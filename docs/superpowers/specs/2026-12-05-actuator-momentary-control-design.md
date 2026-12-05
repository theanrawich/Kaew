# Actuator Momentary Control Design

## Intent

Make the Actuator page operate the water motor through the Gateway: pressing and holding the button opens the relay, and releasing it closes the relay.

## Approaches

1. **Complete the existing cloud command path (selected).** The page posts open/close commands to the cloud queue, and the Gateway polls and applies them. This fits the cloud-hosted page and the API routes already present.
2. **Control the Gateway directly over local Wi-Fi.** This would require a new local HTTP service and would only work when the browser and Gateway share a network, so it does not fit the cloud-hosted page as well.

## Behavior

- The Actuator button sends `open` on press and `close` on release, pointer cancellation, page hide, or loss of focus. Close requests dispatch immediately, including during page exit, so they do not wait for a pending open response.
- A `close` request supersedes commands still waiting in the cloud queue, so an old open command cannot run after a release while the Gateway was offline.
- Each browser tab sends a stable session control ID and increasing command sequence; the server rejects out-of-order requests, including a late `open` that arrives after `close`. The server also rejects a command handler that finishes after a newer actuator request arrived.
- The page reports queued commands and request errors; it does not claim the motor is on until the device reports that state.
- The actuator command creation endpoint has no browser-side authorization. Anyone who can reach the cloud URL can submit actuator commands, as explicitly requested by the user.
- The page keeps its control ID and command sequence in session storage to preserve request ordering; these are not authorization credentials.
- The Gateway consumes and acknowledges commands using its existing `KAEW_DEVICE_TOKEN`.
- Relay output uses Gateway GPIO47, active HIGH, with the relay off at boot and on firmware errors. A configurable 15-second maximum-on watchdog turns it off if the close command is lost.

## Constraints and calls

- The motor must be connected through a relay or motor driver, not directly to the ESP32 GPIO. GPIO47 and active HIGH are the user-confirmed wiring settings.
- The cloud queue is in memory, so server restarts can discard pending commands; the firmware watchdog still limits motor-on time.
- Keep the change within the current Node cloud service, static dashboard, and ESP32 Gateway firmware. The sensor-node firmware is out of scope.
- Keep device authentication on Gateway polling and acknowledgement routes. Do not add a separate browser control token.

## Success criteria

- Holding the Actuator button queues an open command and releasing it queues close.
- The Gateway applies the commands on GPIO47 and acknowledges them.
- Relay output starts and fails closed, and the watchdog stops a motor that remains on past the configured limit.
- The cloud UI can queue open/close commands without a browser token; the Gateway still requires its device token to consume and acknowledge them.
