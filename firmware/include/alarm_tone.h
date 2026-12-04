#pragma once

#include <cstddef>
#include <cstdint>

#include "speaker_wav.h"

// Beep pattern: 1 kHz square wave, 0.25 s on / 0.25 s off.
constexpr uint32_t alarmPeriodFrames = speakerSampleRate / 1000;  // 16 samples per 1 kHz cycle
constexpr uint32_t alarmBeepFrames = speakerSampleRate / 4;
constexpr int16_t alarmAmplitude = 9000;

// Fills `frames` stereo frames; frameIndex carries the pattern position between calls.
inline void fillAlarmFrames(uint16_t* stereo, std::size_t frames, uint32_t& frameIndex) {
  for (std::size_t i = 0; i < frames; ++i, ++frameIndex) {
    const bool beeping = (frameIndex / alarmBeepFrames) % 2 == 0;
    int16_t sample = 0;
    if (beeping) sample = (frameIndex % alarmPeriodFrames) < alarmPeriodFrames / 2 ? alarmAmplitude : -alarmAmplitude;
    stereo[i * 2] = static_cast<uint16_t>(sample);
    stereo[i * 2 + 1] = static_cast<uint16_t>(sample);
  }
}
