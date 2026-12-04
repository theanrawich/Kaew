#pragma once

bool startSpeakerPlayback();

// Rings the local alarm beep until called with false. Safe from any task; no-op if the speaker is off.
void setSpeakerAlarm(bool on);
