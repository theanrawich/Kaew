#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

struct HydrationSettings {
  float cupWeightG;
  uint16_t maxWaterMl;
  float presenceToleranceG;
  float stableChangeG;
  float minimumDrinkG;
  uint32_t maxSampleAgeMs;
  uint32_t maxPumpMs;
  uint8_t maxRefillPulses;
  float pumpFlowMlPerSecond;
};

struct HydrationEvent {
  uint32_t id = 0;
  uint32_t startedAt = 0;
  uint16_t estimatedDrunkMl = 0;
  uint16_t waterLeftMl = 0;
  int32_t minutesSincePrevious = -1;
  bool noDrink = false;  // The cup came back without a measurable drink missing.
};

enum class HydrationRefillKind : uint8_t {
  None, PulseStarted, PulseEnded, TargetReached, CupRemoved, ScaleStale,
  ScaleUnstable, NoWeightGain, PulseLimit, TankEmpty, LowFlow,
};

struct HydrationRefillReport {
  HydrationRefillKind kind;
  unsigned pulse;
  float weightG;
  float startWeightG;
  uint16_t targetMl;
  uint32_t sampleAgeMs;
};

// Owned by the Gateway loop. All times are monotonic and use unsigned elapsed time.
class HydrationCycle {
public:
  static constexpr uint32_t responseWindowMs = 15000;
  // The node reports the tank level about every 500 ms; older data counts as dry.
  static constexpr uint32_t maxTankLevelAgeMs = 3000;
  // A pulse should deliver at least this share of the calibrated flow. The flow varies
  // (air in the line, priming), so one weak pulse only earns a retry; a second weak pulse
  // in a row stops this refill. Only the level sensor locks the pump or asks for a tank refill.
  static constexpr float minFlowFraction = 0.3f;
  static constexpr unsigned maxWeakPulses = 2;
  // The node reports weight every 500 ms, so the pump keeps running for up to one sample
  // after the cup is full. Stop early by the water that one interval delivers.
  static constexpr uint32_t weightSampleIntervalMs = 500;
  // Matches the reminder range the website may set; the cloud keeps the AI inside the user's choice.
  static constexpr unsigned minReminderMinutes = 1;
  static constexpr unsigned maxReminderMinutes = 180;
  static constexpr bool validReminderMinutes(unsigned minutes) {
    return minutes >= minReminderMinutes && minutes <= maxReminderMinutes;
  }
  // The AI's refill waits until this long before the reminder rings, so the water is fresh.
  static constexpr uint32_t refillLeadMs = 30000;

  explicit HydrationCycle(HydrationSettings settings) : settings(settings) {}

  bool enabled() const {
    return settings.maxWaterMl > 0 && settings.maxWaterMl <= 5000 &&
           settings.cupWeightG > settings.presenceToleranceG && settings.maxPumpMs > 0 &&
           settings.maxRefillPulses > 0 &&
           settings.minimumDrinkG > settings.stableChangeG;
  }

