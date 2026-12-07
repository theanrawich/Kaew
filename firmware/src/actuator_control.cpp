#include <Arduino.h>
#include <atomic>
#include <ctime>
#include <sys/time.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "actuator_control.h"
#include "gateway_log.h"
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
bool voiceRefillReserved = false;
bool relaySafetyReady = false;
bool relayWatchdogTripped = false;
bool maintenanceLocked = false;
uint32_t relayStartedAtMs = 0;
int64_t manualLeaseExpiresAtMs = 0;
uint32_t manualLeaseStartedAtMs = 0;
uint32_t manualLeaseDurationMs = 0;
constexpr uint32_t maxManualLeaseMs = 2500;
// How long one allowManualPour(true) keeps manual pouring permitted.
constexpr uint32_t manualPourPermitMs = 300;
uint32_t manualPourPermittedUntilMs = 0;
bool manualPourBlocked = false;  // A manual request was refused or stopped; logged by the safety task.
// Wait for a saved or synchronized setting before allowing automatic refill.
std::atomic<bool> cloudAutoRefill{false};

bool manualPourPermittedLocked() {
  return static_cast<int32_t>(manualPourPermittedUntilMs - millis()) > 0;
}

constexpr uint8_t relayOnLevel = MOTOR_RELAY_ACTIVE_HIGH ? HIGH : LOW;
constexpr uint8_t relayOffLevel = MOTOR_RELAY_ACTIVE_HIGH ? LOW : HIGH;

void updateRelayOutputLocked() {
  const bool shouldBeOn = !maintenanceLocked && !relayWatchdogTripped &&
                          ((manualRelayRequested && manualPourPermittedLocked()) || hydrationRelayRequested);
  if (shouldBeOn && !relayOn) relayStartedAtMs = millis();
  relayOn = shouldBeOn;
  digitalWrite(MOTOR_RELAY_PIN, relayOn ? relayOnLevel : relayOffLevel);
}

int64_t unixTimeMs() {
  timeval now{};
  gettimeofday(&now, nullptr);
  return static_cast<int64_t>(now.tv_sec) * 1000 + now.tv_usec / 1000;
}

void applyManualLease(int64_t expiresAtMs) {
  // gettimeofday can take a system lock. Sample the clocks before taking relayMux.
  const uint32_t sampledAtMs = millis();
  const int64_t remainingMs = expiresAtMs == 0 ? 0 : expiresAtMs - unixTimeMs();
  portENTER_CRITICAL(&relayMux);
  if (expiresAtMs == 0) {
    manualRelayRequested = false;
    manualLeaseExpiresAtMs = 0;
    if (!hydrationRelayRequested) relayWatchdogTripped = false;
    updateRelayOutputLocked();
  } else if (!maintenanceLocked && !voiceRefillReserved && expiresAtMs > manualLeaseExpiresAtMs &&
             remainingMs > static_cast<uint32_t>(millis() - sampledAtMs) && remainingMs <= maxManualLeaseMs) {
    if (!manualPourPermittedLocked()) {
      manualRelayRequested = false;
      manualPourBlocked = true;
      manualLeaseExpiresAtMs = expiresAtMs;
      updateRelayOutputLocked();
      portEXIT_CRITICAL(&relayMux);
      return;
    }
    manualRelayRequested = true;
    manualLeaseExpiresAtMs = expiresAtMs;
    manualLeaseStartedAtMs = sampledAtMs;
    manualLeaseDurationMs = static_cast<uint32_t>(remainingMs);
    updateRelayOutputLocked();
  }
  portEXIT_CRITICAL(&relayMux);
}

void setHydrationRelayRequest(bool open, bool keepVoiceReservation) {
  portENTER_CRITICAL(&relayMux);
  if (!keepVoiceReservation) voiceRefillReserved = false;
  hydrationRelayRequested = open;
  if (!open && !manualRelayRequested) relayWatchdogTripped = false;
  updateRelayOutputLocked();
  portEXIT_CRITICAL(&relayMux);
}

