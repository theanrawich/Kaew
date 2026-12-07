#if USE_SPEAKER && __has_include("gateway_wifi.h")

#include "speaker_playback.h"

#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <driver/i2s.h>
#include <esp_heap_caps.h>
#include <atomic>
#include <ctime>
#include <memory>

#include "gateway_log.h"
#include "cloud_dns.h"
#include "gateway_wifi.h"
#include "render_ca.h"
#include "speaker_wav.h"
#include "task_priorities.h"

#ifndef KAEW_DEVICE_TOKEN
#define KAEW_DEVICE_TOKEN ""
#endif

namespace {

extern const uint8_t wifiDisconnectedWav[] asm("_binary_audio_wifi_disconnected_wav_start");
extern const uint8_t wifiDisconnectedWavEnd[] asm("_binary_audio_wifi_disconnected_wav_end");
extern const uint8_t voiceRefillStartedWav[] asm("_binary_audio_voice_refill_started_wav_start");
extern const uint8_t voiceRefillStartedWavEnd[] asm("_binary_audio_voice_refill_started_wav_end");

constexpr char nextEndpoint[] = "https://kaew-cloud.onrender.com/api/tts/next";
constexpr char wifiConnectedEndpoint[] = "https://kaew-cloud.onrender.com/api/tts/wifi-connected";
constexpr char ackEndpoint[] = "https://kaew-cloud.onrender.com/api/tts/ack";
constexpr char jobHeader[] = "X-TTS-Job-Id";
constexpr char deviceToken[] = KAEW_DEVICE_TOKEN;
constexpr i2s_port_t speakerPort = I2S_NUM_1;  // The microphone uses I2S_NUM_0.
constexpr size_t dmaFrames = 256;
constexpr int maxWavBytes = 4 * 1024 * 1024;
constexpr uint32_t downloadTimeoutMs = 45000;
constexpr uint32_t startupWindowMs = 45000;
std::atomic<bool> startupPending{false};
std::atomic<bool> wifiDisconnectedPending{false};
std::atomic<bool> voiceRefillStartedPending{false};

void onSpeakerWifiEvent(arduino_event_id_t event) {
  // The Wi-Fi event task owns this state. Failed reconnect attempts leave it clear.
  static bool connected = false;
  if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
    connected = true;
  } else if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED && connected) {
    connected = false;
    wifiDisconnectedPending.store(true);
  }
}

bool beginSpeaker() {
  i2s_config_t config{};
  config.mode = static_cast<i2s_mode_t>(I2S_MODE_MASTER | I2S_MODE_TX);
  config.sample_rate = speakerSampleRate;
  config.bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT;
  config.channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT;
  config.communication_format = I2S_COMM_FORMAT_STAND_I2S;
  config.intr_alloc_flags = ESP_INTR_FLAG_LEVEL1;
  config.dma_buf_count = 4;
  config.dma_buf_len = dmaFrames;
  config.tx_desc_auto_clear = true;
  if (i2s_driver_install(speakerPort, &config, 0, nullptr) != ESP_OK) return false;

  i2s_pin_config_t pins{};
  pins.mck_io_num = I2S_PIN_NO_CHANGE;
  pins.bck_io_num = SPEAKER_BCLK_PIN;
  pins.ws_io_num = SPEAKER_LRC_PIN;
  pins.data_out_num = SPEAKER_DIN_PIN;
  pins.data_in_num = I2S_PIN_NO_CHANGE;
  if (i2s_zero_dma_buffer(speakerPort) == ESP_OK && i2s_set_pin(speakerPort, &pins) == ESP_OK) return true;
  i2s_driver_uninstall(speakerPort);
  return false;
}

bool readWav(HTTPClient& http, uint8_t* wav, size_t size) {
  WiFiClient* stream = http.getStreamPtr();
  if (!stream) return false;
  const uint32_t started = millis();
  size_t offset = 0;
  while (offset < size && millis() - started < downloadTimeoutMs) {
    const int available = stream->available();
    if (available <= 0) {
      if (!stream->connected()) return false;
      delay(5);
      continue;
    }
    const size_t count = min(size - offset, static_cast<size_t>(available));
    const int received = stream->read(wav + offset, count);
    if (received <= 0) return false;
    offset += received;
  }
  return offset == size;
}

bool playWav(const uint8_t* wav, size_t size) {
  uint16_t stereo[dmaFrames * 2];
  const uint8_t* pcm = wav + speakerWavHeaderBytes;
  const size_t samples = (size - speakerWavHeaderBytes) / sizeof(uint16_t);
  for (size_t offset = 0; offset < samples; offset += dmaFrames) {
    const size_t count = min(samples - offset, dmaFrames);
    // Fill the final DMA buffer with silence after the last sample.
    fillSpeakerFrames(pcm + offset * sizeof(uint16_t), count, stereo, dmaFrames);
    size_t written = 0;
    if (i2s_write(speakerPort, stereo, sizeof(stereo), &written, pdMS_TO_TICKS(500)) != ESP_OK ||
        written != sizeof(stereo)) return false;
  }
  return true;
}

bool playEmbeddedWav(const uint8_t* start, const uint8_t* end) {
  const size_t size = reinterpret_cast<uintptr_t>(end) - reinterpret_cast<uintptr_t>(start);
  return isSpeakerWav(start, size) && playWav(start, size);
}

