# Controller CLI Module Specification — VCTL v0.4

**Status:** IMPLEMENTATION CONTRACT — pre-code, 2026-10-19. Owner: Member 2. Review/integration: network-core owner.

**Scope:** One Linux/C++17 Controller CLI process, acting as one configured Controller identity over one TCP session to the Vehicle Control Server. This document specifies *module behavior*, not a new wire protocol or a completed implementation. The M1 transport library and Server/Vehicle Agent are developed separately. Implementation/test gates remain open until tested.

## 1. Sources and ownership

Read in this order:

1. `docs/PROTOCOL_SPEC_v0.4.md`: **wire authority** (`wire_version=3`, 12 message types, 8-byte header, exact fields/directions, error/lifecycle and safety rules).
2. `docs/SHARED_API_CONTRACT.md` and `include/vctl/{protocol,frame_parser,transport}.hpp`: public C++ API declarations. No alternate message codec/framing layer in Controller.
3. This file: Controller implementation obligations; any ambiguity or disagreement goes back to wire authority for review. No solo protocol changes.

Controller owns: authenticated local session, current desired control, CLI input validation, shared command sequence, periodic publication, operator-idle STOP, explicit UNSTOP request/result correlation, display of peer/vehicle state and telemetry, and reconnect behavior. It **does not** own Server pair assignment/readiness, VehicleSafety/SAFE transitions, backend acceptance, or authority to route to a different Vehicle. It does not assume TCP writes imply application delivery or physical actuation.

## 2. Dependencies and process shape

- Target: C++17, Linux/POSIX sockets, `g++ -std=c++17 -Wall -Wextra`, repository `Makefile`.
- One Controller CLI executable, one configured `client_id` and PSK; runtime Server host/port and `operator_idle_timeout_ms` (default **2000 ms**, configurable positive) must be configurable. Exact CLI flags/config file schema are implementation decisions, not protocol fields.
- Event loop must service **stdin, socket receive, socket send and monotonic deadlines** without blocking any of them behind terminal input. `poll()` on nonblocking descriptors is acceptable. Avoid blocking `std::getline` / blocking prompts in the network/timer loop.
- Runtime scheduling and connection retry/backoff are implementation choices. Authentication waits must be bounded; the wire contract does **not** lock a client-side numeric authentication timeout.
- Consume shared APIs: `vctl::protocol::Message`, `encode_frame`, `decode_payload`, `FrameParser::feed`, `vctl::net::recv_some`, `send_some`, `UniqueFd`, and `TxCursor`. APIs are **declarations only** until M1 code is linked; a mock transport/clock can support early Controller tests.
- Keep secrets out of Git, logs, UI output and captured runtime evidence. Server sends a fresh nonce; Controller computes `HMAC-SHA256(PSK, nonce[32] || client_id_field[32])`, using the canonical zero-padded 32-byte `client_id_field`; response payload is exactly 64 bytes. Shared HMAC implementation is a separately reviewed M2 integration step, not code supplied by Shared API headers today.

## 3. State model and owner

Use logically distinct dimensions; names below are recommended internal model names, **not** new wire enums:

| Dimension | Suggested values | Meaning |
|---|---|---|
| Connection/auth | `DISCONNECTED`, `CONNECTING`, `AUTHENTICATING`, `AUTHENTICATED` | Locally owns TCP/auth lifecycle. Failed/expired connection retires its whole session state. |
| Peer readiness | `OFFLINE`, `ONLINE` | From the latest Server `PEER_STATUS`; `ONLINE` means application-active, not merely peer authenticated. |
| Operator control | `STOPPED`, `WAITING_UNSTOP_RESULT`, `ARMED_WAIT_INPUT`, `PUBLISHING` | Local permission to publish; never deduce actual Vehicle motion from this state. |
| Pending UNSTOP | none or `{command_seq, current_connection_generation, full_send_time, deadline}` | Used only in `WAITING_UNSTOP_RESULT`, invalidated on STOP/OFFLINE/disconnect/timeout. |

Safety-first baseline: on process start, TCP loss, new/re-authenticated session, `PEER_STATUS(OFFLINE)`, manual STOP, idle STOP and any failed/canceled UNSTOP, local operator control is **STOPPED**, desired state `(0,0)` and ordinary control publication is disabled. Application `ONLINE` alone never restores an old desired state; a deliberate UNSTOP and **new, validated operator command** are required to publish controls after a stop/reconnect.

