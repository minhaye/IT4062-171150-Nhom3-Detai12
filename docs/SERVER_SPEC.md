# Vehicle Control Server Module Specification — VCTL v0.4

**Status:** IMPLEMENTATION CONTRACT — pre-code, 2026-10-19. Owner: network-core/Server developer. Controller implementation: Member 2.

**Scope:** One Linux C++17 process accepting configured Controller and Vehicle Agent TCP clients, authenticating them, managing up to **16 active independent pairs / at least 32 simultaneous TCP connections** for the acceptance target, and routing application messages. This file defines Server behavior, not an extra protocol or a claim of runtime-test success.

## 1. Authority and boundary

1. `docs/PROTOCOL_SPEC_v0.4.md` is the **wire/lifecycle authority**: VCTL `wire_version=3`, 8-byte header, max payload 256, 12 exact message layouts and validation/close policy. Use exact message IDs/fields from it; no new wire payloads or ad-hoc messages.
2. `docs/SHARED_API_CONTRACT.md` and `include/vctl/{protocol,frame_parser,transport}.hpp` are public C++ interfaces for codec, per-connection framing and nonblocking byte I/O. They are initially declarations; M1 implements them before claiming network functionality.
3. This document assigns Server state/ordering/acceptance. In case of contradiction, stop and review authoritative v0.4 spec rather than silently change protocol/implementation.

Server owns all TCP connection/auth state, configured `client_id -> endpoint_type (CONTROLLER/VEHICLE) + pair_id + PSK` lookup, exclusive active identity ownership, pair authenticated presence and application readiness, routing/authorization, per-destination bounded TX scheduler, `CONTROL_RECEIVED` barrier, Server-side correlation of UNSTOP transactions, timeouts and peer lifecycle notifications.

Server **does not** own VehicleSafety, physical/Simulated Backend acceptance or the authoritative `VEHICLE_STATUS` value. It does not generate fabricated successful `UNSTOP_RESULT`, synthesize telemetry, cache `VEHICLE_STATUS` for reconnect, or resume movement after reconnect. Controller and Vehicle Agent are separate peer processes; no P2P controller-to-vehicle core path.

## 2. Runtime model and code boundaries

- C++17, Linux POSIX sockets, GNU `g++` and `Makefile` with at least `-Wall -Wextra`; main Server runtime is **one thread owning a nonblocking `poll()` event loop**. All mutable socket/identity/pair/routing/receipt state is mutated there. No mutex for loop-exclusive state; external helpers must not mutate ownership from other threads.
- Listening socket and accepted sockets are nonblocking. `POLLIN`, error/HUP/NVAL and conditional `POLLOUT` must be handled; `POLLOUT` registered only if actual TX is pending (avoid writable-socket busy-loop). No synchronous backend/serial call, blocking `send`/`recv`, unconditional sleeps or unbounded per-peer work inside the event loop.
- For each connection, a stable internal handle/generation, `UniqueFd`, `FrameParser`, TX cursor, identity/auth phase, message receive state, bounded queues/slots and relevant monotonic deadlines. Never use a raw reused OS fd as a durable identity/session reference. Release fd and identity **exactly once** during cleanup.
- Each `recv_some`/`send_some` does one bounded nonblocking syscall attempt; handle Progress, WouldBlock, Interrupted, Closed and Error. Avoid process exit due to broken socket (`SIGPIPE` suppression). `FrameParser` receives bounded chunks and dispatches bounded work. The exact per-turn byte/frame/call budget is an implementation/testing choice, **not an extra wire constant**.
- `poll()` deadline covers auth, current TX no-progress and receipt timers; check `steady_clock`/monotonic time even when I/O remains continuously ready and after dispatch. A receipt observed after its deadline is not timely merely because a socket was readable.
- Linux keepalive baseline per socket: enabled, `TCP_KEEPIDLE=5 s`, `TCP_KEEPINTVL=2 s`, `TCP_KEEPCNT=3`. Keepalive is for idle TCP cleanup, **not** a 250 ms Vehicle-control safety mechanism.
- Limit configured/active connections and resources suitably to demonstrate **16 pairs/32 sockets** without claiming an exact hard cap unless implemented/configured/tested. Reject capacity overflow safely; no unlimited event queues, input buffers or connection state.

