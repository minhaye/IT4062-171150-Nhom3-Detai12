# IT4062 Topic 12 — Application Protocol Specification

## Status

```text
PROTOCOL v0.4 — LOGICAL + WIRE CONTRACT LOCKED FOR IMPLEMENTATION
WIRE_VERSION = 3
M0 historical v0.3 gate = PASS; v0.4 approved in pre-M1 AR6/AR9
```

This document specifies the custom application protocol used on:

```text
Controller <-> Vehicle Control Server <-> Vehicle Agent
```

The Vehicle Agent <-> ESP32 UART/USB link is an internal device link and is outside this TCP application protocol.

`v0.4` is the current document/design revision. The on-wire `wire_version` is `3`. Older wire versions `1` and `2` are incompatible and MUST be rejected; v0.3 (wire 2) is retained as historical design only. The v0.4 change is required by sequenced STOP, UNSTOP and UNSTOP_RESULT.

---

## 1. Design Goals

The protocol must support:
- low-latency Controller-to-Vehicle control;
- continuous Vehicle telemetry while a pair is active;
- multiple independent Controller–Vehicle pairs on one Server;
- at least 16 active pairs / 32 simultaneous TCP connections in the acceptance scenario;
- explicit client identity, authentication and pair authorization;
- safe disconnect/reconnect lifecycle;
- Vehicle-side safe-stop on stale/lost control;
- bounded behavior when a peer is slow;
- bounded control backlog toward a slow Vehicle;
- correct framing on a TCP byte stream under split/coalesced receives and partial sends;
- malformed-message rejection;
- clear simulator/real-hardware interchangeability below Vehicle Agent.

The course-core protocol deliberately does not include:
- generic user account management;
- JWT/OAuth;
- production-grade PKI/TLS requirements;
- per-message cryptographic MAC after authentication;
- generic publish/subscribe;
- P2P Controller–Vehicle control path;
- UDP telemetry;
- durable command queues/replay;
- multi-controller takeover arbitration;
- obstacle avoidance / ADAS;
- production automotive middleware compatibility.

---

## 2. Configured Identities and Pair Model

The Server is configured with independent pairs.

Acceptance target:

```text
16 pairs
= 16 CONTROLLER identities
+ 16 VEHICLE identities
= 32 simultaneous TCP connections
```

Each pair contains exactly:

```text
1 configured CONTROLLER identity
1 configured VEHICLE identity
```

Example logical configuration:

```text
client_id       endpoint_type   pair_id
controller_01   CONTROLLER      pair_01
vehicle_01      VEHICLE         pair_01
controller_02   CONTROLLER      pair_02
vehicle_02      VEHICLE         pair_02
...
```

Each `client_id` also has a pre-shared secret known to that client and the Server.

`32` is the minimum verified acceptance target, not a claimed hard implementation limit.

There is no MONITOR role in v0.4 core.

---

## 3. Common TCP Frame

Every application message uses the same fixed 8-byte header followed by a bounded binary payload.

```text
Offset  Size  Field
0       4     magic = ASCII "VCTL"
4       1     wire_version:u8
5       1     message_type:u8
6       2     payload_length:u16, big-endian
```

Locked constants:

```text
MAGIC_BYTES       = 56 43 54 4C  (ASCII "VCTL")
WIRE_VERSION      = 3
HEADER_SIZE       = 8 bytes
MAX_PAYLOAD_SIZE  = 256 bytes
MAX_FRAME_SIZE    = 264 bytes
```

Rules:
- `wire_version != 3` is incompatible and fatal for that TCP connection;
- `payload_length > 256` is fatal;
- the parser never assumes one `recv()` equals one frame;
- raw C/C++ structs are never the wire representation;
- multi-byte integers use network/big-endian byte order.

---

## 4. Primitive Wire Types

The specification uses the following primitive types:

```text
u8     unsigned 8-bit integer
u16    unsigned 16-bit integer, big-endian
u32    unsigned 32-bit integer, big-endian
i16    signed 16-bit integer encoded as two's-complement bits, big-endian
bytes[N] exactly N raw bytes
```

For `i16`, sender and receiver must serialize/deserialize explicitly. Do not transmit the in-memory representation of a C/C++ struct.

All enum fields are `u8` unless stated otherwise.

---

## 5. Message Type IDs and Exact Payload Sizes

The v0.4 message set contains 12 message types.

| ID | Message | Payload size |
|---:|---|---:|
| `0x01` | `AUTH_CHALLENGE` | 32 bytes |
| `0x02` | `AUTH_RESPONSE` | 64 bytes |
| `0x03` | `AUTH_RESULT` | 1 byte |
| `0x04` | `PEER_STATUS` | 2 bytes |
| `0x05` | `CONTROL_STATE` | 8 bytes |
| `0x06` | `CONTROL_RECEIVED` | 4 bytes |
| `0x07` | `STOP` | 5 bytes |
| `0x08` | `TELEMETRY` | 12 bytes |
| `0x09` | `VEHICLE_STATUS` | 2 bytes |
| `0x0A` | `ERROR` | 2 bytes |
| `0x0B` | `UNSTOP` | 4 bytes |
| `0x0C` | `UNSTOP_RESULT` | 5 bytes |

For every known message type, the payload length must match the exact value above. A well-framed known message with the wrong exact payload length is `MALFORMED_MESSAGE`.

`CONTROL_RECEIVED` is a transport/application-flow acknowledgment from Vehicle Agent to Server. It is not a backend/actuator completion acknowledgment.

---

## 6. Authentication Identity Encoding

### 6.1 `client_id`

`client_id` uses a fixed 32-byte canonical field:

```text
CLIENT_ID_SIZE = 32 bytes
```

Allowed logical characters:

```text
A-Z a-z 0-9 _ - .
```

Logical length is 1..32 ASCII bytes.

Encoding rules:
- if length is less than 32, copy the ASCII bytes then fill all remaining bytes with `0x00`;
- if length is exactly 32, no terminating NUL is required;
- if any `0x00` occurs before byte 31, every following byte must also be `0x00`;
- an all-zero field is invalid;
- bytes outside the allowed character set before padding are invalid.

Example for `controller_01`:

```text
63 6F 6E 74 72 6F 6C 6C 65 72 5F 30 31 00 00 00
00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
```

The HMAC input uses this exact 32-byte canonical field, including zero padding.

### 6.2 Nonce

```text
AUTH_NONCE_SIZE = 32 bytes
```

The Server generates a fresh unpredictable 32-byte nonce for every TCP authentication attempt using an operating-system cryptographically secure random source.

Nonce bytes are transmitted raw, not as hexadecimal text.

### 6.3 Authenticator

```text
AUTHENTICATOR_SIZE = 32 bytes
```

The authenticator is the raw 32-byte output of HMAC-SHA256:

```text
authenticator = HMAC-SHA256(
    pre_shared_secret,
    nonce[32] || client_id_field[32]
)
```

The pre-shared secret is never sent on the wire.

The Server compares authenticators using a constant-time comparison routine.

---

## 7. Authentication and Authorization Model

Authentication occurs once per TCP connection/session.

Logical exchange:

```text
Client                          Server
  |                               |
  | -------- TCP connect -------> |
  |                               |
  | <----- AUTH_CHALLENGE ------- |
  |          nonce[32]            |
  |                               |
  | HMAC-SHA256(secret,            |
  |   nonce || client_id_field)   |
  |                               |
  | ------ AUTH_RESPONSE -------> |
  | client_id_field + HMAC        |
  |                               |
  |                 lookup client_id
  |                 verify HMAC
  |                 load type/pair
  |                               |
  | <------- AUTH_RESULT -------- |
```

On successful authentication the Server binds to the TCP connection:

```text
client_id
endpoint_type = CONTROLLER or VEHICLE
pair_id
authenticated = true
```

The client never chooses its endpoint type or pair in normal traffic.

At most one active TCP connection may own a configured `client_id`.

If a duplicate identity authenticates while the existing identity connection is still active, the new connection receives `AUTH_RESULT(ALREADY_CONNECTED)` when possible and is closed. The existing connection is not disturbed.

There are no unlimited credential retries on one TCP connection.

---

## 8. Exact Message Payloads

### 8.1 `AUTH_CHALLENGE` — `0x01`

Direction:

```text
Server -> unauthenticated Client
```

Payload:

```text
Offset  Size  Field
0       32    nonce:bytes[32]
```

Total payload: 32 bytes.

The nonce is fresh for this authentication attempt.

### 8.2 `AUTH_RESPONSE` — `0x02`

Direction:

```text
Client -> Server
```

Payload:

```text
Offset  Size  Field
0       32    client_id_field:bytes[32]
32      32    authenticator:bytes[32]
```

Total payload: 64 bytes.

The client does not include `pair_id` or endpoint type.

### 8.3 `AUTH_RESULT` — `0x03`

Direction:

```text
Server -> authenticating Client
```

Payload:

```text
Offset  Size  Field
0       1     result_code:u8
```

Total payload: 1 byte.

Result codes:

| Value | Name |
|---:|---|
| `0` | `OK` |
| `1` | `UNKNOWN_CLIENT` |
| `2` | `AUTH_FAILED` |
| `3` | `ALREADY_CONNECTED` |
| `4` | `AUTH_TIMEOUT` |

`accepted` is not transmitted as a second field. Authentication success is exactly `result_code == OK`, avoiding contradictory wire states.

On `OK`, `AUTH_RESULT` must be sent before any `PEER_STATUS` for that newly authenticated connection.

On a failure result, the Server closes the connection after transmitting the result when possible.

### 8.4 `PEER_STATUS` — `0x04`

Direction:

```text
Server -> authenticated Client
```

Payload:

```text
Offset  Size  Field
0       1     peer_state:u8
1       1     reason:u8
```

Total payload: 2 bytes.

`peer_state`:

| Value | Name |
|---:|---|
| `0` | `OFFLINE` |
| `1` | `ONLINE` |

`reason`:

| Value | Name |
|---:|---|
| `0` | `NONE` |
| `1` | `AUTHENTICATED` |
| `2` | `DISCONNECTED` |
| `3` | `CONNECTION_FAILED` |
| `4` | `SERVER_SHUTDOWN` |

