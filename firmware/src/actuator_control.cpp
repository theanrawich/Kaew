#include <Arduino.h>
#include <ctime>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "actuator_control.h"
#include "task_priorities.h"

#ifndef USE_RELAY
#define USE_RELAY 0
#endif
#ifndef MOTOR_RELAY_PIN
#define MOTOR_RELAY_PIN 47
#endif
#ifndef MOTOR_RELAY_ACTIVE_HIGH
#define MOTOR_RELAY_ACTIVE_HIGH 1
#endif
#ifndef MOTOR_MAX_ON_MS
#define MOTOR_MAX_ON_MS 15000UL
#endif

namespace {
portMUX_TYPE relayMux = portMUX_INITIALIZER_UNLOCKED;
bool relayOn = false;
bool manualRelayRequested = false;
bool hydrationRelayRequested = false;
bool relayWatchdogTripped = false;
uint32_t relayStartedAtMs = 0;

constexpr uint8_t relayOnLevel = MOTOR_RELAY_ACTIVE_HIGH ? HIGH : LOW;
constexpr uint8_t relayOffLevel = MOTOR_RELAY_ACTIVE_HIGH ? LOW : HIGH;

void updateRelayOutputLocked() {
  const bool shouldBeOn = !relayWatchdogTripped && (manualRelayRequested || hydrationRelayRequested);
  if (shouldBeOn && !relayOn) relayStartedAtMs = millis();
  relayOn = shouldBeOn;
  digitalWrite(MOTOR_RELAY_PIN, relayOn ? relayOnLevel : relayOffLevel);
}

void setManualRelay(bool open) {
  portENTER_CRITICAL(&relayMux);
  manualRelayRequested = open;
  if (!open && !hydrationRelayRequested) relayWatchdogTripped = false;
  updateRelayOutputLocked();
  portEXIT_CRITICAL(&relayMux);
}

void setHydrationRelayRequest(bool open) {
  portENTER_CRITICAL(&relayMux);
  hydrationRelayRequested = open;
  if (!open && !manualRelayRequested) relayWatchdogTripped = false;
  updateRelayOutputLocked();
  portEXIT_CRITICAL(&relayMux);
}

void relaySafetyTask(void*) {
  for (;;) {
    bool stoppedByWatchdog = false;
    portENTER_CRITICAL(&relayMux);
    if (relayOn && static_cast<uint32_t>(millis() - relayStartedAtMs) >= MOTOR_MAX_ON_MS) {
      manualRelayRequested = false;
      hydrationRelayRequested = false;
      relayOn = false;
      relayWatchdogTripped = true;
      digitalWrite(MOTOR_RELAY_PIN, relayOffLevel);
      stoppedByWatchdog = true;
    }
    portEXIT_CRITICAL(&relayMux);
    if (stoppedByWatchdog) Serial.println("Actuator watchdog | maximum motor-on time reached; relay off");
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}
}  // namespace

#if __has_include("gateway_wifi.h")
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

#include "gateway_wifi.h"
#include "render_ca.h"

#ifndef KAEW_DEVICE_TOKEN
#define KAEW_DEVICE_TOKEN ""
#endif

namespace {
constexpr char deviceToken[] = KAEW_DEVICE_TOKEN;
constexpr char nextCommandEndpoint[] = "https://kaew-cloud.onrender.com/api/actuator/next";
constexpr char acknowledgeEndpoint[] = "https://kaew-cloud.onrender.com/api/actuator/ack";
constexpr uint32_t commandPollIntervalMs = 500;
constexpr uint32_t commandConnectTimeoutMs = 3000;
constexpr uint32_t commandRequestTimeoutMs = 3000;

String lastAppliedCommandId;

bool cloudTimeReady() {
  return WiFi.status() == WL_CONNECTED && std::time(nullptr) >= 1700000000;
}

bool sendRequest(const char* endpoint, bool post, const String& payload, int& status, String& responseBody) {
  WiFiClientSecure client;
  client.setCACert(renderCa);
  client.setHandshakeTimeout(3);

  HTTPClient request;
  request.setConnectTimeout(commandConnectTimeoutMs);
  request.setTimeout(commandRequestTimeoutMs);
  request.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
  if (!request.begin(client, endpoint)) return false;

  request.addHeader("Authorization", String("Bearer ") + deviceToken);
  if (post) request.addHeader("Content-Type", "text/plain; charset=utf-8");
  status = post ? request.POST(payload) : request.GET();
  if (status > 0 && status != 204) responseBody = request.getString();
  request.end();
  return status > 0;
}

bool acknowledgeCommand(const String& id) {
  int status = -1;
  String responseBody;
  const bool connected = sendRequest(acknowledgeEndpoint, true, id, status, responseBody);
  if (!connected || status != 204) return false;
  return true;
}

bool processNextCommand() {
  int status = -1;
  String responseBody;
  const bool connected = sendRequest(nextCommandEndpoint, false, String(), status, responseBody);
  if (!connected) return false;
  if (status == 204) return true;
  if (status != 200) return false;

  JsonDocument document;
  if (deserializeJson(document, responseBody)) {
    Serial.println("Actuator queue returned invalid JSON");
    return false;
  }
  const String id = document["id"].as<String>();
  const String command = document["command"].as<String>();
  if (id.length() != 36) {
    Serial.println("Actuator queue returned an invalid command ID");
    return false;
  }

  if (id != lastAppliedCommandId) {
    if (command == "open") {
      setManualRelay(true);
      Serial.println("Actuator command | motor on");
    } else if (command == "close") {
      setManualRelay(false);
      Serial.println("Actuator command | motor off");
    } else {
      Serial.printf("Actuator command ignored (unknown command: %s)\n", command.c_str());
    }
    // Store even unknown, valid-ID commands so a repeated delivery cannot affect the relay.
    lastAppliedCommandId = id;
  }
  return acknowledgeCommand(id);
}

void commandPollingTask(void*) {
  uint32_t lastFailureLogMs = 0;
  for (;;) {
    if (cloudTimeReady() && !processNextCommand()) {
      const uint32_t now = millis();
      if (now - lastFailureLogMs >= 5000) {
        Serial.println("Actuator command polling failed; retrying");
        lastFailureLogMs = now;
      }
    }
    vTaskDelay(pdMS_TO_TICKS(commandPollIntervalMs));
  }
}
}  // namespace
#endif

void beginActuatorControl() {
  // Preload the inactive output level before switching the pin to output mode.
  digitalWrite(MOTOR_RELAY_PIN, relayOffLevel);
  pinMode(MOTOR_RELAY_PIN, OUTPUT);
  digitalWrite(MOTOR_RELAY_PIN, relayOffLevel);

#if USE_RELAY
  if (xTaskCreate(relaySafetyTask, "kaew-actuator-safe", 2048, nullptr, TaskPriority::loop, nullptr) != pdPASS) {
    Serial.println("Actuator safety task unavailable; relay remains off");
    return;
  }
#if __has_include("gateway_wifi.h")
  if (!deviceToken[0]) {
    Serial.println("Actuator command polling disabled: configure KAEW_DEVICE_TOKEN");
    return;
  }
  if (xTaskCreate(commandPollingTask, "kaew-actuator-net", 8192, nullptr, TaskPriority::upload, nullptr) != pdPASS) {
    Serial.println("Actuator command task unavailable; relay remains off");
    return;
  }
  Serial.printf("Actuator control ready | GPIO %d active %s, max on %lu ms\n",
                MOTOR_RELAY_PIN, MOTOR_RELAY_ACTIVE_HIGH ? "HIGH" : "LOW",
                static_cast<unsigned long>(MOTOR_MAX_ON_MS));
#else
  Serial.println("Actuator command polling disabled: configure include/gateway_wifi.h");
#endif
#else
  Serial.println("Actuator relay disabled (USE_RELAY=0)");
#endif
}

void setHydrationRelay(bool on) {
#if USE_RELAY
  setHydrationRelayRequest(on);
#else
  (void)on;
#endif
}
