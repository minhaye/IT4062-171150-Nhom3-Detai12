# Shared C++ API Contract — Review-approved draft 1 (pre-M1)

**Status:** The public **declarations** are frozen for the first M1 implementation iteration. This patch does **not** implement the declared functions or claim M1 runtime tests have passed. Both Controller and Server/Vehicle development must use these headers rather than defining a parallel message model or private wire codec.

## Authority and scope

- Wire authority: `docs/PROTOCOL_SPEC_v0.4.md` (snapshot of Project Workspace's authoritative `project/PROTOCOL_SPEC.md`). `wire_version = 3`, 12 exact message IDs and payload sizes. **No wire change is authorized by this document.**
- C++ shared API: `include/vctl/protocol.hpp`, `include/vctl/frame_parser.hpp`, `include/vctl/transport.hpp`.
- Implementations to be added in M1: `src/common/protocol.cpp`, `src/common/frame_parser.cpp`, `src/common/transport.cpp`. M2 adds shared HMAC helpers only after auth interface review.
- `make api-check`: syntax/type-contract check **only**. `make all` / `make test` remain intentionally unavailable until actual code/test implementations exist.
- This is a public API contract, not a `Controller`, `Server`, `VehicleSafety` or `HardwareBackend` implementation.

## 1. Message types and codec (`vctl::protocol`)

`Message` is a `std::variant` of exactly 12 DTOs. Numeric fields match the actual wire widths. All u8 result/reason/status fields are represented as raw `uint8_t` **until owning application semantics validate them**. `control_seq` and `command_seq` are distinct struct member names, but share **one Controller-session logical sequence namespace**. The codec does not allocate or increment command sequence numbers.

`encode_frame(const Message&) -> EncodeResult` produces an owned `vector<uint8_t>` containing the full 8-byte VCTL header and payload in big-endian form. `decode_payload(type, payload) -> DecodeResult` requires a **complete** payload from a validated frame and checks known type and **exact byte length**; it does not infer authentication, direction or authorize state transitions. Unknown type returns `CodecError::UnknownMessageType`; known wrong length returns `WrongPayloadSize`. Neither function reads/writes sockets.

Canonical sequence/range/session/authorization checks, including STOP exceptions, happen **outside codec**, per the spec validation order. In particular:

- Controller `CONTROL_STATE`, `STOP`, `UNSTOP` share monotonically increasing `u32` sequence scoped to authenticated Controller session; STOP(Server shutdown) is server-only `(seq=0, reason=SERVER_SHUTDOWN)`.
- Vehicle may accept a correctly authorized stale Controller STOP for safety without reducing its highest-seen sequence; it may not treat stale UNSTOP as valid.
- `UNSTOP_RESULT(OK)` arms Vehicle internally but **never actuates**. Backend faults reject UNSTOP.
- `CONTROL_RECEIVED` acknowledges receipt/validation, **not** backend application.
- `TELEMETRY.last_applied_control_seq` names only backend-accepted `CONTROL_STATE` sequence.

**Message payload mapping (bytes):** AuthChallenge=32; AuthResponse=64; AuthResult=1; PeerStatus=2; ControlState=8; ControlReceived=4; Stop=5; Telemetry=12; VehicleStatus=2; ErrorMessage=2; Unstop=4; UnstopResult=5. Never serialize C++ objects via `memcpy` or infer payload lengths from `sizeof`.

## 2. FrameParser (`vctl::protocol`)

`FrameParser` instance is **owned by exactly one TCP connection** and called from that connection's receive flow. `feed(data, length, callback)` accepts arbitrary chunks, parses zero or more complete frames, and synchronously hands each frame to callback as `RawFrame{message_type, payload}`. It never stores a FIFO of decoded complete frames. The callback must not throw and must process/dispatch promptly; the **caller** enforces a per-connection/per-poll-iteration RX budget.

`FrameParser` does only framing: checks `VCTL`, version 3 and max payload 256 as soon as full header exists; preserves an incomplete frame for later calls; reports fatal framing failure without magic resync. It **does not** reject an unknown bounded message type or a wrong exact known-message payload size on its own: caller uses `decode_payload` and spec validation order. `buffered_bytes()` reports currently buffered incomplete bytes, bounded by 264. `finish_on_eof()` reports `TruncatedAtEof` if a partial frame remains. `reset()` is used for a fresh connection only; it cannot make a corrupted active stream safe.

If `feed()` detects fatal framing (`BadMagic`, `UnsupportedVersion`, `OversizedPayload`), close the affected TCP connection; do not attempt to skip bytes and continue. `ParseResult.bytes_consumed` counts bytes consumed from the **current invocation's** supplied chunk up to success/error, and `frames_emitted` counts callbacks in that call. `data == nullptr` is allowed only when `length == 0`.

## 3. Socket primitives and ownership (`vctl::net`)

`recv_some` / `send_some` are **one nonblocking socket I/O attempt**, not send-all/recv-all calls. The caller supplies an already-nonblocking fd and non-null buffer with positive capacity/length. They return `IoResult{status, bytes, system_error}`:

- `Progress` = positive byte count (partial progress is normal).
- `WouldBlock` = EAGAIN/EWOULDBLOCK, not a fatal error.
- `Interrupted` = EINTR; caller can retry at next bounded loop iteration.
- `Closed` = `recv()` returned zero (EOF).
- `Error` = fatal syscall error, `system_error` holds errno; for `send()` EPIPE/ECONNRESET are errors, and Linux SIGPIPE must be suppressed (e.g. MSG_NOSIGNAL).

No wrapper loops forever or holds shared global socket state. `UniqueFd` is move-only RAII ownership (`get`, `release`, `reset`); it must not be copied or shared as fd owner. The Server single-threaded poll loop owns its `fd`/connection/identity/pair mutations; generation-safe cleanup is application responsibility.

`TxCursor` retains at most **one complete serialized frame and its current offset**. `set_unsent_frame` may install/replace a frame only before the first byte has been sent, or when empty. `advance(count)` is legal only for bytes actually accepted by local `send`; on completing the frame it becomes empty. Once any byte has been sent, a frame **must** be finished before another frame begins, or the connection closed; `clear()` must not be used to splice a replacement frame onto a live partial one. The Server's STOP priority, one `CONTROL_RECEIVED` outstanding receipt barrier, latest pending control, telemetry coalescing, 16-event bound, timeouts and pair lifecycle are **not** features of `TxCursor`. These remain explicit Server scheduler/pair responsibilities as specified in AR3–AR5.

## 4. Build/integration gates

1. **Now:** apply this contract patch and run `make api-check` on Linux/WSL; it checks header declarations and type compatibility, not runtime behavior.
2. **M1:** implement codec/parser/socket/TxCursor functions and real unit tests, then enable `make all` and `make test`; test split/coalesced TCP frames, partial TX, EOF, wrong version, bad length, encoded reference frames and SIGPIPE/error behavior. These tests are **not yet present/passed**.
3. **Controller & Server module specifications:** may be drafted after this API patch. Both must refer to the exact symbols in public headers and the authoritative wire v0.4 contract. They can define internal modules, input behaviors, event-loop states and acceptance tests, but must not invent incompatible wire formats.
4. **Before simulated/physical backend implementation:** separately review/lock a `VehicleHardwareInterface` API for `submit_control`, SAFE, asynchronous backend acceptance/fault and telemetry; ESP32 UART/USB serial protocol is **not VCTL**.

**Explicit exclusions:** no CLI controller, Server scheduler, Authentication/HMAC implementation, VehicleSafety state machine, serial backend, simulation world or visualizer are implemented by this patch. No M1 gate is claimed passed.