`ONLINE` means the configured peer is application-available to the recipient; it does not merely mean that the peer owns an authenticated Server socket. `OFFLINE` also covers a temporarily not-yet-ready peer session, such as a replacement Controller blocked by a retiring receipt barrier.

Typical combinations:
- initial authenticated client while configured peer is absent/not application-ready: `OFFLINE + NONE`;
- peer has just authenticated and pair activates: `ONLINE + AUTHENTICATED`;
- peer cleanly disconnects/EOF: `OFFLINE + DISCONNECTED`;
- peer socket fails: `OFFLINE + CONNECTION_FAILED`;
- graceful Server shutdown: `OFFLINE + SERVER_SHUTDOWN` when delivery is possible.

For a Vehicle recipient, Controller `OFFLINE` means immediate transition to SAFE and pause normal periodic telemetry.

### 8.5 `CONTROL_STATE` — `0x05`

Normal direction:

```text
CONTROLLER -> Server -> paired VEHICLE
```

Payload:

```text
Offset  Size  Field
0       4     control_seq:u32
4       2     throttle:i16
6       2     steering:i16
```

Total payload: 8 bytes.

Ranges:

```text
throttle = -100 .. +100
steering = -100 .. +100
```

Out-of-range values are rejected and never silently clamped.

`CONTROL_STATE` is a complete latest desired state, not an incremental input event. Its `control_seq` consumes the same monotonically increasing Controller-session command-sequence space as `STOP.command_seq` and `UNSTOP.command_seq`. Only `CONTROL_STATE` can advance telemetry `last_applied_control_seq` after backend acceptance.

### 8.6 `CONTROL_RECEIVED` — `0x06`

Direction:

```text
VEHICLE -> Server
```

Payload:

```text
Offset  Size  Field
0       4     control_seq:u32
```

Total payload: 4 bytes.

Vehicle sends this immediately after a forwarded `CONTROL_STATE` has been completely received, decoded and accepted by Vehicle Agent at the network/application layer.

It is sent before waiting for ESP32/backend mechanical or command acceptance.

Therefore:

```text
CONTROL_RECEIVED(seq)
= Vehicle Agent received + validated CONTROL_STATE(seq)

last_applied_control_seq
= backend accepted that control as active setpoint
```

These are intentionally different milestones.

### 8.7 `STOP` — `0x07`

Normal direction:

```text
CONTROLLER -> Server -> paired VEHICLE
```

The Server may also originate `STOP(SERVER_SHUTDOWN)` during graceful shutdown as a best-effort safety action.

Payload:

```text
Offset  Size  Field
0       4     command_seq:u32 (big-endian)
4       1     reason:u8
```

Total payload: 5 bytes.

Reasons:

| Value | Name | Authorized origin |
|---:|---|---|
| `1` | `USER_REQUEST` | authenticated Controller |
| `2` | `SERVER_SHUTDOWN` | Server only |
| `3` | `OPERATOR_IDLE` | authenticated Controller |

Controller-origin STOP MUST use the next positive shared command sequence and reason `USER_REQUEST` or `OPERATOR_IDLE`. The special Server-origin best-effort `STOP(command_seq=0, SERVER_SHUTDOWN)` does **not** consume or reset the Controller session counter. `command_seq=0` from a Controller, Server-shutdown reason from a Controller, reason 0, or unknown reasons are invalid. A Vehicle accepts a genuinely Server-origin shutdown STOP to enter SAFE even though seq 0 is outside normal Controller sequencing. Never treat a client-supplied reason as evidence that a message originated from the Server.

For a well-formed, correctly sourced Controller STOP with an old/duplicate sequence, Server/Vehicle MAY report `INVALID_SEQUENCE`, but the safety effect of STOP MUST still be enforced and the highest seen command sequence MUST NOT decrease. This safety-only exception does not license an old `UNSTOP` or `CONTROL_STATE`. Pair/identity authorization still applies; a Controller cannot stop another pair. STOP never requires an ACK to guarantee physical stop after a broken link.

Controller disconnect is represented primarily through `PEER_STATUS(OFFLINE)`, not a duplicate `STOP(CONTROLLER_DISCONNECTED)` message.

### 8.8 `TELEMETRY` — `0x08`

Normal direction:

```text
VEHICLE -> Server -> paired CONTROLLER
```

Payload:

```text
Offset  Size  Field
0       4     telemetry_seq:u32
4       4     last_applied_control_seq:u32
8       2     applied_throttle:i16
10      2     applied_steering:i16
```

Total payload: 12 bytes.

`last_applied_control_seq == 0` means no control from the current Controller peer session has yet been accepted by the backend.

`applied_throttle` and `applied_steering` remain normalized `-100..+100` values representing the backend's active accepted setpoint, not guaranteed measured physical motion.

### 8.9 `VEHICLE_STATUS` — `0x09`

Direction:

```text
VEHICLE -> Server -> paired CONTROLLER when Controller is online
```

Payload:

```text
Offset  Size  Field
0       1     control_mode:u8
1       1     reason:u8
```

Total payload: 2 bytes.

`control_mode`:

| Value | Name |
|---:|---|
| `0` | `SAFE` |
| `1` | `CONTROLLED` |

`reason`:

| Value | Name |
|---:|---|
| `0` | `NONE` |
| `1` | `AUTHENTICATED` |
| `2` | `WAITING_FOR_CONTROL` |
| `3` | `FRESH_CONTROL` |
| `4` | `EXPLICIT_STOP` |
| `5` | `CONTROL_TIMEOUT` |
| `6` | `BACKEND_FAULT` |

Vehicle does not emit an unconditional status merely because Vehicle authentication succeeded. It emits one fresh current `VEHICLE_STATUS` when a Controller peer becomes application-active and Vehicle receives `PEER_STATUS(ONLINE, ...)`; thereafter the message is event-driven when mode/reason changes and is not a 10 Hz stream.

Server does not cache or replay `VEHICLE_STATUS` for an offline Controller. The activation-time fresh status is emitted even when mode/reason did not otherwise change, keeping current Vehicle state sourced from Vehicle Agent rather than from Server cache.

### 8.10 `ERROR` — `0x0A`

Primary direction:

```text
Server -> Client
```

Payload:

```text
Offset  Size  Field
0       1     error_code:u8
1       1     related_message_type:u8
```

Total payload: 2 bytes.

Error codes:

| Value | Name |
|---:|---|
| `1` | `NOT_AUTHENTICATED` |
| `2` | `NOT_ALLOWED` |
| `3` | `PEER_OFFLINE` |
| `4` | `INVALID_CONTROL_VALUE` |
| `5` | `INVALID_SEQUENCE` |
| `6` | `UNSUPPORTED_MESSAGE` |
| `7` | `MALFORMED_MESSAGE` |

Value `0` is reserved.

`related_message_type` contains the offending message-type byte. It may contain an unknown raw type value. Use `0` only when no message type is applicable.

Authentication credential failures use `AUTH_RESULT`, not generic `ERROR`.

Backend faults use `VEHICLE_STATUS(SAFE, BACKEND_FAULT)` and, when an UNSTOP is requested, `UNSTOP_RESULT(BACKEND_FAULT)`, not a generic Server `ERROR` pretending to know backend health.

### 8.11 `UNSTOP` — `0x0B`

Direction: authenticated CONTROLLER -> Server -> its application-active paired VEHICLE.

```text
Offset  Size  Field
0       4     command_seq:u32 (big-endian)
```

Total payload: 4 bytes. It participates in the shared positive Controller-session sequence and carries no throttle/steering. The Server validates identity, pair readiness, command sequence and that at most one UNSTOP transaction for that originating Controller/Vehicle connection pair is open. Forward UNSTOP independently of the normal-control receipt barrier, respecting partial-frame and lifecycle ordering. A Controller must issue UNSTOP deliberately; never originate it automatically from reconnect, backend recovery or an old desired setpoint.

### 8.12 `UNSTOP_RESULT` — `0x0C`

Direction: authenticated VEHICLE -> Server -> the exact originating CONTROLLER session when that session and Vehicle connection are still current.

```text
Offset  Size  Field
0       4     command_seq:u32 (big-endian, echoes UNSTOP)
4       1     result_code:u8
```

Total payload: 5 bytes.

| Code | Name | Meaning |
|---:|---|---|
| `0` | `OK` | Vehicle became SAFE_ARMED (still not CONTROLLED) |
| `1` | `BACKEND_FAULT` | backend fault remains active; SAFE_LOCKED |
| `2` | `NOT_READY` | backend/safety subsystem not ready; SAFE_LOCKED |
| `3` | `INVALID_STATE` | Vehicle cannot arm in its present lifecycle/mode |
| `4` | `STALE_SEQUENCE` | Vehicle rejects an obsolete UNSTOP sequence |

No other code is valid. UNSTOP_RESULT is not `CONTROL_RECEIVED` and not ESP32/backend acceptance. The Server validates the result against exactly one outstanding routed UNSTOP request, including its `command_seq`, originating Controller connection generation and Vehicle connection generation, then clears that transaction and forwards it **only** to the still-current originating Controller. Late, unpaired, wrong-sequence, or retired-session results MUST NOT authorize control or be replayed to a replacement Controller; fail the affected inconsistent connection when the transaction state is desynchronized, applying a documented error/close policy. A Controller also correlates by current local request sequence and STOPPED/WAITING state. The result is a required, non-coalescible event within the 16-event queue limit and outranks ordinary unsent telemetry without pre-empting a partial frame.

Server-side authentication/authorization or pair-offline rejections use existing `ERROR`, not a fabricated Vehicle `UNSTOP_RESULT`. Vehicle owns backend/safety rejection. A Vehicle may report `BACKEND_FAULT` or `NOT_READY` even while TCP remains authenticated and the peer is application-active.

---

## 9. Message Direction / State Matrix