void relaySafetyTask(void*) {
  for (;;) {
    bool stoppedByWatchdog = false;
    bool pourBlocked = false;
    portENTER_CRITICAL(&relayMux);
    if (relayOn && static_cast<uint32_t>(millis() - relayStartedAtMs) >= MOTOR_MAX_ON_MS) {
      manualRelayRequested = false;
      relayOn = false;
      relayWatchdogTripped = true;
      digitalWrite(MOTOR_RELAY_PIN, relayOffLevel);
      stoppedByWatchdog = true;
    } else if (manualRelayRequested &&
               static_cast<uint32_t>(millis() - manualLeaseStartedAtMs) >= manualLeaseDurationMs) {
      manualRelayRequested = false;
      updateRelayOutputLocked();
    } else if (manualRelayRequested && !manualPourPermittedLocked()) {
      // Cup lifted, cup full, tank dry or the weight went stale while the button is held.
      manualRelayRequested = false;
      manualPourBlocked = true;
      updateRelayOutputLocked();
    }
    pourBlocked = manualPourBlocked;
    manualPourBlocked = false;
    portEXIT_CRITICAL(&relayMux);
    if (stoppedByWatchdog) gatewayLog("Actuator", "watchdog: maximum motor-on time reached; relay off");
    if (pourBlocked) gatewayLog("Actuator", "manual pour blocked: no cup, cup full or tank empty");
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}
}  // namespace

#if __has_include("gateway_wifi.h")
#include <Preferences.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

#include "cloud_dns.h"
#include "gateway_wifi.h"
#include "render_ca.h"

#ifndef KAEW_DEVICE_TOKEN
#define KAEW_DEVICE_TOKEN ""
#endif

namespace {
constexpr char deviceToken[] = KAEW_DEVICE_TOKEN;
constexpr char nextCommandEndpoint[] = "https://kaew-cloud.onrender.com/api/actuator/next";
// The cloud holds each request until the lease changes (up to 20 s), so the
// relay follows the web button within one round trip instead of a poll cycle.
constexpr uint32_t commandRetryDelayMs = 500;
constexpr uint32_t commandMinGapMs = 50;
constexpr uint32_t commandConnectTimeoutMs = 3000;
constexpr uint32_t commandRequestTimeoutMs = 25000;
// Long enough for a handshake that competes with the other HTTPS tasks.
constexpr uint16_t commandHandshakeTimeoutSec = 10;

bool cloudTimeReady() {
  return WiFi.status() == WL_CONNECTED && std::time(nullptr) >= 1700000000;
}

// One TLS connection is kept open between polls; a fresh handshake per poll
// costs about a second on the ESP32 and was the main source of lag.
WiFiClientSecure leaseClient;
HTTPClient leaseRequest;
String knownLeaseState = "idle";
const char* leaseHeaders[] = {"X-Kaew-Auto-Refill"};
Preferences refillPreferences;
bool refillPreferencesReady = false;

// Reads the switch and returns the suffix the cloud adds to its state key while it is off.
const char* readAutoRefill() {
  const String value = leaseRequest.header("X-Kaew-Auto-Refill");
  if (value == "0" || value == "1") {
    const bool enabled = value == "1";
    if (cloudAutoRefill.exchange(enabled) != enabled) {
      gatewayLog("Hydration", "automatic refill %s", enabled ? "on" : "off");
      if (refillPreferencesReady && refillPreferences.putBool("enabled", enabled) == 0) {
        gatewayLog("Hydration", "could not save automatic refill setting");
      }
    }
  }
  return cloudAutoRefill.load() ? "" : "~off";
}
int lastLeaseStatus = 0;  // HTTP status of the last poll; -1 means the connection failed.

void dropLeaseConnection() {
  leaseRequest.end();
  leaseClient.stop();
}

bool pollManualLease() {
  lastLeaseStatus = 0;  // 0 = failed before any request (DNS or request setup).
  if (!leaseClient.connected() && !ensureCloudDns()) return false;
  const String url = String(nextCommandEndpoint) + "?since=" + knownLeaseState;
  if (!leaseRequest.begin(leaseClient, url)) return false;

  leaseRequest.addHeader("Authorization", String("Bearer ") + deviceToken);
  leaseRequest.collectHeaders(leaseHeaders, 1);
  const int status = leaseRequest.GET();
  lastLeaseStatus = status;
  if (status == 204) {
    const char* suffix = readAutoRefill();
    leaseRequest.end();
    knownLeaseState = String("idle") + suffix;
    applyManualLease(0);
    return true;
  }
  if (status != 200) {
    dropLeaseConnection();
    return false;
  }

  const char* suffix = readAutoRefill();
  const String responseBody = leaseRequest.getString();
  leaseRequest.end();

  JsonDocument document;
  if (deserializeJson(document, responseBody) ||
      document["command"] != "hold" ||
      !document["id"].is<const char*>() ||
      !document["expiresAt"].is<int64_t>()) {
    gatewayLog("Actuator", "returned an invalid lease");
    knownLeaseState = "idle";
    return false;
  }

  const int64_t expiresAtMs = document["expiresAt"].as<int64_t>();
  if (expiresAtMs <= 0) return false;
  char expiresText[24];
  snprintf(expiresText, sizeof(expiresText), "%lld", static_cast<long long>(expiresAtMs));
  knownLeaseState = String(document["id"].as<const char*>()) + "@" + expiresText + suffix;
  applyManualLease(expiresAtMs);
  return true;
}

void commandPollingTask(void*) {
  leaseClient.setCACert(renderCa);
  leaseClient.setHandshakeTimeout(commandHandshakeTimeoutSec);
  leaseRequest.setReuse(true);
  leaseRequest.setConnectTimeout(commandConnectTimeoutMs);
  leaseRequest.setTimeout(commandRequestTimeoutMs);
  leaseRequest.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);