`ARMED_WAIT_INPUT` is internal Controller readiness only. Wire `VEHICLE_STATUS(SAFE, ...)` cannot tell Controller whether Vehicle is internally `SAFE_LOCKED` versus `SAFE_ARMED`; only matching current `UNSTOP_RESULT(OK)` authorizes this local step. Even with `PUBLISHING`, Vehicle may remain SAFE until fresh backend acceptance.

```mermaid
stateDiagram-v2
    [*] --> STOPPED
    STOPPED --> WAITING_UNSTOP_RESULT: User UNSTOP while authenticated and peer ONLINE
    WAITING_UNSTOP_RESULT --> ARMED_WAIT_INPUT: Matching UNSTOP_RESULT(OK) before deadline
    WAITING_UNSTOP_RESULT --> STOPPED: Negative result / STOP / idle / OFFLINE / timeout / disconnect
    ARMED_WAIT_INPUT --> PUBLISHING: New validated human control input
    PUBLISHING --> STOPPED: STOP / idle / OFFLINE / disconnect
    ARMED_WAIT_INPUT --> STOPPED: STOP / idle / OFFLINE / disconnect
    PUBLISHING --> PUBLISHING: 50 ms latest-state tick
```

## 4. Authentication / lifecycle

1. Establish one TCP connection to configured Server (no Controller-to-Vehicle direct TCP). Initialize connection-specific `FrameParser` and `TxCursor`; never use a previous session's RX/TX bytes or auth state.
2. Receive `AUTH_CHALLENGE(nonce[32])` then submit one well-formed `AUTH_RESPONSE(client_id_field[32], HMAC[32])`; wait within a bounded local deadline. Do not send control, STOP or UNSTOP before authenticated.
3. Interpret `AUTH_RESULT(OK)` as authentication only, **not** `PEER_STATUS(ONLINE)`. `AUTH_RESULT` failure or connection error terminates that session. Only `PEER_STATUS(ONLINE, AUTHENTICATED)` / valid ONLINE status grants peer application readiness.
4. While peer `OFFLINE`, pause all 50 ms publications, do not send UNSTOP, keep desired `(0,0)`/local STOPPED as required, and show availability appropriately. Do not stash/replay offline controls.
5. On new Controller authentication, reset shared local command generator so first emitted Controller command is `1`. A *Vehicle-only* reconnect while the same Controller TCP session stays authenticated **does not** reset the counter; keep it increasing across peer OFFLINE/ONLINE.
6. On EOF/socket failure/invalid framing: retire connection, invalidate current UNSTOP transaction, become STOPPED and neutral immediately, close cleanly, and require new auth + deliberate UNSTOP before publishing. Do not resend previous STOP, UNSTOP or CONTROL_STATE upon reconnect. A client may reconnect with bounded backoff, but **never auto-arm**.

## 5. Operator input and command sequencing

Implement a discoverable line-oriented CLI with at least an unambiguous way to request normalized throttle/steering, `STOP`, and `UNSTOP`, plus a way to exit; e.g. `set <throttle> <steering>`, `stop`, `unstop`, `quit`. These sample command words are **local UI choices**, not wire strings. Document actual syntax in Controller README/help.

- Throttle and steering must be integers in `[-100,100]`. Parse and validate before changing the desired state or committing operator activity; invalid/incomplete input has no motion effect and does not refresh the inactivity deadline.
- **Operator activity is the time a complete validated human command is committed with Enter**. Keyboard characters that have not formed a committed valid command, 50 ms timer ticks, telemetry, peer messages and successful `send()` calls never refresh activity.
- A validated `stop` immediately latches STOPPED, clears desired `(0,0)`, cancels pending UNSTOP or publication, and (only if authenticated + pair application-active) attempts **one** `STOP(next_seq, USER_REQUEST)`. If offline, stop locally without caching the STOP for a later session.
- When operator inactivity reaches the configurable default `2000 ms` in a live operator-control or UNSTOP-wait episode, immediately latch STOPPED and desired `(0,0)`, and attempt exactly **one** `STOP(next_seq, OPERATOR_IDLE)` when current pair is active. Do not keep sending idle STOP every tick; this condition can also cancel an in-flight UNSTOP result wait.
- A validated `unstop` while authenticated and peer ONLINE generates **one explicit** `UNSTOP(next_seq)`, enters WAITING_UNSTOP_RESULT and does not send ordinary controls. No automatic UNSTOP after reconnect, fault recovery, a previous rejection or a timer event.
- A `set` command while STOPPED or WAITING must **not** implicitly arm or buffer motion for later replay. After matched UNSTOP_RESULT(OK), reset desired to `(0,0)`; only a **newly entered** valid `set` moves `ARMED_WAIT_INPUT -> PUBLISHING`.
- Use one shared monotonic `uint32_t` across `CONTROL_STATE.control_seq`, `STOP.command_seq`, `UNSTOP.command_seq`: first positive command of **any** type is `1`, gaps allowed, never reuse/roll back, never wrap. If exhausted, do not emit wrapped command; fail safely/retire the session and reauthenticate under a new session before further commands.
- Controller never sends `STOP(command_seq=0)` or reason `SERVER_SHUTDOWN`. That variant is Server-origin only.

