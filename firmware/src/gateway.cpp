#include <Arduino.h>
#include <atomic>
#include <DallasTemperature.h>
#include <OneWire.h>
#include <ctime>
#include <bootloader_random.h>
#include <esp_heap_caps.h>
#include <esp_partition.h>
#include <esp_system.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <mbedtls/platform.h>

#include "drink_reminder.h"
#include "gateway_log.h"
#include "gateway_ota.h"
#include "actuator_control.h"
#include "hydration_client.h"
#include "hydration_cycle.h"
#include "microphone_capture.h"
#include "sensor_deadband.h"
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
#ifndef USE_RELAY
#define USE_RELAY 0
#endif

// Reminder settings come from platformio.ini.
#ifndef COUNTDOWN_SEC
#define COUNTDOWN_SEC 1200  // 20 minutes
#endif
#ifndef DISPLAY_ROTATE_SEC
#define DISPLAY_ROTATE_SEC 10  // seconds each of countdown / clock stays on screen
#endif
#ifndef CUP_WEIGHT_G
#define CUP_WEIGHT_G 200
#endif
#ifndef CUP_TOLERANCE_G
#define CUP_TOLERANCE_G 30
#endif
#ifndef HYDRATION_MAX_WATER_ML
#define HYDRATION_MAX_WATER_ML 0
#endif
#ifndef HYDRATION_MAX_PUMP_MS
#define HYDRATION_MAX_PUMP_MS 0
#endif
#ifndef HYDRATION_MAX_REFILL_PULSES
#define HYDRATION_MAX_REFILL_PULSES 5
#endif
#ifndef HYDRATION_PUMP_FLOW_ML_PER_SECOND
#define HYDRATION_PUMP_FLOW_ML_PER_SECOND 0.0f
#endif
#ifndef HYDRATION_STABLE_CHANGE_G
#define HYDRATION_STABLE_CHANGE_G 4
#endif
#ifndef HYDRATION_MIN_DRINK_G
#define HYDRATION_MIN_DRINK_G 8
#endif
#ifndef HYDRATION_MAX_SAMPLE_AGE_MS
#define HYDRATION_MAX_SAMPLE_AGE_MS 1200
#endif
#ifndef MOTOR_RELAY_ACTIVE_LEVEL
#define MOTOR_RELAY_ACTIVE_LEVEL 1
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
SensorUartDedup receivedReadings;
DrinkReminder reminder(COUNTDOWN_SEC * 1000UL, CUP_WEIGHT_G, CUP_TOLERANCE_G);
constexpr HydrationSettings hydrationSettings{
    CUP_WEIGHT_G, HYDRATION_MAX_WATER_ML, CUP_TOLERANCE_G,
    HYDRATION_STABLE_CHANGE_G, HYDRATION_MIN_DRINK_G, HYDRATION_MAX_SAMPLE_AGE_MS,
    HYDRATION_MAX_PUMP_MS, HYDRATION_MAX_REFILL_PULSES, HYDRATION_PUMP_FLOW_ML_PER_SECOND,
};
HydrationCycle hydration(hydrationSettings);
bool voiceRefillActive = false;
// Written by loop(), read by the display task.
std::atomic<bool> tankEmptyAlert{false};
#if __has_include("gateway_wifi.h")
void queueAlert(AlertKind kind);
#endif
#if USE_RELAY && HYDRATION_MAX_WATER_ML > 0
static_assert(MOTOR_RELAY_ACTIVE_LEVEL == 0 || MOTOR_RELAY_ACTIVE_LEVEL == 1,
              "Set the measured relay polarity before enabling the pump");
static_assert(HYDRATION_MAX_WATER_ML > 0 && HYDRATION_MAX_PUMP_MS > 0,
              "Calibrate the cup and pump before enabling the relay");
#endif

