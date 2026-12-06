#include "hydration_cycle.h"
#include "hydration_event_id.h"
#include "drink_reminder.h"

#include <cassert>
#include <cstring>

namespace {
// Most cases are about the cup: keep the tank reported wet with every weight sample.
bool autoTank = true;

bool feed(HydrationCycle& cycle, float grams, uint32_t t, bool requestDecision = true) {
  if (autoTank) cycle.onTankLevel(true, t);
  return cycle.onWeight(grams, t, requestDecision);
}

constexpr HydrationSettings settings{200, 250, 30, 4, 8, 1200, 4000, 5, 0};

void stable(HydrationCycle& cycle, float grams, uint32_t start) {
  for (uint32_t t = start; t <= start + 1000; t += 500) {
    assert(!feed(cycle, grams, t) || t == start + 1000);
  }
}

// The AI decision, then the reminder reaching its refill time at once.
uint8_t decide(HydrationCycle& cycle, uint32_t id, unsigned minutes, unsigned targetMl, uint32_t now,
               unsigned fallback = 0) {
  const uint8_t result = cycle.resolve(id, minutes, targetMl, now, fallback);
  cycle.startScheduledRefill(now);
  return result;
}

void lift(HydrationCycle& cycle, uint32_t at) {
  feed(cycle, 0, at);
  feed(cycle, 0, at + 500);
}
}  // namespace

