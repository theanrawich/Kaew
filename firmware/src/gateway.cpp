#include <Arduino.h>
#include <DallasTemperature.h>
#include <OneWire.h>
#include <ctime>
#include <bootloader_random.h>
#include <esp_partition.h>
#include <esp_system.h>
#include <freertos/semphr.h>

#include "microphone_capture.h"
#include "sensor_publisher.h"
#include "sensor_queue.h"
#include "speaker_playback.h"
#include "tds.h"
#include "task_priorities.h"

// On/off switches come from platformio.ini; a device left out defaults to on.
#ifndef USE_TEMP
#define USE_TEMP 1
#endif
#ifndef USE_MIC
#define USE_MIC 1
#endif
#ifndef USE_DISPLAY
#define USE_DISPLAY 1
#endif

#if USE_DISPLAY
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Wire.h>
#endif

namespace {

class QueuePartition : public SensorQueueStorage {
public:
  bool begin() {
    partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                         static_cast<esp_partition_subtype_t>(0x40), "sensor_queue");
    return partition && !partition->encrypted && partition->size >= 0x40000;
  }

  size_t size() const override { return partition->size; }

  bool read(size_t offset, void* data, size_t length) override {
    return esp_partition_read(partition, offset, data, length) == ESP_OK;
  }

  bool write(size_t offset, const void* data, size_t length) override {
    return esp_partition_write(partition, offset, data, length) == ESP_OK;
  }

  bool eraseSector(size_t offset) override {
    return esp_partition_erase_range(partition, offset, sectorSize) == ESP_OK;
  }

private:
  const esp_partition_t* partition = nullptr;
};

QueuePartition queuePartition;
SensorQueue outbox(queuePartition);
SemaphoreHandle_t queueMutex = nullptr;
SensorUartReader nodeInput;
#if USE_DISPLAY
constexpr int displayWidth = 128;
constexpr int displayHeight = 64;
Adafruit_SSD1306 display(displayWidth, displayHeight, &Wire, -1);
bool displayReady = false;
time_t lastDisplayedSecond = 0;
bool syncingMessageDisplayed = false;
// After setup, the display task is the only task that accesses Wire.

void updateDisplay() {
  if (!displayReady) return;
  const time_t now = std::time(nullptr);
  if (now < 1700000000) {
    if (syncingMessageDisplayed) return;
    syncingMessageDisplayed = true;
  } else {
    if (now == lastDisplayedSecond) return;
    lastDisplayedSecond = now;
  }
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.println(F("KAEW GATEWAY"));
  display.drawLine(0, 12, displayWidth - 1, 12, SSD1306_WHITE);
  if (now >= 1700000000) {
    struct tm localTime;
    if (localtime_r(&now, &localTime)) {
      char clockText[9];
      std::strftime(clockText, sizeof(clockText), "%H:%M:%S", &localTime);
      display.setTextSize(2);
      display.setCursor(8, 24);
      display.println(clockText);
      char dateText[16];
      std::strftime(dateText, sizeof(dateText), "%d/%m/%Y", &localTime);
      display.setTextSize(1);
      display.setCursor(34, 49);
      display.println(dateText);
    }
  } else {
    display.setCursor(8, 30);
    display.println(F("Syncing time..."));
  }
  display.display();
}

void runDisplay(void*) {
  for (;;) {
    updateDisplay();
    vTaskDelay(pdMS_TO_TICKS(100));
  }
}

void beginDisplay() {
  Wire.begin(DISPLAY_SDA_PIN, DISPLAY_SCL_PIN);
  displayReady = display.begin(SSD1306_SWITCHCAPVCC, 0x3C);
  if (!displayReady) displayReady = display.begin(SSD1306_SWITCHCAPVCC, 0x3D);
  if (!displayReady) {
    Serial.println("OLED not detected at I2C address 0x3C or 0x3D");
    return;
  }
  display.setRotation(2); // Rotate 180 degrees to match the OLED mounting.
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.println(F("KAEW GATEWAY"));
  display.display();
}
#endif

uint64_t newQueueSequenceSeed() {
  uint64_t seed;
  // The RF entropy source is unavailable before Wi-Fi starts.
  bootloader_random_enable();
  esp_fill_random(&seed, sizeof(seed));
  bootloader_random_disable();
  // Start above the sequence range used by firmware that counted from 1.
  return seed | (uint64_t{1} << 62);
}

#if USE_TEMP
OneWire oneWire(TEMP_PIN);
DallasTemperature temperature(&oneWire);
#endif
constexpr uint32_t temperatureIntervalMs = 1000;
constexpr uint32_t temperatureConversionMs = 750;  // DS18B20 12-bit conversion time
uint32_t temperatureRequestedAt = 0;
bool temperaturePending = false;
constexpr uint32_t temperatureMaxAgeMs = 10000;  // older than this, TDS falls back to 25 C
constexpr float defaultWaterTempC = 25.0f;
float lastTemperatureC = defaultWaterTempC;
uint32_t lastTemperatureAt = 0;
bool haveTemperature = false;

void enqueue(SensorKind sensor, float value) {
  if (!queueMutex) return;
  const auto now = std::time(nullptr);
  xSemaphoreTake(queueMutex, portMAX_DELAY);
  const auto result = outbox.append(sensor, value, now >= 1700000000 ? now : 0);
  xSemaphoreGive(queueMutex);
  if (result == QueueAppend::DroppedOldest) {
    Serial.println("Sensor Flash queue full: dropped oldest reading");
  } else if (result == QueueAppend::Failed) {
    Serial.println("Sensor reading could not be saved to Flash");
  }
}