## 3. Suggested internal logical state (no new wire fields)

| State owner | Minimum logical data | Safety/ordering invariant |
|---|---|---|
| Connection | stable `connection_generation`, fd, parser, current TX+offset, auth phase, optional identity, deadlines, event queue, latest snapshot slots | One process-owned fd; no stale fd event may operate on a replacement connection. |
| Identity registry | configured client_id -> role/pair/PSK; optional authenticated owning connection | At most one successful active owner per identity; duplicate new connection rejected, existing owner preserved. |
| Pair registry | controller/vehicle owning connections or absent; authenticated presence; separate `WAITING` / `ACTIVE` application readiness | `BOTH_AUTHENTICATED` may remain `WAITING` while old control receipt barrier retires. |
| Controller session | connection generation; greatest accepted positive command sequence | One space across CONTROL_STATE/STOP/UNSTOP, first accepted command=1 for new Controller auth, then strictly increasing with gaps. |
| Vehicle control-flow | connection generation; `PARTIAL_TX` reserved receipt slot or one fully-sent outstanding seq; 500 ms deadline; one latest pending ControlState | At most one normal control awaiting receipt in the downstream path; partial send occupies slot from first byte. |
| Controller downstream | one latest pending Telemetry; bounded events; current frame + offset | May coalesce only unsent telemetry; preserve event order. |
| Pending UNSTOP transaction | at most one `{command_seq, controller_generation, vehicle_generation, state}` per current pair; canceled/retired requests recognized | Never route result across sessions; canceled valid late result dropped safely; unexpected current-session result is desynchronization. |

Do not represent `ONLINE` as merely authenticated presence. `PEER_STATUS(ONLINE)` is the Server's **application-active** decision, and only the Server transitions a pair into this readiness state.

```mermaid
stateDiagram-v2
    [*] --> EMPTY
    EMPTY --> CONTROLLER_ONLY: Controller auth OK
    EMPTY --> VEHICLE_ONLY: Vehicle auth OK
    CONTROLLER_ONLY --> BOTH_WAITING: Vehicle auth OK
    VEHICLE_ONLY --> BOTH_WAITING: Controller auth OK
    BOTH_WAITING --> BOTH_ACTIVE: Readiness safe; no retiring receipt barrier
    BOTH_ACTIVE --> CONTROLLER_ONLY: Vehicle disconnect
    BOTH_ACTIVE --> VEHICLE_ONLY: Controller disconnect (old barrier may remain)
    BOTH_WAITING --> CONTROLLER_ONLY: Vehicle disconnect
    BOTH_WAITING --> VEHICLE_ONLY: Controller disconnect
```

This is a **logical presence/readiness sketch**, not a complete identity-replacement automaton: replacement Controller may authenticate while old Vehicle barrier exists, without becoming application-active. The implementation must also support cleanup transitions to EMPTY and generation-safe retirement.

## 4. Accept and authentication handshake

