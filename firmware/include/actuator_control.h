#pragma once

// Initialize the relay in its inactive state and start the safety and cloud tasks.
void beginActuatorControl();

// Stop the pump and prevent all relay requests from energizing it until reboot.
void lockActuatorForMaintenance();

// The website's automatic refill switch, as last reported by the cloud (on by default).
bool automaticRefillEnabled();

// Share the physical relay with the calibrated hydration cycle.
bool reserveRelayForVoiceRefill();
void setHydrationRelay(bool on, bool keepVoiceReservation);

// The web hold-to-pour button only runs the pump while this is refreshed with true:
// the cup is on the scale, it is not full and the tank has water. The permission
// lapses on its own when the Gateway loop stops refreshing it.
void allowManualPour(bool allowed);
