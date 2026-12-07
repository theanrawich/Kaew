#pragma once

#include "hydration_cycle.h"
#include "hydration_event_id.h"
#include "sensor_publisher.h"

#if __has_include("gateway_wifi.h")
#include <esp_random.h>

struct HydrationReply {
  uint32_t id;
  uint8_t reminderMinutes;
  uint16_t targetWaterMl;
  uint8_t fallbackMinutes;  // 0 when the cloud could not read the user's range
  // reminderMinutes == 0 means no decision came back; only the fallback is usable.
};

inline bool requestHydrationDecision(const HydrationEvent& event, uint16_t maxWaterMl,
                                     HydrationReply& reply) {
  // The hydration sequence starts over on reboot. Keep the wire ID unique across boots.
  static const uint64_t bootNonce = [] {
    uint64_t nonce;
    esp_fill_random(&nonce, sizeof(nonce));
    return nonce;
  }();
  char eventId[49];
  formatHydrationEventId(ESP.getEfuseMac(), bootNonce, event.id, eventId);
  JsonDocument body;
  body["eventId"] = eventId;
  body["require_profile"] = true;
  body["estimated_drunk_ml"] = event.estimatedDrunkMl;
  if (event.noDrink) {
    body["no_drink"] = true;
  } else if (event.estimatedDrunkMl == 0) {
    body["first_placement"] = true;
  }
  body["water_left_ml"] = event.waterLeftMl;
  body["max_water_ml"] = maxWaterMl;
  if (event.minutesSincePrevious >= 0) {
    body["minutes_since_previous_drink"] = event.minutesSincePrevious;
  }
  const std::time_t now = std::time(nullptr);
  std::tm local{};
  char hhmm[6];
  if (now >= 1700000000 && localtime_r(&now, &local) &&
      std::strftime(hhmm, sizeof(hhmm), "%H:%M", &local)) {
    body["local_time"] = hhmm;
  }

  WiFiClientSecure client;
  client.setCACert(renderCa);
  client.setHandshakeTimeout(6);
  HTTPClient http;
  http.setConnectTimeout(2500);
  // Allow the cloud's timeout response to arrive. The loop enforces its own decision deadline.
  http.setTimeout(HydrationCycle::responseWindowMs + 1500);
  http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
  if (!ensureCloudDns() ||
      !http.begin(client, "https://kaew-cloud.onrender.com/api/hydration/decision")) return false;

  http.addHeader("Content-Type", "application/json");
  http.addHeader("Authorization", String("Bearer ") + sensorDeviceToken);
  String payload;
  serializeJson(body, payload);
  const int status = http.POST(payload);
  const String response = status > 0 ? http.getString() : String();  // Errors carry the fallback too.
  http.end();
  if (status != 200) {
    gatewayLog("Hydration", "decision request failed (HTTP %d)", status);
  }
  if (response.length() > 256) return false;

  JsonDocument result;
  if (deserializeJson(result, response)) return false;
  // Even a failed decision tells the Gateway the reminder to use offline for the user's range.
  const unsigned fallback = result["fallback_minutes"].is<unsigned>() ? result["fallback_minutes"].as<unsigned>() : 0;
  reply = {event.id, 0, 0,
           static_cast<uint8_t>(HydrationCycle::validReminderMinutes(fallback) ? fallback : 0)};
  if (status != 200) return false;
  const char* returnedId = result["eventId"];
  if (!returnedId || std::strcmp(returnedId, eventId) != 0 ||
      !result["profile_used"].is<bool>() || !result["profile_used"].as<bool>() ||
      !result["remind_in_minutes"].is<unsigned>() || !result["target_water_ml"].is<unsigned>()) {
    return false;
  }
  const unsigned minutes = result["remind_in_minutes"];
  const unsigned targetMl = result["target_water_ml"];
  if (!HydrationCycle::validReminderMinutes(minutes) || targetMl > maxWaterMl) return false;

  reply.reminderMinutes = static_cast<uint8_t>(minutes);
  reply.targetWaterMl = static_cast<uint16_t>(targetMl);
  return true;
}
#endif
