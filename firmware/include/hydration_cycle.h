#pragma once

#include <cmath>
#include <cstdint>

struct HydrationSettings {
  float cupWeightG;
  uint16_t maxWaterMl;
  uint16_t fallbackTargetMl;
  float presenceToleranceG;
  float stableChangeG;
  float minimumDrinkG;
  uint32_t maxSampleAgeMs;
  uint32_t maxPumpMs;
};

struct HydrationEvent {
  uint32_t id = 0;
  uint32_t startedAt = 0;
  uint16_t estimatedDrunkMl = 0;
  uint16_t waterLeftMl = 0;
  int32_t minutesSincePrevious = -1;
};

// Owned by the Gateway loop. All times are monotonic and use unsigned elapsed time.
class HydrationCycle {
public:
  static constexpr uint32_t responseWindowMs = 15000;

  explicit HydrationCycle(HydrationSettings settings) : settings(settings) {}

  bool enabled() const {
    return settings.maxWaterMl > 0 && settings.maxWaterMl <= 5000 &&
           settings.fallbackTargetMl > 0 && settings.fallbackTargetMl <= settings.maxWaterMl &&
           settings.cupWeightG > settings.presenceToleranceG && settings.maxPumpMs > 0 &&
           settings.minimumDrinkG > settings.stableChangeG;
  }

  bool onWeight(float grams, uint32_t now) {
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
      refillPhase = RefillPhase::Idle;
      if (absentSamples < 2) ++absentSamples;
      if (absentSamples == 2) lifted = true;
      return false;
    }
    absentSamples = 0;
    const bool wasPumping = pumpOn();
    updateRefill(now);
    if (wasPumping) return false;

    if (stableSamples == 0 || std::fabs(grams - stableAnchorG) > settings.stableChangeG) {
      stableAnchorG = grams;
      stableSamples = 1;
      return false;
    }
    if (stableSamples < 3) ++stableSamples;
    if (stableSamples < 3) return false;

    if (refillPhase == RefillPhase::Settling) {
      if (!reachedTarget() && pulsesStarted < maxRefillPulses &&
          grams - pulseStartWeightG > settings.stableChangeG) {
        startPulse(now);
        return false;
      }
      refillPhase = RefillPhase::Idle;
    }

    const bool firstPlacement = !handledFirstPlacement && waterMl() <= 5000;
    const float lossG = baselineG - grams;
    const bool drank = lifted && baselineReady && lossG >= settings.minimumDrinkG &&
                       lossG <= 5000 && waterMl() <= 5000;
    lifted = false;
    baselineReady = true;
    baselineG = grams;
    if (!firstPlacement && !drank) return false;
    handledFirstPlacement = true;

    if (++sequence == 0) ++sequence;
    activeEvent.id = sequence;
    activeEvent.startedAt = now;
    activeEvent.estimatedDrunkMl = firstPlacement ? 0 : static_cast<uint16_t>(std::lround(lossG));
    activeEvent.waterLeftMl = static_cast<uint16_t>(std::lround(waterMl()));
    activeEvent.minutesSincePrevious = -1;
    canFillEvent = true;
    if (!firstPlacement) {
      if (havePrevious && now - previousAt <= 7UL * 24 * 60 * 60000) {
        activeEvent.minutesSincePrevious = (now - previousAt) / 60000;
      }
      previousAt = now;
      havePrevious = true;
    }
    return true;
  }

  uint8_t resolve(uint32_t id, unsigned minutes, unsigned targetMl, uint32_t now) {
    expireSample(now);
    if (!pending() || id != activeEvent.id || now - activeEvent.startedAt >= responseWindowMs ||
        minutes < 15 || minutes > 90 || targetMl > settings.maxWaterMl) return 0;
    return apply(minutes, targetMl, now);
  }

  uint8_t tick(uint32_t now, bool canUseProvider) {
    expireSample(now);
    updateRefill(now);
    if (!pending()) return 0;
    if (!canUseProvider || now - activeEvent.startedAt >= responseWindowMs) {
      return apply(20, settings.fallbackTargetMl, now);
    }
    return 0;
  }

  bool pending() const { return activeEvent.id != 0; }
  const HydrationEvent& event() const { return activeEvent; }
  bool pumpOn() const { return refillPhase == RefillPhase::Pumping; }
  bool refilling() const { return refillPhase != RefillPhase::Idle; }

  bool requestFullRefill(uint32_t now) {
    expireSample(now);
    if (!haveSample || weightG < settings.cupWeightG - settings.presenceToleranceG ||
        waterMl() >= settings.maxWaterMl || (!refilling() && stableSamples < 3)) return false;
    // Keep any pending reminder decision, but use the configured full level for water.
    canFillEvent = false;
    pumpTargetMl = settings.maxWaterMl;
    if (!refilling()) {
      pulsesStarted = 0;
      startPulse(now);
    }
    return true;
  }