  uint32_t lastFailureLogMs = 0;
  for (;;) {
    if (!cloudTimeReady()) {
      vTaskDelay(pdMS_TO_TICKS(commandRetryDelayMs));
      continue;
    }
    if (pollManualLease()) {
      vTaskDelay(pdMS_TO_TICKS(commandMinGapMs));
      continue;
    }
    // Ask for the current state next time; a held lease still expires on its own.
    knownLeaseState = "idle";
    const uint32_t now = millis();
    if (now - lastFailureLogMs >= 5000) {
      gatewayLog("Actuator", "lease polling failed (HTTP %d); retrying", lastLeaseStatus);
      lastFailureLogMs = now;
    }
    vTaskDelay(pdMS_TO_TICKS(commandRetryDelayMs));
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
    gatewayLog("Actuator", "safety task unavailable; relay remains off");
    return;
  }
  relaySafetyReady = true;
#if __has_include("gateway_wifi.h")
  refillPreferencesReady = refillPreferences.begin("auto-refill");
  if (refillPreferencesReady) cloudAutoRefill.store(refillPreferences.getBool("enabled", false));
  if (!deviceToken[0]) {
    gatewayLog("Actuator", "command polling disabled: configure KAEW_DEVICE_TOKEN");
    return;
  }
  if (xTaskCreate(commandPollingTask, "kaew-actuator-net", 8192, nullptr, TaskPriority::upload, nullptr) != pdPASS) {
    gatewayLog("Actuator", "command task unavailable; relay remains off");
    return;
  }
  gatewayLog("Actuator", "control ready: GPIO %d active %s, max on %lu ms",
             MOTOR_RELAY_PIN, MOTOR_RELAY_ACTIVE_HIGH ? "HIGH" : "LOW",
             static_cast<unsigned long>(MOTOR_MAX_ON_MS));
#else
  gatewayLog("Actuator", "command polling disabled: configure include/gateway_wifi.h");
#endif
#else
  gatewayLog("Actuator", "relay disabled (USE_RELAY=0)");
#endif
}

void lockActuatorForMaintenance() {
  portENTER_CRITICAL(&relayMux);
  maintenanceLocked = true;
  manualRelayRequested = false;
  hydrationRelayRequested = false;
  voiceRefillReserved = false;
  updateRelayOutputLocked();
  portEXIT_CRITICAL(&relayMux);
}

bool automaticRefillEnabled() { return cloudAutoRefill.load(); }

bool reserveRelayForVoiceRefill() {
#if USE_RELAY
  portENTER_CRITICAL(&relayMux);
  const bool available = relaySafetyReady && !maintenanceLocked && !manualRelayRequested && !relayWatchdogTripped;
  if (available) voiceRefillReserved = true;
  portEXIT_CRITICAL(&relayMux);
  return available;
#else
  return false;
#endif
}

void setHydrationRelay(bool on, bool keepVoiceReservation) {
#if USE_RELAY
  setHydrationRelayRequest(on, keepVoiceReservation);
#else
  (void)on;
  (void)keepVoiceReservation;
#endif
}

void allowManualPour(bool allowed) {
#if USE_RELAY
  portENTER_CRITICAL(&relayMux);
  manualPourPermittedUntilMs = allowed ? millis() + manualPourPermitMs : millis();
  if (!allowed) updateRelayOutputLocked();
  portEXIT_CRITICAL(&relayMux);
#else
  (void)allowed;
#endif
}
