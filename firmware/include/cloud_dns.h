#pragma once

#include <Arduino.h>
#include <WiFi.h>
#include <atomic>

#include "gateway_log.h"

constexpr char cloudHost[] = "kaew-cloud.onrender.com";
constexpr uint8_t cloudDnsAttempts = 3;
constexpr uint8_t cloudDnsFailuresBeforeReconnect = 5;
constexpr uint32_t cloudReconnectCooldownMs = 30000;

// Resolve the cloud host before an HTTPS request, so a single lost DNS reply
// does not fail the request. A successful lookup also fills lwIP's DNS cache,
// which HTTPClient then hits when it connects. After repeated failures while
// still associated, the link is likely stale: drop it and get a new lease.
// Safe to call from several tasks.
inline bool ensureCloudDns() {
  static std::atomic<uint8_t> consecutiveFailures{0};
  static std::atomic<uint32_t> lastReconnectAt{0};
  if (WiFi.status() != WL_CONNECTED) return false;

  IPAddress address;
  for (uint8_t attempt = 0; attempt < cloudDnsAttempts; ++attempt) {
    if (WiFi.hostByName(cloudHost, address) == 1 && address != IPAddress(0, 0, 0, 0)) {
      consecutiveFailures = 0;
      return true;
    }
    if (attempt + 1 < cloudDnsAttempts) delay(250 * (attempt + 1));
  }

  const uint8_t failures = ++consecutiveFailures;
  gatewayLog("DNS", "%s not resolved (%u in a row, DNS %s)", cloudHost, failures,
             WiFi.dnsIP().toString().c_str());
  if (failures >= cloudDnsFailuresBeforeReconnect) {
    const uint32_t now = millis();
    uint32_t last = lastReconnectAt.load();
    if ((last == 0 || now - last >= cloudReconnectCooldownMs) &&
        lastReconnectAt.compare_exchange_strong(last, now)) {
      consecutiveFailures = 0;
      gatewayLog("DNS", "reconnecting Wi-Fi for a fresh lease");
      WiFi.reconnect();
    }
  }
  return false;
}
