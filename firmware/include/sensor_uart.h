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

// K1 and K2 remain readable for nodes that don't request ACKs.
constexpr char sensorUartFormat[] = "K2,%u,%c,%.3f\n";
constexpr char sensorUartReliableFormat[] = "K3,%u,%lu,%c,%.3f\n";
constexpr char sensorUartAckFormat[] = "A3,%u,%lu\n";

// Interleaved sensor types have independent retry slots. A newer sample supersedes
// a pending sample of the same type so a stale wet/weight reading cannot be replayed.
constexpr SensorKind sensorUartKinds[] = {
    SensorKind::WaterLevel, SensorKind::Weight, SensorKind::TdsVoltage, SensorKind::Tds};
constexpr size_t sensorUartKindCount = sizeof(sensorUartKinds) / sizeof(sensorUartKinds[0]);

inline size_t sensorUartKindIndex(SensorKind sensor) {
  for (size_t i = 0; i < sensorUartKindCount; ++i) {
    if (sensorUartKinds[i] == sensor) return i;
  }
  return sensorUartKindCount;
}

class SensorUartDelivery {
public:
  uint32_t sequence = 0;
  float value = 0;

  void start(uint32_t id, float reading, uint32_t now) {
    sequence = id;
    value = reading;
    attempts = 0;
    lastSentAt = now;
  }

  bool pending() const { return sequence != 0; }

  void acknowledge(uint32_t id) {
    if (sequence == id) sequence = 0;
  }

  bool transmitDue(uint32_t now) {
    if (!pending() || (attempts && now - lastSentAt < 25)) return false;
    if (attempts == 3) {
      sequence = 0;
      return false;
    }
    ++attempts;
    lastSentAt = now;
    return true;
  }

private:
  uint8_t attempts = 0;
  uint32_t lastSentAt = 0;
};

class SensorUartDedup {
public:
  bool accept(uint8_t node, SensorKind sensor, uint32_t sequence) {
    if (!sequence) return true;
    uint32_t& last = lastSequence[node - 1][sensorUartKindIndex(sensor)];
    if (last == sequence) return false;
    last = sequence;
    return true;
  }

private:
  uint32_t lastSequence[maxNodeId][sensorUartKindCount]{};
};

class SensorUartReader {
public:
  bool push(char byte, uint8_t& nodeId, SensorKind& sensor, float& value, uint32_t& sequence) {
    if (!readLine(byte) || line[0] != 'K' || line[2] != ',') return false;
    const bool legacy = line[1] == '1';
    const bool reliable = line[1] == '3';
    if (!legacy && !reliable && line[1] != '2') return false;

    uint32_t node = legacyNodeId;
    uint32_t id = 0;
    const char* rest = line + 3;  // "<kind>,<value>"
    if (!legacy && (!readNumber(rest, ',', node) || node > maxNodeId)) return false;
    if (reliable && !readNumber(rest, ',', id)) return false;
    if (rest[0] == '\0' || rest[1] != ',') return false;

    const auto kind = static_cast<SensorKind>(rest[0]);
    char* end = nullptr;
    const float parsed = std::strtof(rest + 2, &end);
    if (end == rest + 2 || *end != '\0' || kind == SensorKind::Temperature ||
        !validSensorValue(kind, parsed)) return false;
    nodeId = static_cast<uint8_t>(node);
    sensor = kind;
    value = parsed;
    sequence = id;
    return true;
  }

  bool push(char byte, uint8_t& nodeId, SensorKind& sensor, float& value) {
    uint32_t ignored;
    return push(byte, nodeId, sensor, value, ignored);
  }

  bool push(char byte, SensorKind& sensor, float& value) {
    uint8_t ignored;
    return push(byte, ignored, sensor, value);
  }

  bool pushAck(char byte, uint8_t expectedNode, uint32_t& sequence) {
    if (!readLine(byte) || line[0] != 'A' || line[1] != '3' || line[2] != ',') return false;
    const char* rest = line + 3;
    uint32_t node;
    return readNumber(rest, ',', node) && node == expectedNode && readNumber(rest, '\0', sequence);
  }

private:
  bool readLine(char byte) {
    if (byte != '\n') {
      if (used == sizeof(line) - 1 || byte == '\0') discard = true;
      if (!discard) line[used++] = byte;
      return false;
    }

    if (used && line[used - 1] == '\r') --used;
    line[used] = '\0';
    const bool complete = !discard && used >= 6;
    used = 0;
    discard = false;
    return complete;
  }

  static bool readNumber(const char*& text, char delimiter, uint32_t& result) {
    uint32_t number = 0;
    while (*text >= '0' && *text <= '9') {
      const uint32_t digit = *text++ - '0';
      if (number > (UINT32_MAX - digit) / 10) return false;
      number = number * 10 + digit;
    }
    if (!number || *text++ != delimiter) return false;
    result = number;
    return true;
  }

  char line[48]{};
  size_t used = 0;
  bool discard = false;
};
