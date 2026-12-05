# Actuator Momentary Control Design

## Intent

Make the Actuator page operate the water motor through the Gateway: pressing and holding the button opens the relay, and releasing it closes the relay.

## Approaches

1. **Complete the existing cloud command path (selected).** The page renews a short-lived hold in Cloud, and the Gateway polls for its current deadline. This fits the cloud-hosted page and the API routes already present.
2. **Control the Gateway directly over local Wi-Fi.** This would require a new local HTTP service and would only work when the browser and Gateway share a network, so it does not fit the cloud-hosted page as well.

## Behavior

- Pressing the button reserves a run with `open`. If the button remains held after the response, the browser sends `renew` with the run ID and repeats it about every 600 ms.
- Each renewal lasts up to 2.5 seconds from Cloud receipt, capped at 15 seconds from the initial press request. Cloud accepts renewals only for an active run owned by the same browser control ID.
- Release, pointer cancellation, page hide, and loss of focus stop renewals and dispatch `close`. An expired or closed run cannot be renewed.
- Each browser tab keeps its control ID and increasing command sequence in session storage so Cloud can reject out-of-order requests from that tab.
- The page reports request status and errors. The Gateway uses its existing `KAEW_DEVICE_TOKEN` to poll the current hold.
- The Gateway checks the millisecond deadline before enabling the manual relay on GPIO47. A watchdog expires the manual request during network stalls and enforces the configurable 15-second continuous relay limit.

## Constraints and calls

- The motor must be connected through a relay or motor driver, not directly to the ESP32 GPIO. GPIO47 and active HIGH are the user-confirmed wiring settings.
- Cloud stores the active run in memory. A restart clears the run, and the last deadline still limits the manual request at the Gateway.
- Keep the change within the current Node cloud service, static dashboard, and ESP32 Gateway firmware. The sensor-node firmware is out of scope.
- Keep device authentication on Gateway polling and the legacy acknowledgement route. Web login is scheduled for a later PR.

## Success criteria

- Holding the button confirms and renews the manual request. Releasing it clears the run.
- The Gateway applies a current hold on GPIO47 and clears the manual request on expiry.
- Relay output starts and fails closed, and the watchdog stops a motor that remains on past the configured limit.
- The cloud UI can manage a hold without a browser token, and the Gateway requires its device token to poll.
