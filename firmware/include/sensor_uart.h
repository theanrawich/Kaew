#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

enum class SensorKind : uint32_t {
  Tds = 'T',
  Temperature = 'C',
  WaterLevel = 'L',
  Weight = 'W',
  TdsVoltage = 'V',  // node -> gateway only; the gateway converts it to Tds ppm
};

inline bool validSensorValue(SensorKind sensor, float value) {
  if (!std::isfinite(value)) return false;
  switch (sensor) {
    case SensorKind::Tds: return value >= 0;
    case SensorKind::Temperature: return value >= -55 && value <= 125;
    case SensorKind::WaterLevel: return value == 0 || value == 1;
    case SensorKind::Weight: return true;
    case SensorKind::TdsVoltage: return value >= 0 && value <= 3.6f;
  }
  return false;
}

constexpr unsigned long sensorUartBaud = 115200;
// Pins come from platformio.ini; defaults only for host-side tests.
#ifndef UART_TX_PIN
#define UART_TX_PIN 17
#endif
#ifndef UART_RX_PIN
#define UART_RX_PIN 18
#endif
constexpr int sensorNodeTxPin = UART_TX_PIN;
constexpr int gatewayRxPin = UART_RX_PIN;
constexpr char sensorUartFormat[] = "K1,%c,%.3f\n";

class SensorUartReader {
public:
  bool push(char byte, SensorKind& sensor, float& value) {
    if (byte != '\n') {
      if (used == sizeof(line) - 1 || byte == '\0') discard = true;
      if (!discard) line[used++] = byte;
      return false;
    }

    if (used && line[used - 1] == '\r') --used;
    line[used] = '\0';
    const bool hasFrame = !discard && used >= 6 && line[0] == 'K' && line[1] == '1' &&
                          line[2] == ',' && line[4] == ',';
    used = 0;
    discard = false;
    if (!hasFrame) return false;

    const auto kind = static_cast<SensorKind>(line[3]);
    char* end = nullptr;
    const float parsed = std::strtof(line + 5, &end);
    if (end == line + 5 || *end != '\0' || kind == SensorKind::Temperature ||
        !validSensorValue(kind, parsed)) return false;
    sensor = kind;
    value = parsed;
    return true;
  }

private:
  char line[48]{};
  size_t used = 0;
  bool discard = false;
};
