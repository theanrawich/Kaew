# Actuator Momentary Control Implementation Plan

> The steps below describe the initial queue implementation. The PR review replaced the queue with a short-lived hold. The [updated design](../specs/2026-12-05-actuator-momentary-control-design.md) describes the current protocol.

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Make the cloud Actuator page run the water motor while its button is held and stop it on release or a firmware safety timeout.

**Architecture:** The dashboard sends unauthenticated open/close commands to the existing in-memory cloud queue, as explicitly requested by the user. A Gateway task polls and acknowledges those commands using its device token, drives the active-HIGH relay on GPIO47, and a separate watchdog task turns it off after 15 seconds even if network work stalls.

**Tech Stack:** Node.js 20 HTTP server, browser JavaScript/CSS, ESP32-S3 Arduino firmware built with PlatformIO.

**Spec:** `docs/superpowers/specs/2026-12-05-actuator-momentary-control-design.md`

## Global Constraints

- Use Gateway GPIO47 with active-HIGH relay control.
- Start with relay output off; the motor must use an external relay or motor driver.
- Turn the relay off on release, pointer cancellation, page hide, focus loss, and a 15-second maximum-on timeout.
- The browser command-creation endpoint has no authorization; anyone who can reach its URL can request motor control.
- Use the Gateway's existing `KAEW_DEVICE_TOKEN` to poll and acknowledge cloud commands.
- Keep sensor-node firmware out of scope.
- Do not add or run tests unless the user asks for testing or verification.

## Review Focus

- The actuator UI can request open/close without a browser token; it must report queued/requested state rather than actual motor state.
- Fast press and release while the open request is pending: preserve open-then-close order.
- Browser cancellation or navigation away: queue a close command.
- Pointer moves outside the button while held: keep tracking the same pointer until release or cancellation.
- Repeated network delivery of the same command ID: do not restart the 15-second safety timer.
- Slow or failed HTTPS polling while the relay is on: the separate watchdog still turns it off.

## Files and responsibilities

- `cloud/public/index.html`, `cloud/public/app.js`, `cloud/public/style.css`: momentary-button events, ordered requests, and clear queued/error status.
- `cloud/server.js`: accept public browser actuator commands, reject out-of-order commands, and make release commands supersede pending commands so stale opens cannot execute after reconnect. Gateway polling and acknowledgement remain device-authenticated.
- `firmware/platformio.ini`: enable relay control and pin the user-confirmed pin, polarity, watchdog limit, and controller source.
- `firmware/include/actuator_control.h`, `firmware/src/actuator_control.cpp`: own relay initialization, HTTPS polling/acknowledgement, duplicate-command handling, and the independent watchdog.
- `firmware/src/gateway.cpp`: start actuator control during boot so the output is initialized off before cloud work begins.

---

### Task 1: Connect the Actuator page to the cloud command queue

**Files:**
- Modify: `render.yaml`
- Modify: `cloud/server.js`
- Modify: `cloud/public/index.html`
- Modify: `cloud/public/app.js`
- Modify: `cloud/public/style.css`

**Interfaces:**
- Consumes: `POST /api/actuator/commands`, JSON `{ "command": "open" | "close", "clientId": "<session-id>", "sequence": <positive integer> }` with no browser authorization.
- Success response: HTTP 202 with `{ id, command, createdAt, status: "queued" }`.
- Produces: immediate page requests with a per-tab control ID and increasing sequence; control ID and sequence retained only in `sessionStorage`.

- [x] Do not configure a separate Actuator control token; the browser command endpoint is intentionally public per user request.
- [x] Make a valid `close` command clear pending actuator commands before enqueueing close, so a release always supersedes unconsumed opens and is accepted even when the old queue is full.
- [x] Validate each request's per-tab control ID and increasing sequence; reject older requests, including a body handler that finishes after a newer actuator request arrived.
- [x] Add status text to the Actuator panel; label the status as queued/requested rather than claiming hardware state.
- [x] Keep a stable control ID and next sequence in session storage; send them for each command.
- [x] Capture the active pointer while held; queue `open` on a valid pointer press and queue `close` on pointer release, pointer cancel, blur, page hide, and leaving the Actuator page. Use a keepalive request for page-hide close.
- [x] Dispatch close immediately so page exit cannot strand it behind an open request; rely on server sequence/arrival-order checks to reject reordered older commands, and prevent duplicate press/release events from producing repeated commands.
- [x] Show a clear error for HTTP errors or network failure; do not mark an open command as accepted unless the server returns 202.

### Task 2: Consume actuator commands and drive the Gateway relay safely

**Files:**
- Modify: `firmware/platformio.ini`
- Modify: `firmware/src/gateway.cpp`
- Create: `firmware/include/actuator_control.h`
- Create: `firmware/src/actuator_control.cpp`

**Interfaces:**
- Consumes: Gateway Wi-Fi settings and `KAEW_DEVICE_TOKEN`; `GET /api/actuator/next` returns 204 when empty or JSON `{ id, command, createdAt }` when queued.
- Acknowledges: `POST /api/actuator/ack` with the command ID as the request body.
- Produces: `void beginActuatorControl()` initializes GPIO47 off and starts command polling plus an independent relay watchdog.

- [x] Set `USE_RELAY=1`, `MOTOR_RELAY_PIN=47`, `MOTOR_RELAY_ACTIVE_HIGH=1`, and `MOTOR_MAX_ON_MS=15000` in the Gateway build; include `actuator_control.cpp` in the Gateway source filter.
- [x] Initialize the relay off before starting network tasks; if cloud Wi-Fi configuration is absent, leave the relay off and report that command polling is unavailable.
- [x] Poll `https://kaew-cloud.onrender.com/api/actuator/next` with the Gateway device token; treat 204 as no command and reject malformed or unknown commands without energizing the relay.
- [x] Apply valid `open`/`close` commands and acknowledge their IDs at `/api/actuator/ack`; repeated delivery of the same ID must be idempotent.
- [x] Track the first activation time for each accepted open command so retries cannot extend the 15-second maximum-on period.
- [x] Run the safety timeout independently of HTTPS work and force the relay off when the limit expires.
- [x] Call `beginActuatorControl()` from `gateway.cpp` setup before starting tasks that can contact the cloud.

## Scope check

The cloud UI and Gateway firmware are sequential parts of one end-to-end actuator capability, not independent deliverables: neither alone can satisfy the approved behavior. The existing server queue already provides the shared command interface, so no new API subsystem or dependency is planned.
