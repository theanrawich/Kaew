#include <Arduino.h>
#include <HX711.h>
#include <esp_system.h>
#include "level_edge.h"
#include "sensor_uart.h"

#if USE_NODE_LIGHT_SLEEP
#include <driver/gpio.h>
#include <esp_sleep.h>
#endif

// On/off switches come from platformio.ini; a sensor left out defaults to on.
#ifndef USE_SCALE
#define USE_SCALE 1
#endif
#ifndef USE_TDS
#define USE_TDS 1
#endif
#ifndef USE_LEVEL
#define USE_LEVEL 1
#endif

namespace
{

  SensorUartReader ackInput;
  SensorUartDelivery outgoing[sensorUartKindCount];
  uint32_t nextSequence;

  void sendReading(SensorKind sensor, float value)
  {
    if (++nextSequence == 0)
      ++nextSequence;
    outgoing[sensorUartKindIndex(sensor)].start(nextSequence, value, millis());
  }

  void serviceSensorUart()
  {
    for (int i = 0; i < 128 && Serial1.available(); ++i)
    {
      uint32_t sequence;
      if (ackInput.pushAck(static_cast<char>(Serial1.read()), sensorNodeId, sequence))
      {
        for (auto& reading : outgoing)
          reading.acknowledge(sequence);
      }
    }

    const uint32_t now = millis();
    for (size_t i = 0; i < sensorUartKindCount; ++i)
    {
      auto& reading = outgoing[i];
      const uint32_t sequence = reading.sequence;
      if (reading.transmitDue(now))
      {
        Serial1.printf(sensorUartReliableFormat, static_cast<unsigned>(sensorNodeId),
                       static_cast<unsigned long>(sequence), static_cast<int>(sensorUartKinds[i]),
                       reading.value);
      }
      else if (sequence && !reading.pending())
      {
        Serial.printf("Sensor UART ACK timeout: seq=%lu\n", static_cast<unsigned long>(sequence));
      }
    }
  }

  constexpr uint32_t sensorSampleIntervalMs = 500;
  uint32_t lastSensorSampleAt = 0;

#if USE_TDS
  constexpr int tdsSampleCount = 50;
  constexpr float tdsVref = 3.3f;
  constexpr uint32_t tdsSampleIntervalMs = 40;
  constexpr uint32_t tdsReportIntervalMs = 800;
  int tdsSamplesRaw[tdsSampleCount];
  int nextTdsSample = 0;
  uint32_t lastTdsSampleAt = 0;
  uint32_t lastTdsReportAt = 0;
#endif

#if USE_LEVEL
  // Water-level edges raise an interrupt so a change is sent right away instead of
  // waiting for the next 500 ms sample.
  LevelEdgeDebouncer levelEdges(50);
#if USE_NODE_LIGHT_SLEEP
  bool gpioWakeReady = false;
  portMUX_TYPE levelWakeMux = portMUX_INITIALIZER_UNLOCKED;
#endif

  void IRAM_ATTR onLevelEdge()
  {
    levelEdges.onEdge(millis());
  }

  bool readLevelWet()
  {
    return digitalRead(LEVEL_PIN) == LEVEL_WET_STATE;
  }
#endif

  HX711 scale;
  constexpr float calibrationFactor = 735.7f;
  constexpr int tareSamples = 8;
  constexpr uint32_t tareTimeoutMs = 5000;
  bool tared = false;

  void tareScale()
  {
    long long total = 0;
    int taken = 0;
    const uint32_t started = millis();
    while (taken < tareSamples && millis() - started < tareTimeoutMs)
    {
      if (scale.is_ready())
      {
        total += scale.read();
        ++taken;
      }
      delay(1);
    }
    if (taken == tareSamples)
    {
      scale.set_offset(static_cast<long>(total / tareSamples));
      tared = true;
      Serial.println("tare complete");
    }
    else
    {
      Serial.println("HX711 not ready: weight disabled");
    }
  }

#if USE_TDS
  int getMedianNum(const int bArray[], int iFilterLen)
  {
    int bTab[tdsSampleCount];
    for (int i = 0; i < iFilterLen; i++)
    {
      bTab[i] = bArray[i];
    }
    for (int j = 0; j < iFilterLen - 1; j++)
    {
      for (int i = 0; i < iFilterLen - j - 1; i++)
      {
        if (bTab[i] > bTab[i + 1])
        {
          const int bTemp = bTab[i];
          bTab[i] = bTab[i + 1];
          bTab[i + 1] = bTemp;
        }
      }
    }
    if ((iFilterLen & 1) > 0)
    {
      return bTab[(iFilterLen - 1) / 2];
    }
    return (bTab[iFilterLen / 2] + bTab[iFilterLen / 2 - 1]) / 2;
  }