void updatePumpOutput() {
  voiceRefillActive = voiceRefillActive && hydration.refilling();
  setHydrationRelay(hydration.pumpOn(), voiceRefillActive);
  // The automatic refill has its own checks; the web button gets the same ones here.
  allowManualPour(!hydration.refilling() && hydration.canPour(millis()));

  const bool tankEmpty = hydration.tankEmpty(millis());
  if (tankEmptyAlert.exchange(tankEmpty) != tankEmpty) {
    gatewayLog("Hydration", tankEmpty ? "tank empty: pump locked until the tank is refilled"
                                      : "tank refilled: pump unlocked");
  }
#if __has_include("gateway_wifi.h")
  // Queue the cloud alert on a confirmed dry reading, once per wet-to-dry cycle
  // and at most every 10 minutes so a flickering sensor cannot spam.
  constexpr uint32_t tankAlertGapMs = 10UL * 60 * 1000;
  static bool tankDryAlerted = false;
  static bool tankAlertSent = false;
  static uint32_t tankAlertAt = 0;
  const uint32_t now = millis();
  if (!tankDryAlerted && hydration.tankReportsDry(now) &&
      (!tankAlertSent || now - tankAlertAt >= tankAlertGapMs)) {
    tankDryAlerted = true;
    tankAlertSent = true;
    tankAlertAt = now;
    queueAlert(AlertKind::TankEmpty);
  } else if (tankDryAlerted && hydration.tankReportsWet(now)) {
    tankDryAlerted = false;
  }
#endif

  const auto report = hydration.takeRefillReport();
  const char* message = nullptr;
  switch (report.kind) {
    case HydrationRefillKind::None: return;
    case HydrationRefillKind::PulseStarted: message = "pulse started"; break;
    case HydrationRefillKind::PulseEnded: message = "pulse ended; waiting for scale"; break;
    case HydrationRefillKind::TargetReached: message = "target reached"; break;
    case HydrationRefillKind::CupRemoved: message = "cup removed"; break;
    case HydrationRefillKind::ScaleStale: message = "weight sample stale"; break;
    case HydrationRefillKind::ScaleUnstable: message = "scale did not settle"; break;
    case HydrationRefillKind::NoWeightGain: message = "weight gain too small"; break;
    case HydrationRefillKind::PulseLimit: message = "pulse limit reached"; break;
    case HydrationRefillKind::TankEmpty: message = "tank empty; refill stopped"; break;
    case HydrationRefillKind::LowFlow: message = "pump flow too low; refill stopped"; break;
  }
  gatewayLog("Hydration", "%s; pulse=%u weight=%.2f g delta=%.2f g target=%u mL age=%lu ms",
             message, report.pulse, report.weightG, report.weightG - report.startWeightG,
             static_cast<unsigned>(report.targetMl), static_cast<unsigned long>(report.sampleAgeMs));
#if __has_include("gateway_wifi.h")
  if (report.kind == HydrationRefillKind::LowFlow) queueAlert(AlertKind::LowFlow);
#endif
}

#if __has_include("gateway_wifi.h")
// Wi-Fi signal strength: > -60 dBm good, -60..-75 fair, < -75 weak (uploads time out).
void logWifiSignal() {
  static uint32_t lastLoggedAt = 0;
  const uint32_t now = millis();
  if (now - lastLoggedAt < 10000) return;
  lastLoggedAt = now;
  if (WiFi.status() == WL_CONNECTED) {
    gatewayLog("WiFi", "%s RSSI %d dBm, IP %s, DNS %s", WiFi.SSID().c_str(), WiFi.RSSI(),
               WiFi.localIP().toString().c_str(), WiFi.dnsIP().toString().c_str());
  } else {
    gatewayLog("WiFi", "not connected (status %d)", static_cast<int>(WiFi.status()));
  }
}

QueueHandle_t hydrationRequests = nullptr;
QueueHandle_t hydrationReplies = nullptr;

