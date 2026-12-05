#pragma once

#include "sensor_uart.h"

#include <cmath>
#include <cstdint>

// Report-by-exception: a reading is stored for upload only when it moved past
// its sensor's deadband since the last stored value, or when the heartbeat
// interval has elapsed so the cloud still sees the device is alive. State is kept
// per node, so one node's readings never suppress another's.
#ifndef SENSOR_HEARTBEAT_MS
#define SENSOR_HEARTBEAT_MS 30000
#endif
#ifndef DEADBAND_TDS_PPM
#define DEADBAND_TDS_PPM 5.0f
#endif
#ifndef DEADBAND_TEMPERATURE_C
#define DEADBAND_TEMPERATURE_C 0.2f
#endif
#ifndef DEADBAND_WEIGHT_G
#define DEADBAND_WEIGHT_G 2.0f
#endif

// Node 0 is the gateway, 1..maxTrackedNodes-1 are sensor nodes. IDs beyond that are always sent.
#ifndef DEADBAND_MAX_NODES
#define DEADBAND_MAX_NODES 8
#endif

class SensorDeadband {
public:
  explicit SensorDeadband(uint32_t heartbeatMs = SENSOR_HEARTBEAT_MS) : heartbeat(heartbeatMs) {}

  bool shouldSend(SensorKind sensor, float value, uint32_t nowMs, uint8_t nodeId = gatewayNodeId) {
    Channel* channel = channelFor(nodeId, sensor);
    if (!channel) return true;
    if (channel->sent && std::fabs(value - channel->value) < thresholdFor(sensor) &&
        nowMs - channel->sentAt < heartbeat) {
      return false;
    }
    *channel = {value, nowMs, true};
    return true;
  }

private:
  struct Channel {
    float value;
    uint32_t sentAt;
    bool sent;
  };

  static float thresholdFor(SensorKind sensor) {
    switch (sensor) {
      case SensorKind::Tds: return DEADBAND_TDS_PPM;
      case SensorKind::Temperature: return DEADBAND_TEMPERATURE_C;
      case SensorKind::Weight: return DEADBAND_WEIGHT_G;
      case SensorKind::WaterLevel: return 0.5f;  // 0/1: any change is sent.
      default: return 0.0f;
    }
  }

  Channel* channelFor(uint8_t nodeId, SensorKind sensor) {
    if (nodeId >= DEADBAND_MAX_NODES) return nullptr;
    Channel* node = channels[nodeId];
    switch (sensor) {
      case SensorKind::Tds: return &node[0];
      case SensorKind::Temperature: return &node[1];
      case SensorKind::WaterLevel: return &node[2];
      case SensorKind::Weight: return &node[3];
      default: return nullptr;
    }
  }

  Channel channels[DEADBAND_MAX_NODES][4]{};
  uint32_t heartbeat;
};
