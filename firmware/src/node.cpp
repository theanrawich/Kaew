#include <Arduino.h>
#include <HX711.h>
#include "sensor_uart.h"

namespace
{

  constexpr float VREF = 3.3f; // แรงดันอ้างอิง ADC ของ ESP32-S3 (3.3V)
  constexpr int SCOUNT = 30;   // จำนวนตัวอย่างสำหรับ Median Filter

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

  int getMedianNum(const int bArray[], int iFilterLen)
  {
    int bTab[SCOUNT];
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

  // อ่านแรงดันเฉลี่ย (Median Filter) ส่วนการชดเชยอุณหภูมิและแปลงเป็น ppm ทำที่ gateway
  float readTdsVoltage(int pin)
  {
    int analogBuffer[SCOUNT];
    for (int i = 0; i < SCOUNT; i++)
    {
      analogBuffer[i] = analogRead(pin);
      delay(5); // เว้นระยะอ่าน 5 ms ต่อตัวอย่าง (รวม 150 ms)
    }

    // แปลงค่า ADC 12-bit (0-4095) เป็นแรงดัน (Volt)
    return getMedianNum(analogBuffer, SCOUNT) * VREF / 4096.0f;
  }
} // namespace

void setup()
{
  Serial.begin(115200);
  Serial1.begin(sensorUartBaud, SERIAL_8N1, -1, sensorNodeTxPin);
  scale.begin(HX711_DT_PIN, HX711_SCK_PIN);
  Serial.println("Keep the scale unloaded for tare");
  tareScale();
  analogReadResolution(12);

  if (TDS_PIN >= 0)
  {
    pinMode(TDS_PIN, INPUT);
    analogSetPinAttenuation(TDS_PIN, ADC_11db);
  }
  if (LEVEL_PIN >= 0)
  {
    pinMode(LEVEL_PIN, INPUT);
  }

  Serial.printf("Sensor UART TX on GPIO %d\n", sensorNodeTxPin);
}

void loop()
{
  const uint32_t started = millis();

  // 1. อ่านแรงดันจากหัววัด TDS
  float tdsVoltage = -1.0f;
  if (TDS_PIN >= 0)
  {
    tdsVoltage = readTdsVoltage(TDS_PIN);
  }

  // 2. อ่านค่าระดับน้ำ
  const bool wet = LEVEL_PIN >= 0 && digitalRead(LEVEL_PIN) == LEVEL_WET_STATE;
  const char *waterLevel = "unknown";
  if (LEVEL_PIN >= 0)
  {
    waterLevel = wet ? "wet" : "dry";
  }

  // 3. อ่านน้ำหนักจาก HX711
  bool validWeight = false;
  float grams = 0.0f;
  if (tared && scale.is_ready())
  {
    grams = (scale.read() - scale.get_offset()) / calibrationFactor;
    validWeight = validSensorValue(SensorKind::Weight, grams);
  }

  Serial.printf("tds_v=%.3f water_level=%s weight_g=%.2f\n",
                tdsVoltage, waterLevel, validWeight ? grams : NAN);

  if (validSensorValue(SensorKind::TdsVoltage, tdsVoltage))
    Serial1.printf(sensorUartFormat, static_cast<int>(SensorKind::TdsVoltage), tdsVoltage);
  if (validWeight)
    Serial1.printf(sensorUartFormat, static_cast<int>(SensorKind::Weight), grams);
  if (LEVEL_PIN >= 0)
    Serial1.printf(sensorUartFormat, static_cast<int>(SensorKind::WaterLevel), wet ? 1.0 : 0.0);

  const uint32_t elapsed = millis() - started;
  if (elapsed < 1000)
    delay(1000 - elapsed);
}