void fetchHydrationDecisions(void*) {
  for (;;) {
    HydrationEvent event;
    if (xQueueReceive(hydrationRequests, &event, portMAX_DELAY) != pdPASS) continue;
    if (!cloudUploadReady() || millis() - event.startedAt >= HydrationCycle::responseWindowMs) continue;
    HydrationReply reply{};
    // A failed decision can still carry the reminder to use offline for the user's range.
    if (requestHydrationDecision(event, hydrationSettings.maxWaterMl, reply) || reply.fallbackMinutes) {
      xQueueOverwrite(hydrationReplies, &reply);
    }
  }
}
#endif

void processCupWeight(float grams, uint32_t now) {
  reminder.onWeight(grams, now);
#if __has_include("gateway_wifi.h")
  const bool online = hydrationRequests && cloudUploadReady();
  if (hydration.onWeight(grams, now, !online || !speakerStartupPending()) && online) {
    xQueueOverwrite(hydrationRequests, &hydration.event());
  }
#else
  hydration.onWeight(grams, now);
#endif
  updatePumpOutput();
}

void updateHydration() {
  if (!hydration.enabled()) return;
  const uint32_t now = millis();
#if USE_MIC
  if (takeVoiceFullRefillRequest() && !voiceRefillActive && reserveRelayForVoiceRefill()) {
    voiceRefillActive = hydration.requestFullRefill(now);
    updatePumpOutput();
    if (voiceRefillActive) {
      announceVoiceRefillStarted();
      gatewayLog("Hydration", "voice command: target %u mL",
                 static_cast<unsigned>(hydrationSettings.maxWaterMl));
    }
  }
#endif
  bool online = false;
#if __has_include("gateway_wifi.h")
  online = hydrationRequests && cloudUploadReady();
  HydrationReply reply;
  if (hydrationReplies && xQueueReceive(hydrationReplies, &reply, 0) == pdPASS) {
    if (reply.fallbackMinutes) {
      // A new cup starts at the user's range instead of the built-in 20 minutes; a pending
      // event still waiting for the AI shows it at once.
      hydration.setFallbackMinutes(reply.fallbackMinutes);
      reminder.setDefaultMinutes(reply.fallbackMinutes);
      if (hydration.pending() && reply.id == hydration.event().id &&
          now - hydration.event().startedAt < HydrationCycle::responseWindowMs) {
        reminder.setCycleMinutes(reply.fallbackMinutes);
      }
    }
    const uint8_t minutes = hydration.resolve(reply.id, reply.reminderMinutes, reply.targetWaterMl, now,
                                              reply.fallbackMinutes);
    if (minutes) {
      reminder.setCycleMinutes(minutes);
      gatewayLog("Hydration", "Typhoon: %u min, target %u mL",
                 static_cast<unsigned>(minutes), static_cast<unsigned>(reply.targetWaterMl));
    }
  }
#endif
  const uint8_t minutes = hydration.tick(now, online);
  if (minutes) {
    reminder.setCycleMinutes(minutes);
    gatewayLog("Hydration", "fallback: %u min", static_cast<unsigned>(minutes));
  }
  // The switch is checked only when the refill is due, so turning it back on still refills this reminder.
  if (hydration.scheduledRefill() && automaticRefillEnabled() && reminder.state() != ReminderState::Idle &&
      reminder.remainingMs(now) <= HydrationCycle::refillLeadMs && hydration.startScheduledRefill(now)) {
    gatewayLog("Hydration", "refill %u s before the reminder",
               static_cast<unsigned>(HydrationCycle::refillLeadMs / 1000));
  }
  updatePumpOutput();
}

#if USE_DISPLAY
constexpr int displayWidth = 128;
constexpr int displayHeight = 64;
Adafruit_SSD1306 display(displayWidth, displayHeight, &Wire, -1);
bool displayReady = false;
uint64_t lastDisplayKey = UINT64_MAX;  // Never equals a real key, so the first frame always draws.
// After setup, the display task is the only task that accesses Wire.