int main() {
  char firstBoot[49];
  char secondBoot[49];
  char retry[49];
  formatHydrationEventId(0x112233445566, 0xabcd, 2, firstBoot);
  formatHydrationEventId(0x112233445566, 0xef01, 2, secondBoot);
  formatHydrationEventId(0x112233445566, 0xabcd, 2, retry);
  assert(std::strcmp(firstBoot, "112233445566-000000000000abcd-00000002") == 0);
  assert(std::strcmp(firstBoot, secondBoot) != 0);
  assert(std::strcmp(firstBoot, retry) == 0);

  HydrationCycle cycle(settings);
  stable(cycle, 200, 0);
  assert(cycle.pending());
  auto first = cycle.event();
  assert(first.estimatedDrunkMl == 0 && first.waterLeftMl == 0);
  assert(first.minutesSincePrevious == -1);
  assert(decide(cycle, first.id, 25, 150, 1000) == 25);
  assert(cycle.pumpOn());
  const auto firstPulse = cycle.takeRefillReport();
  assert(firstPulse.kind == HydrationRefillKind::PulseStarted && firstPulse.pulse == 1);
  assert(firstPulse.weightG == 200 && firstPulse.targetMl == 150);
  assert(cycle.takeRefillReport().kind == HydrationRefillKind::None);
  feed(cycle, 400, 1100);
  assert(cycle.takeRefillReport().kind == HydrationRefillKind::TargetReached);
  stable(cycle, 400, 1200);
  assert(!cycle.pending());
  lift(cycle, 2300);
  stable(cycle, 397, 2900);
  assert(cycle.pending());  // Picking up the same cup still asks for a decision.
  assert(cycle.event().noDrink && cycle.event().estimatedDrunkMl == 0);
  assert(cycle.event().waterLeftMl == 197);
  assert(cycle.event().minutesSincePrevious == -1);
  assert(decide(cycle, cycle.event().id, 25, 190, 3950) == 25 && !cycle.pumpOn());
  lift(cycle, 4000);
  stable(cycle, 310, 5000);
  assert(cycle.pending());
  auto event = cycle.event();
  assert(event.estimatedDrunkMl == 87 && event.waterLeftMl == 110);
  assert(event.minutesSincePrevious == -1);
  assert(decide(cycle, event.id, 25, 150, 6000) == 25);
  assert(cycle.pumpOn());
  assert(decide(cycle, event.id, 25, 150, 6000) == 0);
  feed(cycle, 349, 6500);
  assert(cycle.pumpOn());
  feed(cycle, 350, 7000);
  assert(!cycle.pumpOn());

  stable(cycle, 350, 7500);
  lift(cycle, 9000);
  stable(cycle, 300, 10000);
  event = cycle.event();
  assert(cycle.tick(11000, false) == 20);
  assert(!cycle.pumpOn());
  assert(decide(cycle, event.id, 25, 220, 11001) == 0);
  feed(cycle, 0, 11500);
  assert(!cycle.pumpOn());
  feed(cycle, 0, 12000);
  stable(cycle, 300, 12500);
  assert(cycle.pending() && cycle.event().noDrink);  // Same cup back, nothing drunk.
  assert(decide(cycle, cycle.event().id, 25, 0, 13600) == 25);

  lift(cycle, 14000);
  stable(cycle, 260, 15000);
  event = cycle.event();
  for (uint32_t t = 16500; t < 31000; t += 500) {
    feed(cycle, 260, t);
    assert(cycle.tick(t, true) == 0);
  }
  feed(cycle, 260, 31000);
  assert(decide(cycle, event.id, 25, 150, 31000) == 0);
  assert(cycle.tick(31000, true) == 20);
  assert(!cycle.pumpOn());
  assert(cycle.tick(32201, true) == 0);
  assert(!cycle.pumpOn());  // Scale data went stale.

  HydrationCycle deadline(settings);
  stable(deadline, 400, 0);
  assert(decide(deadline, deadline.event().id, 25, 150, 1000) == 25);
  lift(deadline, 1500);
  stable(deadline, 310, 2500);
  assert(decide(deadline, deadline.event().id, 25, 150, 3500) == 25);
  for (uint32_t t = 4000; t <= 7500; t += 500) {
    feed(deadline, 320, t);
    deadline.tick(t, true);
  }
  assert(!deadline.pumpOn());  // Pump duration reached its calibrated cap.
  feed(deadline, 320, 8000);
  feed(deadline, 320, 8500);
  assert(!deadline.pumpOn());  // Wait for three fresh samples after stopping.
  feed(deadline, 320, 9000);
  assert(deadline.pumpOn());  // Water increased, but is still below the target.
  for (uint32_t t = 9500; t <= 13000; t += 500) {
    feed(deadline, 320, t);
    deadline.tick(t, true);
  }
  stable(deadline, 320, 13500);
  assert(deadline.pumpOn());  // One pulse without progress may be air in the line: retry.
  for (uint32_t t = 15000; t <= 18500; t += 500) {
    feed(deadline, 320, t);
    deadline.tick(t, true);
  }
  stable(deadline, 320, 19000);
  assert(!deadline.pumpOn());  // A second pulse without progress ends the refill.
  const auto noProgress = deadline.takeRefillReport();
  assert(noProgress.kind == HydrationRefillKind::NoWeightGain);
  assert(noProgress.pulse == 3 && noProgress.weightG == noProgress.startWeightG);

  HydrationCycle stale(settings);
  stable(stale, 200, 0);
  assert(decide(stale, stale.event().id, 25, 150, 1000) == 25);
  stale.tick(2201, true);
  assert(!stale.refilling());
  const auto staleWeight = stale.takeRefillReport();
  assert(staleWeight.kind == HydrationRefillKind::ScaleStale && staleWeight.sampleAgeMs == 1201);

  constexpr HydrationSettings calibrated{283, 190, 5, 4, 15, 1200, 1000, 12, 16.6f};
  HydrationCycle fromEmpty(calibrated);
  stable(fromEmpty, 283, 0);
  assert(decide(fromEmpty, fromEmpty.event().id, 25, 190, 1000) == 25);
  unsigned starts = 0;
  float cupWeight = 283;
  uint32_t now = 1000;
  for (;;) {
    if (fromEmpty.pumpOn()) ++starts;
    if (starts == 12 || !fromEmpty.pumpOn()) break;
    cupWeight += 8.3f;
    feed(fromEmpty, cupWeight, now + 500);
    cupWeight += 8.3f;
    feed(fromEmpty, cupWeight, now + 1000);
    stable(fromEmpty, cupWeight, now + 1500);
    now += 2500;
  }
  assert(starts == 12 && fromEmpty.pumpOn());
  const float lastPulseWater = (473.0f - cupWeight) + 0.1f;
  const uint32_t lastPulseMs = static_cast<uint32_t>(std::ceil((473.0f - cupWeight) * 1000.0f / 16.6f));
  assert(lastPulseMs < 1000);
  fromEmpty.tick(now + lastPulseMs - 1, true);
  assert(fromEmpty.pumpOn());
  fromEmpty.tick(now + lastPulseMs, true);
  assert(!fromEmpty.pumpOn());
  stable(fromEmpty, cupWeight + lastPulseWater, now + 500);
  assert(!fromEmpty.refilling());
  assert(fromEmpty.takeRefillReport().kind == HydrationRefillKind::TargetReached);

  HydrationCycle voiceExtendsPulse(calibrated);
  stable(voiceExtendsPulse, 453, 0);
  assert(decide(voiceExtendsPulse, voiceExtendsPulse.event().id, 25, 174, 1000) == 25);
  assert(voiceExtendsPulse.requestFullRefill(1100));
  voiceExtendsPulse.tick(1500, true);
  assert(voiceExtendsPulse.pumpOn());

  // The website's reminder range (1-180 min) and the offline fallback derived from it.
  HydrationCycle ranged(settings);
  stable(ranged, 400, 0);
  assert(decide(ranged, ranged.event().id, 0, 0, 1000) == 0);
  assert(decide(ranged, ranged.event().id, 181, 0, 1000) == 0);
  assert(decide(ranged, ranged.event().id, 180, 0, 1000, 45) == 180);
  lift(ranged, 2000);
  stable(ranged, 400, 3000);
  assert(ranged.pending());
  assert(ranged.tick(4000, false) == 45);  // Remembers the last fallback the cloud sent.
  lift(ranged, 5000);
  stable(ranged, 400, 6000);
  assert(decide(ranged, ranged.event().id, 5, 0, 7000, 0) == 5);  // 0 keeps the stored fallback.
  lift(ranged, 8000);
  stable(ranged, 400, 9000);
  assert(ranged.tick(10000, false) == 45);

  // A failed decision still delivers the fallback; an out-of-range one is ignored.
  HydrationCycle learned(settings);
  learned.setFallbackMinutes(0);
  learned.setFallbackMinutes(181);
  learned.setFallbackMinutes(1);
  stable(learned, 400, 0);
  assert(learned.tick(1000, false) == 1);

  HydrationCycle offline(settings);
  stable(offline, 200, 0);
  assert(offline.tick(1000, false) == 20);
  assert(!offline.pumpOn());
  feed(offline, 0, 1500);
  assert(!offline.pumpOn());

  HydrationCycle starting(settings);
  for (uint32_t t = 0; t <= 1000; t += 500) {
    assert(!feed(starting, 200, t, false));
  }
  assert(!starting.pending());
  assert(feed(starting, 200, 1500));
  assert(starting.event().estimatedDrunkMl == 0);

  HydrationCycle removed(settings);
  stable(removed, 200, 0);
  first = removed.event();
  feed(removed, 0, 1500);
  assert(decide(removed, first.id, 25, 150, 1500) == 0);
  assert(!removed.pumpOn());

  HydrationCycle fullRefill(settings);
  assert(!fullRefill.requestFullRefill(0));
  stable(fullRefill, 300, 100);
  const auto placement = fullRefill.event();
  assert(fullRefill.requestFullRefill(1100));
  assert(decide(fullRefill, placement.id, 25, 150, 1150) == 25);
  feed(fullRefill, 350, 1600);
  assert(fullRefill.pumpOn());  // The automatic decision must not override a full refill.
  feed(fullRefill, 450, 2100);
  assert(!fullRefill.refilling());
  stable(fullRefill, 450, 2600);
  assert(!fullRefill.requestFullRefill(3600));

  HydrationCycle interrupted(settings);
  stable(interrupted, 300, 0);
  assert(!interrupted.requestFullRefill(2201));  // Stale weight.
  stable(interrupted, 300, 2500);
  assert(interrupted.requestFullRefill(3500));
  feed(interrupted, 0, 3600);
  assert(!interrupted.refilling());
  assert(interrupted.takeRefillReport().kind == HydrationRefillKind::CupRemoved);
  assert(!interrupted.requestFullRefill(3600));

  autoTank = false;

  // No tank report yet: the pump stays locked.
  HydrationCycle unknownTank(settings);
  assert(unknownTank.tankEmpty(0));
  stable(unknownTank, 200, 0);
  assert(decide(unknownTank, unknownTank.event().id, 25, 150, 1000) == 25);
  assert(!unknownTank.refilling());
  assert(unknownTank.takeRefillReport().kind == HydrationRefillKind::TankEmpty);

  // A dry tank blocks the automatic refill but still sets the reminder.
  HydrationCycle dryTank(settings);
  dryTank.onTankLevel(false, 0);
  assert(dryTank.tankEmpty(0));
  stable(dryTank, 200, 0);
  assert(decide(dryTank, dryTank.event().id, 25, 150, 1000) == 25);
  assert(!dryTank.refilling());
  assert(dryTank.takeRefillReport().kind == HydrationRefillKind::TankEmpty);
  assert(!dryTank.requestFullRefill(1000));
  assert(!dryTank.refilling());
  dryTank.onTankLevel(true, 1100);
  assert(!dryTank.tankEmpty(1100));
  assert(dryTank.requestFullRefill(1100) && dryTank.pumpOn());

  // The tank running dry mid-pulse stops the pump immediately.
  HydrationCycle runsDry(settings);
  runsDry.onTankLevel(true, 0);
  stable(runsDry, 200, 0);
  runsDry.onTankLevel(true, 900);
  assert(decide(runsDry, runsDry.event().id, 25, 150, 1000) == 25 && runsDry.pumpOn());
  runsDry.takeRefillReport();
  runsDry.onTankLevel(false, 1200);
  assert(!runsDry.pumpOn() && !runsDry.refilling());
  assert(runsDry.takeRefillReport().kind == HydrationRefillKind::TankEmpty);

  // Losing tank reports during a refill counts as dry.
  HydrationCycle staleTank(settings);
  staleTank.onTankLevel(true, 0);
  stable(staleTank, 200, 0);
  staleTank.onTankLevel(true, 1000);
  assert(decide(staleTank, staleTank.event().id, 25, 150, 1000) == 25 && staleTank.pumpOn());
  feed(staleTank, 250, 2000);
  feed(staleTank, 260, 3000);
  staleTank.tick(3500, true);
  assert(staleTank.pumpOn());  // Still fresh at 2.5 s.
  feed(staleTank, 270, 4000);
  staleTank.tick(4100, true);
  assert(!staleTank.refilling());
  assert(staleTank.takeRefillReport().kind == HydrationRefillKind::TankEmpty);

  // Calibrated flow: a nearly empty tank still reads wet but delivers a trickle.
  autoTank = true;
  constexpr HydrationSettings flowSettings{200, 250, 30, 4, 8, 1200, 4000, 5, 20};
  HydrationCycle trickle(flowSettings);
  stable(trickle, 200, 0);
  assert(decide(trickle, trickle.event().id, 25, 150, 1000) == 25 && trickle.pumpOn());
  for (uint32_t t = 1500; t <= 5000; t += 500) feed(trickle, 205, t);
  assert(!trickle.pumpOn() && trickle.refilling());  // 4 s pulse should give ~80 mL.
  stable(trickle, 210, 5500);
  assert(trickle.pumpOn());  // First weak pulse: maybe air, retry.
  for (uint32_t t = 7000; t <= 10500; t += 500) feed(trickle, 212, t);
  stable(trickle, 215, 11000);
  assert(!trickle.refilling());  // Second weak pulse: stop this refill.
  assert(trickle.takeRefillReport().kind == HydrationRefillKind::LowFlow);
  assert(!trickle.tankEmpty(12000));  // Only the level sensor reports an empty tank.
  lift(trickle, 12500);
  stable(trickle, 210, 13500);
  assert(decide(trickle, trickle.event().id, 25, 150, 14500) == 25);
  assert(trickle.pumpOn());  // The next refill tries again.

  // Air in the line: a weak first pulse, then normal flow, keeps filling.
  HydrationCycle primed(flowSettings);
  stable(primed, 200, 0);
  assert(decide(primed, primed.event().id, 25, 150, 1000) == 25);
  for (uint32_t t = 1500; t <= 5000; t += 500) feed(primed, 203, t);
  stable(primed, 203, 5500);
  assert(primed.pumpOn());
  for (uint32_t t = 7000; t <= 10500; t += 500) feed(primed, 270, t);
  stable(primed, 280, 11000);
  assert(primed.pumpOn());
  feed(primed, 350, 12500);
  assert(!primed.refilling());
  assert(primed.takeRefillReport().kind == HydrationRefillKind::TargetReached);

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

  // Overflow guard: no water without a cup, into a full cup, or from stale data.
  {
    constexpr HydrationSettings guarded{283, 190, 5, 4, 15, 1200, 15000, 12, 16.6f};
    HydrationCycle cup(guarded);
    assert(!cup.canPour(0));  // No weight yet.
    feed(cup, 0, 0);
    feed(cup, 0, 500);
    assert(!cup.canPour(500));  // Empty scale.
    assert(!cup.requestFullRefill(500));
    assert(!cup.pumpOn());
    stable(cup, 283, 1000);
    assert(cup.canPour(2000));
    assert(!cup.canPour(3201));  // Weight went stale.
    stable(cup, 283 + 185, 4000);  // 185 mL + one sample of flow would pass 190 mL.
    assert(!cup.canPour(5000));  // The web button stops short; a timed refill may top it up.
    stable(cup, 283 + 190, 5500);
    assert(!cup.requestFullRefill(6500));
    assert(!cup.pumpOn());
    stable(cup, 283 + 100, 6000 + 1000);
    assert(cup.canPour(8000));
    cup.onTankLevel(false, 8000);
    assert(!cup.canPour(8000));  // Dry tank.

    // A long pulse stops one sample early instead of overshooting the full level.
    HydrationCycle filling(guarded);
    stable(filling, 283, 0);
    assert(filling.requestFullRefill(1000) && filling.pumpOn());
    float grams = 283;
    uint32_t t = 1000;
    while (filling.pumpOn()) {
      t += 500;
      grams += 8.3f;
      feed(filling, grams, t);
      assert(t < 20000);
    }
    assert(grams - 283 <= 190);
    assert(filling.takeRefillReport().kind == HydrationRefillKind::TargetReached);
  }

  // The AI refill waits for the gateway to say the reminder is near.
  {
    HydrationCycle later(settings);
    stable(later, 200, 0);
    assert(later.resolve(later.event().id, 25, 150, 1000) == 25);
    assert(later.scheduledRefill() && !later.pumpOn());
    stable(later, 200, 1500);
    assert(later.startScheduledRefill(2500) && later.pumpOn() && !later.scheduledRefill());

    HydrationCycle liftedFirst(settings);
    stable(liftedFirst, 200, 0);
    assert(liftedFirst.resolve(liftedFirst.event().id, 25, 150, 1000) == 25);
    lift(liftedFirst, 1500);
    assert(!liftedFirst.scheduledRefill());  // A lifted cup cancels the waiting refill.
    stable(liftedFirst, 200, 2500);
    assert(!liftedFirst.startScheduledRefill(3500) && !liftedFirst.pumpOn());
  }
}