| Message | Sender | Receiver/route | Valid state |
|---|---|---|---|
| `AUTH_CHALLENGE` | Server | unauthenticated Client | immediately after TCP accept |
| `AUTH_RESPONSE` | Client | Server | unauthenticated, after challenge |
| `AUTH_RESULT` | Server | authenticating Client | auth completion/failure |
| `PEER_STATUS` | Server | authenticated Client | after auth and on peer lifecycle changes |
| `CONTROL_STATE` | Controller | Server -> paired Vehicle | authenticated Controller; forwarded only while pair active |
| `CONTROL_RECEIVED` | Vehicle | Server | authenticated Vehicle with exactly one outstanding control receipt barrier |
| `STOP` | authenticated Controller or Server shutdown | Server -> paired Vehicle | Controller STOP only for active pair; shutdown best-effort when possible; safety authority independent of Controller |
| `UNSTOP` | Controller | Server -> paired Vehicle | one correlated request at a time; pair active; no automatic unlock |
| `UNSTOP_RESULT` | Vehicle | Server -> exact originating Controller session | only for tracked matching UNSTOP transaction; no stale replay |
| `TELEMETRY` | Vehicle | Server -> paired Controller | pair active |
| `VEHICLE_STATUS` | Vehicle | Server -> paired Controller when online | authenticated Vehicle |
| `ERROR` | Server | Client | well-framed protocol/application rejection |

Authorization is based on the authenticated connection identity. A client cannot select another pair by putting an ID in a normal payload because normal payloads contain no target pair ID.

---

## 10. Connection and Pair Lifecycle

A TCP connection begins unauthenticated.

```text
CONNECTED_UNAUTHENTICATED
        ↓ AUTH OK
AUTHENTICATED_WAITING_PEER
        ↓ configured peer online and no retiring-control barrier
PAIR_ACTIVE
        ↓ peer disconnect
AUTHENTICATED_WAITING_PEER
```

Pair authenticated presence and application readiness are separate logical dimensions.

Authenticated presence is represented conceptually as:

```text
EMPTY
CONTROLLER_ONLY
VEHICLE_ONLY
BOTH_AUTHENTICATED
```

Application readiness is represented conceptually as:

```text
WAITING
ACTIVE
```

`PAIR_ACTIVE` is shorthand for the normal `BOTH_AUTHENTICATED + ACTIVE` condition. `BOTH_AUTHENTICATED + WAITING` is valid, notably while a retiring `CONTROL_RECEIVED` barrier from the previous Controller session still blocks activation of the replacement Controller session.

`PEER_STATUS(ONLINE, ...)` is the application-readiness signal exposed to a peer; it must not be interpreted as merely "the configured peer owns an authenticated socket". A peer may therefore be authenticated at the Server while the other endpoint still observes `OFFLINE` until the pair is safe to activate.

Vehicle motion/control mode is separate:

```text
SAFE
CONTROLLED
```

`PAIR_ACTIVE` never implies automatic movement.

When both peers become application-active:

```text
PAIR_ACTIVE
    ↓
Vehicle remains SAFE
    ↓
wait for fresh valid CONTROL_STATE
    ↓
CONTROLLED after backend accepts an active setpoint
```

Reconnect/re-authentication never resumes previous motion.

---

## 11. Authentication Ordering and Timeout

The Server sends `AUTH_CHALLENGE` after TCP accept.

`AUTH_TIMEOUT = 5000 ms` starts when the full challenge frame has been handed to the local TCP send path.

Before authentication:
- only `AUTH_RESPONSE` is valid client application traffic;
- a structurally valid but unauthorized normal message may receive `ERROR(NOT_AUTHENTICATED, type)` and the connection is then closed;
- a malformed `AUTH_RESPONSE` may receive `ERROR(MALFORMED_MESSAGE, AUTH_RESPONSE)` and is then closed;
- unknown client -> `AUTH_RESULT(UNKNOWN_CLIENT)` then close;
- wrong HMAC -> `AUTH_RESULT(AUTH_FAILED)` then close;
- duplicate active identity -> `AUTH_RESULT(ALREADY_CONNECTED)` then close the new connection while preserving the existing authenticated owner;
- auth timer expiry -> `AUTH_RESULT(AUTH_TIMEOUT)` when possible, then close.

Identity ownership obeys the logical invariant:

```text
configured client_id -> zero or one authenticated owning connection
```

Ownership is acquired as part of the successful-authentication transition and released as part of connection cleanup. The exact mutex/event-loop synchronization technique is an implementation decision, but two connections must never simultaneously own the same configured identity.

Controller and Vehicle clients must also bound their local waits for authentication progress (`AUTH_CHALLENGE` / `AUTH_RESULT`) rather than block forever. No additional wire-visible timeout value is locked here; reconnect/backoff policy is reviewed separately from the protocol encoding.

On success:

```text
AUTH_RESULT(OK)
then PEER_STATUS(current peer application state)
```

If this authentication activates a pair, the already-authenticated peer also receives `PEER_STATUS(ONLINE, AUTHENTICATED)`.

For each destination TCP stream, activation ordering must ensure that the destination's own `AUTH_RESULT(OK)` (when applicable) and activation `PEER_STATUS(ONLINE, AUTHENTICATED)` are ordered before normal application traffic for the newly active pair. In particular, the Vehicle-side `PEER_STATUS(ONLINE, ...)` must precede the first `CONTROL_STATE` of the new Controller peer session on the Vehicle TCP stream, and the Controller-side activation status must precede newly routed telemetry/status traffic on the Controller TCP stream.

---

## 12. Peer Online / Offline Behavior

### 12.1 Controller online, Vehicle offline

Controller may remain authenticated.

Server reports `PEER_STATUS(OFFLINE, ...)` and Controller pauses periodic `CONTROL_STATE`.

If Controller still sends control:
- validate the frame;
- do not queue/replay it for later;
- return `ERROR(PEER_OFFLINE, CONTROL_STATE)`;
- keep the Controller connection unless another failure exists.

### 12.2 Vehicle online, Controller offline

Vehicle remains authenticated but SAFE.

Vehicle pauses normal 10 Hz telemetry.

Vehicle does not emit an unconditional `VEHICLE_STATUS` merely because Vehicle authentication succeeded while the Controller is unavailable. When the Controller later becomes application-active and Vehicle receives `PEER_STATUS(ONLINE, ...)`, Vehicle emits one fresh current `VEHICLE_STATUS` for forwarding to that Controller.

### 12.3 Controller disconnect

Server:
- drops unsent pending control snapshots from that Controller session;
- sends `PEER_STATUS(OFFLINE, reason)` to Vehicle when possible;
- Vehicle enters SAFE immediately on that status;
- Vehicle pauses normal telemetry;
- old control is never replayed into a later Controller session.

If an old `CONTROL_STATE` frame is already partially transmitted to Vehicle, the Server must finish that frame before the following `PEER_STATUS(OFFLINE)` frame because the TCP stream cannot be truncated mid-frame.

Vehicle control-freshness timeout remains the independent fallback if lifecycle notification cannot be delivered.

### 12.4 Vehicle disconnect

Server:
- removes Vehicle connection ownership;
- clears Vehicle-side outstanding control receipt state;
- sends `PEER_STATUS(OFFLINE, reason)` to Controller when possible;
- Controller pauses periodic control;
- no stale control is queued for the Vehicle's later reconnect.

### 12.5 Peer reconnect

Re-authentication restores communication only.

Vehicle remains SAFE_LOCKED on reconnect, even when its Controller peer stays authenticated; communication/pair readiness alone is not authorization to move. A deliberate valid UNSTOP and then a *new* post-UNSTOP CONTROL_STATE are required. If only Vehicle reconnects, Controller command-sequence counter continues in that live Controller session.

### 12.6 Vehicle Agent loses its own Server connection

If Vehicle Agent itself detects EOF, socket failure or another definitive loss of its TCP connection to Server:
- Vehicle enters SAFE immediately;
- Vehicle requests/attempts backend safe behavior immediately;
- this path does not wait for `STOP`, `PEER_STATUS` or the 250 ms freshness timeout.

`CONTROL_TIMEOUT` remains an independent fallback for cases where fresh control stops arriving but the TCP stack has not yet reported the connection as failed.

---

## 13. Shared Controller `command_seq` and Session Boundaries

Controller owns one shared monotonic `u32` sequence across `CONTROL_STATE.control_seq`, `STOP.command_seq`, and `UNSTOP.command_seq`, scoped to one authenticated Controller session. Fields keep their named wire layouts, but all three consume the **same** next sequence value.

Rules:

```text
first emitted sequence = 1
0 = reserved
strictly increasing
skipped values = allowed
duplicate/regressive value = invalid for CONTROL_STATE/UNSTOP; valid sourced STOP still enforces SAFE without lowering the high watermark
UINT32_MAX = last usable value in the session
no wrap inside one authenticated session
```

Server validates sequence before routing.

On a new Controller authenticated session, Server resets its shared command-sequence validator and expects the first valid **Controller command of any of these three types** to use sequence `1`. Gaps are permitted; duplicate/regressive values are invalid for CONTROL_STATE/UNSTOP and safety-only special for STOP. Server updates its high watermark only for a valid strictly newer Controller command; an old/duplicate STOP cannot rewind it.

Vehicle resets Controller-session control tracking when the Server activates a new Controller peer session after the previous peer was offline. `last_applied_control_seq` is reset to `0` for correlation with the new Controller session. The observed `PEER_STATUS(OFFLINE) -> PEER_STATUS(ONLINE, AUTHENTICATED)` lifecycle boundary identifies the end of the previous Controller peer session and activation of the next one from the Vehicle's perspective.

If only the Vehicle disconnects/re-authenticates while the Controller's authenticated TCP session stays alive, that Controller session does not restart: its shared Controller command sequence keeps increasing and the Server retains its Controller-session validator. The new Vehicle session begins in `SAFE` with `last_applied_control_seq = 0`. Its first fresh control may use a continued sequence such as `53`, not necessarily `1`; after valid backend acceptance, correlation can advance directly from `0` to `53`. The Vehicle must not use a new Vehicle session as evidence that the Controller session restarted.

The Server retains the authoritative greatest accepted Controller command sequence while that Controller TCP session survives, even if the Vehicle TCP session reconnects. Vehicle maintains a greatest-observed positive sequence for its **current active Controller peer lifecycle**, including STOP/UNSTOP; after a Vehicle process/socket restart this local observer may begin at 0 and accept the first forwarded continued sequence (for example 53), since Server still rejects stale/regressive Controller traffic. Vehicle must never demand seq 1 merely due to its own reconnect. When a genuinely new Controller peer session is activated after OFFLINE->ONLINE, the Vehicle resets its comparison/correlation state. `last_applied_control_seq` remains separate telemetry correlation for backend-accepted CONTROL_STATE only.