  // ส่งค่ามัธยฐานของแรงดันให้ Gateway ชดเชยอุณหภูมิและคำนวณ ppm
  void updateTds(uint32_t now)
  {
    if (now - lastTdsSampleAt >= tdsSampleIntervalMs)
    {
      lastTdsSampleAt = now;
      tdsSamplesRaw[nextTdsSample] = analogRead(TDS_PIN);
      nextTdsSample = (nextTdsSample + 1) % tdsSampleCount;
    }

    if (now - lastTdsReportAt < tdsReportIntervalMs)
      return;

    lastTdsReportAt = now;
    // ADC 12-bit (0-4095) -> แรงดัน
    const float voltage = getMedianNum(tdsSamplesRaw, tdsSampleCount) * tdsVref / 4096.0f;
    Serial.printf("tds_v=%.3f\n", voltage);
    if (validSensorValue(SensorKind::TdsVoltage, voltage))
      sendReading(SensorKind::TdsVoltage, voltage);
  }
#endif

#if USE_NODE_LIGHT_SLEEP
  uint32_t timeUntilSample(uint32_t now, uint32_t last, uint32_t interval)
  {
    const uint32_t elapsed = now - last;
    return elapsed < interval ? interval - elapsed : 0;
  }

  bool sleepUntilNextSample(bool levelWet)
  {
    // Keep the UART awake while waiting for an ACK or the next retry.
    for (const auto& reading : outgoing)
      if (reading.pending())
        return false;
#if USE_LEVEL
    if (!gpioWakeReady || levelEdges.hasPendingEdge())
      return false;
#endif

    // Finish the sensor UART frame before the ESP suspends the transmitter.
    Serial1.flush();
    Serial.flush();
    const uint32_t now = millis();
    uint32_t idleMs = timeUntilSample(now, lastSensorSampleAt, sensorSampleIntervalMs);
#if USE_TDS
    idleMs = min(idleMs, timeUntilSample(now, lastTdsSampleAt, tdsSampleIntervalMs));
    idleMs = min(idleMs, timeUntilSample(now, lastTdsReportAt, tdsReportIntervalMs));
#endif
    // Leave 1 ms for the fractional part of millis() and skip short idle windows.
    if (idleMs < 4 || esp_sleep_enable_timer_wakeup((idleMs - 1) * 1000ULL) != ESP_OK)
      return false;

#if USE_LEVEL
    constexpr auto levelPin = static_cast<gpio_num_t>(LEVEL_PIN);
    const bool pinWasHigh = levelWet == (LEVEL_WET_STATE == HIGH);
    const auto wakeLevel = pinWasHigh ? GPIO_INTR_LOW_LEVEL : GPIO_INTR_HIGH_LEVEL;

    // Wake uses the same GPIO interrupt type register as CHANGE on the ESP32-S3.
    // Pause the ISR while the wake level is armed, then restore it on every path.
    gpio_intr_disable(levelPin);
    const bool canSleep = !levelEdges.hasPendingEdge() && readLevelWet() == levelWet &&
                          gpio_wakeup_enable(levelPin, wakeLevel) == ESP_OK;
#else
    const bool canSleep = true;
#endif
    const bool slept = canSleep && esp_light_sleep_start() == ESP_OK;
#if USE_LEVEL
    gpio_wakeup_disable(levelPin);
    gpio_set_intr_type(levelPin, GPIO_INTR_ANYEDGE);
    // Hand the pin back to the ISR without leaving a gap after the final read.
    portENTER_CRITICAL(&levelWakeMux);
    gpio_intr_enable(levelPin);
    // A transition during sleep (or entry) may not have reached the ISR.
    if (readLevelWet() != levelWet || (slept && esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_GPIO))
      levelEdges.onEdge(millis());
    portEXIT_CRITICAL(&levelWakeMux);
#endif
    return slept;
  }
#endif
} // namespace