## 6. Periodic control and TX ordering

- In `PUBLISHING`, while authenticated + peer ONLINE, publish a **complete latest desired-state snapshot** as `CONTROL_STATE(next_seq, throttle, steering)` every **50 ms** (20 Hz), even when values are unchanged. Local input events update only the latest state; they do not produce one TCP command per keystroke and must not create an unbounded queue.
- When STOPPED / WAITING_UNSTOP_RESULT / ARMED_WAIT_INPUT / peer OFFLINE, **no ordinary CONTROL_STATE** is published. Control after UNSTOP must be newer than that UNSTOP and derive from new human input.
- `encode_frame` creates the exact VCTL frame. Retain unsent TCP bytes via `TxCursor`; no `send()` call is assumed to transmit the whole frame. Handle `EAGAIN`, `EINTR`, EOF and socket error. No partial frame splicing. A safety STOP must take priority over **not-yet-started** control snapshots and discard stale unsent snapshots; a frame with bytes already sent must finish or the connection must fail. Never put STOP or UNSTOP behind an unbounded FIFO of old controls.
- Local socket acceptance is **not** a `CONTROL_RECEIVED`, Vehicle backend acknowledgment or proof of movement. Controller does not wait for a per-control ACK; `CONTROL_RECEIVED` is Vehicle -> Server only.
- If a new operator STOP supersedes a pending UNSTOP, that STOP wins local state immediately even if older UNSTOP bytes are already partially/in fully on the TCP stream. Preserve TCP byte ordering; a later UNSTOP_RESULT(OK) must not unlock locally.

## 7. UNSTOP result transaction

Controller tracks at most one current UNSTOP result wait:

| Event | Required response |
|---|---|
| All UNSTOP frame bytes successfully sent into local socket | Start monotonic **1000 ms** result deadline at that moment (not at queue insertion, not first byte). |
| Matching `UNSTOP_RESULT(seq, OK)` before deadline; same live connection; still WAITING; no intervening STOP/OFFLINE | Clear pending; become ARMED_WAIT_INPUT with neutral desired state; require fresh Enter-committed setpoint before CONTROL_STATE. |
| Matching negative result: BACKEND_FAULT / NOT_READY / INVALID_STATE / STALE_SEQUENCE | Clear pending and remain STOPPED, desired neutral. Show result; a later deliberate UNSTOP may be attempted when conditions permit. |
| Mismatched, duplicate, late or unexpected result | Never arm. Ignore stale canceled result for safety; on active desynchronization may close connection according to wire close policy. |
| 1000 ms deadline expires | Remain STOPPED; retire/close Controller TCP session; reauthentication + **new user UNSTOP** required. Do not auto retry old UNSTOP. |
| Manual STOP, operator-idle, peer OFFLINE, socket error while waiting | Cancel pending; latch STOPPED immediately. Late OK is never applied. |

If an UNSTOP frame is still **partially transmitted** and STOP is requested, do not splice TCP bytes: finish that frame in stream order (or close), then send STOP if still able. An unsent zero-byte UNSTOP may be canceled as an application scheduling decision. Do not reset command sequence to hide cancellation.

## 8. RX / display / validation

