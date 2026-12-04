#ifndef USE_RELAY
#define USE_RELAY 0
#endif

#if USE_RELAY

#include <Arduino.h>

#ifndef MOTOR_RELAY_PIN
#define MOTOR_RELAY_PIN 47
#endif
#ifndef MOTOR_RELAY_ACTIVE_LEVEL
#define MOTOR_RELAY_ACTIVE_LEVEL HIGH
#endif

namespace {
constexpr uint8_t relayOnLevel = MOTOR_RELAY_ACTIVE_LEVEL;
constexpr uint8_t relayOffLevel = relayOnLevel == HIGH ? LOW : HIGH;
}

void initializeActuatorOutput() {
  digitalWrite(MOTOR_RELAY_PIN, relayOffLevel);
  pinMode(MOTOR_RELAY_PIN, OUTPUT);
  digitalWrite(MOTOR_RELAY_PIN, relayOffLevel);
}

#else

void initializeActuatorOutput() {}

#endif

#if USE_RELAY && __has_include("gateway_wifi.h")

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <ctime>
#include <freertos/queue.h>

#include "gateway_wifi.h"
#include "render_ca.h"
#include "task_priorities.h"

#ifndef KAEW_DEVICE_TOKEN
#define KAEW_DEVICE_TOKEN ""
#endif

namespace {
constexpr char commandEndpoint[] = "https://kaew-cloud.onrender.com/api/actuator/command";
constexpr char deviceToken[] = KAEW_DEVICE_TOKEN;
constexpr uint32_t relayPollOffMs = 750;
constexpr uint32_t relayPollOnMs = 250;
constexpr uint32_t relayRetryMs = 500;
constexpr uint32_t relayWatchdogTickMs = 20;

struct ActuatorCommand {
  bool on;
  uint32_t leaseMs;
};

QueueHandle_t actuatorCommandQueue = nullptr;

void publishActuatorCommand(bool on, uint32_t leaseMs) {
  if (!actuatorCommandQueue) return;
  const ActuatorCommand command{on && leaseMs > 0, on ? leaseMs : 0};
  xQueueOverwrite(actuatorCommandQueue, &command);
}

bool readActuatorCommand(bool& requestedOn, uint32_t& leaseMs) {
  WiFiClientSecure client;
  client.setCACert(renderCa);
  client.setHandshakeTimeout(5);
  HTTPClient http;
  http.setReuse(false);
  http.setConnectTimeout(1500);
  http.setTimeout(1500);
  http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
  if (!http.begin(client, commandEndpoint)) return false;
  http.addHeader("Authorization", String("Bearer ") + deviceToken);
  const int status = http.GET();
  if (status != HTTP_CODE_OK) {
    http.end();
    return false;
  }

  JsonDocument response;
  const String payload = http.getString();
  http.end();
  if (payload.length() == 0) return false;
  const DeserializationError error = deserializeJson(response, payload);
  if (error) return false;
  requestedOn = response["on"].as<bool>();
  leaseMs = response["leaseMs"] | 0U;
  const uint64_t expiresAt = response["expiresAt"] | 0ULL;
  const std::time_t now = std::time(nullptr);
  const uint64_t nowMs = now > 0 ? static_cast<uint64_t>(now) * 1000ULL : 0;
  if (!requestedOn || expiresAt <= nowMs) {
    requestedOn = false;
    leaseMs = 0;
  } else if (expiresAt - nowMs < leaseMs) {
    leaseMs = static_cast<uint32_t>(expiresAt - nowMs);
  }
  return true;
}

void pollActuator(void*) {
  uint32_t nextPollAt = millis();
  for (;;) {
    if (!deviceToken[0] || WiFi.status() != WL_CONNECTED || std::time(nullptr) < 1700000000) {
      delay(100);
      continue;
    }
    if (static_cast<int32_t>(millis() - nextPollAt) < 0) {
      delay(20);
      continue;
    }

    bool requestedOn = false;
    uint32_t leaseMs = 0;
    if (!readActuatorCommand(requestedOn, leaseMs)) {
      nextPollAt = millis() + relayRetryMs;
      continue;
    }
    if (requestedOn && leaseMs > 0) {
      publishActuatorCommand(true, leaseMs);
      nextPollAt = millis() + relayPollOnMs;
    } else {
      publishActuatorCommand(false, 0);
      nextPollAt = millis() + relayPollOffMs;
    }
  }
}

void enforceMotorLease(void*) {
  bool motorOn = false;
  uint32_t motorLeaseDeadlineMs = 0;
  for (;;) {
    ActuatorCommand command{};
    if (xQueueReceive(actuatorCommandQueue, &command, pdMS_TO_TICKS(relayWatchdogTickMs)) == pdPASS) {
      if (command.on && command.leaseMs > 0) {
        motorLeaseDeadlineMs = millis() + command.leaseMs;
        if (!motorOn) {
          digitalWrite(MOTOR_RELAY_PIN, relayOnLevel);
          motorOn = true;
          Serial.println("Actuator | motor running");
        }
      } else {
        motorLeaseDeadlineMs = 0;
        if (motorOn) {
          digitalWrite(MOTOR_RELAY_PIN, relayOffLevel);
          motorOn = false;
          Serial.println("Actuator | motor stopped");
        }
      }
    }

    if (motorOn && motorLeaseDeadlineMs != 0 &&
        static_cast<int32_t>(millis() - motorLeaseDeadlineMs) >= 0) {
      digitalWrite(MOTOR_RELAY_PIN, relayOffLevel);
      motorOn = false;
      motorLeaseDeadlineMs = 0;
      Serial.println("Actuator | lease expired; motor stopped");
    }
  }
}
}  // namespace

bool startActuatorControl() {
  if (!deviceToken[0]) return false;
  actuatorCommandQueue = xQueueCreate(1, sizeof(ActuatorCommand));
  if (!actuatorCommandQueue) return false;
  if (xTaskCreate(enforceMotorLease, "kaew-motor-safe", 2048, nullptr, TaskPriority::actuatorSafety, nullptr) != pdPASS) {
    return false;
  }
  if (xTaskCreate(pollActuator, "kaew-actuator", 6144, nullptr, TaskPriority::actuatorPoll, nullptr) != pdPASS) {
    return false;
  }
  return true;
}

#else

bool startActuatorControl() { return false; }

#endif