1. On `accept`, allocate bounded connection state and send `AUTH_CHALLENGE` with **fresh unpredictable 32-byte nonce** from an OS cryptographic random source. Use shared codec; no raw-struct wire writes.
2. Start the **5000 ms** Server auth deadline only **after all bytes of AUTH_CHALLENGE have been locally sent**. Until authenticated, only `AUTH_RESPONSE` is legitimate application traffic; enforce framing, validation and phase ordering.
3. Parse exact canonical `client_id_field[32]`, look up configured secret/type/pair and validate HMAC-SHA256 over `nonce[32] || client_id_field[32]`; compare HMAC in constant time. Never log/store plaintext PSKs in repository or wire payload. A client does not declare its own role or target pair.
4. Unknown ID -> `AUTH_RESULT(UNKNOWN_CLIENT)` and close after sending if possible; wrong credential -> `AUTH_FAILED`; duplicate authenticated identity -> `ALREADY_CONNECTED` and close **new** socket while old owner remains; auth deadline -> `AUTH_TIMEOUT`; malformed pre-auth message -> appropriate `ERROR` and close. Do not allow unlimited auth retries per connection.
5. Successful auth atomically binds identity/type/pair to this owning TCP session. On its destination byte stream send `AUTH_RESULT(OK)` **before** any `PEER_STATUS` or application traffic; notify initial peer readiness with `PEER_STATUS(OFFLINE,NONE)` if not application-active. If pair becomes active, notify both endpoints in correct destination-stream order with `PEER_STATUS(ONLINE,AUTHENTICATED)` before routing new-session normal application traffic.
6. New Controller authenticated session resets Server's shared command-sequence validator. A Vehicle-only reconnect must **not** reset the still-live Controller session's high watermark. Activation of replacement Controller must wait for prior Vehicle-side retiring receipt barrier to clear.

Auth cryptography helpers and client configuration parsing are a separately testable M2 module; the Shared API contract patch does not implement HMAC.

## 5. RX validation, authorization and routing

For each complete frame, apply spec Section 24 **in order**: framing -> known type/exact length -> auth phase -> role/direction -> enum/value -> sequence/receipt state -> pair readiness -> routing. Unknown bounded type and known wrong size are distinct recoverable application errors when authenticated; integrity failures (bad magic, unsupported version, payload >256 or truncated-at-EOF frame) close affected TCP stream.

| Incoming role | Permitted relevant application messages | Server behavior |
|---|---|---|
| Unauthenticated peer | `AUTH_RESPONSE` after challenge | Verify or fail handshake; never route control/telemetry. |
| Authenticated CONTROLLER | `CONTROL_STATE`, `STOP`, `UNSTOP` | Validate own pair, shared command sequence, enum/value, readiness, then forward/handle per Section 6–7. |
| Authenticated VEHICLE | `CONTROL_RECEIVED`, `TELEMETRY`, `VEHICLE_STATUS`, `UNSTOP_RESULT` | Validate receipt/telemetry/result correlations and active pair; forward only to configured Controller when applicable. |

Unexpected direction/role -> Server `ERROR(NOT_ALLOWED, offending_type)` when framing remains trustworthy; client must not inject `PEER_STATUS`, spoof Server shutdown STOP or issue Vehicle-only messages. For Controller control while its Vehicle is application-offline, return `ERROR(PEER_OFFLINE, CONTROL_STATE)` and **do not queue/replay**; keep authenticated Controller connection if otherwise healthy.

Server checks `CONTROL_STATE` range `[-100,100]` for both axes; invalid -> `ERROR(INVALID_CONTROL_VALUE, CONTROL_STATE)`. Validate known enum fields and shared command sequence. Duplicate/regressive ordinary commands and telemetry -> `ERROR(INVALID_SEQUENCE, type)`; a **correctly authorized stale Controller STOP** still has safety effect without lowering the greatest accepted command sequence. Forbidden reason `SERVER_SHUTDOWN`, seq=0 or unknown STOP reason from Controller is invalid; Server-only best-effort `STOP(seq=0, SERVER_SHUTDOWN)` consumes no Controller sequence.

Vehicle `telemetry_seq` is per authenticated Vehicle session: first `1`, gaps allowed, strictly increasing, `0` reserved, no wrap; reject duplicate/regressive seq. Server does not interpret `last_applied_control_seq` as a receipt or as proof physical motion completed. Drop ordinary telemetry while pair not active; never route to another pair. Server never caches/replays VEHICLE_STATUS when Controller offline, and never manufactures its values; Agent emits fresh status on its next Controller-active transition.