bool pollSpeaker(String& pendingAck, bool startup = false) {
  WiFiClientSecure client;
  client.setCACert(renderCa);
  client.setHandshakeTimeout(10);
  HTTPClient http;
  http.setReuse(false);
  http.setConnectTimeout(5000);
  http.setTimeout(15000);
  http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
  const bool acknowledging = pendingAck.length() != 0;
  const char* endpoint = startup ? wifiConnectedEndpoint : (acknowledging ? ackEndpoint : nextEndpoint);
  if (!ensureCloudDns() || !http.begin(client, endpoint)) return false;
  http.addHeader("Authorization", String("Bearer ") + deviceToken);
  if (acknowledging) {
    http.addHeader("Content-Type", "text/plain");
    const int status = http.POST(pendingAck);
    http.end();
    if (status != HTTP_CODE_NO_CONTENT) {
      gatewayLog("Speaker", "TTS acknowledgement failed (HTTP %d)", status);
      return false;
    }
    pendingAck = "";
    return true;
  }

  const char* keys[] = {jobHeader};
  http.collectHeaders(keys, 1);
  const int status = http.GET();
  if (status != HTTP_CODE_OK) {
    http.end();
    if (!startup && status == HTTP_CODE_NO_CONTENT) return true;
    gatewayLog("Speaker", "TTS request failed (HTTP %d)", status);
    return false;
  }

  const String jobId = http.header(jobHeader);
  if (!startup && jobId.length() != 36) {
    http.end();
    gatewayLog("Speaker", "missing or invalid TTS job ID");
    return false;
  }
  const int size = http.getSize();
  if (size <= static_cast<int>(speakerWavHeaderBytes) || size > maxWavBytes) {
    http.end();
    gatewayLog("Speaker", "unsupported WAV length (%d bytes)", size);
    return false;
  }
  // Keep the whole clip in PSRAM so a slow Wi-Fi transfer can't starve I2S.
  std::unique_ptr<uint8_t, decltype(&heap_caps_free)> wav(
      static_cast<uint8_t*>(heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)), heap_caps_free);
  const bool downloaded = wav && readWav(http, wav.get(), size);
  http.end();
  if (!downloaded || !isSpeakerWav(wav.get(), size)) {
    gatewayLog("Speaker", "WAV download incomplete, invalid or out of PSRAM");
    return false;
  }
  gatewayLog("Speaker", "received %d bytes of WAV", size);
  gatewayLog("Speaker", "starting playback");
  if (playWav(wav.get(), size)) {
    if (!startup) pendingAck = jobId;
    return true;
  }
  gatewayLog("Speaker", "I2S write failed");
  return false;
}

void runSpeaker(void*) {
  const bool cloudPlaybackEnabled = startupPending.load();
  String pendingAck;
  uint32_t nextPollAt = 0;
  uint32_t nextStartupAttemptAt = 0;
  const uint32_t startedAt = millis();
  bool startupPlayed = false;
  for (;;) {
    if (wifiDisconnectedPending.exchange(false)) {
      const bool played = playEmbeddedWav(wifiDisconnectedWav, wifiDisconnectedWavEnd);
      gatewayLog("Speaker", "%s", played ? "played Wi-Fi disconnected" : "Wi-Fi disconnected playback failed");
    }
    if (voiceRefillStartedPending.exchange(false) && !playEmbeddedWav(voiceRefillStartedWav, voiceRefillStartedWavEnd)) {
      gatewayLog("Speaker", "voice refill confirmation playback failed");
    }
    if (startupPending.load() && millis() - startedAt >= startupWindowMs) {
      startupPending.store(false);
      gatewayLog("Speaker", "Wi-Fi announcement deferred until the cloud is reachable");
    }
    if (!cloudPlaybackEnabled || static_cast<int32_t>(millis() - nextPollAt) < 0 || WiFi.status() != WL_CONNECTED ||
        std::time(nullptr) < 1700000000) {
      delay(20);
      continue;
    }
    if (!startupPlayed && pendingAck.length() == 0 &&
        static_cast<int32_t>(millis() - nextStartupAttemptAt) >= 0) {
      startupPlayed = pollSpeaker(pendingAck, true);
      if (startupPlayed) {
        startupPending.store(false);
        gatewayLog("Speaker", "played Wi-Fi connected");
        continue;
      }
      nextStartupAttemptAt = millis() + 10000;
    }
    if (!pollSpeaker(pendingAck)) {
      nextPollAt = millis() + 10000;
    } else if (pendingAck.length() == 0) {
      nextPollAt = millis() + 3000;
    }
  }
}

}  // namespace

bool speakerStartupPending() { return startupPending.load(); }

void announceVoiceRefillStarted() { voiceRefillStartedPending.store(true); }

bool startSpeakerPlayback() {
  if (!beginSpeaker()) return false;
  startupPending.store(deviceToken[0] && psramFound());
  if (xTaskCreate(runSpeaker, "kaew-speaker", 8192, nullptr, TaskPriority::speaker, nullptr) == pdPASS) {
    WiFi.onEvent(onSpeakerWifiEvent, ARDUINO_EVENT_WIFI_STA_GOT_IP);
    WiFi.onEvent(onSpeakerWifiEvent, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
    return true;
  }
  startupPending.store(false);
  i2s_driver_uninstall(speakerPort);
  return false;
}

#else

#include "speaker_playback.h"

bool speakerStartupPending() { return false; }
void announceVoiceRefillStarted() {}

#endif
