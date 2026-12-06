#pragma once

#include <cstdint>

// IRAM_ATTR keeps the ISR entry point in RAM on ESP32; host tests do not need it.
#ifndef IRAM_ATTR
#define IRAM_ATTR
#endif

// Debounces water-level pin edges captured by an interrupt.
//
// The ISR only counts the edge and stamps its time (no Serial, no delay, no heap).
// The main loop calls poll() and reports a change once the pin has stayed quiet
// for settleMs, so a splash or a bouncing probe produces a single event.
class LevelEdgeDebouncer {
 public:
  explicit LevelEdgeDebouncer(uint32_t settleMs = 50) : settleMs_(settleMs) {}

  void reset(bool level) {
    stable_ = level;
    seenEdges_ = edges_;
  }

  // Called from the ISR.
  void IRAM_ATTR onEdge(uint32_t nowMs) {
    lastEdgeMs_ = nowMs;
    edges_ = edges_ + 1;
  }

  bool hasPendingEdge() const {
    return edges_ != seenEdges_;
  }

  // Called from loop(). Returns true once when the settled level differs from the
  // last reported one; the new level is written to `level`.
  bool poll(uint32_t nowMs, bool rawLevel, bool& level) {
    const uint32_t edges = edges_;
    if (edges == seenEdges_) return false;
    // The ISR can record an edge after loop() captured nowMs.
    const uint32_t quietMs = nowMs - lastEdgeMs_;
    if (quietMs < settleMs_ || quietMs >= 0x80000000u) return false;
    seenEdges_ = edges;  // An edge arriving after the snapshot is handled on the next poll.
    if (rawLevel == stable_) return false;
    stable_ = rawLevel;
    level = rawLevel;
    return true;
  }

 private:
  const uint32_t settleMs_;
  volatile uint32_t edges_ = 0;
  volatile uint32_t lastEdgeMs_ = 0;
  uint32_t seenEdges_ = 0;
  bool stable_ = false;
};
