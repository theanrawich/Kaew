#include "drink_reminder.h"

#include <cassert>

namespace {
// Two consecutive samples are needed to change cup state.
void feed(DrinkReminder& r, float grams, uint32_t nowMs) {
  r.onWeight(grams, nowMs);
  r.onWeight(grams, nowMs);
}
}  // namespace

int main() {
  DrinkReminder r(20 * 60 * 1000UL, 200, 30);  // cup present at >= 170 g
  assert(r.state() == ReminderState::Idle);

  feed(r, 0, 100);
  assert(r.state() == ReminderState::Idle);

  // A single noisy sample does not start the countdown.
  r.onWeight(250, 1000);
  r.onWeight(0, 1500);
  assert(r.state() == ReminderState::Idle);

  feed(r, 205, 2000);
  assert(r.state() == ReminderState::Counting);
  assert(r.startedMs() == 2000);
  assert(r.remainingMs(2000) == 20 * 60 * 1000UL);
  assert(r.remainingMs(2000 + 60000) == 19 * 60 * 1000UL);

  // A fallback learned from the cloud applies to the next cup, not the one counting now.
  r.setDefaultMinutes(1);
  assert(r.remainingMs(2000) == 20 * 60 * 1000UL);
  feed(r, 10, 3000);
  feed(r, 205, 4000);
  assert(r.remainingMs(4000) == 60 * 1000UL);
  r.setDefaultMinutes(20);
  feed(r, 10, 4500);
  feed(r, 205, 4600);
  assert(r.remainingMs(4600) == 20 * 60 * 1000UL);

  // Lifting the cup mid-countdown resets it.
  feed(r, 10, 5000);
  assert(r.state() == ReminderState::Idle);
  feed(r, 205, 6000);
  assert(r.state() == ReminderState::Counting && r.startedMs() == 6000);

  r.tick(6000 + 20 * 60 * 1000UL - 1);
  assert(r.state() == ReminderState::Counting);
  r.tick(6000 + 20 * 60 * 1000UL);
  assert(r.state() == ReminderState::Alarm);
  assert(r.startedMs() == 6000 + 20 * 60 * 1000UL);

  // The reminder stays expired until the cup is lifted.
  feed(r, 208, 1300000);
  assert(r.state() == ReminderState::Alarm);
  feed(r, 0, 1400000);
  assert(r.state() == ReminderState::Idle);

  // Tolerance: a slightly light cup still counts as present.
  feed(r, 172, 1500000);
  assert(r.state() == ReminderState::Counting);

  // millis() wraparound.
  DrinkReminder w(1000, 200, 30);
  feed(w, 200, 0xFFFFFF00u);
  w.tick(0xFFFFFF00u + 1000);  // wraps past zero
  assert(w.state() == ReminderState::Alarm);

  return 0;
}
