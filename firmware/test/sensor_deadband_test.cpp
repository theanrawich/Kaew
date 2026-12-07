#include "sensor_deadband.h"

#include <cassert>

int main() {
  SensorDeadband filter(30000);

  // The first reading of each sensor is always sent.
  assert(filter.shouldSend(SensorKind::Weight, 200.0f, 1000));
  assert(filter.shouldSend(SensorKind::Tds, 120.0f, 1000));

  // Noise inside the deadband is suppressed.
  assert(!filter.shouldSend(SensorKind::Weight, 201.5f, 1500));
  assert(!filter.shouldSend(SensorKind::Weight, 198.5f, 2000));
  assert(!filter.shouldSend(SensorKind::Tds, 124.0f, 1800));

  // A real change is sent at once.
  assert(filter.shouldSend(SensorKind::Weight, 185.0f, 2500));

  // Slow drift is measured against the last sent value, so it cannot creep past unseen.
  assert(!filter.shouldSend(SensorKind::Weight, 186.0f, 3000));
  assert(filter.shouldSend(SensorKind::Weight, 187.0f, 3500));

  // Water level: every flip is sent, repeats are not.
  assert(filter.shouldSend(SensorKind::WaterLevel, 0.0f, 1000));
  assert(!filter.shouldSend(SensorKind::WaterLevel, 0.0f, 1500));
  assert(filter.shouldSend(SensorKind::WaterLevel, 1.0f, 2000));

  // A steady value is still sent once per heartbeat.
  assert(!filter.shouldSend(SensorKind::WaterLevel, 1.0f, 31999));
  assert(filter.shouldSend(SensorKind::WaterLevel, 1.0f, 32000));
  assert(!filter.shouldSend(SensorKind::WaterLevel, 1.0f, 32500));

  // Each node has its own state: node 2's first reading is sent even if node 1 just sent the same value.
  SensorDeadband nodes(30000);
  assert(nodes.shouldSend(SensorKind::Tds, 120.0f, 1000, 1));
  assert(!nodes.shouldSend(SensorKind::Tds, 120.0f, 1500, 1));
  assert(nodes.shouldSend(SensorKind::Tds, 120.0f, 1500, 2));
  assert(!nodes.shouldSend(SensorKind::Tds, 121.0f, 2000, 2));
  assert(nodes.shouldSend(SensorKind::Tds, 120.0f, 2000));  // gateway (node 0)
  // IDs beyond the tracked range are never suppressed.
  assert(nodes.shouldSend(SensorKind::Tds, 120.0f, 2000, 200));
  assert(nodes.shouldSend(SensorKind::Tds, 120.0f, 2001, 200));

  // millis() wraparound still triggers the heartbeat.
  SensorDeadband wrap(30000);
  assert(wrap.shouldSend(SensorKind::Tds, 100.0f, 0xFFFFF000u));
  assert(!wrap.shouldSend(SensorKind::Tds, 100.0f, 0xFFFFF000u + 10000));
  assert(wrap.shouldSend(SensorKind::Tds, 100.0f, 0xFFFFF000u + 30000));
  return 0;
}