## 6. Normal CONTROL_STATE receipt barrier (AR3–AR5)

Downstream Server -> Vehicle connection maintains **at most one normal CONTROL_STATE barrier** and one `latest_pending_control` slot:

```text
NO_BARRIER -> zero-byte selected CONTROL_STATE (replaceable)
NO_BARRIER -> PARTIAL_TX (first positive byte sent; barrier reserved)
PARTIAL_TX -> WAIT_RECEIPT (entire frame locally sent; start 500 ms timer)
WAIT_RECEIPT -> NO_BARRIER (matching CONTROL_RECEIVED only)
PARTIAL_TX / WAIT_RECEIPT -> teardown (Vehicle connection fails)
```

- Selecting a frame but sending **zero** bytes does not reserve barrier. A newer snapshot, STOP, retired Controller or cleanup may replace/drop it. After first positive `send()` progress, the frame is irrevocably partial on this stream: complete its bytes or close Vehicle connection; reserve the slot immediately and start **no second CONTROL_STATE** while occupied.
- Only after full local send, start **500 ms** monotonic receipt deadline. Prior to that, only TX no-progress policy applies; do **not** begin receipt timer at first byte.
- Newer controls arriving while barrier held only replace the **single latest pending snapshot**; their command sequences may be noncontiguous. On valid matching `CONTROL_RECEIVED(seq)`, retire barrier and select newest pending control **if pair/session still application-active**.
- Unexpected/duplicate/mismatched CONTROL_RECEIVED while no matching outstanding full-send receipt -> optional `ERROR(INVALID_SEQUENCE, CONTROL_RECEIVED)`, then **close Vehicle connection**, signal peer OFFLINE/CONNECTION_FAILED. A reply to a still-partial frame cannot count as valid full-send receipt.
- If receipt deadline expires (even if receipt appears readable at/after expiry), close affected Vehicle connection, clear barrier and notify Controller `PEER_STATUS(OFFLINE, CONNECTION_FAILED)` when possible. This is independent of Vehicle's own **250 ms** freshness timer.
- STOP **does not clear receipt barrier** and may be forwarded while waiting for matching control receipt. UNSTOP/UNSTOP_RESULT are separate ordered transactions and do not acknowledge/clear the normal-control barrier.

### Controller retirement while barrier exists

On old Controller disconnect, discard its zero-byte-unsent pending controls, but finish any already partially sent old CONTROL_STATE. Keep its barrier until valid receipt or Vehicle failure/timeout. Send `PEER_STATUS(OFFLINE,...)` to Vehicle after any partial frame permits, and **before** future `ONLINE` on the same Vehicle byte stream. A replacement Controller may successfully authenticate but must remain `BOTH_AUTHENTICATED + WAITING` / application-OFFLINE until old receipt retirement completes. Never let its seq 1 collide with the prior session's still-outstanding seq or cross-wire notifications. If old receipt times out, close Vehicle, requiring Vehicle reconnect rather than guessing state.

## 7. TX scheduler, STOP/UNSTOP and required events

Per outgoing connection enforce:

| Work type | Capacity / scheduling |
|---|---|
| `TxCursor` | **One** current serialized frame with byte offset. Never splice partially transmitted frames. |
| Non-coalescible events | **At most 16** queued events, *excluding* current frame and snapshot slots. Required events (AUTH/PEER_STATUS/STOP/UNSTOP/UNSTOP_RESULT/VEHICLE_STATUS/ERROR etc.) may not be silently coalesced. |
| Normal control to Vehicle | One current/receipt-gated control and **one latest pending** unsent ControlState. |
| Telemetry to Controller | **One latest pending** unsent Telemetry. |

An ordinary selected snapshot at offset `0` is replaceable. Once bytes sent, finish frame in order or fail connection. Queue overflow for a required event fails **only the affected connection** and updates pair lifecycle. On `send()` no positive progress for **1000 ms** while a current frame still has unsent bytes, close affected connection; positive progress restarts timer. This is **not an absolute frame/network age bound**.

