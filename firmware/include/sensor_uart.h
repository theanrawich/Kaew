#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

// One byte on the wire and in the Flash record; the numeric value is the frame's kind character.
enum class SensorKind : uint8_t {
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

// Node IDs identify who measured a reading. 0 is the gateway itself; each sensor node is
// built with its own NODE_ID in 1..250 (platformio.ini), so several nodes can share one gateway.
#ifndef NODE_ID
#define NODE_ID 1
#endif
constexpr uint8_t gatewayNodeId = 0;
constexpr uint8_t maxNodeId = 250;
constexpr uint8_t legacyNodeId = 1;  // Old "K1" frames carried no ID and came from the one node.
static_assert(NODE_ID >= 1 && NODE_ID <= 250, "NODE_ID must be in 1..250");
constexpr uint8_t sensorNodeId = NODE_ID;

// K2,<node id>,<kind>,<value>. The reader also accepts the old K1,<kind>,<value> frame.
constexpr char sensorUartFormat[] = "K2,%u,%c,%.3f\n";

class SensorUartReader {
public:
  bool push(char byte, uint8_t& nodeId, SensorKind& sensor, float& value) {
    if (byte != '\n') {
      if (used == sizeof(line) - 1 || byte == '\0') discard = true;
      if (!discard) line[used++] = byte;
      return false;
    }

    if (used && line[used - 1] == '\r') --used;
    line[used] = '\0';
    const bool hasFrame = !discard && used >= 6 && line[0] == 'K';
    const bool legacy = hasFrame && line[1] == '1' && line[2] == ',' && line[4] == ',';
    const bool current = hasFrame && line[1] == '2' && line[2] == ',';
    used = 0;
    discard = false;
    if (!legacy && !current) return false;

    uint8_t node = legacyNodeId;
    const char* rest = line + 3;  // "<kind>,<value>"
    if (current) {
      char* idEnd = nullptr;
      const long id = std::strtol(line + 3, &idEnd, 10);
      if (idEnd == line + 3 || *idEnd != ',' || id < 1 || id > maxNodeId) return false;
      node = static_cast<uint8_t>(id);
      rest = idEnd + 1;
    }
    if (rest[0] == '\0' || rest[1] != ',') return false;

    const auto kind = static_cast<SensorKind>(rest[0]);
    char* end = nullptr;
    const float parsed = std::strtof(rest + 2, &end);
    if (end == rest + 2 || *end != '\0' || kind == SensorKind::Temperature ||
        !validSensorValue(kind, parsed)) return false;
    nodeId = node;
    sensor = kind;
    value = parsed;
    return true;
  }

  bool push(char byte, SensorKind& sensor, float& value) {
    uint8_t ignored;
    return push(byte, ignored, sensor, value);
  }

private:
  char line[48]{};
  size_t used = 0;
  bool discard = false;
};