  bool onWeight(float grams, uint32_t now, bool requestDecision = true) {
    if (!enabled() || !std::isfinite(grams)) return false;
    expireSample(now);
    haveSample = true;
    sampledAt = now;
    weightG = grams;

    // A single off-scale sample is enough to stop the pump or invalidate a response.
    if (grams < settings.cupWeightG - settings.presenceToleranceG) {
      stableSamples = 0;
      if (pending() || refillPhase != RefillPhase::Idle) baselineReady = false;
      activeEvent = {};
      refillScheduled = false;
      if (refilling()) recordRefill(HydrationRefillKind::CupRemoved, now);
      refillPhase = RefillPhase::Idle;
      if (absentSamples < 2) ++absentSamples;
      if (absentSamples == 2) lifted = true;
      return false;
    }
    absentSamples = 0;
    const bool wasPumping = pumpOn();
    updateRefill(now, true);
    if (wasPumping) return false;

    if (stableSamples == 0 || std::fabs(grams - stableAnchorG) > settings.stableChangeG) {
      stableAnchorG = grams;
      stableSamples = 1;
      return false;
    }
    if (stableSamples < 3) ++stableSamples;
    if (stableSamples < 3) return false;

    if (refillPhase == RefillPhase::Settling) {
      if (reachedTarget()) {
        recordRefill(HydrationRefillKind::TargetReached, now);
      } else if (pulsesStarted >= settings.maxRefillPulses) {
        recordRefill(HydrationRefillKind::PulseLimit, now);
      } else if (grams - pulseStartWeightG > minimumPulseGainG()) {
        weakPulses = 0;
        startPulse(now);
        return false;
      } else if (++weakPulses < maxWeakPulses) {
        startPulse(now);  // Maybe air in the line: give it one more pulse.
        return false;
      } else {
        recordRefill(settings.pumpFlowMlPerSecond > 0 ? HydrationRefillKind::LowFlow
                                                      : HydrationRefillKind::NoWeightGain, now);
      }
      refillPhase = RefillPhase::Idle;
    }

    const bool firstPlacement = !handledFirstPlacement && waterMl() <= 5000;
    const float lossG = baselineG - grams;
    const bool returned = lifted && baselineReady && waterMl() <= 5000;
    const bool drank = returned && lossG >= settings.minimumDrinkG && lossG <= 5000;
    const bool noDrink = returned && !firstPlacement && lossG < settings.minimumDrinkG;
    lifted = false;
    baselineReady = true;
    baselineG = grams;
    if (!requestDecision || (!firstPlacement && !drank && !noDrink)) return false;
    handledFirstPlacement = true;
    refillScheduled = false;

    if (++sequence == 0) ++sequence;
    activeEvent.id = sequence;
    activeEvent.startedAt = now;
    activeEvent.estimatedDrunkMl = (firstPlacement || noDrink) ? 0 : static_cast<uint16_t>(std::lround(lossG));
    activeEvent.waterLeftMl = static_cast<uint16_t>(std::lround(waterMl()));
    activeEvent.minutesSincePrevious = -1;
    activeEvent.noDrink = noDrink;
    canFillEvent = true;
    if (!firstPlacement) {
      if (havePrevious && now - previousAt <= 7UL * 24 * 60 * 60000) {
        activeEvent.minutesSincePrevious = (now - previousAt) / 60000;
      }
      if (!noDrink) {  // Only a real drink moves the "previous drink" time.
        previousAt = now;
        havePrevious = true;
      }
    }
    return true;
  }

  // Tank level from the reservoir's water-level sensor. The pump stays locked until
  // the first report arrives.
  void onTankLevel(bool wet, uint32_t now) {
    haveTankLevel = true;
    tankWet = wet;
    tankLevelAt = now;
    if (!wet && refilling()) stopForEmptyTank(now);
  }

  // True when no tank report has arrived, the last one says dry, or it is too old to trust.
  bool tankEmpty(uint32_t now) const {
    return !haveTankLevel || !tankWet || now - tankLevelAt > maxTankLevelAgeMs;
  }

  // A fresh report that actually says dry or wet; a missing or stale report is neither.
  bool tankReportsDry(uint32_t now) const { return freshTankLevel(now) && !tankWet; }
  bool tankReportsWet(uint32_t now) const { return freshTankLevel(now) && tankWet; }

  // fallback is the offline reminder the cloud derived from the user's range; 0 keeps the current one.
  uint8_t resolve(uint32_t id, unsigned minutes, unsigned targetMl, uint32_t now, unsigned fallback = 0) {
    expireSample(now);
    if (!pending() || id != activeEvent.id || now - activeEvent.startedAt >= responseWindowMs ||
        !validReminderMinutes(minutes) || targetMl > settings.maxWaterMl) return 0;
    if (validReminderMinutes(fallback)) fallbackMinutes = static_cast<uint8_t>(fallback);
    return apply(minutes, targetMl, now);
  }

  // The cloud's offline reminder for the user's range, even when no AI decision came with it.
  void setFallbackMinutes(unsigned minutes) {
    if (validReminderMinutes(minutes)) fallbackMinutes = static_cast<uint8_t>(minutes);
  }

  uint8_t tick(uint32_t now, bool canUseProvider) {
    expireSample(now);
    if (refilling() && tankEmpty(now)) stopForEmptyTank(now);
    updateRefill(now);
    if (!pending()) return 0;
    if (!canUseProvider || now - activeEvent.startedAt >= responseWindowMs) {
      return apply(fallbackMinutes, 0, now);
    }
    return 0;
  }

  // Whether water may be poured into the cup right now, for any source (web, voice, AI):
  // a fresh weight sample shows the cup on the scale with room below the full level,
  // and the tank has water.
  bool canPour(uint32_t now) const {
    return enabled() && haveSample && now - sampledAt <= settings.maxSampleAgeMs &&
           cupPresent() && waterMl() + stopMarginMl() < settings.maxWaterMl && !tankEmpty(now);
  }