Safety/lifecycle ordering rules:

- Auth success and `PEER_STATUS(ONLINE)` precede application traffic to the same destination. An OFFLINE retirement notification precedes later ONLINE activation. Event priority must never overtake these dependencies.
- On a valid online Controller STOP, drop unsent normal control snapshots; forward STOP **ahead of not-yet-started ordinary work**, including while an old control receipt barrier exists. A partial frame must finish first, and the old barrier persists through STOP until its receipt/teardown. If a sequence is stale but STOP is authenticated+authorized, it still enforces SAFE without unwinding command watermark.
- STOP and UNSTOP are **ordered mandatory events**, not coalescible snapshots. A newer STOP cancels an earlier not-yet-started, zero-byte-unsent UNSTOP when safe; an already-partial UNSTOP must finish before STOP. Do not let a prioritized newer UNSTOP overtake a causally prior STOP or a required lifecycle frame. No automatic UNSTOP is generated by Server.
- A CONTROL_RECEIVED generated Vehicle-side should be scheduled ahead of not-yet-started telemetry (Vehicle Agent owns that scheduler; Server must not invent receipts). Server output to Controller prioritizes required status/UNSTOP_RESULT ahead of unsent telemetry without jumping in front of partial frames.
- Normal CONTROL_STATE still blocked by receipt barrier even if UNSTOP is forwarded; do not queue old motion for delivery when pair later reactivates.

## 8. Correlated UNSTOP transaction

- Accept a Controller UNSTOP only if correct authenticated Controller, application-active configured Vehicle, strictly newer shared session seq and **no conflicting open UNSTOP transaction**. Route to current paired Vehicle connection, not the socket sharing an old fd number.
- Track `command_seq`, originating **Controller connection generation**, destination **Vehicle connection generation**, and transaction state. `UNSTOP_RESULT` is a **required non-coalescible event**, not `CONTROL_RECEIVED` and not backend/ESP32 acceptance.
- Validate an incoming Vehicle UNSTOP_RESULT against **exactly one live routed request**, both generations, echo sequence and known result enum (`OK`, `BACKEND_FAULT`, `NOT_READY`, `INVALID_STATE`, `STALE_SEQUENCE`). If it matches and origin session remains current, clear transaction and forward to that exact Controller session. The Server never fabricates success or accepts a result for a replacement Controller.
- A manual/idle STOP or OFFLINE may cancel the pending request for safety. Record enough canceled/retired transaction identity to recognize a **valid but late result** and drop it safely; do not treat it as permission to arm. Cancellation correlation must stay **bounded and scoped to the relevant connection generations**; if an implementation cannot safely disambiguate a late canceled response within bounded state, fail the affected connection rather than guess or route it. A genuinely **unexpected/mismatched active-session** result is fatal Vehicle-side transaction desynchronization: `ERROR(INVALID_SEQUENCE, UNSTOP_RESULT)` when possible, then close affected Vehicle connection. Retired-origin responses are dropped and never replayed or forwarded to a new session.
- If Controller closes after its own **1000 ms** UNSTOP_RESULT_TIMEOUT, clean up Controller identity/session and its transaction. Server does not use the Controller timeout as a replacement for its own receipt/TX deadlines; a late old result cannot activate a later Controller session.
- Pair offline / authorization errors use `ERROR` (e.g. PEER_OFFLINE/NOT_ALLOWED), **not** a fabricated Vehicle `UNSTOP_RESULT`. Backend faults are Vehicle authority, conveyed as `UNSTOP_RESULT(BACKEND_FAULT)` and/or `VEHICLE_STATUS(SAFE, BACKEND_FAULT)`.

## 9. Pair lifecycle and safety handling

