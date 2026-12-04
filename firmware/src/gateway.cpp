#include <Arduino.h>
#include <HX711.h>
#include <ctime>
#include <bootloader_random.h>
#include <esp_partition.h>
#include <esp_system.h>
#include <freertos/semphr.h>

#include "microphone_capture.h"
#include "sensor_publisher.h"
#include "sensor_queue.h"
#include "task_priorities.h"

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

uint64_t newQueueSequenceSeed() {
  uint64_t seed;
  // The RF entropy source is unavailable before Wi-Fi starts.
  bootloader_random_enable();
  esp_fill_random(&seed, sizeof(seed));
  bootloader_random_disable();
  // Start above the sequence range used by firmware that counted from 1.
  return seed | (uint64_t{1} << 62);
}

HX711 scale;
constexpr float calibrationFactor = 735.7f;
constexpr int tareSamples = 8;
constexpr uint32_t weightIntervalMs = 500;
int tareCount = 0;
int64_t tareTotal = 0;
uint32_t lastWeightCheck = 0;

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

void readNodeUart() {
  // Limit each pass so a noisy UART can't starve the local scale.
  for (int i = 0; i < 256 && Serial1.available(); ++i) {
    SensorKind sensor;
    float value;
    if (nodeInput.push(static_cast<char>(Serial1.read()), sensor, value)) {
      enqueue(sensor, value);
      Serial.printf("Node UART | %s = %.3f\n", labelFor(sensor).name, value);
    }
  }
}

void readScale() {
  const uint32_t now = millis();
  if (tareCount < tareSamples && scale.is_ready()) {
    tareTotal += scale.read();
    if (++tareCount == tareSamples) {
      scale.set_offset(tareTotal / tareSamples);
      Serial.println("tare complete");
    }
    return;
  }

  if (now - lastWeightCheck < weightIntervalMs) return;
  lastWeightCheck = now;
  if (!scale.is_ready()) {
    Serial.println("HX711 not ready");
    return;
  }
  if (tareCount < tareSamples) return;

  const long raw = scale.read();
  const float grams = (raw - scale.get_offset()) / calibrationFactor;
  enqueue(SensorKind::Weight, grams);
  Serial.printf("Raw    | %ld\nWeight | %.2f g\n\n", raw, grams);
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
  Serial1.setRxBufferSize(2048);
  Serial1.begin(sensorUartBaud, SERIAL_8N1, gatewayRxPin, -1);
  Serial.printf("Sensor UART RX on GPIO %d\n", gatewayRxPin);
  scale.begin(5, 4);  // DT=GPIO5, SCK=GPIO4
  Serial.println("Keep the scale unloaded for tare");

  if (queuePartition.begin() && outbox.begin(newQueueSequenceSeed())) queueMutex = xSemaphoreCreateMutex();
  if (!queueMutex) Serial.println("Sensor Flash queue unavailable: check partition table");

#if __has_include("gateway_wifi.h")
  beginSensorPublisher();
  if (queueMutex && xTaskCreate(uploadReadings, "kaew-upload", 8192, nullptr, TaskPriority::upload, nullptr) != pdPASS) {
    Serial.println("Could not start sensor upload task; readings will remain queued");
  }
  if (!startMicrophoneCapture()) Serial.println("Voice unavailable: check KAEW_DEVICE_TOKEN, PSRAM and I2S");
#else
  Serial.println("Cloud upload disabled: configure include/gateway_wifi.h");
#endif
}

void loop() {
  readNodeUart();
  readScale();
  delay(1);
}