  bool pending() const { return activeEvent.id != 0; }
  // An AI refill decided earlier and waiting for its time (refillLeadMs before the reminder).
  bool scheduledRefill() const { return refillScheduled; }

  // Starts the scheduled refill if the same cup is still on the scale, stable, and below
  // the target. Returns false and keeps waiting while the scale is unsettled.
  bool startScheduledRefill(uint32_t now) {
    expireSample(now);
    if (!refillScheduled || refilling() || !haveSample || !cupPresent() || !baselineReady ||
        stableSamples < 3) return false;
    refillScheduled = false;
    pumpTargetMl = scheduledTargetMl;
    if (reachedTarget()) return false;
    pulsesStarted = 0;
    weakPulses = 0;
    startPulse(now);
    return refilling();
  }
  const HydrationEvent& event() const { return activeEvent; }
  bool pumpOn() const { return refillPhase == RefillPhase::Pumping; }
  bool refilling() const { return refillPhase != RefillPhase::Idle; }

  HydrationRefillReport takeRefillReport() {
    const auto report = refillReport;
    refillReport.kind = HydrationRefillKind::None;
    return report;
  }

  bool requestFullRefill(uint32_t now) {
    expireSample(now);
    if (!haveSample || weightG < settings.cupWeightG - settings.presenceToleranceG ||
        waterMl() >= settings.maxWaterMl || (!refilling() && stableSamples < 3)) return false;
    // Keep any pending reminder decision, but use the configured full level for water.
    if (tankEmpty(now)) {
      recordRefill(HydrationRefillKind::TankEmpty, now);
      return false;
    }
    canFillEvent = false;
    refillScheduled = false;  // The full refill covers it.
    pumpTargetMl = settings.maxWaterMl;
    if (!refilling()) {
      pulsesStarted = 0;
      weakPulses = 0;
      startPulse(now);
    } else if (pumpOn()) {
      pulseDurationMs = durationForPulse(pulseStartWeightG);
    }
    return true;
  }

private:
  enum class RefillPhase : uint8_t { Idle, Pumping, Settling };
  static constexpr uint32_t maxSettlingMs = 5000;

  // One gram of water is approximately one milliliter.
  bool freshTankLevel(uint32_t now) const { return haveTankLevel && now - tankLevelAt <= maxTankLevelAgeMs; }
  float waterMl() const { return std::fmax(0.0f, weightG - settings.cupWeightG); }
  bool cupPresent() const { return absentSamples == 0 && weightG >= settings.cupWeightG - settings.presenceToleranceG; }
  float stopMarginMl() const { return settings.pumpFlowMlPerSecond * weightSampleIntervalMs / 1000.0f; }
  // marginMl is water the running pump will still add before the next check.
  bool reachedTarget(float marginMl = 0) const {
    return waterMl() + marginMl >= std::fmin<float>(pumpTargetMl, settings.maxWaterMl);
  }

  float minimumPulseGainG() const {
    const float expectedMl = pulseDurationMs * settings.pumpFlowMlPerSecond / 1000.0f;
    return std::fmax(settings.stableChangeG, minFlowFraction * expectedMl);
  }

  void recordRefill(HydrationRefillKind kind, uint32_t now) {
    refillReport = {kind, pulsesStarted, weightG, pulseStartWeightG, pumpTargetMl, now - sampledAt};
  }

  uint32_t durationForPulse(float startingWeight) const {
    if (settings.pumpFlowMlPerSecond > 0) {
      const float remainingMl = pumpTargetMl - std::fmax(0.0f, startingWeight - settings.cupWeightG);
      const float estimatedMs = std::ceil(remainingMl * 1000.0f / settings.pumpFlowMlPerSecond);
      if (estimatedMs > 0 && estimatedMs < settings.maxPumpMs) {
        return static_cast<uint32_t>(estimatedMs);
      }
    }
    return settings.maxPumpMs;
  }

  void stopForEmptyTank(uint32_t now) {
    recordRefill(HydrationRefillKind::TankEmpty, now);
    if (!refilling()) return;  // Blocked before the pump ran: the cup did not change.
    refillPhase = RefillPhase::Idle;
    stableSamples = 0;  // Water may still be settling; wait for a fresh stable baseline.
    baselineReady = false;
  }

