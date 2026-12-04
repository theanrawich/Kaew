#pragma once

// FreeRTOS priorities for the gateway (higher number = more urgent).
//
// Ranked by what is lost if the task runs late:
//   actuator safety - Must cut motor output when a cloud lease expires, including during TLS delays.
//   mic        - I2S DMA has a fixed buffer. A late read overwrites audio that can never be
//                recovered, so it has a hard deadline and the highest priority.
//   loop       - Drains the node UART (2 KiB RX buffer, ~3 lines/s) and samples the HX711 at 2 Hz.
//                A late run only delays the data, and the buffers absorb tens of milliseconds, so it
//                sits below the mic but above display and network work.
//   display    - A late redraw only leaves the clock briefly stale; no data is lost.
//   speaker    - Downloads WAV before playing and feeds I2S in DMA-sized blocks.
//   actuator   - Polls cloud relay commands; the separate safety task stops the motor on lease expiry.
//   uploads    - kaew-upload and stt_upload spend most of their time blocked on Wi-Fi/TLS. A late
//                run loses nothing: readings stay in the Flash queue and clips stay in readyClips.
//                Display and uploads share the lowest application priority so they never starve capture.
namespace TaskPriority {
constexpr UBaseType_t upload = 1;  // kaew-upload (sensor batches), stt_upload (voice clips)
constexpr UBaseType_t display = 1; // kaew-display (OLED clock)
constexpr UBaseType_t speaker = 1; // kaew-speaker (TTS polling and playback)
constexpr UBaseType_t actuatorPoll = 1; // kaew-actuator (cloud command polling)
constexpr UBaseType_t loop = 2;    // Arduino loop(): node UART + HX711
constexpr UBaseType_t mic = 3;     // kaew-mic: I2S capture
constexpr UBaseType_t actuatorSafety = 4; // kaew-motor-safe: local relay lease watchdog
}  // namespace TaskPriority