void drawWifiStatus(bool connected) {
  constexpr int x = displayWidth - 11;
  if (connected) {
    display.fillRect(x, 6, 2, 3, SSD1306_WHITE);
    display.fillRect(x + 4, 4, 2, 5, SSD1306_WHITE);
    display.fillRect(x + 8, 2, 2, 7, SSD1306_WHITE);
  } else {
    display.drawLine(x + 2, 2, x + 8, 8, SSD1306_WHITE);
    display.drawLine(x + 8, 2, x + 2, 8, SSD1306_WHITE);
  }
}

void drawClock(time_t now) {
  struct tm localTime;
  if (now < 1700000000 || !localtime_r(&now, &localTime)) {
    display.setCursor(8, 30);
    display.println(F("Syncing time..."));
    return;
  }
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

void updateDisplay() {
  if (!displayReady) return;
  const uint32_t nowMs = millis();
  const time_t now = std::time(nullptr);
  const ReminderState state = reminder.state();
  const uint32_t remainingSec = (reminder.remainingMs(nowMs) + 999) / 1000;
  const bool synced = now >= 1700000000;
#if __has_include("gateway_wifi.h")
  const bool wifiConnected = WiFi.status() == WL_CONNECTED;
#else
  const bool wifiConnected = false;
#endif

  // Counting alternates countdown / clock every DISPLAY_ROTATE_SEC, starting with the countdown.
  const uint32_t rotateMs = DISPLAY_ROTATE_SEC * 1000UL;
  const bool showCountdown =
      state == ReminderState::Counting && ((nowMs - reminder.startedMs()) / rotateMs) % 2 == 0;

  // Redraw only when something visible changes.
  uint64_t key = static_cast<uint64_t>(state) << 60 | static_cast<uint64_t>(showCountdown) << 56;
  key |= showCountdown ? remainingSec : (synced ? static_cast<uint64_t>(now) : 0);
  if (state == ReminderState::Alarm) key |= static_cast<uint64_t>((nowMs / 500) & 1) << 55;  // blink
  key |= static_cast<uint64_t>(wifiConnected) << 54;
  const bool tankEmpty = tankEmptyAlert.load();
  key |= static_cast<uint64_t>(tankEmpty) << 53;
  if (key == lastDisplayKey) return;
  lastDisplayKey = key;

  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  display.setCursor(0, 0);
  if (tankEmpty) {
    display.println(F("REFILL WATER TANK"));
  } else {
    switch (state) {
      case ReminderState::Idle: display.println(F("PLACE CUP ON SCALE")); break;
      case ReminderState::Counting: display.println(showCountdown ? F("COUNTDOWN") : F("KAEW GATEWAY")); break;
      case ReminderState::Alarm: display.println(F("TIME'S UP!")); break;
    }
  }
  drawWifiStatus(wifiConnected);
  display.drawLine(0, 12, displayWidth - 1, 12, SSD1306_WHITE);

  if (state == ReminderState::Alarm) {
    if ((nowMs / 500) & 1) {
      display.setTextSize(2);
      display.setCursor(16, 28);
      display.println(F("LIFT CUP"));
    }
  } else if (showCountdown) {
    char countdownText[8];
    snprintf(countdownText, sizeof(countdownText), "%02u:%02u", static_cast<unsigned>(remainingSec / 60),
             static_cast<unsigned>(remainingSec % 60));
    display.setTextSize(3);
    display.setCursor(19, 26);
    display.println(countdownText);
  } else {
    drawClock(now);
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
    gatewayLog("Display", "OLED not detected at I2C address 0x3C or 0x3D");
    return;
  }
  display.setRotation(2); // Rotate 180 degrees to match the OLED mounting.
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.println(F("KAEW GATEWAY"));
  drawWifiStatus(false);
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
float lastTemperatureC = 25.0f;  // latest DS18B20 reading; 25 C only until the first one arrives
bool haveTemperature = false;

SensorDeadband deadband;  // Used only by loop().

// loop() controls the pump, so it never writes Flash or waits for queueMutex itself.
// It hands readings to kaew-store through this RAM queue; a Flash sector erase or an
// upload holding the mutex then delays only kaew-store, not the pump stop.
struct PendingReading {
  int64_t capturedAt;
  float value;
  SensorKind sensor;
  uint8_t nodeId;
};
constexpr UBaseType_t pendingReadingCapacity = 64;  // ~15 s of readings at the normal rate
QueueHandle_t pendingReadings = nullptr;

void enqueue(SensorKind sensor, float value, uint8_t nodeId = gatewayNodeId) {
  if (!pendingReadings) return;
  if (!deadband.shouldSend(sensor, value, millis(), nodeId)) return;
  const auto now = std::time(nullptr);
  const PendingReading reading{now >= 1700000000 ? now : 0, value, sensor, nodeId};
  if (xQueueSend(pendingReadings, &reading, 0) != pdPASS) {
    gatewayLog("Sensor", "RAM queue full: reading dropped");
  }
}

void storeReadings(void*) {
  for (;;) {
    PendingReading reading;
    if (xQueueReceive(pendingReadings, &reading, portMAX_DELAY) != pdPASS) continue;
    xSemaphoreTake(queueMutex, portMAX_DELAY);
    const auto result = outbox.append(reading.sensor, reading.value, reading.capturedAt, reading.nodeId);
    xSemaphoreGive(queueMutex);
    if (result == QueueAppend::DroppedOldest) {
      gatewayLog("Sensor", "Flash queue full: dropped oldest reading");
    } else if (result == QueueAppend::Failed) {
      gatewayLog("Sensor", "reading could not be saved to Flash");
    }
  }
}

// The node sends the raw probe voltage; compensate it with the gateway's own water temperature.
void handleTdsVoltage(float voltage, uint8_t nodeId) {
  const float waterTempC = lastTemperatureC;
  const float ppm = tdsPpmFromVoltage(voltage, waterTempC);
  if (!validSensorValue(SensorKind::Tds, ppm)) return;
  enqueue(SensorKind::Tds, ppm, nodeId);
  char note[32];
  snprintf(note, sizeof(note), "@ %.1f C (%s)", waterTempC, haveTemperature ? "measured" : "default");
  gatewayLogSensor(nodeId, GatewaySensorCells().set(ColTds, ppm).set(ColTdsVoltage, voltage), note);
}

void readNodeUart() {
  // Limit each pass so a noisy UART can't starve the local temperature sensor.
  for (int i = 0; i < 256 && Serial1.available(); ++i) {
    uint8_t nodeId;
    SensorKind sensor;
    float value;
    uint32_t sequence;
    if (nodeInput.push(static_cast<char>(Serial1.read()), nodeId, sensor, value, sequence)) {
      const bool firstDelivery = receivedReadings.accept(nodeId, sensor, sequence);
      if (sequence) {
        char ack[24];
        const int length = snprintf(ack, sizeof(ack), sensorUartAckFormat, static_cast<unsigned>(nodeId),
                                    static_cast<unsigned long>(sequence));
        // ACK duplicates too. Let the node retry if the TX FIFO has no room.
        if (Serial1.availableForWrite() >= length) {
          Serial1.write(reinterpret_cast<const uint8_t*>(ack), length);
        }
      }
      if (!firstDelivery) continue;
      if (sensor == SensorKind::TdsVoltage) {
        handleTdsVoltage(value, nodeId);
        continue;
      }
      if (sensor == SensorKind::Weight) processCupWeight(value, millis());
      if (sensor == SensorKind::WaterLevel) {
        hydration.onTankLevel(value >= 0.5f, millis());
        updatePumpOutput();
      }
      enqueue(sensor, value, nodeId);
      switch (sensor) {
        case SensorKind::Temperature: gatewayLogSensor(nodeId, ColTemperature, value); break;
        case SensorKind::Tds: gatewayLogSensor(nodeId, ColTds, value); break;
        case SensorKind::TdsVoltage: gatewayLogSensor(nodeId, ColTdsVoltage, value); break;
        case SensorKind::Weight: gatewayLogSensor(nodeId, ColWeight, value); break;
        case SensorKind::WaterLevel: gatewayLogSensor(nodeId, ColWaterLevel, value); break;
      }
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
      haveTemperature = true;
      enqueue(SensorKind::Temperature, celsius);
      gatewayLogSensor(0, ColTemperature, celsius);
    } else {
      gatewayLog("Temperature", "DS18B20 not ready");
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
struct ReminderEvent {
  uint64_t sequence;
  uint32_t raisedAt;
  AlertKind kind;
};

QueueHandle_t reminderEvents = nullptr;

void queueAlert(AlertKind kind) {
  if (!reminderEvents) return;
  uint64_t sequence;
  esp_fill_random(&sequence, sizeof(sequence));
  const ReminderEvent event{sequence | 1, millis(), kind};
  if (xQueueSend(reminderEvents, &event, 0) != pdPASS) {
    gatewayLog("Telegram", "%s alert dropped: queue full", alertName(kind));
  }
}

// Keep an event through brief outages, then discard it once it is too old to be useful.
void uploadAlert() {
  constexpr uint32_t reminderLifetimeMs = 120000;
  static bool retryPending = false;
  static uint32_t lastAttempt = 0;

  ReminderEvent event;
  if (!reminderEvents || xQueuePeek(reminderEvents, &event, 0) != pdPASS) return;

  const uint32_t now = millis();
  if (now - event.raisedAt >= reminderLifetimeMs) {
    xQueueReceive(reminderEvents, &event, 0);
    retryPending = false;
    gatewayLog("Telegram", "%s alert expired before delivery", alertName(event.kind));
    return;
  }
  if (!cloudUploadReady() || (retryPending && now - lastAttempt < uploadRetryMs)) return;

  const int status = publishAlert(event.sequence, event.kind);
  if (status == 204) {
    xQueueReceive(reminderEvents, &event, 0);
    retryPending = false;
    gatewayLog("Telegram", "%s alert delivered", alertName(event.kind));
  } else {
    lastAttempt = millis();
    retryPending = true;
    gatewayLog("Telegram", "%s alert not delivered (HTTP %d); retrying", alertName(event.kind), status);
  }
}
#endif

// Advances the countdown and queues an alert when it expires.
void updateReminder() {
  static ReminderState lastState = ReminderState::Idle;
  reminder.tick(millis());
  const ReminderState state = reminder.state();
  if (state == lastState) return;
  lastState = state;
  switch (state) {
    case ReminderState::Idle: gatewayLog("Reminder", "cup lifted: idle"); break;
    case ReminderState::Counting: gatewayLog("Reminder", "cup placed: counting %d s", COUNTDOWN_SEC); break;
    case ReminderState::Alarm:
      gatewayLog("Reminder", "time's up");
#if __has_include("gateway_wifi.h")
      queueAlert(AlertKind::Drink);
#endif
      break;
  }
}

#if __has_include("gateway_wifi.h")
void uploadReadings(void*) {
  constexpr uint32_t sensorBatchIntervalMs = 1000;
  SensorReading batch[sensorBatchLimit];
  for (;;) {
    uploadAlert();
    if (!queueMutex || !sensorUploadReady()) {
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
          gatewayLog("Sensor", "could not acknowledge upload in Flash; retrying");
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
  gatewayLogHeader();
#if __has_include("gateway_wifi.h")
  // Concurrent cloud connections exhaust the SDK's internal-only TLS heap.
  // Install the allocator before starting any HTTPS tasks.
  if (psramFound()) {
    const int status = mbedtls_platform_set_calloc_free(
        [](size_t count, size_t size) -> void* {
          return heap_caps_calloc_prefer(count, size, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
                                         MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        },
        heap_caps_free);
    gatewayLog("TLS", "%s", status == 0 ? "PSRAM allocator active" : "PSRAM allocator setup failed");
  }
#endif
  beginActuatorControl();
  logGatewayFirmware();
#if USE_DISPLAY
  beginDisplay();
  if (displayReady && xTaskCreate(runDisplay, "kaew-display", 4096, nullptr, TaskPriority::display, nullptr) != pdPASS) {
    gatewayLog("Display", "could not start OLED display task");
  }
#endif
  Serial1.setRxBufferSize(2048);
  Serial1.begin(sensorUartBaud, SERIAL_8N1, UART_RX_PIN, UART_TX_PIN);
  gatewayLog("Node UART", "RX on GPIO %d, ACK TX on GPIO %d", UART_RX_PIN, UART_TX_PIN);
#if USE_TEMP
  temperature.begin();
  temperature.setWaitForConversion(false);
#else
  gatewayLog("Temperature", "off (USE_TEMP=0): TDS uses 25 C");
#endif

  if (queuePartition.begin() && outbox.begin(newQueueSequenceSeed())) queueMutex = xSemaphoreCreateMutex();
  if (queueMutex) {
    pendingReadings = xQueueCreate(pendingReadingCapacity, sizeof(PendingReading));
    if (!pendingReadings ||
        xTaskCreate(storeReadings, "kaew-store", 4096, nullptr, TaskPriority::store, nullptr) != pdPASS) {
      if (pendingReadings) vQueueDelete(pendingReadings);
      pendingReadings = nullptr;
      gatewayLog("Sensor", "could not start storage task");
    }
  } else {
    gatewayLog("Sensor", "Flash queue unavailable: check partition table");
  }

#if __has_include("gateway_wifi.h")
#if USE_SPEAKER
  if (!startSpeakerPlayback()) gatewayLog("Speaker", "could not start I2S or playback task");
#else
  gatewayLog("Speaker", "off (USE_SPEAKER=0)");
#endif
  beginSensorPublisher();
  if (hydration.enabled() && sensorDeviceToken[0]) {
    hydrationRequests = xQueueCreate(1, sizeof(HydrationEvent));
    hydrationReplies = xQueueCreate(1, sizeof(HydrationReply));
    if (!hydrationRequests || !hydrationReplies ||
        xTaskCreate(fetchHydrationDecisions, "kaew-hydration", 8192, nullptr,
                    TaskPriority::upload, nullptr) != pdPASS) {
      if (hydrationRequests) vQueueDelete(hydrationRequests);
      if (hydrationReplies) vQueueDelete(hydrationReplies);
      hydrationRequests = nullptr;
      hydrationReplies = nullptr;
      gatewayLog("Hydration", "Typhoon task unavailable; using fallback");
    }
  }
  if (sensorDeviceToken[0]) {
    reminderEvents = xQueueCreate(4, sizeof(ReminderEvent));
    if (!reminderEvents) gatewayLog("Telegram", "could not create reminder queue");
  }
  if ((queueMutex || reminderEvents) &&
      xTaskCreate(uploadReadings, "kaew-upload", 8192, nullptr, TaskPriority::upload, nullptr) != pdPASS) {
    if (reminderEvents) vQueueDelete(reminderEvents);
    reminderEvents = nullptr;
    gatewayLog("Cloud", "could not start upload task");
  }
#if USE_MIC
  if (!startMicrophoneCapture()) gatewayLog("Mic", "voice unavailable: check KAEW_DEVICE_TOKEN, PSRAM and I2S");
#else
  gatewayLog("Mic", "off (USE_MIC=0)");
#endif
#else
  gatewayLog("Cloud", "upload disabled: configure include/gateway_wifi.h");
#endif
}

void loop() {
  if (serviceGatewayOta()) {
    delay(1);
    return;
  }
  readNodeUart();
  updateHydration();
  updateReminder();
  readTemperature();
#if __has_include("gateway_wifi.h")
  logWifiSignal();
#endif
  delay(1);
}
