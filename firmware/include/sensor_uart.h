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
};

inline bool validSensorValue(SensorKind sensor, float value) {
  if (!std::isfinite(value)) return false;
  switch (sensor) {
    case SensorKind::Tds: return value >= 0;
    case SensorKind::Temperature: return value >= -55 && value <= 125;
    case SensorKind::WaterLevel: return value == 0 || value == 1;
    case SensorKind::Weight: return true;
  }
  return false;
}

constexpr unsigned long sensorUartBaud = 115200;
constexpr int sensorNodeTxPin = 17;
constexpr int gatewayRxPin = 18;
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
    if (end == line + 5 || *end != '\0' || kind == SensorKind::Weight ||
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