  // Every pulse starts here, so a dry tank never runs the pump.
  void startPulse(uint32_t now) {
    if (tankEmpty(now)) {
      stopForEmptyTank(now);
      return;
    }
    // Never start the pump without a cup on the scale or into a cup that is already full.
    if (!haveSample || !cupPresent() || reachedTarget()) {
      recordRefill(cupPresent() ? HydrationRefillKind::TargetReached : HydrationRefillKind::CupRemoved, now);
      refillPhase = RefillPhase::Idle;
      return;
    }
    refillPhase = RefillPhase::Pumping;
    phaseStartedAt = now;
    pulseDurationMs = durationForPulse(weightG);
    pulseStartWeightG = weightG;
    ++pulsesStarted;
    stableSamples = 0;
    baselineReady = false;
    recordRefill(HydrationRefillKind::PulseStarted, now);
  }

  // freshWeight: called with a sample that just arrived.
  void updateRefill(uint32_t now, bool freshWeight = false) {
    const uint32_t elapsed = now - phaseStartedAt;
    if (pumpOn()) {
      // Until the next sample (or the end of this pulse) the pump keeps adding water,
      // so stop that much early rather than overflow the cup.
      const uint32_t untilNextCheckMs = elapsed >= pulseDurationMs ? 0
          : std::min(weightSampleIntervalMs, pulseDurationMs - elapsed);
      const float marginMl = freshWeight ? settings.pumpFlowMlPerSecond * untilNextCheckMs / 1000.0f : 0.0f;
      if (elapsed >= pulseDurationMs) {
        recordRefill(HydrationRefillKind::PulseEnded, now);
        refillPhase = RefillPhase::Settling;
        phaseStartedAt = now;
      } else if (reachedTarget(marginMl)) {
        recordRefill(HydrationRefillKind::TargetReached, now);
        refillPhase = RefillPhase::Idle;
      }
    } else if (refillPhase == RefillPhase::Settling && elapsed >= maxSettlingMs) {
      recordRefill(HydrationRefillKind::ScaleUnstable, now);
      refillPhase = RefillPhase::Idle;
    }
  }

  void expireSample(uint32_t now) {
    if (!haveSample || now - sampledAt <= settings.maxSampleAgeMs) return;
    if (refilling()) recordRefill(HydrationRefillKind::ScaleStale, now);
    haveSample = false;
    lifted = false;
    baselineReady = false;
    stableSamples = 0;
    absentSamples = 0;
    // Keep the reminder decision pending, but never restart filling without fresh,
    // stable data from the same placement.
    refillPhase = RefillPhase::Idle;
    canFillEvent = false;
    refillScheduled = false;
  }

  uint8_t apply(uint8_t minutes, uint16_t targetMl, uint32_t now) {
    activeEvent = {};
    if (canFillEvent && haveSample && baselineReady && stableSamples >= 3 &&
        weightG >= settings.cupWeightG - settings.presenceToleranceG && waterMl() < targetMl) {
      if (tankEmpty(now)) {
        pumpTargetMl = targetMl;
        recordRefill(HydrationRefillKind::TankEmpty, now);  // Report the dry tank right away.
      } else {
        scheduledTargetMl = targetMl;
        refillScheduled = true;
      }
    }
    return minutes;
  }

  const HydrationSettings settings;
  HydrationEvent activeEvent;
  HydrationRefillReport refillReport{};
  uint32_t sequence = 0;
  uint32_t previousAt = 0;
  uint32_t sampledAt = 0;
  uint32_t phaseStartedAt = 0;
  uint32_t pulseDurationMs = 0;
  uint16_t pumpTargetMl = 0;
  uint8_t fallbackMinutes = 20;
  float weightG = 0;
  float pulseStartWeightG = 0;
  float baselineG = 0;
  float stableAnchorG = 0;
  unsigned stableSamples = 0;
  unsigned absentSamples = 0;
  unsigned pulsesStarted = 0;
  unsigned weakPulses = 0;
  bool haveSample = false;
  bool handledFirstPlacement = false;
  bool havePrevious = false;
  bool lifted = false;
  bool baselineReady = false;
  RefillPhase refillPhase = RefillPhase::Idle;
  bool canFillEvent = false;
  bool refillScheduled = false;
  uint16_t scheduledTargetMl = 0;
  bool haveTankLevel = false;
  bool tankWet = false;
  uint32_t tankLevelAt = 0;
};
