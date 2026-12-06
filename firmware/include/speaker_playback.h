#pragma once

bool startSpeakerPlayback();
bool speakerStartupPending();

// Rings the local alarm beep until called with false. Safe from any task; no-op if the speaker is off.
void setSpeakerAlarm(bool on);

// Plays the short tank-empty beep cue once, after any drink alarm that is ringing. Safe from any task.
void playSpeakerTankEmpty();