- Controller disconnect: drop unsent pending control, coordinate old partial/receipt barrier retirement, notify Vehicle `PEER_STATUS(OFFLINE, DISCONNECTED|CONNECTION_FAILED)` in stream order when possible; no old control replay. Vehicle Agent owns immediate SAFE response on receiving OFFLINE.
- Vehicle disconnect: clear its receipt barrier and UNSTOP transactions, drop stale pending control, mark pair WAITING and notify Controller `PEER_STATUS(OFFLINE, reason)`. A later Vehicle must reauthenticate. **Controller command sequence stays in its live authenticated session** across Vehicle-only reconnect.
- New peer authentication or recovery of TCP does **not** make Vehicle move; it stays SAFE_LOCKED per Vehicle Agent. Only the Vehicle may accept deliberate UNSTOP, and only later fresh ControlState/backend acceptance permits CONTROLLED.
- Definitive loss of Vehicle Agent's own Server TCP connection must cause **Vehicle Agent local SAFE immediately**, without depending on Server sending STOP. Server does not claim to stop hardware over a failed TCP link. Independent Vehicle 250 ms freshness timeout and ESP32 watchdog remain required.
- Graceful Server shutdown may *best-effort* send `STOP(command_seq=0,SERVER_SHUTDOWN)` to connected Vehicles and `PEER_STATUS(OFFLINE,SERVER_SHUTDOWN)` when delivery is possible. It never injects seq 0 on behalf of a Controller, never considers the send guaranteed, and must preserve partial-frame/lifecycle ordering. Server cleanup remains safe on forced shutdown.

## 10. Fatal/recoverable errors and resource hygiene

| Case | Expected Server response |
|---|---|
| Bad `VCTL` magic / version !=3 / payload >256 / EOF with partial frame | Close only that TCP connection. Do not resynchronize corrupted stream by scanning for next magic. |
| Unknown bounded type / known wrong exact payload size, authenticated | Send `ERROR(UNSUPPORTED_MESSAGE|MALFORMED_MESSAGE, type)` as applicable; keep connection if state remains coherent. |
| Wrong role/direction, invalid control range, stale ordinary seq, control to offline Vehicle | `ERROR(NOT_ALLOWED|INVALID_CONTROL_VALUE|INVALID_SEQUENCE|PEER_OFFLINE, type)`, normally keep authenticated session. |
| Auth unknown/bad/duplicate/timeout | `AUTH_RESULT` appropriate code, then close new/failing connection (where send possible). |
| Unexpected `CONTROL_RECEIVED` / active mismatched UNSTOP_RESULT | ERROR when possible, close offending Vehicle connection and update peer lifecycle. |
| Required event queue >16 / current TX no progress >=1000 ms / control receipt >=500 ms | Close affected connection, notify configured peer OFFLINE/CONNECTION_FAILED if possible. |
| Any fd closes, then OS reuses the same numeric fd | Stable generation/handle prevents stale queued reference/timer/result from mutating or closing a newer connection. |

No raw C++ struct transmission. No unlimited RX append, pending control FIFO or unbounded retries. Authentication secrets never printed or committed. A bad peer cannot crash the Server or starve unrelated pairs. Counter cleanup and lifecycle notifications must be explainable/testable with `ss`, `tcpdump`, sanitizer/valgrind when appropriate.

## 11. Development plan and verification gates

Implement incrementally, not as one giant initial Server class:

| Gate | Server work | Minimum observable evidence |
|---|---|---|
| **M1 transport** | Listener, nonblocking sockets, per-connection frame parser and partial RX/TX using shared codec, clean fd ownership. | Fragmented/coalesced frame and partial-send/EOF tests; one malformed connection does not kill listener; `make` build/test (real implementations). |
| **M2 auth/pair** | PSK nonce/HMAC auth, identity exclusivity, configured pair registry, ordered PEER_STATUS, auth deadlines. | Valid/invalid/duplicate identities, Controller-first/Vehicle-first, auth timeout, 16 configured pairs load scaffold. |
| **M3 one-pair E2E** | Controller command route, STOP/UNSTOP/result routing, Vehicle receipt gate, telemetry/status routing and safety/reconnect lifecycle. | One Controller + Agent + simulated backend; receipt seq matching, stale STOP safe, UNSTOP result generation correlation, no auto-resume, 250/500/1000 ms fault paths. |
| **M4 multi-pair/backpressure** | Robust fairness, bounded event queue and latest slots, slow receiver isolation, cleanup/generation races and 16 pairs. | 16 active pairs/32 TCP connections, strict pair isolation, delayed ACK/backpressure, fd reuse, no memory/fd leaks or poll busy-loop. |

