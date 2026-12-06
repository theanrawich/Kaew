#include "gateway_log.h"

#include <cassert>
#include <cstring>

static size_t row(char* out, size_t size, uint32_t ms, const char* source, const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  const size_t length = formatGatewayLogRow(out, size, ms, source, fmt, args);
  va_end(args);
  return length;
}

int main() {
  char line[gatewayLogLineMax];

  // Columns are fixed width, so rows line up under the header.
  size_t length = row(line, sizeof(line), 12345, "WiFi", "RSSI %d dBm", -61);
  assert(strcmp(line, "|     12345 | WiFi        | RSSI -61 dBm |\n") == 0);
  assert(length == strlen(line));

  length = row(line, sizeof(line), 4294967295u, "Temperature", "%.2f C", 24.5);
  assert(strcmp(line, "| 4294967295 | Temperature | 24.50 C |\n") == 0);

  // A long message is cut but the row still closes and fits the buffer.
  char big[400];
  memset(big, 'x', sizeof(big) - 1);
  big[sizeof(big) - 1] = '\0';
  length = row(line, sizeof(line), 1, "Mic", "%s", big);
  assert(length == strlen(line));
  assert(length == sizeof(line) - 1);
  assert(strcmp(line + length - 3, " |\n") == 0);

  // A tiny buffer never overruns.
  char small[8];
  length = row(small, sizeof(small), 1, "Mic", "hello");
  assert(length == strlen(small));
  assert(strcmp(small + length - 3, " |\n") == 0);
  assert(row(small, 3, 1, "Mic", "hello") == 0);

  // Sensor readings: one column per sensor, blank when a sensor did not report.
  length = formatGatewaySensorRow(line, sizeof(line), 500, 1, GatewaySensorCells().set(ColWeight, 283.5f), "");
  assert(strcmp(line, "|       500 |    1 |            |            |            |     283.50 |            |  |\n") == 0);
  length = formatGatewaySensorRow(line, sizeof(line), 500, 0,
                                  GatewaySensorCells().set(ColTds, 120.04f).set(ColTdsVoltage, 0.812f), "@ 25.0 C");
  assert(strcmp(line, "|       500 |    0 |            |      120.0 |      0.812 |            |            | @ 25.0 C |\n") == 0);
  assert(length == strlen(line));
  length = formatGatewaySensorRow(small, sizeof(small), 1, 0, GatewaySensorCells(), "x");
  assert(length == strlen(small) && strcmp(small + length - 3, " |\n") == 0);
  length = formatGatewaySensorRow(line, sizeof(line), 1, 0, GatewaySensorCells().set(ColWaterLevel, 1), "n");
  assert(strstr(line, "|          1 |") != nullptr);
  return 0;
}
