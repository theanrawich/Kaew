#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

constexpr std::size_t speakerWavHeaderBytes = 44;
constexpr uint32_t speakerSampleRate = 16000;

inline uint16_t speakerReadLe16(const uint8_t* bytes) {
  return uint16_t(bytes[0]) | (uint16_t(bytes[1]) << 8);
}

inline uint32_t speakerReadLe32(const uint8_t* bytes) {
  return uint32_t(speakerReadLe16(bytes)) | (uint32_t(speakerReadLe16(bytes + 2)) << 16);
}

inline bool isSpeakerWav(const uint8_t* wav, std::size_t size) {
  if (size <= speakerWavHeaderBytes || size % 2 != 0) return false;
  // /api/tts/next emits a fixed PCM WAV header with no extra chunks.
  return std::memcmp(wav, "RIFF", 4) == 0 && speakerReadLe32(wav + 4) == size - 8 &&
         std::memcmp(wav + 8, "WAVEfmt ", 8) == 0 && speakerReadLe32(wav + 16) == 16 &&
         speakerReadLe16(wav + 20) == 1 && speakerReadLe16(wav + 22) == 1 &&
         speakerReadLe32(wav + 24) == speakerSampleRate &&
         speakerReadLe32(wav + 28) == speakerSampleRate * 2 &&
         speakerReadLe16(wav + 32) == 2 && speakerReadLe16(wav + 34) == 16 &&
         std::memcmp(wav + 36, "data", 4) == 0 &&
         speakerReadLe32(wav + 40) == size - speakerWavHeaderBytes;
}

inline void fillSpeakerFrames(const uint8_t* mono, std::size_t samples, uint16_t* stereo,
                              std::size_t frames) {
  // Duplicate mono to both slots so either channel setting on the amp works.
  for (std::size_t i = 0; i < frames; ++i) {
    const uint16_t sample = i < samples ? speakerReadLe16(mono + i * 2) : 0;
    stereo[i * 2] = sample;
    stereo[i * 2 + 1] = sample;
  }
}
