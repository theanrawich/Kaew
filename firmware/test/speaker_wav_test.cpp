#include "speaker_wav.h"

#include <cassert>

int main() {
  // The cloud emits a 44-byte WAV header followed by signed little-endian PCM.
  uint8_t wav[] = {
    'R', 'I', 'F', 'F', 40, 0, 0, 0, 'W', 'A', 'V', 'E',
    'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 1, 0, 0x80, 0x3e, 0, 0,
    0x00, 0x7d, 0, 0, 2, 0, 16, 0, 'd', 'a', 't', 'a', 4, 0, 0, 0,
    0x34, 0x12, 0xfe, 0xff,
  };

  assert(isSpeakerWav(wav, sizeof(wav)));
  uint16_t stereo[8];
  fillSpeakerFrames(wav + speakerWavHeaderBytes, 2, stereo, 4);
  assert(stereo[0] == 0x1234 && stereo[1] == 0x1234);
  assert(stereo[2] == 0xfffe && stereo[3] == 0xfffe);
  assert(stereo[4] == 0 && stereo[5] == 0 && stereo[6] == 0 && stereo[7] == 0);

  assert(!isSpeakerWav(wav, sizeof(wav) - 1));
  assert(!isSpeakerWav(wav, speakerWavHeaderBytes));
  wav[22] = 2;  // Stereo input is unsupported.
  assert(!isSpeakerWav(wav, sizeof(wav)));
  wav[22] = 1;
  wav[24] = 0;  // Header advertises the wrong sample rate.
  assert(!isSpeakerWav(wav, sizeof(wav)));
  wav[24] = 0x80;
  wav[40] = 2;  // PCM size disagrees with the HTTP body length.
  assert(!isSpeakerWav(wav, sizeof(wav)));
}
