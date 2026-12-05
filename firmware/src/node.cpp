#include <Arduino.h>
#include <HX711.h>
#include "level_edge.h"
#include "sensor_uart.h"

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

  // Every frame carries this node's ID (NODE_ID in platformio.ini) so the gateway and the
  // cloud can tell several nodes apart.
  void sendReading(SensorKind sensor, float value)
  {
    Serial1.printf(sensorUartFormat, static_cast<unsigned>(sensorNodeId), static_cast<int>(sensor), value);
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
} // namespace

void setup()
{
  Serial.begin(115200);
  Serial1.begin(sensorUartBaud, SERIAL_8N1, -1, sensorNodeTxPin);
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
#else
  Serial.println("Water level off (USE_LEVEL=0)");
#endif

  Serial.printf("Sensor UART TX on GPIO %d\n", sensorNodeTxPin);
  const uint32_t now = millis();
#if USE_TDS
  lastTdsSampleAt = now;
  lastTdsReportAt = now;
#endif
  lastSensorSampleAt = now - sensorSampleIntervalMs;
}

void loop()
{
  const uint32_t now = millis();
#if USE_TDS
  updateTds(now);
#endif

#if USE_LEVEL
  bool levelChanged = false;
  if (levelEdges.poll(now, readLevelWet(), levelChanged))
  {
    Serial.printf("water_level_edge=%s\n", levelChanged ? "wet" : "dry");
    sendReading(SensorKind::WaterLevel, levelChanged ? 1.0f : 0.0f);
  }
#endif

  if (now - lastSensorSampleAt < sensorSampleIntervalMs)
  {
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