- Use shared FrameParser per TCP session. After `decode_payload`, enforce message direction, current auth phase and valid enum fields/semantics. Controller expects: `AUTH_CHALLENGE`, `AUTH_RESULT`, `PEER_STATUS`, paired `TELEMETRY`, `VEHICLE_STATUS`, and Server `ERROR`; current `UNSTOP_RESULT` is forwarded by Server from Vehicle. It must not accept direct peer-origin control or auth responses from Server.
- Display `PEER_STATUS` as peer application readiness, and `VEHICLE_STATUS` as Vehicle's reported SAFE/CONTROLLED state/reason; **do not infer mode from telemetry receipt, control publication or UNSTOP_RESULT alone**.
- Display `TELEMETRY(telemetry_seq, last_applied_control_seq, applied_throttle, applied_steering)` without claiming measured physical velocity; that sequence is the backend-accepted CONTROL_STATE correlation, not a STOP/UNSTOP ACK. `telemetry_seq` may skip due to Server coalescing. A fresh Vehicle session may reset it; do not compare it across sessions as if globally monotonic.
- `ERROR` from Server is not a substitute for `UNSTOP_RESULT`. `ERROR(PEER_OFFLINE, CONTROL_STATE)` never authorizes retrying/replaying old nonneutral controls after the Vehicle comes back. Stop publishing when peer is offline.
- On bad magic, wire version other than 3, payload >256, incomplete frame at EOF or unrecoverable connection error, end the affected Controller session. Other close/error policy follows the wire spec; avoid silent repair of corrupted streams.

## 9. Test matrix / milestone acceptance

Tests may use a deterministic fake Server, fake monotonic clock, deliberately split bytes and controlled network errors. The mock should consume/produce **shared DTOs or real encoded frames**, not invent alternate payloads.

| ID | Scenario / evidence | Expected behavior | Earliest integration |
|---|---|---|---|
| C01 | AuthChallenge split over `recv`, HMAC over nonce + canonical 32-byte ID | Correct response bytes; bounded auth wait; no pre-auth control | M1/M2 |
| C02 | Auth OK but peer OFFLINE; later peer ONLINE | Remains STOPPED; no cached old control; explicit UNSTOP needed after stop/reconnect | M2/M3 |
| C03 | `set` entered while STOPPED / WAITING | Never publishes or caches an automatic post-arm setpoint | M3 |
| C04 | UNSTOP frame partially transmitted, then matching result | Deadline starts only at complete local send; matching OK arms but does not move | M3 |
| C05 | UNSTOP negative code or backend-fault status | STOPPED, no actuation request, show rejection | M3 |
| C06 | Mismatched/late UNSTOP_RESULT or STOP/OFFLINE during wait | No unintended re-arm, no automatic retry | M3 |
| C07 | UNSTOP result never received | After 1000 ms close session, fresh auth + deliberate retry required | M3 |
| C08 | Valid new setpoint after OK; repeated 50 ms timer ticks | Latest full desired state at 20 Hz; increasing shared sequence; unchanged values republished | M3 |
| C09 | No committed CLI input for 2000 ms, despite 50 ms publishes | Immediate local STOPPED + `(0,0)`; exactly one OPERATOR_IDLE STOP if active | M3 |
| C10 | Partial TX + STOP; broken socket/SIGPIPE | No spliced frames, no stale control replay, safe local STOPPED | M1/M3 |
| C11 | Controller TCP reconnect; Vehicle-only reconnect separately | New Controller auth seq begins 1; Vehicle-only reconnect does not reset active Controller seq | M3 |
| C12 | Stream of telemetry/status including skipped seq values | Correct parse/render; no false backend-ACK claim; responsive stdin/timers | M3 |
| C13 | Idle expires while WAITING_UNSTOP_RESULT | One newer STOP, cancel pending; later OK cannot arm | M3 |

**Controller handoff gate:** build without warnings, test the above relevant cases with reproducible output, document actual CLI syntax and run instructions, demonstrate one Controller instance against a configured Server/Vehicle pair, and explain framing, sequence, SAFE/UNSTOP, operator-idle, timeout and reconnection. Passing `make api-check` alone is **not** Controller DONE.

## 10. Out of scope / collaboration rules

- No direct Controller -> Vehicle socket; Server alone authorizes pair routing. No new wire messages, version negotiation, PING/PONG or UDP telemetry.
- No Controller-side backend/ESP32 control or assumption that a user can override VehicleSafety.
- Do not edit public shared headers or v0.4 protocol snapshot unilaterally. Raise an interface change request, review with network-core owner and merge an explicit API change before dependent code.
- Controller code belongs under `src/controller/`; its tests under `tests/` (organize as implementation grows). Merge small tested changes via `feature/controller-cli` PRs; do not wait until the entire simulator is done.

**Known limitation inherited from wire v0.4:** sequences prove session order, not bounded network age; delayed UNSTOP across fault/recovery has residual risk. Do not claim production/functional safety certification.
