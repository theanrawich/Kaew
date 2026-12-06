#include "hydration_cycle.h"
#include "drink_reminder.h"

#include <cassert>

namespace {
constexpr HydrationSettings settings{200, 250, 30, 4, 8, 1200, 4000};

void stable(HydrationCycle& cycle, float grams, uint32_t start) {
  for (uint32_t t = start; t <= start + 1000; t += 500) {
    assert(!cycle.onWeight(grams, t) || t == start + 1000);
  }
}

void lift(HydrationCycle& cycle, uint32_t at) {
  cycle.onWeight(0, at);
  cycle.onWeight(0, at + 500);
}
}  // namespace

int main() {
  HydrationCycle cycle(settings);
  stable(cycle, 200, 0);
  assert(cycle.pending());
  auto first = cycle.event();
  assert(first.estimatedDrunkMl == 0 && first.waterLeftMl == 0);
  assert(first.minutesSincePrevious == -1);
  assert(cycle.resolve(first.id, 25, 150, 1000) == 25);
  assert(cycle.pumpOn());
  cycle.onWeight(400, 1100);
  stable(cycle, 400, 1200);
  assert(!cycle.pending());
  lift(cycle, 2300);
  stable(cycle, 397, 2900);
  assert(!cycle.pending());  // Noise from picking up the same cup.
  lift(cycle, 4000);
  stable(cycle, 310, 5000);
  assert(cycle.pending());
  auto event = cycle.event();
  assert(event.estimatedDrunkMl == 87 && event.waterLeftMl == 110);
  assert(event.minutesSincePrevious == -1);
  assert(cycle.resolve(event.id, 25, 150, 6000) == 25);
  assert(cycle.pumpOn());
  assert(cycle.resolve(event.id, 25, 150, 6000) == 0);
  cycle.onWeight(349, 6500);
  assert(cycle.pumpOn());
  cycle.onWeight(350, 7000);
  assert(!cycle.pumpOn());

  stable(cycle, 350, 7500);
  lift(cycle, 9000);
  stable(cycle, 300, 10000);
  event = cycle.event();
  assert(cycle.tick(11000, false) == 20);
  assert(!cycle.pumpOn());
  assert(cycle.resolve(event.id, 25, 220, 11001) == 0);
  cycle.onWeight(0, 11500);
  assert(!cycle.pumpOn());
  cycle.onWeight(0, 12000);
  stable(cycle, 300, 12500);
  assert(!cycle.pending());

  lift(cycle, 14000);
  stable(cycle, 260, 15000);
  event = cycle.event();
  for (uint32_t t = 16500; t < 31000; t += 500) {
    cycle.onWeight(260, t);
    assert(cycle.tick(t, true) == 0);
  }
  cycle.onWeight(260, 31000);
  assert(cycle.resolve(event.id, 25, 150, 31000) == 0);
  assert(cycle.tick(31000, true) == 20);
  assert(!cycle.pumpOn());
  assert(cycle.tick(32201, true) == 0);
  assert(!cycle.pumpOn());  // Scale data went stale.

  HydrationCycle deadline(settings);
  stable(deadline, 400, 0);
  assert(deadline.resolve(deadline.event().id, 25, 150, 1000) == 25);
  lift(deadline, 1500);
  stable(deadline, 310, 2500);
  assert(deadline.resolve(deadline.event().id, 25, 150, 3500) == 25);
  for (uint32_t t = 4000; t <= 7500; t += 500) {
    deadline.onWeight(320, t);
    deadline.tick(t, true);
  }
  assert(!deadline.pumpOn());  // Pump duration reached its calibrated cap.
  deadline.onWeight(320, 8000);
  deadline.onWeight(320, 8500);
  assert(!deadline.pumpOn());  // Wait for three fresh samples after stopping.
  deadline.onWeight(320, 9000);
  assert(deadline.pumpOn());  // Water increased, but is still below the target.
  for (uint32_t t = 9500; t <= 13000; t += 500) {
    deadline.onWeight(320, t);
    deadline.tick(t, true);
  }
  stable(deadline, 320, 13500);
  assert(!deadline.pumpOn());  // A pulse without measurable progress ends the refill.

  HydrationCycle offline(settings);
  stable(offline, 200, 0);
  assert(offline.tick(1000, false) == 20);
  assert(!offline.pumpOn());
  offline.onWeight(0, 1500);
  assert(!offline.pumpOn());

  HydrationCycle starting(settings);
  for (uint32_t t = 0; t <= 1000; t += 500) {
    assert(!starting.onWeight(200, t, false));
  }
  assert(!starting.pending());
  assert(starting.onWeight(200, 1500));
  assert(starting.event().estimatedDrunkMl == 0);

  HydrationCycle removed(settings);
  stable(removed, 200, 0);
  first = removed.event();
  removed.onWeight(0, 1500);
  assert(removed.resolve(first.id, 25, 150, 1500) == 0);
  assert(!removed.pumpOn());

  HydrationCycle fullRefill(settings);
  assert(!fullRefill.requestFullRefill(0));
  stable(fullRefill, 300, 100);
  const auto placement = fullRefill.event();
  assert(fullRefill.requestFullRefill(1100));
  assert(fullRefill.resolve(placement.id, 25, 150, 1150) == 25);
  fullRefill.onWeight(350, 1600);
  assert(fullRefill.pumpOn());  // The automatic decision must not override a full refill.
  fullRefill.onWeight(450, 2100);
  assert(!fullRefill.refilling());
  stable(fullRefill, 450, 2600);
  assert(!fullRefill.requestFullRefill(3600));

  HydrationCycle interrupted(settings);
  stable(interrupted, 300, 0);
  assert(!interrupted.requestFullRefill(2201));  // Stale weight.
  stable(interrupted, 300, 2500);
  assert(interrupted.requestFullRefill(3500));
  interrupted.onWeight(0, 3600);
  assert(!interrupted.refilling());
  assert(!interrupted.requestFullRefill(3600));

  DrinkReminder reminder(1200000, 200, 30);
  reminder.onWeight(310, 10);
  reminder.onWeight(310, 20);
  reminder.setCycleMinutes(25);
  assert(reminder.remainingMs(20) == 25 * 60000UL);
  reminder.onWeight(0, 500);
  reminder.onWeight(0, 1000);
  reminder.onWeight(310, 1500);
  reminder.onWeight(310, 2000);
  assert(reminder.remainingMs(2000) == 20 * 60000UL);
}
