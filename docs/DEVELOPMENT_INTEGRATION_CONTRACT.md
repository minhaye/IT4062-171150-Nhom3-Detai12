# Development & Integration Contract — IT4062 Topic 12

**Contract revision:** DIC-1 (2026-10-19)
**Status:** Proposed for `main`; becomes the team's active **development/integration** contract once merged and both owners have access to that `main` revision.
**Scope:** Linux/C++17 development for VCTL v0.4 (`wire_version=3`) in the shared **code repository**. No executable implementation or runtime tests are implied by this document.

**Current navigation (informational):** Use the [workflow](DEV_WORKFLOW.md#current-baseline-and-commands) for actual commands, the [roadmap](DEVELOPMENT_ROADMAP.md#implementation-packages) for remaining packages and the [responsibility register](DEVELOPMENT_ROADMAP.md#responsibility-register) for the three responsibility dimensions. The ownership and milestone examples below describe DIC-1 at issuance; the proposed reassignment is pending. CLI, wire and integration requirements below are unchanged.

## 1. Authority, purpose, and non-goals

This file freezes the *collaboration-facing decisions* needed for two people to work mostly independently: ownership, build/output names, development configuration, local CLI commands, mocks, integration checkpoints and PR acceptance. It is **not** a new wire protocol or replacement for the module specs.

Read/apply in this precedence order:

1. `docs/PROTOCOL_SPEC_v0.4.md` — the immutable-for-implementation VCTL wire/lifecycle authority; Project Workspace's `project/PROTOCOL_SPEC.md` is the originating source of truth.
2. `docs/SHARED_API_CONTRACT.md` and `include/vctl/{protocol,frame_parser,transport}.hpp` — approved shared C++ API declarations.
3. `docs/SERVER_SPEC.md` and `docs/CONTROLLER_SPEC.md` — application-specific state, safety, routing, errors and acceptance cases.
4. **This document** — implementation conventions where the above leave a choice open. If these sources contradict each other, stop and submit a small contract-change PR; do not silently pick the more convenient behavior.

**Non-goals:** no new network messages/fields, no HTTP/JSON replacement for VCTL, no new auth/vehicle-safety rules, no complete Server/Controller/Agent design, no premature Backend or ESP32 serial API. The wire stays **8-byte header, 12 message types, big-endian, maximum payload 256**.

## 2. Team ownership and repository boundaries

| Area | Primary owner | Contributor responsibility |
|---|---|---|
| `include/vctl/`, `src/common/` (codec, FrameParser, TCP primitives; M2 shared HMAC helper) | Member 1 (network core) | Member 2 consumes, tests and proposes API changes by PR; no private competing codec |
| `src/server/`, Server-specific tests | Member 1 | Member 2 may contribute test clients/review |
| `src/vehicle/`, VehicleSafety, Agent-specific tests | Member 1 | Member 2 integrates through approved backend interface |
| `src/controller/`, Controller-specific tests | **Member 2** | Member 1 reviews protocol/state compliance and integration |
| Simulated Backend, simulation world, map/visualizer | **Member 2** | Member 1 reviews against Vehicle Hardware Interface |
| ESP32 Hardware Backend, UART/USB serial, Raspberry Pi | Member 1 | Member 2 supports simulation-versus-hardware equivalence tests |
| `Makefile`, public headers, shared integration fixtures, common docs | Member 1 coordinates | Either may propose changes; changes used by both must be reviewed before dependent PRs merge |

The Project Workspace and this code repository are **separate Git repositories**. Project Workspace manages architecture, milestone status and the originating protocol; this repository manages source, module specs, this contract and executable test evidence. A Markdown copy of `PROTOCOL_SPEC_v0.4.md` lives here for both contributors; do not edit it independently. If a wire change is truly required, obtain explicit approval, update originating spec, synchronize the snapshot and update affected tests/specs in a coordinated PR.

**Branch policy:** `main` = integrated baseline. Member 1 starts `feature/transport-core` (later smaller Server/Agent branches); Member 2 starts `feature/controller-cli` (later `feature/simulated-backend`/`feature/visualizer`). Each starts from the latest `main`; make small, reviewable PRs into `main`. No direct unrelated edits to the other member's owned module and no force-push to `main`. A PR changing shared headers must be reviewed by both owners before dependent work merges.

## 3. Build targets, executable names and layout

**Historical pre-M1 target plan:** Availability below refers to the DIC-1 issue date. See the [current workflow](DEV_WORKFLOW.md#current-baseline-and-commands) and Makefile for implemented targets.

| Make target | Expected output / meaning | Earliest gate |
|---|---|---|
| `make api-check` | Header syntax/type check only; **already exists**, not a runtime test | Pre-M1 |
| `make all` | Build all currently implemented applications and shared code (never claim complete system before M3+) | M1 onward |
| `make server` | `build/bin/vctl-server` | M1 listener skeleton; feature-complete later |
| `make controller` | `build/bin/vctl-controller` | Member 2 CLI work; network-ready after shared library |
| `make vehicle` | `build/bin/vctl-vehicle-agent` | M3 |
| `make test-protocol` | Real codec/framing/transport tests | M1 |
| `make test-controller` | Controller state/timing/auth/mock tests | Member 2 incrementally |
| `make test-server` | Server framing/auth/pair/routing/negative tests | Member 1 incrementally |
| `make test` | Runs all existing automated tests, returns failure if any fail | M1 onward |
| `make clean` | Remove generated build outputs only | Existing target |

At DIC-1 issuance, the Makefile's `all`/`test` were **intentional failure placeholders**. Do not report placeholders as passing or turn them into no-op success. Add functional targets only together with actual implementation and runnable tests. C++17 and `-Wall -Wextra -Wpedantic` are baseline; the acceptance build must have no warnings. No Boost.Asio or other high-level networking framework for course core.

Stable paths: public API headers in `include/vctl/`; shared implementation in `src/common/`; applications in `src/server/`, `src/controller/`, `src/vehicle/`; backend code under `src/backends/` as agreed later; tests under `tests/` with discoverable names. Generated output belongs under `build/`, never checked into Git. Keep one Makefile at repo root; build/test from Linux VM or Linux host.

## 4. Local development process contracts (not wire fields)

These are **new development CLI/config decisions**, chosen because the module specs left exact flags and formats open. The process argument interface must stay stable once each executable is introduced. Additional optional flags are permitted if documented, but no module may silently change these agreed names/defaults.

### Server process

```text
build/bin/vctl-server --listen <IP> --port <PORT> --pairs-file <PATH>
```

- Defaults when omitted: `--listen 127.0.0.1`; `--port 9000`. `--pairs-file` is **required** in M2+ and may be omitted for the M1 framing-only listener, which must explicitly label itself unauthenticated/test-only.
- For testing from another Linux VM, explicitly set `--listen 0.0.0.0` or the VM NIC address and apply suitable firewall/network isolation. Do **not** expose a dev server using public test credentials to untrusted networks.
- The pair file is a local **tab-separated UTF-8 ASCII subset** text file, with **no header**, exactly five columns per nonblank/noncomment line:

```text
pair_id<TAB>controller_id<TAB>controller_psk_hex<TAB>vehicle_id<TAB>vehicle_psk_hex
```

  Lines beginning with `#` and empty lines are ignored. IDs use the canonical allowed `client_id` characters and limits from the wire spec. A hex secret is **64 hex digits representing 32 raw PSK bytes**; lowercase/uppercase hex is accepted, decoded before HMAC. This 32-byte PSK is a **development configuration convention**, not a VCTL wire field or new protocol-wide limitation. Reject malformed rows, duplicate IDs and duplicate pair IDs at startup with a clear error; do not start a partially configured authoritative pair registry.
- Store this file **outside the Git repository**, for example `~/.config/vctl/pairs.tsv` (`chmod 600`); do not commit it, include it in screenshots or paste it into logs/PRs. Do not accept/rely on a checked-in secret-bearing config.

### Controller process

```text
build/bin/vctl-controller --host <HOST> --port <PORT> --id <CLIENT_ID> [--operator-idle-ms <POSITIVE_INTEGER>]
```

- Defaults: `--host 127.0.0.1`, `--port 9000`, `--operator-idle-ms 2000`; `--id` is required.
- Provide client PSK as **environment variable** `VCTL_PSK_HEX` (64 hex digits, same 32 raw bytes as the Server pair file). Never pass PSK on the command line; never print/log its contents. Missing/malformed secret -> fail before attempting authentication. This is a course/dev convenience, **not** production credential handling.
- Bounded Controller-side authentication wait: default **7000 ms from established TCP connection until AUTH_RESULT**, a *local implementation configuration* rather than a new wire timer. It may fail earlier for socket/validation errors. Server's separate **5000 ms** auth deadline begins after its entire `AUTH_CHALLENGE` frame has been locally sent, per wire spec. Never claim the two timers have identical start events.
- Canonical **line-oriented human commands** (local CLI text, not wire messages):

```text
help
set <throttle-int> <steering-int>
stop
unstop
quit
```

  Commands are recognized after Enter. `set` accepts integer `[-100,100]` axes; malformed input does not change desired state or reset operator-idle. `stop` and `unstop` map to the wire semantics **only** when current auth/readiness permits, as required by `CONTROLLER_SPEC.md`. `help`/`quit` are local UX actions and do not create a wire message. `quit` must terminate safely; it is not a substitute for sending a reliable STOP over a broken connection. Format of diagnostic/display lines is owner-selected; include useful state, peer availability, last telemetry and errors.

### Vehicle Agent process (deferred to M3)

**Historical target heading.** A production Agent with `--backend simulated` now exists; see the [workflow](DEV_WORKFLOW.md#current-baseline-and-commands). The original reservation below is retained for context.

Reserve `build/bin/vctl-vehicle-agent`, runtime `--host`, `--port`, `--id`, and the same `VCTL_PSK_HEX` convention for its configured Vehicle identity. **Backend selection/arguments and the backend↔Agent interface are not locked here**; define them in `VEHICLE_AGENT_SPEC.md` and `HARDWARE_BACKEND_CONTRACT.md` before implementing two backends. The Agent uses VCTL only toward Server, never as its internal ESP32 UART/USB protocol.

### Development fixture identities and secrets

The default **identity names for one-pair tests** are `pair_01`, `controller_01`, `vehicle_01`; the default port is `9000`. The identity is sent canonically as `client_id_field[32]` in the VCTL auth payload; pair ID is **not** transmitted in the normal Controller/Vehicle messages. Each developer should generate locally **two different 32-byte test PSKs**, put their hex values in the Server's local pair file, and give the Controller developer only `controller_01`'s *throwaway test secret* via an appropriate private channel (or independently instantiate their own fake Server with an arbitrary matching test key). No real hardware key or production credential is shared in the repository. A reproducible nonsecret fixture may use deterministic clearly labeled *test-only* credentials on `127.0.0.1`; never reuse them for exposed network or real vehicle.

**Independent work does not require the real Server to be running.** Matching live credentials and VM endpoint configuration are needed only for the scheduled integration run.

## 5. Cross-module dependency checkpoints

| Checkpoint | Member 1 supplies | Member 2 can complete independently | Merge/hand-off condition |
|---|---|---|---|
| Pre-M1 now | Locked VCTL snapshot, shared API headers and `SERVER_SPEC.md` | Controller CLI parser, state machine, monotonic clock/timer scheduling, mock socket/status/result tests | `CONTROLLER_SPEC.md` C03/C05/C06/C09/C13 can be exercised with fakes; no real TCP/server required |
| M1 | Working `encode_frame`/`decode_payload`, `FrameParser`, `UniqueFd`, `TxCursor`, nonblocking socket wrappers; real library build and protocol tests | Controller logic via fakes; later link to common library | Public API stays compatible, `make test-protocol` passes, tests include split/coalesced/EOF/partial TX |
| M2 | Server auth+pair and reviewed shared HMAC helper, if one is provided | Client auth with same canonical ID/HMAC semantics; fake challenge/result tests | Known canonical HMAC test vectors agree before live integration; auth success/failure and peer OFFLINE/ONLINE tested |
| M3 | Server route + receipt barrier + Vehicle Agent/VehicleSafety + backend contract | Controller completes network integration; minimal Simulated Backend once backend interface locked | One-pair E2E, STOP/UNSTOP/timeout/reconnect, telemetry and `last_applied_control_seq` behavior tested |
| M4–M5 | Server multi-pair/backpressure behavior + Agent integration | Multi-instance simulator/world/map, load and negative-test support | 16-pair scenario, pair isolation, slow peer tests and visualizer independence |
| M6 onward | ESP32 serial/hardware implementation | Simulation-vs-physical equivalence tests and ongoing support | Physical safety/serial watchdog evidence, then robustness/demo gates |

A feature can start before its milestone's shared dependencies are implemented by using fakes. **Do not merge mock-only Controller integration as if live TCP/E2E behavior had passed.** Keep mocks/test adapters distinct from production `src/common` public API and document which test uses a fake.

## 6. Fake peers, tests, and observable evidence

Both contributors must be able to test their owned module without waiting for the other's executable:

- **Controller owner:** deterministic fake Server/mock transport, fake monotonic clock, VCTL `AUTH_CHALLENGE`/`AUTH_RESULT`/`PEER_STATUS`/`TELEMETRY`/`UNSTOP_RESULT` scenarios; wrong/late/mismatched result, 50 ms publication, 2000 ms idle STOP, 1000 ms UNSTOP deadline from **full local TX**, partial write, socket failure. Reuse DTO/codec when available. No parallel "test JSON protocol" masquerading as VCTL.
- **Server owner:** scripted fake Controller and fake Vehicle using **actual VCTL frames** once M1 codec works; split/coalesced input, auth invalid/duplicate, role violations, receipt gating 500 ms, TX stall 1000 ms, STOP priority/partial frame, canceled UNSTOP result, Controller/Vehicle reconnect and socket fd reuse. One bad peer must not break unrelated pair traffic.
- **Shared developer:** reference encoded frames, wrong version/length, endian, framing at arbitrary split offsets, FIFO bounding, no-SIGPIPE and EOF cleanup; distinguish compile-only `make api-check` from real runtime test results.

M1 is a transport test gate; M2 is auth/pair; M3 is first live end-to-end; M4 is 16 pairs and bounded concurrency. The independent Controller task can show passing *mock/unit* tests long before M3, but must not claim M3 PASS until live Server + Vehicle Agent + Simulated Backend are integrated.

Each feature PR supplies a short reproducibility report: exact base `main` commit, files changed, Linux compiler/toolchain, commands actually run, observed PASS/FAIL, test IDs from `SERVER_SPEC.md` (`S01`–`S12`) or `CONTROLLER_SPEC.md` (`C01`–`C13`) as appropriate, known limitations, and example run command with **redacted** credentials. State what was **not** tested. Reviewers check that tests are repeatable and no secret/test output was inadvertently committed.

## 7. Mandatory safety and sequencing invariants (not negotiable locally)

- Shared Controller-session command sequence across `CONTROL_STATE`/`STOP`/`UNSTOP`; first command 1, gaps allowed, no wrap; Vehicle-only reconnect does **not** reset a live Controller counter.
- Controller idle from committed valid human input (**not 50 ms control ticks**) defaults to 2000 ms; one `STOP(OPERATOR_IDLE)` where permitted, local desired `(0,0)`, no repeated STOP spam.
- STOP/timeout/offline/reconnect/fault force Vehicle SAFE_LOCKED; explicit UNSTOP plus a **new user-entered** control are necessary before movement; successful `UNSTOP_RESULT` alone never actuates. Backend fault rejects UNSTOP.
- Controller `UNSTOP_RESULT` wait is 1000 ms starting **after entire UNSTOP frame was locally sent**; timeout closes that Controller TCP session and requires fresh auth + deliberate UNSTOP. Never apply canceled/late OK.
- Server controls pair authorization/readiness. No Controller-to-Vehicle direct socket. Receipt `CONTROL_RECEIVED` is Agent network-layer validation, not backend acceptance; one outstanding normal control receipt plus latest pending snapshot.
- Do not splice partial TCP frames. Required events are non-coalescible, event queue bounded (16), normal control/telemetry snapshot coalescing is allowed only as defined by v0.4. Server receipt deadline 500 ms from *full send*, TX-stall 1000 ms is *no progress*; Vehicle freshness timeout 250 ms with otherwise healthy TCP stays connected.
- A delayed UNSTOP across backend fault recovery remains a documented v0.4 residual risk (no rearm token/sender timestamp); do not silently claim production functional safety.

## 8. Change control and when a conversation is necessary

**No cross-owner coordination is normally required** for implementation-internal functions/classes, console colors/formatting, test helper structure, and private refactors that preserve public API, CLI/config contract, wire semantics, observable behavior and existing acceptance tests.

**One small change-request PR + review by both is required** for edits to `include/vctl/*.hpp`, `docs/PROTOCOL_SPEC_v0.4.md`, `docs/SHARED_API_CONTRACT.md`, this file, shared executable flags/paths, credential-file format, or the meaning of a shared status/error. If a change is protocol-level, update the originating Project Workspace source of truth first. Record lasting integration decisions in the shared repository.

**Before backend work**: review and merge `docs/VEHICLE_AGENT_SPEC.md` and `docs/HARDWARE_BACKEND_CONTRACT.md`. Both Simulated Backend and ESP32 Backend must honor *one* Agent-facing C++ backend contract; the ESP32 UART/USB byte protocol is a **separate** internal contract, not a use of VCTL over TCP. The map/visualizer only reads simulation snapshots and does not own vehicle state/safety.

## 9. Acceptance checklist for this contract

- [ ] Document reviewed and merged into code repository `main` without modifying VCTL v0.4 or shared API declarations.
- [ ] Both contributors base new feature branches on that `main` and know the module they own.
- [ ] Member 2 acknowledges `CONTROLLER_SPEC.md`, this contract and the shared headers as implementation requirements.
- [ ] Member 1 begins M1 `feature/transport-core`; Member 2 begins independent Controller state/timer/mock work on `feature/controller-cli`.
- [ ] No M1/M2/M3 runtime gate is marked PASS merely because this document was merged or `make api-check` compiled.
- [ ] Project Workspace is updated with the **two-repository arrangement, new team ownership, active M1 status, and a pointer to this code-repo contract**. Its generated contexts are then regenerated. Do not copy this Git patch to the other repository or edit generated bundles manually.

**Next planned integration gate:** M1 shared Protocol/Transport implementation and tests; first two-person live integration follows after M2 auth and M3 Vehicle Agent/Simulated Backend are available.
