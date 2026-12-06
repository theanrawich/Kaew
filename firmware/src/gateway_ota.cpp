#include "gateway_ota.h"

#include <Arduino.h>
#include <ArduinoOTA.h>
#include <WiFi.h>
#include <esp_ota_ops.h>
#include <esp_system.h>

#include "actuator_control.h"
#include "gateway_log.h"

void logGatewayFirmware() {
  char hash[65]{};
  esp_ota_get_app_elf_sha256(hash, sizeof(hash));
  const auto* partition = esp_ota_get_running_partition();
  gatewayLog("Firmware", "image %.12s, partition %s", hash, partition ? partition->label : "unknown");
}

namespace {
constexpr char otaCommand[] = "ota";
constexpr size_t otaCommandLength = sizeof(otaCommand) - 1;
constexpr uint32_t otaWindowMs = 180000;
constexpr uint16_t otaPort = 3232;

bool maintenanceActive = false;
bool otaListening = false;
uint32_t otaStartedAt = 0;

bool receivedOtaCommand() {
  static size_t matched = 0;
  // Bound the work per loop, even if the serial input is continuously busy.
  for (size_t count = 0; count < 32 && Serial.available(); ++count) {
    const int byte = Serial.read();
    if (byte == '\n' || byte == '\r') {
      const bool complete = matched == otaCommandLength;
      matched = 0;
      if (complete) return true;
    } else if (matched < otaCommandLength && byte == otaCommand[matched]) {
      ++matched;
    } else {
      matched = sizeof(otaCommand);
    }
  }
  return false;
}

void startOta() {
  lockActuatorForMaintenance();
  maintenanceActive = true;

  // AP-only mode keeps OTA off the normal network. Enable radio entropy before creating a password.
  WiFi.persistent(false);
  if (!WiFi.mode(WIFI_AP)) {
    gatewayLog("OTA", "Could not switch to Wi-Fi access point mode; restart Gateway");
    return;
  }
  uint8_t entropy[16];
  esp_fill_random(entropy, sizeof(entropy));
  char password[sizeof(entropy) * 2 + 1]{};
  for (size_t i = 0; i < sizeof(entropy); ++i) {
    snprintf(password + i * 2, 3, "%02x", static_cast<unsigned>(entropy[i]));
  }

  char ssid[sizeof("Kaew-OTA-123456")];
  const auto macSuffix = static_cast<unsigned long>((ESP.getEfuseMac() >> 24) & 0xffffff);
  snprintf(ssid, sizeof(ssid), "Kaew-OTA-%06lx", macSuffix);
  if (!WiFi.softAP(ssid, password, 1, false, 1)) {
    WiFi.mode(WIFI_OFF);
    gatewayLog("OTA", "Could not start %s; restart Gateway", ssid);
    return;
  }

  ArduinoOTA.setPort(otaPort);
  ArduinoOTA.setMdnsEnabled(false);
  ArduinoOTA.setPassword(password);
  // Update ignores the label for app images. No filesystem partition has this label.
  ArduinoOTA.setPartitionLabel("app-only");
  ArduinoOTA.onStart([] { gatewayLog("OTA", "Receiving firmware"); });
  ArduinoOTA.onEnd([] { gatewayLog("OTA", "Firmware installed; rebooting"); });
  ArduinoOTA.onError([](ota_error_t error) {
    gatewayLog("OTA", "Update error %u", static_cast<unsigned>(error));
  });
  ArduinoOTA.begin();
  otaStartedAt = millis();
  otaListening = true;
  gatewayLog("OTA", "Join %s for 3 min; Gateway %s:%u",
             ssid, WiFi.softAPIP().toString().c_str(), static_cast<unsigned>(otaPort));
  gatewayLog("OTA", "One-time Wi-Fi and upload password: %s", password);
}
}  // namespace


bool serviceGatewayOta() {
  if (!maintenanceActive && receivedOtaCommand()) startOta();
  if (otaListening) {
    if (static_cast<uint32_t>(millis() - otaStartedAt) >= otaWindowMs) {
      ArduinoOTA.end();
      WiFi.mode(WIFI_OFF);
      otaListening = false;
      gatewayLog("OTA", "Maintenance window closed; restart Gateway to restore normal operation");
    } else {
      ArduinoOTA.handle();
    }
  }
  return maintenanceActive;
}