Sequence ordering is meaningful only inside one Controller session. A Vehicle must not compare the first `control_seq = 1` of a newly activated Controller session against a larger sequence value from the retired session and reject it as regressive.

Because sequence values may repeat after reconnect, the Server must never allow an old unreceipted control from a retired Controller session to be confused with a new session's control. The receipt barrier in Section 14 defines the required transition rule.

---

## 14. `CONTROL_RECEIVED` Receipt Gate and Bounded Control Backlog

### 14.1 Purpose

Application-level coalescing alone cannot retract bytes already accepted into the operating system TCP send buffer.

Therefore the v0.4 contract retains the v0.3 `CONTROL_RECEIVED` and the Server enforces:

```text
at most one normal CONTROL_STATE may be outstanding without receipt
per Server -> Vehicle connection
```

This bounds normal control backlog that the Server itself can place into the TCP path.

It does not claim zero transport delay: the one outstanding frame may still be delayed by the network/OS. Vehicle-side `CONTROL_TIMEOUT` remains the safety mechanism for missing fresh control.

### 14.2 Server state

Per authenticated Vehicle connection, control forwarding logically keeps:

```text
current_frame + current_offset
outstanding_control_seq = none or one seq
latest_pending_control = none or one snapshot
```

When `current_frame` is a `CONTROL_STATE`, the one-control receipt slot is **reserved as soon as the first byte is locally sent**, even though `outstanding_control_seq` and its 500 ms timer become active only on full local send. A control in partial TX and a fully sent control awaiting receipt are mutually exclusive phases of one logical barrier; neither permits a second normal control to start. This distinction also governs readiness during Controller replacement. A frame with zero bytes sent may still be discarded if its originating Controller disconnects.

The Server may have many newer Controller snapshots arrive while one control is outstanding, but it stores only the newest pending snapshot.

Example:

```text
outstanding = 100
101 arrives -> pending = 101
102 arrives -> pending = 102
103 arrives -> pending = 103
104 arrives -> pending = 104
```

Vehicle receives and validates `100`, then sends:

```text
CONTROL_RECEIVED(100)
```

Server clears the receipt barrier and may forward pending `104`, skipping `101..103`.

Gaps are therefore valid and expected.

### 14.2a Current frame before first byte

A serialized normal `CONTROL_STATE` selected as `current_frame` but not yet transmitted (`current_offset == 0`) is still unsent and may be replaced/dropped by newer state, `STOP`, session retirement, or cleanup. It must not create a receipt barrier by mere selection. From the first positive byte transmitted, the frame occupies the receipt barrier through full local send and matching receipt or Vehicle connection failure/cleanup. A different normal control must not be started while that barrier exists. The exact `outstanding_control_seq` representation may be an explicit `PARTIAL_TX` state or an equivalent invariant; counting only fully transmitted controls is insufficient.

### 14.3 When the receipt timer starts

`CONTROL_RECEIPT_TIMEOUT = 500 ms` starts only after the complete serialized `CONTROL_STATE` frame has been handed from application TX state to the local TCP socket (`send()` progress has consumed all bytes of that frame).

Before full local transmission, normal TX-stall rules apply instead. Reserving the receipt slot for a partially sent control must **not** start the 500 ms receipt timer early.

### 14.4 Receipt validation

A valid receipt must exactly match the current `outstanding_control_seq`. UNSTOP/UNSTOP_RESULT do NOT count as normal-control receipts, do NOT clear this barrier and are not required to wait for it. STOP and UNSTOP are routed as ordered events around the existing partial-frame invariant; no new normal control is started until the former receipt clears.

If Vehicle sends `CONTROL_RECEIVED` when no control receipt is outstanding, or sends a different sequence:
- Server may send `ERROR(INVALID_SEQUENCE, CONTROL_RECEIVED)`;
- Server closes that Vehicle connection because control-flow state is desynchronized and must not be guessed/repaired.

Vehicle-side TX scheduling must not let ordinary telemetry delay a ready `CONTROL_RECEIVED` behind an avoidable telemetry backlog. If no frame is partially transmitted, `CONTROL_RECEIVED` has priority over not-yet-started telemetry. If another frame is already partially transmitted, that frame is completed first to preserve framing.

### 14.5 Receipt timeout

If the matching receipt does not arrive within 500 ms:
- Server treats the Vehicle connection as unusable for realtime control;
- Server closes/cleans that Vehicle connection;
- paired Controller is notified through `PEER_STATUS(OFFLINE, CONNECTION_FAILED)` when possible.

This 500 ms timeout is not the Vehicle safety timer. Vehicle's 250 ms control freshness timeout remains independent and earlier.

### 14.6 Controller disconnect with an old control frame or receipt outstanding

On Controller disconnect:
- drop unsent pending controls from the retired Controller session, including a selected frame if **zero bytes** were sent;
- if an old `CONTROL_STATE` is already partial-TX, finish that frame; its reserved retiring barrier remains occupied until matching receipt or Vehicle connection failure/cleanup;
- for a fully sent old control, keep its outstanding receipt barrier until matching receipt or the 500 ms receipt timeout expires;
- start the 500 ms receipt timer only after full local send of a formerly partial frame; apply ordinary TX-stall policy while sending its remaining bytes;
- send Vehicle `PEER_STATUS(OFFLINE, ...)` as soon as stream ordering permits, ordered before any later activation `PEER_STATUS(ONLINE, ...)` on the Vehicle stream;
- do not activate a replacement Controller or forward its `CONTROL_STATE` to this Vehicle until the retiring barrier has cleared.

A replacement Controller connection may authenticate, but application pair activation/control forwarding is deferred until the retiring receipt barrier is cleared. During this blocked interval the replacement Controller receives/retains `PEER_STATUS(OFFLINE, NONE)` rather than `ONLINE`; both authenticated sockets existing is not sufficient to advertise application readiness. When the old barrier clears and both peer connections are still valid, Server activates the new pair session and emits `PEER_STATUS(ONLINE, AUTHENTICATED)` according to the ordering rules in Section 11.

If the old receipt times out, close the Vehicle connection and require Vehicle reconnect/authentication before control resumes. This avoids ambiguous sequence reuse across Controller sessions without adding a session-ID field to every control frame.

---

## 15. Control Publication and Vehicle Freshness

Controller maintains one current desired state and publishes snapshots while pair active:

```text
CONTROL_PERIOD = 50 ms (20 Hz)
```

User/input events update that latest desired state; they do not map 1:1 to network messages and do not create a FIFO of keyboard/input events. The 50 ms publication tick samples the current desired state, limiting ordinary control publication to 20 Hz even if local input events arrive faster.

Periodic `CONTROL_STATE` has two roles: it carries the latest desired setpoint and it proves end-to-end control freshness from Controller through Server to Vehicle. An unchanged setpoint is therefore still republished while the pair remains active; core v0.4 does not replace this with change-only control or a separate application heartbeat.

Vehicle uses a monotonic clock.

`last_valid_control_time` is refreshed when Vehicle Agent completely receives and semantically accepts a valid `CONTROL_STATE` from Server — the same application-layer point at which it emits `CONTROL_RECEIVED`.

Before first valid control, Vehicle remains SAFE.

After control has started:

```text
CONTROL_TIMEOUT = 250 ms
```

If:

```text
now - last_valid_control_time >= 250 ms
```

Vehicle enters SAFE locally.

Invalid/malformed/out-of-range control never refreshes freshness.

`PEER_STATUS(OFFLINE)` may force SAFE_LOCKED earlier than 250 ms. Definitive loss of Vehicle Agent's own TCP connection to Server also forces SAFE_LOCKED immediately. After a 250 ms control timeout on an otherwise healthy Vehicle TCP connection, **retain the TCP connection** but lock normal actuation until deliberate UNSTOP.