### Named negative and race tests

| Test ID | Deliberate condition | Invariant |
|---|---|---|
| S01 | Bad magic/version/oversized frame, malformed auth | Affected socket is closed appropriately; Server remains live. |
| S02 | Same identity connects twice | Existing owner survives; new session receives ALREADY_CONNECTED and closes. |
| S03 | Both peers authenticated with retiring Controller receipt outstanding | Replacement Controller remains app-OFFLINE until old barrier clears; no seq reuse confusion. |
| S04 | CONTROL_STATE first byte sent, STOP arrives, `CONTROL_RECEIVED` not yet returned | Partial frame finishes; STOP forwards without waiting; barrier not cleared by STOP. |
| S05 | Receipt after 500 ms / mismatch / stray receipt | Affected Vehicle connection closes; peer informed; other pairs unaffected. |
| S06 | Flood controls during slow Vehicle TX | Exactly one receipt barrier + latest pending control; older unsent snapshot coalesced. |
| S07 | Stale STOP then later UNSTOP / stale UNSTOP | Correct authorized STOP enforces SAFE; watermark monotonic; old UNSTOP rejected. |
| S08 | UNSTOP_RESULT wrong seq or wrong connection generation | Never routed across sessions; current desync closes Vehicle; canceled valid late result dropped. |
| S09 | STOP cancels UNSTOP while frame partial/full | Stream not spliced; safety STOP ordered; late OK cannot rearm Controller. |
| S10 | Vehicle-only reconnect; Controller remains authenticated | Controller high watermark retained; new Vehicle receives continued seq; no old control replay. |
| S11 | 17th queued required event or TX no-progress >=1000 ms | Affected destination connection closes with bounded memory; other pairs progress. |
| S12 | 16 active pairs with one slow/broken peer; repeated fd reuse | Pair isolation, stable generations, deadline fairness, no busy-wait or fd leak. |

**Merge/defense gate:** source compiles warning-free on Linux with Makefile, tests actually run and evidence is attached, all wire v0.4 ordering/lengths preserved, Controller integration tested using shared API, and owner can explain ownership, nonblocking `poll`, partial TX, auth, pair activation, sequence, receipt, STOP/UNSTOP safety and failure/reconnect. `make api-check` by itself is **not** a Server test pass.

## 12. Deferred interfaces and non-goals

- The Vehicle Agent is a separate application/process; its own `VEHICLE_AGENT_SPEC.md` and the shared `VehicleHardwareInterface` contract must be reviewed **before backend development**. Do not implement hardware backend semantics inside Server or introduce a second Server-side Simulator protocol.
- Simulator graphical snapshots are local/read-only; no generic pub/sub, application PING/PONG, UDP telemetry, monitor role, cross-pair takeover, cloud services, production TLS/PKI or certified functional-safety claim in the course core.
- Protocol lacks a rearm token/sender timestamp/hard frame-age limit. Delayed UNSTOP across an independent fault/recovery may still satisfy ordering; Vehicle cannot actuate on UNSTOP alone, but residual risk is **accepted/known**, not a safety proof.
- Changes to `include/vctl/*.hpp` or `docs/PROTOCOL_SPEC_v0.4.md` require explicit review and a matching Project Workspace source-of-truth update. Server and Controller specifications must change together when a shared invariant changes.
