#pragma once

#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>

// Gateway serial log as a table row: | Time (ms) | Source | Message |
// Time is right-aligned and Source is padded so the columns line up in the monitor.
constexpr size_t gatewayLogLineMax = 192;

// Writes " |\n" after the first `length` bytes of a row that was formatted with `size - 3` bytes.
inline size_t closeGatewayLogRow(char* out, size_t size, int written) {
  constexpr size_t tail = 3;  // " |\n"
  size_t length = written < 0 ? 0 : static_cast<size_t>(written);
  if (length > size - tail - 1) length = size - tail - 1;
  out[length++] = ' ';
  out[length++] = '|';
  out[length++] = '\n';
  out[length] = '\0';
  return length;
}

// Formats one row into `out` (always NUL-terminated, ends with " |\n"). A message that does not
// fit is truncated. Returns the row length without the NUL.
inline size_t formatGatewayLogRow(char* out, size_t size, uint32_t ms, const char* source,
                                  const char* fmt, va_list args) {
  constexpr size_t tail = 3;
  if (size < tail + 1) {
    if (size) out[0] = '\0';
    return 0;
  }
  const int head = snprintf(out, size - tail, "| %9lu | %-11s | ", static_cast<unsigned long>(ms), source);
  size_t length = head < 0 ? 0 : static_cast<size_t>(head);
  if (length > size - tail - 1) length = size - tail - 1;
  const size_t room = size - tail - length;  // message bytes plus the NUL written by vsnprintf
  const int message = vsnprintf(out + length, room, fmt, args);
  if (message > 0) length += static_cast<size_t>(message) < room ? static_cast<size_t>(message) : room - 1;
  return closeGatewayLogRow(out, size, static_cast<int>(length));
}

// Sensor readings get their own table with one column per sensor:
// | Time (ms) | Node | Temp (C) | TDS (ppm) | TDS (V) | Weight (g) | Level | Note |
// Each row is one reading from one node; sensors that did not report stay blank.
enum GatewaySensorColumn : uint8_t { ColTemperature, ColTds, ColTdsVoltage, ColWeight, ColWaterLevel, GatewaySensorColumns };

#define GATEWAY_SENSOR_HEADER \
  "| Time (ms) | Node | Temp (C)   | TDS (ppm)  | TDS (V)    | Weight (g) | Level      | Note |\n" \
  "|-----------|------|------------|------------|------------|------------|------------|------|\n"

struct GatewaySensorCells {
  float value[GatewaySensorColumns];
  bool present[GatewaySensorColumns] = {};
  GatewaySensorCells() {
    for (float& v : value) v = 0;
  }
  GatewaySensorCells& set(GatewaySensorColumn column, float v) {
    value[column] = v;
    present[column] = true;
    return *this;
  }
};

// Appends `text` to the row, stopping at `limit` bytes; keeps `out` NUL-terminated.
inline void appendGatewayLogText(char* out, size_t limit, size_t& length, const char* text) {
  while (*text && length < limit) out[length++] = *text++;
  out[length] = '\0';
}

inline size_t formatGatewaySensorRow(char* out, size_t size, uint32_t ms, unsigned node,
                                     const GatewaySensorCells& cells, const char* note) {
  constexpr size_t tail = 3;
  if (size < tail + 1) {
    if (size) out[0] = '\0';
    return 0;
  }
  static const char* const formats[GatewaySensorColumns] = {"%.2f", "%.1f", "%.3f", "%.2f", "%.0f"};
  const size_t limit = size - tail - 1;  // bytes usable before " |\n"
  size_t length = 0;
  char piece[40];
  snprintf(piece, sizeof(piece), "| %9lu | %4u |", static_cast<unsigned long>(ms), node);
  appendGatewayLogText(out, limit, length, piece);
  for (uint8_t i = 0; i < GatewaySensorColumns; ++i) {
    char text[16] = "";
    if (cells.present[i]) snprintf(text, sizeof(text), formats[i], static_cast<double>(cells.value[i]));
    snprintf(piece, sizeof(piece), " %10s |", text);
    appendGatewayLogText(out, limit, length, piece);
  }
  appendGatewayLogText(out, limit, length, " ");
  appendGatewayLogText(out, limit, length, note);
  return closeGatewayLogRow(out, size, static_cast<int>(length));
}

#ifdef ARDUINO
#include <Arduino.h>

// Prints the table headers (log and sensor readings); call once after Serial.begin().
inline void gatewayLogHeader() {
  Serial.print("| Time (ms) | Source      | Message |\n"
               "|-----------|-------------|---------|\n"
               "\n" GATEWAY_SENSOR_HEADER);
}

// One Serial.write per row keeps rows from different tasks from interleaving.
__attribute__((format(printf, 2, 3))) inline void gatewayLog(const char* source, const char* fmt, ...) {
  char line[gatewayLogLineMax];
  va_list args;
  va_start(args, fmt);
  const size_t length = formatGatewayLogRow(line, sizeof(line), millis(), source, fmt, args);
  va_end(args);
  Serial.write(reinterpret_cast<const uint8_t*>(line), length);
}

// Sensor readings are rows of the sensor table. The header repeats every 20 rows so it stays
// on screen while other log rows scroll past.
inline void gatewayLogSensor(unsigned node, const GatewaySensorCells& cells, const char* note = "") {
  static uint32_t rows = 0;
  if (rows++ % 20 == 19) Serial.print(GATEWAY_SENSOR_HEADER);
  char line[gatewayLogLineMax];
  const size_t length = formatGatewaySensorRow(line, sizeof(line), millis(), node, cells, note);
  Serial.write(reinterpret_cast<const uint8_t*>(line), length);
}

inline void gatewayLogSensor(unsigned node, GatewaySensorColumn column, float value) {
  gatewayLogSensor(node, GatewaySensorCells().set(column, value));
}
#endif