private:
  enum class RefillPhase : uint8_t { Idle, Pumping, Settling };
  static constexpr unsigned maxRefillPulses = 5;
  static constexpr uint32_t maxSettlingMs = 5000;

  // One gram of water is approximately one milliliter.
  float waterMl() const { return std::fmax(0.0f, weightG - settings.cupWeightG); }
  bool reachedTarget() const { return waterMl() >= pumpTargetMl; }

  void startPulse(uint32_t now) {
    refillPhase = RefillPhase::Pumping;
    phaseStartedAt = now;
    pulseStartWeightG = weightG;
    ++pulsesStarted;
    stableSamples = 0;
    baselineReady = false;
  }

  void updateRefill(uint32_t now) {
    const uint32_t elapsed = now - phaseStartedAt;
    if (pumpOn()) {
      if (reachedTarget()) {
        refillPhase = RefillPhase::Idle;
      } else if (elapsed >= settings.maxPumpMs) {
        refillPhase = RefillPhase::Settling;
        phaseStartedAt = now;
      }
    } else if (refillPhase == RefillPhase::Settling && elapsed >= maxSettlingMs) {
      refillPhase = RefillPhase::Idle;
    }
  }

  void expireSample(uint32_t now) {
    if (!haveSample || now - sampledAt <= settings.maxSampleAgeMs) return;
    haveSample = false;
    lifted = false;
    baselineReady = false;
    stableSamples = 0;
    absentSamples = 0;
    // Keep the reminder decision pending, but never restart filling without fresh,
    // stable data from the same placement.
    refillPhase = RefillPhase::Idle;
    canFillEvent = false;
  }

  uint8_t apply(uint8_t minutes, uint16_t targetMl, uint32_t now) {
    activeEvent = {};
    if (canFillEvent && haveSample && baselineReady && stableSamples >= 3 &&
        weightG >= settings.cupWeightG - settings.presenceToleranceG && waterMl() < targetMl) {
      pumpTargetMl = targetMl;
      pulsesStarted = 0;
      startPulse(now);
    }
    return minutes;
  }

  const HydrationSettings settings;
  HydrationEvent activeEvent;
  uint32_t sequence = 0;
  uint32_t previousAt = 0;
  uint32_t sampledAt = 0;
  uint32_t phaseStartedAt = 0;
  uint16_t pumpTargetMl = 0;
  float weightG = 0;
  float pulseStartWeightG = 0;
  float baselineG = 0;
  float stableAnchorG = 0;
  unsigned stableSamples = 0;
  unsigned absentSamples = 0;
  unsigned pulsesStarted = 0;
  bool haveSample = false;
  bool handledFirstPlacement = false;
  bool havePrevious = false;
  bool lifted = false;
  bool baselineReady = false;
  RefillPhase refillPhase = RefillPhase::Idle;
  bool canFillEvent = false;
};