void setup()
{
  Serial.begin(115200);
  Serial1.begin(sensorUartBaud, SERIAL_8N1, UART_RX_PIN, UART_TX_PIN);
  // Avoid reusing IDs if the Node reboots while the Gateway still has its previous ID.
  nextSequence = esp_random();
#if USE_SCALE
  scale.begin(HX711_DT_PIN, HX711_SCK_PIN);
  Serial.println("Keep the scale unloaded for tare");
  tareScale();
#else
  Serial.println("Scale off (USE_SCALE=0)");
#endif
  analogReadResolution(12);

#if USE_TDS
  pinMode(TDS_PIN, INPUT);
  analogSetPinAttenuation(TDS_PIN, ADC_11db);
  for (int &sampleRaw : tdsSamplesRaw)
  {
    sampleRaw = analogRead(TDS_PIN);
    delay(5);
  }
#else
  Serial.println("TDS off (USE_TDS=0)");
#endif
#if USE_LEVEL
  // XKC-Y25-PNP drives the pin to VCC when wet and floats when dry, so the pin needs
  // a pull-down or it reads HIGH forever.
  pinMode(LEVEL_PIN, INPUT_PULLDOWN);
  levelEdges.reset(readLevelWet());
  attachInterrupt(digitalPinToInterrupt(LEVEL_PIN), onLevelEdge, CHANGE);
#if USE_NODE_LIGHT_SLEEP
  gpioWakeReady = esp_sleep_enable_gpio_wakeup() == ESP_OK;
  Serial.println(gpioWakeReady ? "Node light sleep enabled" : "Node light sleep disabled: GPIO wake unavailable");
#endif
#else
  Serial.println("Water level off (USE_LEVEL=0)");
#endif

  Serial.printf("Sensor UART TX on GPIO %d, ACK RX on GPIO %d\n", UART_TX_PIN, UART_RX_PIN);
  const uint32_t now = millis();
#if USE_TDS
  lastTdsSampleAt = now;
  lastTdsReportAt = now;
#endif
  lastSensorSampleAt = now - sensorSampleIntervalMs;
}

void loop()
{
  serviceSensorUart();
  const uint32_t now = millis();
#if USE_TDS
  updateTds(now);
#endif

  bool levelWet = false;
#if USE_LEVEL
  bool levelChanged = false;
  levelWet = readLevelWet();
  if (levelEdges.poll(now, levelWet, levelChanged))
  {
    Serial.printf("water_level_edge=%s\n", levelChanged ? "wet" : "dry");
    sendReading(SensorKind::WaterLevel, levelChanged ? 1.0f : 0.0f);
  }
#endif

  if (now - lastSensorSampleAt < sensorSampleIntervalMs)
  {
#if USE_NODE_LIGHT_SLEEP
    if (sleepUntilNextSample(levelWet))
      return;
#endif
    delay(1);
    return;
  }
  lastSensorSampleAt = now;

  // อ่านค่าระดับน้ำ
  bool wet = false;
  const char *waterLevel = "unknown";
#if USE_LEVEL
  wet = readLevelWet();
  waterLevel = wet ? "wet" : "dry";
#endif

  // อ่านน้ำหนักจาก HX711
  bool validWeight = false;
  float grams = 0.0f;
  if (tared && scale.is_ready())
  {
    grams = (scale.read() - scale.get_offset()) / calibrationFactor;
    validWeight = validSensorValue(SensorKind::Weight, grams);
  }

  Serial.printf("water_level=%s weight_g=%.2f\n", waterLevel, validWeight ? grams : NAN);

  if (validWeight)
    sendReading(SensorKind::Weight, grams);
  if (USE_LEVEL)
    sendReading(SensorKind::WaterLevel, wet ? 1.0f : 0.0f);
}