// The node sends the raw probe voltage; compensate it with the gateway's own water temperature.
void handleTdsVoltage(float voltage) {
  const bool fresh = haveTemperature && millis() - lastTemperatureAt <= temperatureMaxAgeMs;
  const float waterTempC = fresh ? lastTemperatureC : defaultWaterTempC;
  const float ppm = tdsPpmFromVoltage(voltage, waterTempC);
  if (!validSensorValue(SensorKind::Tds, ppm)) return;
  enqueue(SensorKind::Tds, ppm);
  Serial.printf("Node UART | tds_v = %.3f V @ %.1f C (%s) -> %.1f ppm\n", voltage, waterTempC,
                fresh ? "measured" : "default", ppm);
}

void readNodeUart() {
  // Limit each pass so a noisy UART can't starve the local temperature sensor.
  for (int i = 0; i < 256 && Serial1.available(); ++i) {
    SensorKind sensor;
    float value;
    if (nodeInput.push(static_cast<char>(Serial1.read()), sensor, value)) {
      if (sensor == SensorKind::TdsVoltage) {
        handleTdsVoltage(value);
        continue;
      }
      enqueue(sensor, value);
      Serial.printf("Node UART | %s = %.3f\n", labelFor(sensor).name, value);
    }
  }
}

// Non-blocking: request a conversion, then collect it once the sensor has finished.
void readTemperature() {
#if USE_TEMP
  const uint32_t now = millis();
  if (temperaturePending) {
    if (now - temperatureRequestedAt < temperatureConversionMs) return;
    temperaturePending = false;
    const float celsius = temperature.getTempCByIndex(0);
    if (validSensorValue(SensorKind::Temperature, celsius)) {
      lastTemperatureC = celsius;
      lastTemperatureAt = now;
      haveTemperature = true;
      enqueue(SensorKind::Temperature, celsius);
      Serial.printf("Temperature | %.2f C\n", celsius);
    } else {
      Serial.println("DS18B20 not ready");
    }
    return;
  }
  if (now - temperatureRequestedAt < temperatureIntervalMs) return;
  temperature.requestTemperatures();
  temperatureRequestedAt = now;
  temperaturePending = true;
#endif
}

#if __has_include("gateway_wifi.h")
void uploadReadings(void*) {
  constexpr uint32_t sensorBatchIntervalMs = 1000;
  SensorReading batch[sensorBatchLimit];
  for (;;) {
    if (!sensorUploadReady()) {
      delay(100);
      continue;
    }

    xSemaphoreTake(queueMutex, portMAX_DELAY);
    const size_t count = outbox.peekBatch(batch, sensorBatchLimit);
    xSemaphoreGive(queueMutex);
    if (count == 0) {
      delay(50);
      continue;
    }

    if (!publishSensorBatch(batch, count)) continue;

    // Commit only the readings in the confirmed snapshot, in Flash order.
    for (size_t i = 0; i < count; ++i) {
      bool saved;
      do {
        xSemaphoreTake(queueMutex, portMAX_DELAY);
        saved = outbox.acknowledge(batch[i].sequence);
        xSemaphoreGive(queueMutex);
        if (!saved) {
          Serial.println("Could not acknowledge sensor upload in Flash; retrying");
          delay(1000);
        }
      } while (!saved);
    }
    delay(count == sensorBatchLimit ? 1 : sensorBatchIntervalMs);
  }
}
#endif

}  // namespace

void setup() {
  vTaskPrioritySet(nullptr, TaskPriority::loop);  // loop() runs in this task; see task_priorities.h
  Serial.begin(115200);
#if USE_DISPLAY
  beginDisplay();
  if (displayReady && xTaskCreate(runDisplay, "kaew-display", 4096, nullptr, TaskPriority::display, nullptr) != pdPASS) {
    Serial.println("Could not start OLED display task");
  }
#endif
  Serial1.setRxBufferSize(2048);
  Serial1.begin(sensorUartBaud, SERIAL_8N1, gatewayRxPin, -1);
  Serial.printf("Sensor UART RX on GPIO %d\n", gatewayRxPin);
#if USE_TEMP
  temperature.begin();
  temperature.setWaitForConversion(false);
#else
  Serial.println("Temperature off (USE_TEMP=0): TDS uses 25 C");
#endif

  if (queuePartition.begin() && outbox.begin(newQueueSequenceSeed())) queueMutex = xSemaphoreCreateMutex();
  if (!queueMutex) Serial.println("Sensor Flash queue unavailable: check partition table");

#if __has_include("gateway_wifi.h")
  beginSensorPublisher();
  if (queueMutex && xTaskCreate(uploadReadings, "kaew-upload", 8192, nullptr, TaskPriority::upload, nullptr) != pdPASS) {
    Serial.println("Could not start sensor upload task; readings will remain queued");
  }
#if USE_MIC
  if (!startMicrophoneCapture()) Serial.println("Voice unavailable: check KAEW_DEVICE_TOKEN, PSRAM and I2S");
#else
  Serial.println("Microphone off (USE_MIC=0)");
#endif
#if USE_SPEAKER
  if (!startSpeakerPlayback()) Serial.println("Speaker unavailable: check KAEW_DEVICE_TOKEN, PSRAM and I2S");
#else
  Serial.println("Speaker off (USE_SPEAKER=0)");
#endif
#else
  Serial.println("Cloud upload disabled: configure include/gateway_wifi.h");
#endif
}

void loop() {
  readNodeUart();
  readTemperature();
  delay(1);
}
