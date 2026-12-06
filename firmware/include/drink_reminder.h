#pragma once

#include <atomic>
#include <cstdint>

// Countdown reminder driven by the cup on the scale.
//   Idle      - no cup on the scale; waiting for it to be placed.
//   Counting  - cup placed; countdown running. Lifting the cup resets to Idle.
//   Alarm     - countdown finished; rings until the cup is lifted.
//
// Only one task may call tick()/onWeight(); any task may read state()/startedMs().
enum class ReminderState : uint8_t { Idle, Counting, Alarm };

class DrinkReminder {
public:
  // The cup counts as "on the scale" at or above cupWeightG - toleranceG.
  DrinkReminder(uint32_t countdownMs, float cupWeightG, float toleranceG)
      : defaultDurationMs(countdownMs), durationMs(countdownMs), presentAtG(cupWeightG - toleranceG) {}

  // A change of cup state must hold for this many consecutive weight samples.
  static constexpr int debounceSamples = 2;

  void onWeight(float grams, uint32_t nowMs) {
    const bool seenOnScale = grams >= presentAtG;
    if (seenOnScale == cupOnScale) {
      opposingSamples = 0;
      return;
    }
    if (++opposingSamples < debounceSamples) return;
    opposingSamples = 0;
    cupOnScale = seenOnScale;

    if (cupOnScale) {
      durationMs.store(defaultDurationMs.load());
      if (state() == ReminderState::Idle) begin(ReminderState::Counting, nowMs);
    } else {
      begin(ReminderState::Idle, nowMs);  // Lifting resets the countdown and stops the alarm.
    }
  }

  void tick(uint32_t nowMs) {
    if (state() == ReminderState::Counting && nowMs - started.load() >= durationMs.load()) {
      begin(ReminderState::Alarm, nowMs);
    }
  }

  ReminderState state() const { return current.load(); }
  uint32_t startedMs() const { return started.load(); }
  uint32_t countdownMs() const { return durationMs.load(); }
  void setCycleMinutes(uint8_t minutes) {
    if (state() == ReminderState::Counting) durationMs.store(minutes * 60000UL);
  }
  // The countdown a newly placed cup starts with, until the AI picks one.
  void setDefaultMinutes(uint8_t minutes) { defaultDurationMs.store(minutes * 60000UL); }
  bool cupPresent() const { return cupOnScale; }

  uint32_t remainingMs(uint32_t nowMs) const {
    const uint32_t elapsed = nowMs - started.load();
    const uint32_t duration = durationMs.load();
    return elapsed >= duration ? 0 : duration - elapsed;
  }

private:
  void begin(ReminderState next, uint32_t nowMs) {
    started.store(nowMs);  // Written first so a reader seeing the new state sees its start time.
    current.store(next);
  }

  std::atomic<uint32_t> defaultDurationMs;
  std::atomic<uint32_t> durationMs;
  const float presentAtG;
  std::atomic<uint32_t> started{0};
  std::atomic<ReminderState> current{ReminderState::Idle};
  bool cupOnScale = false;
  int opposingSamples = 0;
};
