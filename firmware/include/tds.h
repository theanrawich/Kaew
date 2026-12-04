#pragma once

// Converts the node's median TDS probe voltage to ppm, compensated to 25 °C.
inline float tdsPpmFromVoltage(float voltage, float waterTempC) {
  const float coefficient = 1.0f + 0.02f * (waterTempC - 25.0f);
  const float v = voltage / coefficient;
  const float ppm = (133.42f * v * v * v - 255.86f * v * v + 857.39f * v) * 0.5f;
  return ppm < 0.0f ? 0.0f : ppm;
}
