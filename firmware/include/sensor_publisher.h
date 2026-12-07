#pragma once

#include "gateway_log.h"
#include "sensor_queue.h"

struct SensorLabel {
  const char* name;
  const char* unit;
};

inline SensorLabel labelFor(SensorKind sensor) {
  switch (sensor) {
    case SensorKind::Tds: return {"tds", "ppm"};
    case SensorKind::Temperature: return {"temperature", "°C"};
    case SensorKind::WaterLevel: return {"water_level", ""};
    case SensorKind::Weight: return {"hx711", "g"};
    case SensorKind::TdsVoltage: return {"tds_voltage", "V"};
  }
  return {"", ""};
}

// Telegram messages the cloud sends for the gateway; the cloud picks the text by name.
enum class AlertKind : uint8_t { Drink, TankEmpty, LowFlow };

inline const char* alertName(AlertKind kind) {
  switch (kind) {
    case AlertKind::Drink: return "drink";
    case AlertKind::TankEmpty: return "tank-empty";
    case AlertKind::LowFlow: return "low-flow";
  }
  return "drink";
}

#if __has_include("gateway_wifi.h")
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <lwip/dns.h>
#include <WiFiClientSecure.h>
#include <ctime>
#include <cstring>
#include "cloud_dns.h"
#include "gateway_wifi.h"
#include "render_ca.h"

#ifndef KAEW_DEVICE_TOKEN
#define KAEW_DEVICE_TOKEN ""
#endif

constexpr char sensorDeviceToken[] = KAEW_DEVICE_TOKEN;

constexpr char sensorEndpoint[] = "https://kaew-cloud.onrender.com/api/sensors";
constexpr char reminderEndpoint[] = "https://kaew-cloud.onrender.com/api/reminders/drink";
constexpr size_t sensorBatchLimit = 64;
constexpr unsigned long uploadRetryMs = 5000;
unsigned long lastUploadFailureMs = 0;
bool uploadFailed = false;
WiFiClientSecure sensorClient;
HTTPClient sensorRequest;

inline bool cloudUploadReady() {
  return sensorDeviceToken[0] && WiFi.status() == WL_CONNECTED && std::time(nullptr) >= 1700000000;
}

inline bool sensorUploadReady() {
  return cloudUploadReady() && (!uploadFailed || millis() - lastUploadFailureMs >= uploadRetryMs);
}

inline void formatReadingId(uint64_t sequence, char (&id)[34]) {
  snprintf(id, sizeof(id), "%012llx-%llu",
           static_cast<unsigned long long>(ESP.getEfuseMac()),
           static_cast<unsigned long long>(sequence));
}

// Called by the upload task, which owns the HTTPS client for both endpoints.
inline int publishAlert(uint64_t sequence, AlertKind kind) {
  char id[34];
  formatReadingId(sequence, id);
  char payload[80];
  snprintf(payload, sizeof(payload), "{\"eventId\":\"%s\",\"kind\":\"%s\"}", id, alertName(kind));

  if (!ensureCloudDns() || !sensorRequest.begin(sensorClient, reminderEndpoint)) return -1;
  sensorRequest.addHeader("Content-Type", "application/json");
  sensorRequest.addHeader("Authorization", String("Bearer ") + sensorDeviceToken);
  const int status = sensorRequest.POST(reinterpret_cast<uint8_t*>(payload), strlen(payload));
  if (status > 0 && status != 204) sensorRequest.getString();  // Drain before reusing TLS.
  sensorRequest.end();
  return status;
}

inline bool encodeSensorBatch(const SensorReading* batch, size_t count, String& payload) {
  JsonDocument request;
  JsonArray readings = request["readings"].to<JsonArray>();
  for (size_t i = 0; i < count; ++i) {
    const SensorReading& reading = batch[i];
    const auto label = labelFor(reading.sensor);
    char id[34];
    formatReadingId(reading.sequence, id);

    JsonObject item = readings.add<JsonObject>();
    item["id"] = id;
    item["nodeId"] = reading.nodeId;
    item["sensor"] = label.name;
    item["unit"] = label.unit;
    item["value"] = reading.value;
    item["measuredAt"] = nullptr;
    if (reading.capturedAt != 0) {
      const auto capturedAt = static_cast<std::time_t>(reading.capturedAt);
      std::tm utc{};
      char timestamp[21];
      if (gmtime_r(&capturedAt, &utc) &&
          std::strftime(timestamp, sizeof(timestamp), "%Y-%m-%dT%H:%M:%SZ", &utc)) {
        item["measuredAt"] = timestamp;
      }
    }
  }
  const size_t length = measureJson(request);
  return !request.overflowed() && payload.reserve(length) &&
         serializeJson(request, payload) == length;
}

