#pragma once

// FreeRTOS priorities for the gateway (higher number = more urgent).
//
// Ranked by what is lost if the task runs late:
//   mic        - I2S DMA has a fixed buffer. A late read overwrites audio that can never be
//                recovered, so it has a hard deadline and the highest application priority.
//                It is pinned to core 1, away from the Wi-Fi and lwIP system tasks (core 0,
//                priorities 18-23), which would otherwise preempt it during TLS uploads.
//   loop       - Drains the node UART (2 KiB RX buffer, ~3 lines/s), samples the HX711 at 2 Hz
//                and stops the pump. It never touches Flash: readings go to kaew-store through a
//                RAM queue, so a sector erase cannot delay the pump stop.
//   display    - A late redraw only leaves the clock briefly stale; no data is lost.
//   speaker    - Downloads WAV before playing and feeds I2S in DMA-sized blocks.
//   store      - kaew-store writes readings from the RAM queue to the Flash queue. A late run only
//                fills the RAM queue (64 readings, ~15 s).
//   uploads    - kaew-upload and stt_upload spend most of their time blocked on Wi-Fi/TLS. A late
//                run loses nothing: readings stay in the Flash queue and clips stay in readyClips.
//                Display and uploads share the lowest application priority so they never starve capture.
namespace TaskPriority {
constexpr UBaseType_t upload = 1;  // kaew-upload (sensor batches), stt_upload (voice clips)
constexpr UBaseType_t store = 1;   // kaew-store (RAM queue -> Flash queue)
constexpr UBaseType_t display = 1; // kaew-display (OLED clock)
constexpr UBaseType_t speaker = 1; // kaew-speaker (TTS polling and playback)
constexpr UBaseType_t loop = 2;    // Arduino loop(): node UART + HX711 + pump
constexpr UBaseType_t mic = 3;     // kaew-mic: I2S capture
constexpr BaseType_t micCore = 1;  // away from the Wi-Fi/lwIP tasks on core 0
}  // namespace TaskPriority
