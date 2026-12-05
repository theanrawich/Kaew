#pragma once

// Initialize the relay in its inactive state and start the safety and cloud tasks.
void beginActuatorControl();

// Share the physical relay with the calibrated hydration cycle.
bool reserveRelayForVoiceRefill();
void setHydrationRelay(bool on, bool keepVoiceReservation);