The freshness watchdog belongs to the current control episode. A transition that ends that episode (`STOP`, Controller `OFFLINE`, definitive loss of Vehicle's Server connection, backend-fault safe transition, or the timeout itself) disarms the old freshness episode. It must not later overwrite an already-meaningful SAFE reason merely because 250 ms elapses. After any SAFE_LOCKED transition, a later CONTROL_STATE by itself cannot start a new actuation episode: a valid, explicitly confirmed UNSTOP followed by a newly issued CONTROL_STATE is required. A control correctly parsed while locked can still receive CONTROL_RECEIVED, but is never submitted to backend or retained for replay. An authorized post-UNSTOP control can start a new freshness episode; backend acceptance is still required before CONTROLLED.

Network freshness and backend acceptance are separate. A backend fault has its own safe-state behavior and does not rely on the network freshness timer. Valid network-layer controls arriving during backend fault can still refresh reception freshness and receive `CONTROL_RECEIVED`, but must not re-arm motion, clear `BACKEND_FAULT` or create a control eligible for automatic replay after recovery.

---

## 16. Server TX / Coalescing / Partial-Send Policy

The final Server uses non-blocking/event-driven TX.

Per connection it logically maintains:

```text
one current serialized frame + byte offset
bounded non-coalescible event queue
latest pending CONTROL_STATE slot when destination is Vehicle
latest pending TELEMETRY slot when destination is Controller
```

Snapshot classes:

```text
CONTROL_STATE
TELEMETRY
```

A newer unsent snapshot may replace an older unsent snapshot of the same class.

Non-coalescible events:

```text
AUTH_CHALLENGE
AUTH_RESPONSE
AUTH_RESULT
PEER_STATUS
CONTROL_RECEIVED
STOP
UNSTOP
UNSTOP_RESULT
VEHICLE_STATUS
ERROR
```

The event queue bound is:

```text
EVENT_QUEUE_LIMIT = 16 queued non-coalescible events
```

This limit excludes:
- the frame currently being transmitted;
- the dedicated latest-control snapshot slot;
- the dedicated latest-telemetry snapshot slot.

If enqueueing a required event would exceed the limit, treat the connection as failed and close it rather than allowing unbounded memory growth.

### 16.1 Partial frame invariant

Once any bytes of a serialized frame have entered the TCP stream, that frame must be completed before another frame starts.

Example:

```text
CONTROL_STATE 100 partially sent
new snapshots 101..104 arrive

finish frame 100
keep only latest pending 104
wait for CONTROL_RECEIVED(100)
then send 104
```

Never splice half of one frame with another.

### 16.2 TX stall timeout

```text
TX_STALL_TIMEOUT = 1000 ms
```

This timer applies while the connection has a current frame with unsent bytes and `send()` makes no positive byte progress.

Any positive send progress resets the timer.

`EAGAIN` / `EWOULDBLOCK` is not itself an error; it becomes a failure only if no-progress persists through the configured stall timeout.

On expiry, close the connection and update its pair lifecycle.

This is a **no-progress** timeout, not an absolute frame-delivery deadline. A peer making occasional tiny positive progress can extend the time a partial frame occupies the TCP stream. Server must not claim hard realtime latency bounds from this timer or from `poll()`; the delayed-frame risk remains a known network limitation, mitigated by local SAFE_LOCKED and mandatory UNSTOP, not eliminated by sequence numbers or TCP.

### 16.3 Server runtime ownership and fairness (AR4 PASS)

The Server core uses **one event-loop thread with `poll()`**, non-blocking listening and accepted sockets, and application-owned per-connection RX/TX state. Registry and connection lifecycle mutations occur on that thread; no `mutex` is required for state exclusively accessed there. Do not block this loop on backend, serial, sleep, blocking socket calls, or a single client.

- Register writable interest (`POLLOUT`) only if there is actual TX work; avoid busy-wait on always-writable idle sockets.
- Bound work per ready connection per pass (for example, bytes/frames/system calls) and bound RX accumulation, so a continually readable client cannot monopolize parsing, sending or timer processing. Specific work budgets are implementation/test choices, **not new locked protocol constants**.
- Connection object owns `fd`, RX/parser, current TX frame/offset, pending slots and relevant timers; event loop owns lifecycle, and identity/pair registries own their logical mappings. A TCP `fd` number can be reused: stale references/events must not affect another connection that later receives the same `fd`. Use a stable internal connection handle/generation or an equivalent safe ownership strategy. Close/release only once, relinquish configured identity only for its actual authenticated owner, then update peer readiness/status.
- Check `POLLERR`, `POLLHUP`, `POLLNVAL`, failed `send()`/`recv()` and EOF; avoid process-wide termination on broken-peer writes (e.g. suppress `SIGPIPE`). A failing connection must not crash or stall unrelated pairs.
- Use monotonic time for authentication, control receipt and TX progress deadlines; compute the nearest due deadline when entering `poll()` and re-check actual time on processing, including under heavy traffic. Treat a receipt processed at/after its expiry as expired, rather than declaring it on time solely because a socket became readable.
- Preserve lifecycle order within each destination byte stream, especially `AUTH_RESULT(OK)` / activation `PEER_STATUS(ONLINE)` before new-session application frames. Event priority must not reorder dependent lifecycle messages.

### 16.4 Selecting next frame under backpressure (AR5 PASS)

Before the **first transmitted byte**, an ordinary chosen snapshot can be replaced by the newest unsent snapshot of the same class. Once partially transmitted, the chosen frame must finish before any other frame starts, or the connection must fail. Keep only one latest pending control/telemetry snapshot as already specified; do not silently coalesce mandatory event messages.

On the Server -> Vehicle stream, `STOP` discards any unsent normal control (including a selected `current_frame` with offset 0) and takes priority over not-yet-started ordinary work while respecting mandatory lifecycle ordering. A normal control received *after* `STOP` must not overtake the STOP frame on the wire; post-STOP controls are receipt-acknowledged but **never actuated** while SAFE_LOCKED until deliberate accepted UNSTOP; STOP and UNSTOP must also respect the rules of Section 17. `STOP` cannot erase an already partially transmitted control or an outstanding receipt barrier.

On Vehicle -> Server, a ready `CONTROL_RECEIVED` takes priority over unsent ordinary telemetry without interrupting a partially transmitted frame. No wait for hardware ACK is introduced.

---

## 17. STOP Priority and UNSTOP Safety Ordering

`STOP` is an explicit fast transition to SAFE.

When Server accepts a STOP for an online Vehicle:
- discard unsent pending normal `CONTROL_STATE` snapshot(s);
- do not wait for the outstanding control receipt before forwarding STOP;
- do not clear an already-existing `outstanding_control_seq` merely because STOP is forwarded;
- if another frame is already partially transmitted, finish that frame first;
- then transmit STOP before not-yet-started normal control snapshots and ordinary non-safety work.

If a normal control was already fully handed to the kernel, STOP cannot retract those bytes. The receipt gate ensures there is at most one such normal unreceipted control frame from the Server. A matching `CONTROL_RECEIVED` for that pre-STOP outstanding control remains valid and clears the barrier; otherwise the normal receipt timeout policy still applies.

Safety never depends solely on STOP delivery after a broken link; `PEER_STATUS(OFFLINE)` and `CONTROL_TIMEOUT` remain independent mechanisms.

When Vehicle receives STOP it enters SAFE and ends the current control-freshness episode as defined in Section 15.

A later CONTROL_STATE cannot unlock SAFE_LOCKED. Only a deliberate successful UNSTOP can move Vehicle into internal SAFE_ARMED, and only a new CONTROL_STATE with command sequence newer than the accepted UNSTOP can start backend submission. Backend acceptance then permits CONTROLLED. Reconnect/backend recovery never auto-arm.

---

## 18. Vehicle Agent -> Hardware Backend Semantics

Vehicle Agent forwards validated control through the Vehicle Hardware Interface:

```text
apply_control(seq, throttle, steering)
```

The Vehicle Hardware Interface is a logical backend contract, not a network/application authority. Control submission and later backend acceptance/fault may be asynchronous; Vehicle Agent's network receive/`CONTROL_RECEIVED` path must not block waiting for ESP32/backend acceptance. Transport-specific command/ACK progress belongs to the backend implementation.

For a real ESP32 backend, an internal acknowledgment such as:

```text
CONTROL_ACCEPTED(seq)
```

means:
- backend/ESP32 accepted the state;
- that state became the low-level controller's current active setpoint;
- Vehicle Agent may advance `last_applied_control_seq`.

It does not mean:
- motor reached an exact physical speed;
- steering mechanically finished;
- obstacle-free motion is guaranteed.

Vehicle Agent must not build an unbounded backend command FIFO.

If backend communication requires ACK, use conceptually:

```text
one backend command in-flight
+ one latest pending control snapshot
```

Any transition to SAFE invalidates normal control submissions from the preceding control episode for state-transition/correlation purposes. If a late backend acceptance/ACK for such an invalidated control arrives after SAFE, Vehicle Agent must not advance `last_applied_control_seq` from that stale acceptance and must not transition back to `CONTROLLED`. The exact internal technique (generation/epoch, expected-sequence state, cancellation flag, etc.) is a backend/implementation choice rather than a VCTL wire field.

Backend acceptance timeout must exist and be configurable for the ESP32 backend, but its numeric value is intentionally deferred to M6 bench measurement because it is an internal serial/backend contract, not required to implement M1-M4 TCP protocol framing.

On backend failure:
- stop normal actuation flow;
- enter/attempt safe behavior;
- emit `VEHICLE_STATUS(SAFE, BACKEND_FAULT)` when network is alive.

While the network session survives a backend fault, Vehicle Agent still parses/validates each `CONTROL_STATE` and emits `CONTROL_RECEIVED` for a valid message: that receipt confirms **network/application acceptance only**, not backend acceptance. Do not submit normal control while the backend remains faulted; do not queue fault-period normal controls for replay. Backend recovery alone leaves Vehicle in `SAFE_LOCKED` with its existing safe reason and no resumed motion. A deliberate valid UNSTOP **after recovery**, then a fresh newly issued `CONTROL_STATE`, are both required before a new backend submission/control episode is possible. Controls and late ACKs invalidated by the earlier SAFE transition cannot revive the previous episode.

On backend fault, Agent enters SAFE_LOCKED and rejects UNSTOP with BACKEND_FAULT. After backend recovery, it stays SAFE_LOCKED; no control during fault and no old ACK is replayed, and deliberate UNSTOP is required to enter SAFE_ARMED. Preserve the meaningful SAFE reason until current post-UNSTOP backend acceptance; simply becoming armed does not report WAITING_FOR_CONTROL in place of an existing meaningful SAFE reason.

ESP32 also has its own local watchdog/fail-safe for loss of Agent/serial traffic.

---

## 19. Telemetry Sequence and Coalescing

Vehicle publishes telemetry while pair active:

```text
TELEMETRY_PERIOD = 100 ms (10 Hz)
```

`telemetry_seq` is `u32` scoped to one authenticated Vehicle session:

```text
first = 1
0 = reserved
strictly increasing
gaps allowed
no wrap inside one session
```

Server rejects duplicate/regressive telemetry sequence with `ERROR(INVALID_SEQUENCE, TELEMETRY)`.

When Controller is offline, Vehicle pauses normal periodic telemetry.

Telemetry is a latest-state snapshot. On a slow Controller, Server may replace an older unsent telemetry snapshot with the newest one. A telemetry snapshot chosen but with zero bytes sent may still be replaced; already-partial telemetry must be completed or its connection failed. Skipped telemetry sequence values are valid.

Do not queue/replay stale telemetry across pair application-offline/reconnect transitions. `VEHICLE_STATUS` is an event, not a replaceable telemetry snapshot, and retains the existing event-queue/ordering policy.

A partially transmitted telemetry frame must still be completed.

Telemetry remains on TCP in course core.

---

## 20. Vehicle Status Semantics

`PEER_STATUS` owns configured-peer application availability/lifecycle (`ONLINE` means application-ready to the recipient). `VEHICLE_STATUS` owns Vehicle local control/backend state.

Vehicle does not send an unconditional status merely because Vehicle authentication succeeded.

Vehicle sends:
- one fresh current status when a Controller peer becomes application-active and Vehicle receives `PEER_STATUS(ONLINE, ...)`;
- thereafter, a new status whenever `control_mode` or `reason` changes.

Typical transitions:

```text
SAFE + WAITING_FOR_CONTROL
CONTROLLED + FRESH_CONTROL
SAFE + EXPLICIT_STOP
SAFE + CONTROL_TIMEOUT
SAFE + BACKEND_FAULT
```

After Vehicle receives a new valid `CONTROL_STATE` but before the backend accepts that active setpoint, Vehicle **remains `SAFE` and retains its existing SAFE reason**. Receipt/validation or mere backend submission must not invent a `WAITING_FOR_CONTROL` transition when control has already arrived, nor prematurely emit `CONTROLLED + FRESH_CONTROL`. A successful UNSTOP changes only the internal arm latch and is reported via UNSTOP_RESULT(OK); it does not overwrite a meaningful SAFE reason merely to show SAFE_ARMED. Only valid backend acceptance in the current, non-invalidated control episode permits CONTROLLED/FRESH_CONTROL; then normal event-driven status rules apply.

The existing `AUTHENTICATED` reason code remains assigned in wire version 2, but the revised core lifecycle does not require a standalone post-authentication `VEHICLE_STATUS(SAFE, AUTHENTICATED)` emission.

Server does not cache `VEHICLE_STATUS` for later replay. If Controller is offline, a received status is not retained as authoritative pair state.

When the Controller peer becomes application-active, Vehicle emits the fresh current status after `PEER_STATUS(ONLINE, ...)`, so the Controller learns state from the current Vehicle owner rather than from a Server cache.

---

## 21. TCP Keepalive

Core v0.4 uses TCP keepalive for stale idle authenticated-connection cleanup. It does not add application `PING/PONG`.

Linux baseline socket configuration:

```text
SO_KEEPALIVE  = enabled
TCP_KEEPIDLE  = 5 s
TCP_KEEPINTVL = 2 s
TCP_KEEPCNT   = 3
```

These values are configuration defaults for this project and may be exposed through runtime config, but changing them is a spec/config change that must remain synchronized with evidence.

Important separation:

```text
TCP keepalive
= stale idle TCP cleanup / liveness assistance

CONTROL_TIMEOUT = 250 ms
= Vehicle motion safety mechanism
```

Keepalive is intentionally much slower than the Vehicle control-freshness safety path.

---

## 22. Receive Buffer / Parser Behavior

Each TCP connection owns independent RX buffer/parser state.

Required algorithm:

```text
1. append recv() bytes to this connection's RX buffer
2. if fewer than 8 bytes, wait for more
3. validate magic / wire_version / bounded payload_length
4. compute full frame size = 8 + payload_length
5. if full frame not yet present, retain bytes and wait
6. consume exactly one complete frame
7. validate known type + exact payload size
8. validate auth state / authorization / enums / values / sequence / pair state
9. dispatch or reject
10. continue parsing any remaining complete frames
```

Required cases:
- partial header;
- complete header + partial payload;
- multiple frames in one `recv()`;
- complete frames followed by partial next frame;
- EOF with incomplete buffered frame.

No magic resynchronization is attempted inside a corrupted TCP stream.

---

## 23. Send Behavior / Partial Sends

A serialized frame is an exact byte sequence.

Sender must retain unsent bytes until:
- the complete frame has been accepted by the local socket; or
- the connection fails/is closed by policy.

One successful `send()` does not imply the whole frame was sent.

The final Server core uses non-blocking per-connection TX state. One slow peer must not block other connections/pairs.

Controller and Vehicle implementations may also use appropriate complete-frame send state; they must not assume one call always transmits the complete frame.

---

## 24. Validation Order

For a complete frame whose common framing is trustworthy, validation order is:

```text
1. magic == "VCTL"
2. wire_version == 3
3. payload_length <= 256
4. full frame bytes available
5. message_type known/unknown handling
6. exact payload size for known message
7. authentication phase legality
8. endpoint authorization/direction
9. enum / ASCII client_id / application value validity
10. sequence / outstanding-control receipt state
11. pair/peer availability
12. routing/current-system state
```

Framing validation happens before trusting any payload field.

---

## 25. Error / Close Policy

### 25.1 Fatal framing / transport conditions

Close immediately when stream integrity/compatibility cannot be trusted:

```text
bad magic
wire_version != 3
payload_length > 256
unrecoverable socket error
EOF with incomplete buffered frame
```

No attempt is made to scan for another magic marker inside corrupted stream bytes.

### 25.2 Authentication failures

Credential/identity failures send the relevant `AUTH_RESULT` when possible and then close.

Malformed or illegal pre-auth traffic may receive `ERROR` when frame boundaries are trustworthy, then close.

### 25.3 Recoverable authenticated application errors

When framing remains trustworthy, Server normally sends `ERROR` and keeps the authenticated connection for:

```text
wrong role / message direction                  -> NOT_ALLOWED
control while Vehicle offline                  -> PEER_OFFLINE
throttle/steering outside -100..100             -> INVALID_CONTROL_VALUE
duplicate/regressive Controller or telemetry seq -> INVALID_SEQUENCE
unknown bounded message type                    -> UNSUPPORTED_MESSAGE
known message with wrong exact payload/schema   -> MALFORMED_MESSAGE
```

### 25.4 Fatal authenticated state-desynchronization

A mismatched/unexpected `CONTROL_RECEIVED` indicates Server and Vehicle disagree about the realtime control-flow barrier.

Policy:

```text
ERROR(INVALID_SEQUENCE, CONTROL_RECEIVED) when possible
then close Vehicle connection
```

Do not guess or silently resynchronize receipt state.

### 25.5 UNSTOP result loss, mismatches and safety failures

A mismatched/unexpected/retired-session `UNSTOP_RESULT` must NEVER authorize control. Server correlates it to tracked current Controller and Vehicle connection generations and exact command sequence. For a fully authenticated Vehicle that sends an unexpected result (desynchronized transaction state), Server sends ERROR(INVALID_SEQUENCE, UNSTOP_RESULT) when possible and closes the affected Vehicle connection; peer lifecycle then becomes OFFLINE. An otherwise valid result that reaches Server only **after** its legitimate Controller disconnected/canceled request is stale and dropped; it is never forwarded to a replacement Controller. A Controller that sees a stale/unexpected UNSTOP_RESULT ignores it for arming, and may treat its current connection as failed if correlation cannot be maintained.

Controller `UNSTOP_RESULT_TIMEOUT = 1000 ms` only governs its own pending request after full local send. On timeout, remain STOPPED, close its socket, and require a fresh authenticated session and a deliberate new UNSTOP. If backend is faulted, Vehicle actively sends UNSTOP_RESULT(BACKEND_FAULT), not an ACK pretending success. After any STOP or OFFLINE that cancels the request, a later OK does not unlock.

### 25.6 Bounded queue / stall failures

Close the affected connection when:
- required non-coalescible event queue would exceed `16`;
- TX no-progress exceeds `1000 ms`;
- matching control receipt exceeds `500 ms`.

The paired peer is notified via `PEER_STATUS(OFFLINE, CONNECTION_FAILED)` when possible.

---

## 26. Locked Timing / Capacity Parameters

| Parameter | Value | Meaning |
|---|---:|---|
| `CONTROL_PERIOD` | 50 ms | Controller publishes latest desired state at 20 Hz while pair active |
| `TELEMETRY_PERIOD` | 100 ms | Vehicle publishes telemetry at 10 Hz while pair active |
| `CONTROL_TIMEOUT` | 250 ms | Vehicle enters SAFE_LOCKED after active control goes stale; TCP remains open if healthy |
| `OPERATOR_IDLE_TIMEOUT` | 2000 ms default, configurable | Controller operator inactivity -> local STOPPED and one STOP(OPERATOR_IDLE); not refreshed by 50 ms publishing |
| `UNSTOP_RESULT_TIMEOUT` | 1000 ms | Controller starts monotonic deadline after full local UNSTOP frame send; on expiry remain STOPPED, close that session and require explicit retry after re-auth |
| `AUTH_TIMEOUT` | 5000 ms | Maximum authentication response window after challenge transmission |
| `CONTROL_RECEIPT_TIMEOUT` | 500 ms | Maximum wait for matching Vehicle `CONTROL_RECEIVED` after a full control frame is handed to local TCP |
| `TX_STALL_TIMEOUT` | 1000 ms | Maximum no-progress period for a current frame with unsent bytes |
| `EVENT_QUEUE_LIMIT` | 16 messages | Maximum queued non-coalescible events per connection, excluding current frame and snapshot slots |
| `TCP_KEEPIDLE` | 5 s | Linux idle period before keepalive probing |
| `TCP_KEEPINTVL` | 2 s | Linux interval between keepalive probes |
| `TCP_KEEPCNT` | 3 | Linux failed probes before keepalive declares failure |

Backend/ESP32 acknowledgment timeout is intentionally not assigned a numeric value in M0. It must be configured and bench-validated in M6.

---

## 27. Reference Byte Encodings

### 27.1 `CONTROL_STATE(seq=42, throttle=20, steering=-15)`

Header:

```text
56 43 54 4C   magic "VCTL"
03            wire_version = 3
05            CONTROL_STATE
00 08         payload_length = 8
```

Payload:

```text
00 00 00 2A   control_seq = 42
00 14         throttle = 20
FF F1         steering = -15 (i16 two's complement)
```

Complete frame:

```text
56 43 54 4C 03 05 00 08 00 00 00 2A 00 14 FF F1
```

### 27.2 `CONTROL_RECEIVED(seq=42)`

```text
56 43 54 4C 03 06 00 04 00 00 00 2A
```

### 27.3 `AUTH_RESULT(OK)`

```text
56 43 54 4C 03 03 00 01 00
```

### 27.4 `STOP(command_seq=102, OPERATOR_IDLE)`

```text
56 43 54 4C 03 07 00 05 00 00 00 66 03
```

### 27.5 `UNSTOP(command_seq=103)`

```text
56 43 54 4C 03 0B 00 04 00 00 00 67
```

### 27.6 `UNSTOP_RESULT(command_seq=103, OK)`

```text
56 43 54 4C 03 0C 00 05 00 00 00 67 00
```

### 27.7 `STOP(command_seq=0, SERVER_SHUTDOWN)`

```text
56 43 54 4C 03 07 00 05 00 00 00 00 02
```

### 27.8 `client_id = controller_01`

Canonical 32-byte field:

```text
63 6F 6E 74 72 6F 6C 6C 65 72 5F 30 31 00 00 00
00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
```

The AUTH HMAC input is:

```text
nonce[32] || the exact 32 bytes above
```

The HMAC output is transmitted as 32 raw bytes, not 64 ASCII hexadecimal characters.

---

## 28. Protocol Acceptance Matrix

Before course core freeze, retain reproducible evidence for at least the following.

### 28.1 Framing / stream behavior

- header split across several `recv()` calls;
- payload split across several `recv()` calls;
- multiple complete frames coalesced into one `recv()`;
- complete frame + partial next frame;
- exact payload-length mismatch for known type;
- payload length above 256;
- bad magic;
- wire versions 1 and 2 sent to v0.4 endpoint -> connection rejected;
- EOF mid-header;
- EOF mid-payload;
- partial/non-blocking sends.

### 28.2 Authentication

- valid Controller auth;
- valid Vehicle auth;
- unknown `client_id`;
- wrong HMAC;
- malformed client-id padding/characters;
- replay old `AUTH_RESPONSE` against a new nonce -> failure;
- duplicate active identity -> new connection rejected, existing preserved;
- auth timeout after 5 s;
- normal application message before auth -> reject/close.

### 28.3 Pair isolation / authorization

- both peers connect Controller-first;
- both peers connect Vehicle-first;
- Controller-only state;
- Vehicle-only state;
- both peers may be authenticated while application readiness remains WAITING behind a retiring receipt barrier;
- replacement Controller sees `PEER_STATUS(OFFLINE, NONE)` until that barrier clears, then both sides receive activation `ONLINE` in correct per-stream order;
- Controller cannot choose/control another pair;
- wrong endpoint type sends `CONTROL_STATE`/`TELEMETRY` -> `NOT_ALLOWED`;
- 16 configured pairs route independently.

### 28.4 Control flow / receipt gate

- first Controller command of CONTROL_STATE/STOP/UNSTOP in a fresh authenticated Controller session has shared seq = 1;
- duplicate/regressive seq rejected;
- gaps accepted;
- only one normal control is outstanding without receipt;
- while seq 100 outstanding, 101..104 coalesce to pending 104;
- `CONTROL_RECEIVED(100)` releases pending 104;
- wrong/unexpected receipt closes Vehicle connection;
- 500 ms receipt timeout closes Vehicle connection;
- Controller disconnect while an old control is partial-TX or awaiting receipt blocks replacement pair activation until the retiring barrier clears; partial-TX is completed before receipt timer starts;
- new Controller session restarts shared command sequence at 1 and Vehicle resets cross-session control tracking rather than comparing against the retired session's larger sequence;
- Vehicle-side `CONTROL_RECEIVED` scheduling is not starved by unsent ordinary telemetry;
- old pending control never replays after Vehicle reconnect.

### 28.5 Safety / lifecycle

- explicit STOP -> SAFE;
- STOP discards pending normal control;
- STOP waits only for an already-partial frame boundary, not for control receipt;
- STOP does not erase an older outstanding receipt barrier; a matching late receipt is still accepted/clears it;
- STOP/peer-offline SAFE transition ends the old freshness episode rather than later rewriting the reason to `CONTROL_TIMEOUT`;
- Controller disconnect -> Vehicle immediate SAFE when `PEER_STATUS` arrives;
- Vehicle Agent detects its own Server TCP loss -> immediate SAFE without waiting 250 ms;
- loss of fresh control -> Vehicle SAFE_LOCKED at 250 ms without closing a healthy TCP connection;
- reconnect/re-auth does not resume previous motion and requires deliberate UNSTOP plus newly entered CONTROL_STATE;
- Vehicle authentication alone does not emit an unconditional initial `VEHICLE_STATUS`;
- Controller coming online causes Vehicle to emit a fresh current `VEHICLE_STATUS`; Server cache is not used;
- `last_applied_control_seq` resets to 0 for a new Controller peer session until new backend acceptance;
- if only Vehicle reconnects, Controller `control_seq` continues while the new Vehicle session starts SAFE with `last_applied_control_seq = 0` and may first accept a non-1 control sequence;
- after valid control but before backend acceptance, Vehicle remains SAFE with its prior SAFE reason.

### 28.6 Backpressure / bounded memory

- AR4 runtime: a single non-blocking `poll()` event loop preserves independence across 16 pairs; per-connection work/RX accumulation stay bounded, `POLLOUT` is not polled when idle, deadlines are checked under persistent RX load, and `fd` reuse does not misdirect stale events;
- AR5 current-frame offset 0 is replaceable; from first byte the control receipt barrier is occupied and partial transmission cannot be spliced;
- STOP overtakes not-yet-started normal work without overtaking lifecycle prerequisites; post-STOP controls never overtake STOP; outstanding earlier receipt remains valid;
- Vehicle `CONTROL_RECEIVED` is not delayed by avoidable unsent telemetry and never waits for backend acceptance;
- intermittent tiny `send()` progress does not incorrectly count as a hard frame age bound (local SAFE_LOCKED and deliberate UNSTOP mitigate but do not erase latency risk);
- intentionally slow Vehicle does not stall unrelated pairs;
- intentionally slow Controller does not stall unrelated pairs;
- telemetry snapshots coalesce;
- control snapshots coalesce behind one receipt barrier;
- event queue never exceeds 16;
- queue overflow closes only affected connection;
- 1000 ms TX no-progress closes only affected connection;
- no unbounded application memory growth.

### 28.7 Load

```text
16 active Controller–Vehicle pairs
= 32 simultaneous TCP connections
```

Verify:
- no cross-pair routing;
- stable event loop behavior;
- bounded memory/fd use;
- repeated connect/disconnect cleanup;
- no normal-operation busy-wait.

### 28.8 Backend / hardware

- simulated backend acceptance advances `last_applied_control_seq`;
- backend acceptance is distinguishable from `CONTROL_RECEIVED`;
- ESP32 backend ACK advances `last_applied_control_seq` only after active-setpoint acceptance;
- a late acceptance from a pre-SAFE invalidated control cannot advance `last_applied_control_seq` or resurrect `CONTROLLED`;
- backend/serial failure enters SAFE_LOCKED, emits safe status and refuses UNSTOP while fault remains;
- during backend fault, valid CONTROL_STATE still receives network-layer CONTROL_RECEIVED, but is neither submitted for normal actuation nor replayed after recovery; a post-recovery fresh control is required;
- ESP32 local watchdog handles lost Agent/serial traffic;
- no obstacle-detection claim is made.

### 28.9 v0.4 STOP/UNSTOP, idle and safety-rearm

- exact 5-byte STOP, 4-byte UNSTOP and 5-byte UNSTOP_RESULT payloads/IDs; big-endian reference vectors in Section 27;
- all three Controller commands share one sequence, gaps valid; first command may be STOP, not CONTROL_STATE; duplicate/regressive UNSTOP/CONTROL_STATE rejected;
- valid sourced stale STOP still forces SAFE without rewinding sequence watermark; authenticated forged SERVER_SHUTDOWN or seq=0 rejected;
- 2000 ms idle from last committed valid operator input (not the 50 ms publication) triggers one OPERATOR_IDLE STOP, clears desired state and pauses normal control;
- manual STOP or STOP after pending UNSTOP supersedes old pending request; late UNSTOP_RESULT OK does not unlock Controller;
- Vehicle control timeout at 250 ms keeps healthy TCP connected but SAFE_LOCKED, ignores actuation of incoming controls while preserving CONTROL_RECEIVED flow;
- Vehicle rejects UNSTOP with BACKEND_FAULT while fault active and stays locked after backend recovery until deliberate UNSTOP;
- UNSTOP_RESULT(OK) transitions internal SAFE_ARMED only, does not apply a setpoint or overwrite meaningful SAFE reason; subsequent newly issued control plus backend acceptance required;
- Server correlates UNSTOP_RESULT to originating Controller and Vehicle connection generations and exact seq; late result from retired peer or unexpected result never routes to replacement;
- Controller waits for matching UNSTOP_RESULT no longer than 1000 ms after full local UNSTOP send; on timeout stays STOPPED, closes session and requires deliberate retry after auth;
- Controller/Vehicle reconnect cannot restore armed state, even if surviving Controller seq continues;
- partial frames, STOP safety priority, previous outstanding CONTROL_RECEIVED and queue limit 16 remain correct under UNSTOP traffic;
- no rearm_token; test delayed pre-fault UNSTOP that arrives after fault recovery as documented residual risk.

### 28.10 AR7–AR8 deployment and code-boundary acceptance

- same Vehicle Agent and VehicleSafety for simulated and physical backends; no duplicate STOP/UNSTOP semantics inside ESP32/visualizer;
- visualizer is local read-only and may fail without affecting VehicleAgent or TCP;
- Pi substitution for VM B changes runtime config and backend link, not VCTL;
- Protocol encode/decode independent from socket; Controller CLI input loop and Vehicle backend acceptance never block network/deadline handling;
- no source claims of functional-safety certification.

---

## 29. Current Limits / Non-Goals

Current v0.4 intentionally remains bounded:
- no generic account database;
- no TLS requirement in course core;
- no per-frame HMAC after session authentication;
- no generic pub/sub;
- no P2P control path;
- no UDP telemetry;
- no sender wall-clock timestamp / clock synchronization;
- no durable control replay;
- no generic TLV/schema framework;
- no production automotive middleware compliance claim;
- no obstacle avoidance/path planning.

`CONTROL_RECEIVED` bounds normal Server-created control backlog to one unreceipted control plus one latest pending application snapshot. It does not claim the one in-flight TCP frame can never be delayed by the network or OS. The design therefore retains Vehicle-side freshness timeout and safe lifecycle handling rather than treating the receipt gate as a safety proof.

---

### 29.1 v0.4 Safety Lock, UNSTOP, Controller Idle and Correlation (AR6 PASS)

### Vehicle safety ownership / precedence

Vehicle Agent owns internal `SAFE_LOCKED`, `SAFE_ARMED`, `CONTROLLED`; wire `VEHICLE_STATUS.control_mode` remains `SAFE`/`CONTROLLED`. Triggers to SAFE_LOCKED: Controller or Server STOP; local control freshness >=250 ms in an active episode; peer OFFLINE; definitive own TCP EOF/error; backend/ESP32 fault; session change. A backend fault has higher priority than UNSTOP and must reject with `UNSTOP_RESULT(BACKEND_FAULT)`. A backend recovery or reconnect alone NEVER unlocks. If peer/socket itself is offline, UNSTOP cannot be routed or accepted. Local safety actions do not depend on delivery of STOP over a broken connection.

While SAFE_LOCKED, Vehicle continues to parse and acknowledge valid CONTROL_STATE with CONTROL_RECEIVED, to avoid desynchronizing the 500 ms Server receipt barrier, but it MUST NOT actuate, submit to backend, queue for replay, or re-arm the watchdog/control episode based only on those frames. Controller should pause normal control publishing when locally STOPPED or informed Vehicle is SAFE_LOCKED. A valid late control with a high sequence cannot unlock. A valid UNSTOP can move to SAFE_ARMED only if backend is healthy and ready and lifecycle/session authorization is satisfied. SAFE_ARMED is still wire SAFE; UNSTOP_RESULT(OK) is the positive arm signal. Only a newly issued CONTROL_STATE with `control_seq > accepted_unstop_seq` and a matching current Controller session may be submitted after arming; previous pending controls and stale backend ACKs cannot be replayed. Control receipt and backend acceptance remain separate events. Before backend acceptance, retain prior meaningful SAFE reason; after it, report CONTROLLED/FRESH_CONTROL. `VEHICLE_STATUS` payload/reason enum remains unchanged.

A valid Controller-origin STOP always performs the safe action even if its sequence is duplicate/regressive; keep highest observed command sequence monotonic. An old UNSTOP, even if it is well-framed, cannot arm after a newer STOP (Vehicle high-watermark comparison). If STOP arrives when an UNSTOP transaction is pending, the Controller locally cancels the arm intent; later UNSTOP_RESULT(OK) must not re-open its local stopped state. The Server may cancel/drop a **zero-byte-unsent** stale UNSTOP whose origin Controller has issued a newer STOP, recording the safety cancellation, but must finish any partially sent frame, preserve mandatory events and route STOP as soon as stream boundaries/lifecycle allow. It must not allow old UNSTOP_RESULT to route to a new Controller session.

### Controller 2000 ms operator-idle STOP

`operator_idle_timeout_ms = 2000` is a configurable positive Controller runtime value, default 2000 ms. Monotonic idle time is measured since the most recent **validated human CLI input** (line committed with Enter). Periodic 50 ms CONTROL_STATE publishes never count as operator input. When idle reaches the threshold in a live operator-control mode, Controller locally becomes STOPPED immediately, clears desired state to `(0,0)`, and attempts exactly one authenticated STOP(seq, OPERATOR_IDLE) when pair is application-active; it pauses periodic controls. STOP cannot guarantee delivery on a failed link. While STOPPED, Controller does not keep re-emitting STOP or a non-neutral desired state. Manual STOP follows the same local latch/desired-state reset.

Explicit user UNSTOP while connected and application-active is a deliberate new request; Controller enters WAITING_UNSTOP_RESULT, emits one UNSTOP with next command sequence, and does not emit ordinary CONTROL_STATE while waiting. Its monotonic `UNSTOP_RESULT_TIMEOUT=1000 ms` begins **only after the entire serialized UNSTOP frame has entered the local TCP send path**. Until complete send, transport send-stall/failure handling applies; a session that cannot send the UNSTOP cannot be considered armed. An exact matching UNSTOP_RESULT(OK) before deadline while no intervening STOP/OFFLINE/fault has canceled the intent moves Controller to an armed-but-neutral state; desired `(0,0)` is not resurrected. An operator must enter a **new** desired state to resume normal 50 ms publication. A negative result leaves it STOPPED and permits a fresh deliberate UNSTOP attempt when conditions change. A mismatched/stale result never enables control.

If 1000 ms expires without matching result, Controller stays STOPPED, closes its current TCP session and requires successful reauthentication plus a **new operator UNSTOP**. Do not retry the identical request automatically or accept its late result in a later session. If the 2000 ms idle timer expires while waiting for UNSTOP_RESULT, Controller returns to STOPPED and attempts one newer STOP if connected; older UNSTOP_RESULT cannot re-arm. If the peer goes OFFLINE at any point, Controller is STOPPED and any pending UNSTOP intent is canceled. A UNSTOP transaction cannot be forwarded or completed across Controller/Vehicle connection generations. A Server-origin shutdown STOP must remain effective even if an UNSTOP was pending.

### Known non-goals / residual risk

No rearm_token, synchronized-clock timestamp, absolute frame-age bound or functional-safety claim is added. Sequence numbers establish order within one authenticated Controller session, not elapsed network age. A delayed, previously sent UNSTOP can in some fault-recovery races still arm a later SAFE episode if its seq is newer and backend already recovered. UNSTOP alone cannot actuate, so new post-OK operator input is additionally required to move. This risk is explicit and MUST be exercised in negative/integration tests; for production hardware a stronger generation/arming proof would be required.

---

## 30. Implementation Invariants

M1-M4 implementation must preserve these invariants:

```text
1. TCP is treated as a byte stream, never as message-preserving transport.
2. Every known message has the exact fixed payload size specified here.
3. A partially transmitted frame is never abandoned/spliced.
4. No unauthenticated connection can act as Controller or Vehicle.
5. Server owns identity -> endpoint type -> pair routing.
6. No pair can route control/telemetry into another pair.
7. At most one normal CONTROL_STATE is outstanding without Vehicle receipt.
8. At most one newest pending CONTROL_STATE is retained per Vehicle.
9. At most one newest pending TELEMETRY is retained per Controller.
10. Non-coalescible event queues are bounded to 16.
11. STOP is never silently coalesced away.
12. Vehicle safety does not depend on a final packet arriving after link failure.
13. Vehicle Agent enters SAFE immediately when it definitively detects loss of its own Server TCP connection.
14. Reconnect never restores previous movement.
15. Backend acceptance and physical completion are never conflated.
16. Server does not cache/replay `VEHICLE_STATUS`; current status is emitted by Vehicle when Controller becomes application-active and thereafter on mode/reason change.
17. Authenticated peer presence and pair application readiness are distinct; `ONLINE` is not advertised while a retiring receipt barrier still blocks activation.
18. Shared Controller command sequence for CONTROL_STATE/STOP/UNSTOP is scoped to one authenticated Controller session, begins at 1, and resets only for a genuinely new Controller session; last_applied_control_seq still tracks backend-accepted CONTROL_STATE alone.
19. Periodic `CONTROL_STATE` samples the latest desired state at 20 Hz and also carries end-to-end freshness; input events do not directly create a network FIFO.
20. `CONTROL_RECEIVED` is not intentionally queued behind unsent ordinary telemetry when no frame is already partial.
21. STOP may bypass waiting for an outstanding receipt, but it does not erase that receipt barrier.
22. SAFE invalidates pre-SAFE backend control acceptance for future mode/correlation transitions; a stale late ACK cannot resurrect old control.
23. A completed SAFE transition ends the old freshness episode; the 250 ms watchdog must not later overwrite its reason until a new valid control episode starts.
24. A partial-TX CONTROL_STATE occupies the same one-control receipt slot as a fully sent control; a retiring partial frame blocks replacement activation until the resulting receipt barrier clears or the Vehicle connection fails.
25. Vehicle reconnection alone does not restart a still-authenticated Controller session's control_seq; the new Vehicle starts SAFE with applied correlation 0.
26. Backend fault/recovery never replays fault-period control or automatically resumes motion; SAFE reason remains latched until current-episode backend acceptance actually allows CONTROLLED.
27. UNSTOP is deliberate, acknowledged by correlated UNSTOP_RESULT, and cannot bypass active backend fault or own TCP/peer-offline constraints.
28. Controller STOPPED after STOP/idle/timeout/reconnect never publishes old control or auto-rearms.
29. STOP, UNSTOP and CONTROL_STATE share Controller-session sequence; STOP remains safety-first even when stale and cannot unwind high watermark.
30. UNSTOP_RESULT must be matched to the same Controller and Vehicle connection generations and must not be cached/replayed across pair/session changes.
31. No UNSTOP/old CONTROL_STATE can restore actuation from SAFE_LOCKED without explicit accepted UNSTOP and new operator-issued control.
32. AR4 event loop and AR5 receipt/coalescing policy remain in force across all 12 message types.
```

---

## 31. M0 Lock Result

The v0.4 implementation contract supersedes historical v0.3 (M0 gate originally PASS). AR9 consistency review approved the new contract; M1 starts only after the pre-M1 review/source synchronization gate passes.

Locked in this pass:
- wire version `3` (incompatible with previous wire 2);
- common 8-byte VCTL header;
- 12 message IDs including UNSTOP and UNSTOP_RESULT;
- exact payload layouts/sizes;
- client-id / nonce / HMAC representations;
- enum/result/error IDs;
- `CONTROL_RECEIVED` receipt gating;
- validation and fatal/recoverable error policy;
- sequence/session rules;
- control/telemetry timing;
- auth / receipt / TX-stall / event-queue bounds;
- Linux TCP keepalive defaults;
- reference encodings;
- acceptance matrix.

The numeric ESP32/backend ACK timeout is intentionally deferred to M6 because it depends on the separate internal serial/backend link and does not block TCP transport/auth/pair implementation.

Historical AR2–AR5 reviews clarified lifecycle, runtime and receipt/backpressure behavior without changing wire v0.3. AR6 added sequenced STOP/UNSTOP, UNSTOP_RESULT, SAFE_LOCKED/SAFE_ARMED and operator-idle policy; AR7 locked simulator/Pi/ESP32 interchangeability; AR8 locked code boundaries. The wire v0.4 change is intentional and was user-approved on 2026-10-19.

Next implementation milestone:

```text
M1 — TCP Transport Core
```