inline bool confirmsSensorBatch(const String& response, const SensorReading* batch, size_t count) {
  JsonDocument reply;
  if (deserializeJson(reply, response)) return false;
  const auto accepted = reply["acceptedIds"].as<JsonArrayConst>();
  if (accepted.size() != count) return false;
  for (size_t i = 0; i < count; ++i) {
    char expected[34];
    formatReadingId(batch[i].sequence, expected);
    const auto id = accepted[i].as<JsonString>();
    if (id.isNull() || id.size() != strlen(expected) || strcmp(id.c_str(), expected) != 0) return false;
  }
  return true;
}

inline bool publishSensorBatch(const SensorReading* batch, size_t count) {
  if (!sensorUploadReady() || count == 0 || count > sensorBatchLimit) return false;
  String payload;
  if (!encodeSensorBatch(batch, count, payload)) {
    gatewayLog("Sensor", "could not encode batch");
    uploadFailed = true;
    lastUploadFailureMs = millis();
    return false;
  }

  if (!ensureCloudDns()) {
    uploadFailed = true;
    lastUploadFailureMs = millis();
    return false;
  }
  if (!sensorRequest.begin(sensorClient, sensorEndpoint)) {
    gatewayLog("Sensor", "could not initialize HTTPS request");
    uploadFailed = true;
    lastUploadFailureMs = millis();
    return false;
  }
  sensorRequest.addHeader("Content-Type", "application/json");
  sensorRequest.addHeader("Authorization", String("Bearer ") + sensorDeviceToken);
  const int status = sensorRequest.POST(payload);
  bool confirmed = false;
  if (status > 0) {
    const String response = sensorRequest.getString();  // Drain the response before reusing TLS.
    confirmed = status == 201 && confirmsSensorBatch(response, batch, count);
  }
  sensorRequest.end();
  uploadFailed = !confirmed;
  if (uploadFailed) {
    lastUploadFailureMs = millis();
    gatewayLog("Sensor", "batch not confirmed (HTTP %d)", status);
  }
  return confirmed;
}

inline void beginSensorPublisher() {
  sensorClient.setCACert(renderCa);
  // A handshake that competes with the other HTTPS tasks can take over 3 s. Cutting it off
  // forces a full new handshake 5 s later, which delays uploads more than waiting does.
  sensorClient.setHandshakeTimeout(10);
  sensorRequest.setReuse(true);
  sensorRequest.setConnectTimeout(3000);
  sensorRequest.setTimeout(10000);
  sensorRequest.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
  if (!sensorDeviceToken[0]) gatewayLog("Sensor", "upload disabled: configure KAEW_DEVICE_TOKEN");
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  // Modem sleep can drop DNS replies and TLS packets while the link looks fine.
  WiFi.setSleep(false);
  // The router's DHCP DNS sometimes fails ("DNS Failed for kaew-cloud.onrender.com").
  // DHCP overwrites DNS on every lease, so force public DNS after each IP assignment.
  WiFi.onEvent([](arduino_event_t*) {
    ip_addr_t cloudflare, google;
    IP_ADDR4(&cloudflare, 1, 1, 1, 1);
    IP_ADDR4(&google, 8, 8, 8, 8);
    dns_setserver(0, &cloudflare);
    dns_setserver(1, &google);
  }, ARDUINO_EVENT_WIFI_STA_GOT_IP);
  WiFi.begin(wifiSsid, wifiPassword);
  configTime(7 * 60 * 60, 0, "time.google.com", "pool.ntp.org");
}
#endif
