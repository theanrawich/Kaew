#pragma once

// FreeRTOS priorities for the gateway (higher number = more urgent).
//
// Ranked by what is lost if the task runs late:
//   mic        - I2S DMA has a fixed buffer. A late read overwrites audio that can never be
//                recovered, so it has a hard deadline and the highest priority.
//   loop       - Drains the node UART (2 KiB RX buffer, ~3 lines/s) and samples the HX711 at 2 Hz.
//                A late run only delays the data, and the buffers absorb tens of milliseconds, so it
//                sits below the mic but above the network work.
//   uploads    - kaew-upload and stt_upload spend most of their time blocked on Wi-Fi/TLS. A late
//                run loses nothing: readings stay in the Flash queue and clips stay in readyClips.
//                They run at the lowest priority so a slow network never starves capture.
namespace TaskPriority {
constexpr UBaseType_t upload = 1;  // kaew-upload (sensor batches), stt_upload (voice clips)
constexpr UBaseType_t loop = 2;    // Arduino loop(): node UART + HX711
constexpr UBaseType_t mic = 3;     // kaew-mic: I2S capture
}  // namespace TaskPriority
