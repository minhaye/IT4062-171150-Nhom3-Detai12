# Vehicle Agent specification — I-02 review proposal

**Original I-02 status: PROPOSED, NOT APPROVED FOR IMPLEMENTATION.** Base:
`b250fc0a880f27b655855b0a95718aa856d3220c`. Owner: Member 1; backend
interface and integration review: both members. The original proposal
does not implement an Agent, change VehicleSafety, or claim runtime/E2E PASS.

**Current navigation:** The I-03 sections below record scoped implementation; the
[workflow](DEV_WORKFLOW.md#current-baseline-and-commands) describes the production
logical Agent and [HW01](HW01_ASYNC_CANDIDATE.md) describes subsequent software
readiness behavior. The [responsibility register](DEVELOPMENT_ROADMAP.md#responsibility-register)
tracks the pending allocation; earlier authorizations retain their original scope.
**I-02-R1 revision:** clarifies per-frame backend progress and confirmed-SAFE
rearming for initial simulation only; all recommendations still require both
owners' approval.

### I-03A scoped implementation authorization

**Dev1 project-owner decision:** Dev1 authorizes independent implementation of
the **I-03A networking/authentication subset**, recorded against merged base
`c4f434f7231417f5165160ca059c8b096e2ed1d9`. Dev2 approval is **not a prerequisite**
for this scoped implementation. The earlier joint-approval attribution was
inaccurate and is withdrawn; no Dev2 approval is asserted.

This is a development-coordination workflow decision limited to reusable Linux
TCP/connect, shared VCTL framing, Vehicle-side HMAC authentication, peer lifecycle
observation and their tests. It includes the local connect/auth defaults
(5000/7000 ms) and Agent-local OpenSSL adapter. It does not change VCTL v0.4,
public shared APIs, component ownership or the approved technical architecture,
and does not waive review/change control for changes outside I-03A.

I-03A supplies a separately named **network/auth test harness**, not the future
`build/bin/vctl-vehicle-agent` or a working `--backend simulated` runtime. The
harness uses `--host`, `--port`, `--id`, timeout flags and `VCTL_PSK_HEX`; it
closes on application traffic rather than generating receipts, status, results
or telemetry. Reconnect may be driven explicitly through the reusable component;
automatic runtime retry/backoff remains deferred. ONLINE is observed readiness,
never movement authorization. No VehicleSafety/backend integration is approved.

The overall proposal status, §9 gate and backend approval checklist remain in
force outside this subset. R1–R4, backend signatures/implementations, safety
integration, public VCTL interfaces and wire changes are **not authorized by this
decision**. Backend/safety decisions remain pending, including the proposed
future reconnect/backoff runtime. This is not whole-contract approval or E2E proof.

I-03A implementation boundary: `src/vehicle/agent_network.*` owns one nonblocking
socket, shared parser/cursor, phase, connect/auth/TX-progress deadlines and local
connection/peer-lifecycle incarnations. Its synchronous nonthrowing observer
receives communication-only events; it must not re-enter/mutate the client or
block. Authentication has exactly one outgoing frame, so the TX inventory is
bounded to one AUTH_RESPONSE with no application FIFO. Explicit reconnect clears
all old RX/TX/auth/lifecycle state. Startup resolution selects the first usable
IPv4/IPv6 address once (no address failover; DNS itself is outside the bounded
connect deadline). Keepalive follows VCTL §21. Socket work is bounded to four
calls/direction and 1024 bytes/RX call; deadlines are rechecked between callbacks.
Any Server ERROR is validated/reported and closes this subset because it has no
outgoing application transactions to repair. Future integration must supply the
existing safety/backend semantics before removing the fail-closed boundary.

#### I-03A interface and integration notes for Dev2

The implemented internal interface is `src/vehicle/agent_network.hpp` in
`vctl::vehicle`; it is **not** a new public `include/vctl/` API or a backend API.
Controller development continues to use the existing shared VCTL DTOs/codec.

| Interface | Caller obligation / meaning |
|---|---|
| `NetworkConfig` | Owns host, port, client ID and positive connect/auth durations; defaults are 127.0.0.1:9000 and 5000/7000 ms. |
| `AgentNetwork(config, observer)` | Noncopyable socket owner; observer must outlive the client. Use one owning event-loop thread. |
| `prepare()` | Validate environment PSK/ID/config, resolve once before a live loop. Returns false on startup failure. DNS is synchronous and outside connect timing. |
| `connect()` | Begin a fresh nonblocking TCP incarnation after prepare, only while disconnected. False means no live connection was started/retained; inspect phase/failure/events. Never resumes an old auth session. |
| `poll_once(max_wait_ms)` | One bounded turn; nonnegative caller wait cap is shortened by internal deadlines. Caller must account for any future outer-loop deadlines. |
| `disconnect()` | Retire connection immediately and emit Requested disconnect; does not invoke VehicleSafety or a backend. Destruction closes silently, without an observer callback. |
| `phase()`, `failure()`, `incarnation()`, `authenticated()` | Communication diagnostics only. `authenticated()` is true in AuthenticatedWaiting or PeerOnline, neither grants actuation permission. |
| `NetworkObserver::observe(const NetworkEvent&) noexcept` | Prompt, nonblocking, non-reentrant synchronous observation; do not call back into/mutate the client or retain the borrowed event reference. Copy bounded value data if needed. |

`NetworkEvent` carries kind, connection incarnation, peer lifecycle, current phase,
failure and raw code/reason. Connected/Challenge/ResponseSent/Authenticated expose
handshake progress. PeerStatus uses code=peer_state and reason=wire reason;
ServerError uses code=error_code and reason=related_message_type. Disconnected
uses failure for local classification and code for an auth rejection, when any.
Other event code/reason fields default to zero. Peer lifecycle begins at zero,
increments on first ONLINE or OFFLINE→ONLINE, and is unchanged on repeated ONLINE;
it resets on TCP retirement/reconnect, so correlate it with connection incarnation.
No fd, pair selector, movement authority or Controller command counter is exposed.

The configured Server assigns identity role/pair; the client sends no role/pair
flag. Use a Vehicle identity and its own PSK from an external owner-only DIC-1
pair file. AUTH_RESULT(OK) precedes PEER_STATUS; initial OFFLINE may precede ONLINE
even when the peer is present. Neither proves motion readiness. There is no
application TX or control handler in I-03A: routed control, STOP or UNSTOP closes
the connection, with no receipt/result/status/telemetry. A real Controller must
not expect application E2E from this harness. Any future safety/backend integration
requires its own authorization; the pending backend contract is not made usable
by this networking interface. Retry/backoff is caller-owned and not implemented
by the harness; credential rejection must not be retried automatically.

Build dependencies, exact test commands and the implemented harness flags are in
[Development workflow — I-03A](DEV_WORKFLOW.md#i-03a-networkauth-procedures-for-dev2).

### I-03B scoped implementation authorization and current integration

**Dev1 project-owner decision:** the I-03B task authorizes independent application/
safety integration against merged I-03A base
`2848413b6ebf6b17302f3f84e9172d6d340d7c20` (PR #12). Dev2 approval is **not an
implementation prerequisite**, and no joint/Dev2 approval is asserted. This
decision extends the earlier I-03A scope only for the task described here; the
historical proposal/checklists elsewhere in these documents are not evidence of
whole-contract approval. VCTL v0.4, public headers, VehicleSafety, DIC-1 executable
names/CLI, Server and Controller behavior remain unchanged.

The implemented chain is `AgentNetwork → NetworkApplication → AgentApplication
→ VehicleSafety → VehicleHardwareInterface`. The last interface's exact §2 backend
declarations are now in `src/backends/vehicle_hardware_interface.hpp`. This task
implements **no production backend or production vehicle executable**. The only
backend implementation is `tests/fake_vehicle_backend.hpp`, a deterministic
test fixture, not Member 2's Simulated Backend or a physics/vehicle model.

#### Internal interfaces and ownership

- `AgentNetwork(config, observer, application=nullptr)` preserves I-03A behavior
  without the optional borrowed `NetworkApplication*`. The application and
  observer must outlive the network; neither may re-enter it. Its diagnostic
  observer is unchanged. Network alone owns fd/parser/auth/current TX frame.
- `NetworkApplication` callbacks are synchronous/noexcept on that owner thread:
  `network_event`, `dispatch`, `check_time`, `service`, `next_deadline`,
  `take_required`, `healthy`. They update application-owned state only. Network
  pulls an owned required message **after** dispatch returns, encodes it through
  the shared codec and retains partial TX. There is no socket mutation through
  an application callback. Parser retirement defers `reset()` until `feed()`
  returns; remaining callbacks in that chunk see Disconnected and do nothing.
- Construct `AgentApplication(unique_ptr<VehicleHardwareInterface>)` before the
  network. It owns one process-lifetime unchanged VehicleSafety and exactly one
  backend incarnation, initializes it, requests startup SAFE and does a bounded
  service turn. No hot replacement or external backend callback delivery exists.
  Backend events come only from that owned instance's `take_event()`; shutdown/
  destruction drains that instance, never transfers its events to a new object.
- Application owns a fixed 16-message required FIFO, excluding the network's
  one current frame. No telemetry slot/publication exists in I-03B. `take_required`
  is network-owner-only, not a second consumer API. Read-only `safety`, `last_fault`
  and `queued_events` provide diagnostics, not mutation/arming authority.
- Application destructor makes one bounded SAFE/service attempt then backend
  shutdown; this is not a hardware-neutral confirmation guarantee. Production
  signal/retry/backoff/shutdown runtime remains a later task. Network destruction
  stays silent to its observer but notifies its still-live application of loss.

#### Safety and scheduling decisions (Dev1-scoped, not joint approval)

I-03B uses R1(a), R2(a) and R4 from the companion contract for the initial fast
backend integration boundary. R3 telemetry publication is deferred entirely.
Normal backend calls and events must be bounded/nonblocking; no callback may
throw, wait for an ACK or call back into AgentNetwork/VehicleSafety.

1. Network decodes exact payload lengths, authenticates, validates peer enums and
   restricts application direction. Application rejects inactive-peer controls/
   UNSTOP/Controller STOP; only authenticated Server `(STOP seq=0, reason=2)` is
   allowed while waiting. VehicleSafety alone validates shared command sequence,
   axes and STOP variants. Zero UNSTOP is invalid; positive stale UNSTOP gets its
   actual correlated core negative. Invalid input closes locally/SAFE without an
   unauthorized receipt; Agent never fabricates Server ERROR.
2. Control performs a pre-dispatch backend turn and core call, enqueues exactly
   one receipt before submission, forwards only the exact returned command, then
   performs one post-control turn **inside the callback**, before another frame
   from the same TCP chunk. Queued/receipt/UNSTOP OK never advances applied seq.
   Only an exact current Accepted with matching token/axes and coherent backend
   snapshot/current SAFE fence calls `backend_accepted`. Unresolved previous
   candidate at the next eligible control fails safe rather than replacing it.
3. STOP has no pre-dispatch normal backend service: core locks, adapter drops its
   candidate and requests a new SAFE fence immediately, even for duplicate/stale
   positive STOP or unchanged status. It neither drops prior required receipts/
   results nor splices a partial frame; Server's receipt barrier is untouched.
4. UNSTOP gets one bounded pre-turn and checks possible **new** arming against a
   consumed latest SafeApplied and ready/healthy/known neutral coherent snapshot.
   Missing confirmation in an already-ready backend is the documented integration
   fault: core backend_fault → unready → new backend SAFE → core unstop **once** →
   actual result. Initially unready remains NOT_READY; already-armed healthy
   remains INVALID_STATE; core alone chooses STALE_SEQUENCE. No delayed replay,
   rewritten OK or additional arm/sequence state machine exists.
5. Adapter retains only candidate/current accepted token metadata and a retired
   epoch watermark learned from actual commands, never guesses core epoch.
   Retired queued acceptance cannot restore correlation. If an old acceptance
   describes a **newly active stale backend setpoint**, or a live event/snapshot
   is inconsistent, it faults and requests SAFE instead of silently ignoring
   actual backend truth. Unknown/runtime-unready snapshot likewise faults.
6. Every ONLINE episode, OFFLINE, own transport loss, STOP, freshness expiry and
   backend fault locks/fences through existing core methods and requests backend
   SAFE. Genuine backend recovery needs Recovered plus confirmed neutral readiness,
   preserves the reason and never arms. One core persists across reconnect; no
   seq=1 rule is introduced. TCP retirement clears all application TX; peer
   OFFLINE alone retains already-generated ordered receipts/results for Server
   correlation/cancellation. Current status is emitted on activation and each
   mode/reason change while active, never just on authentication.
7. The 250 ms monotonic watchdog is checked before each semantic action and each
   acceptance, including inside coalesced parsing. Its nearest deadline caps
   poll alongside network/backend deadlines. Timeout requests SAFE but retains
   healthy TCP. Each backend turn is one service call plus at most 16 regular
   events and one reserved fault; each control has at most two turns, UNSTOP one,
   STOP none before fencing. Socket limits remain four calls/direction, 1024
   bytes/RX call. Outer poll turns service backend before and after I/O (also
   while disconnected when explicitly polled). Overflow fails locally/SAFE;
   required FIFO is causal, non-coalescible, partial-frame safe. TX stall remains
   1000 ms without positive progress, not an absolute frame-age bound.
   Already-expired network deadlines are checked before backend progress, so a
   still-fresh pending command cannot be accepted on a TX-stalled retired session.

Build and reproducible test commands are in [Development workflow — I-03B](DEV_WORKFLOW.md#i-03b-applicationsafety-integration).
Tests use serialized VCTL and production state transitions. The live smoke is
canonical Server + actual integrated Agent + test-only C++ backend + Python
**mock Controller**, not a complete real Controller/Simulated Backend E2E system.

#### Remaining collaboration and physical-backend limitations

Member 2 still implements the genuine Simulated Backend through the exact internal
interface, including immediate logical neutral on SAFE, asynchronous events,
coherent snapshots, capacity/fault/recovery ordering and bounded next deadlines.
The fake must not become a production backend/factory or `--backend simulated`.
Periodic TELEMETRY, real Controller integration and production Agent runtime are
deferred. For physical hardware, R1 delayed/superseded ACK design, non-faulting
pending-SAFE rearm/reason preservation, unknown-state telemetry, serial bytes,
ACK deadlines, device reset/watchdog and physical shutdown confirmation remain
unresolved. This conservative path faults on missing fast-backend confirmation;
it does not claim general delayed-hardware support. VCTL still lacks sender-age/
rearm token proof for a delayed UNSTOP arriving after recovery; a successful arm
never actuates without a later fresh control and matching acceptance.

### I-03C scoped runtime and telemetry implementation

**Dev1 independently authorizes I-03C** against merged I-03A/I-03B base
`032e7812eb2a9a28d921ed9f7cb01107ae7c2d87`. Dev2 approval is not a prerequisite;
no Dev2/joint approval is asserted. This section records implemented scope, not
whole-proposal approval or production backend/E2E readiness. Historical I-03A/B
deferred-work descriptions above describe those tasks at their recorded bases.
Wire, public headers, backend interface, VehicleSafety and Server are unchanged.

#### Composition, ownership and lifecycle

`src/vehicle/agent_runtime.*` is the production composition root: config → owned
`AgentApplication` (one unchanged process-lifetime VehicleSafety + unique backend)
→ `AgentNetwork` (borrowed application/observer). Network is destroyed before the
application/backend; the external observer must outlive the runtime. Only the
network owns TCP fd/parser/TxCursor; callbacks remain synchronous/noexcept,
nonblocking and non-reentrant. No second dispatcher, thread, socket protocol,
backend interface or safety state machine is introduced.

`start()` prepares credentials/resolves once outside live control, then connects.
`step(max_wait_ms=100)` drives bounded existing network/backend work with nearest
monotonic deadlines, including 100 ms telemetry and independent 250 ms freshness.
I-03B per-frame ordering, four I/O calls/direction (1024 RX bytes/call), and
16 regular backend events + reserved fault per turn are preserved. No live DNS,
blocking backend operation or sleep-based control loop is introduced.

Transport/connect/auth-timeout/EOF/poll/TX-stall failures retry at a fixed bounded
interval, default 1000 ms; 0 disables retries. Configuration/auth rejection exits
2 without credential retries. Protocol/resource/unknown-truth failures are terminal
(exit 1). Backend SAFE progress continues during disconnected backoff; no stale
RX/TX, telemetry, commands or armed state is restored. A new connection is a fresh
auth incarnation, not a resumed session. One safety core/backend instance persists.

SIGINT/SIGTERM request shutdown on the owner thread. Runtime closes TCP, locks,
requests a Shutdown SAFE fence, services bounded backend progress until confirmed
neutral or 1000 ms, then invokes backend shutdown once. Clean requested shutdown
returns 0 only with confirmed neutral; timeout returns 1. Destructor fallback makes
one bounded attempt and cleanup, not a physical-stop guarantee. Backend methods
must themselves remain bounded; no process/kernel/device failure guarantee exists.

#### Executable and backend boundary

`make vehicle` builds `build/bin/vctl-vehicle-agent`. Required: canonical `--id`,
explicit `--backend simulated`, and private environment `VCTL_PSK_HEX` (64 hex
digits). Defaults: `--host 127.0.0.1`, `--port 9000`, `--connect-timeout-ms 5000`,
`--auth-timeout-ms 7000`, `--reconnect-ms 1000`. Timeouts are positive signed-int
milliseconds; reconnect may be 0; port is 1..65535. Duplicate recognized flags use
the last value. Unknown flags/selectors, missing values, invalid ID/ranges/secrets
exit 2 without DNS/connect. No secrets as arguments/diagnostics or new config file.

**No production backend exists.** `simulated` is a recognized reserved selector,
NOT operational. After valid configuration the production factory refuses startup
with a non-secret diagnostic and exit 1, before DNS/socket/backend creation.
`esp32`/`fake` are not supported selectors. This is fail-closed behavior, not
evidence of a complete operational production Vehicle Agent executable.

`tests/vehicle_runtime_harness.cpp` separately injects the existing I-03B
`tests/fake_vehicle_backend.hpp` into **the actual AgentRuntime**, builds only as
`build/tests/vehicle-runtime-harness`, and labels itself TEST ONLY. It reuses the
config parser, with fixed 20 s observation/10 ms step caps in test source, not
production flags. The production target never links tests.

For Dev2: implement genuine simulation against the exact unchanged
`src/backends/vehicle_hardware_interface.hpp`, then integrate its factory at
`production_backend()` in `src/vehicle/main.cpp` and the root Makefile. Never
substitute the fake or modify Server/VCTL. Honor initialization, latest-fence
SafeApplied-before-Ready/Recovered, bounded service/events/deadlines, actual
Accepted token/axes, immediate logical SAFE with event confirmation, fault latch
and coherent known snapshots. Backend resources remain exclusively backend-owned.
Review that dependent integration before merge; I-03C is not Dev2's approval.

#### Telemetry truth, cadence and TX ownership

I-03C implements initial fast-backend R3(a), including §6's bounded exceptional
unknown-snapshot fault/SAFE/retirement path. Delayed physical R3(b)/(c) remains
unresolved/unclaimed. No shared declaration or wire semantics changes.

- First sampling deadline is ONLINE + 100 ms; repeated ONLINE does not reset it.
  Sample at due 100 ms boundaries after a bounded backend turn. Skip missed ticks
  arithmetically, do not burst. Pause normal telemetry while application-OFFLINE.
- Shared Telemetry/codec: `u32 telemetry_seq`, `u32 last_applied_control_seq`,
  `i16 applied_throttle`, `i16 applied_steering`, exact 12-byte big-endian payload.
  Axes come from a coherent backend snapshot; correlation only from existing
  VehicleSafety acceptance semantics. Queued/requested/receipted control and
  UNSTOP OK never advance it. No physical/sensor/world fields are added.
- Active truth requires consumed current Accepted token/axes, matching latest
  SAFE fence and core correlation/mode. Neutral truth requires consumed latest
  SafeApplied, known zero axes, no active token and no pending SAFE. Faulted but
  genuinely confirmed neutral can be published. Old pre-SAFE snapshots cannot
  prove current neutral; optimistic core zero getters are never the source.
- Every SAFE fence discards unsent telemetry. STOP/SAFE preserves accepted control
  correlation but publishes zero axes only after genuine neutral confirmation.
  Fault/recovery never fabricates truth or arms/replays controls. Unknown or
  inconsistent truth faults/requests SAFE; allow only one further bounded SAFE
  turn at sampling. If truth remains unavailable, discard unsent telemetry and
  retire TCP. A previously started valid frame completes or TCP closes.
- Counter belongs to Vehicle authentication, not Controller lifecycle. First
  **wire** sequence is 1. Until its first byte is transmitted, replacements update
  payload truth but retain reserved 1 (Server requires first received 1).
  Thereafter sampled replacements may consume sequence values/gaps. Never 0 or
  wrap; exhaustion fails closed at the next allocation and retires TCP. New
  Vehicle auth resets to 1; Controller replacement does not. Old samples retire
  on OFFLINE/TCP loss, with fresh sampling only after activation.
- Application owns one latest pending unsent snapshot. Network may encode its
  borrowed value at offset 0: the same logical snapshot, not another unsent FIFO.
  `telemetry_started(seq)` transfers ownership on first positive TX. A started
  cursor can coexist with one newer pending sample. Each selection rechecks the
  latest slot, drops stale zero-byte selection, and pulls required FIFO first.
  Partial telemetry never splices or yields mid-frame.
- Required FIFO remains 16 excluding current/telemetry; receipt/result/status
  causal ordering is unchanged. Replacing zero-byte telemetry or yielding to a
  required event does NOT reset the 1000 ms no-positive-progress origin. Positive
  TX resets it. Telemetry never refreshes control freshness/operator activity.

Build/tests and evidence boundaries:
[Development workflow — I-03C](DEV_WORKFLOW.md#i-03c-runtime-and-telemetry).
Real-Server smoke uses production Server/runtime/network/application/safety,
test-only C++ Fake Backend and Python mock Controller in both connection orders;
not full real Controller + production Simulated Backend E2E or hardware proof.

### I-03D production simulated backend integration

Dev1 independently authorizes the minimal production backend foundation against
merged base `9c8094e9aa2e3dfcac4b9b0dbf0e87034c6a0ce1`. This scoped ownership
adjustment asserts **no Dev2/joint approval**. Historical I-03A/B/C descriptions
above retain their original task boundaries; current `--backend simulated` is now
operational, not I-03C's unavailable-backend refusal.

`src/backends/simulated_backend.{hpp,cpp}` implements the unchanged internal
VehicleHardwareInterface. The factory `production_backend()` in
`src/vehicle/main.cpp` constructs it after successful existing CLI/environment
validation; unique ownership flows unchanged through AgentRuntime/AgentApplication.
No test backend is linked into the production executable. All existing flags,
defaults, TCP/HMAC, lifecycle, per-frame bounded backend turns, required-event TX,
250 ms freshness, 100 ms confirmed telemetry and unchanged VehicleSafety remain.
Unsupported selectors including `esp32`/`fake` still fail configuration (exit2).
Existing preparation failures, including DNS failure, also remain exit2.

Startup SAFE establishes actual logical neutral and service emits SafeApplied
before Ready. Submission only admits bounded work; next-turn Accepted contains
the exact sequence/epoch/axes and matches the authoritative applied snapshot.
SAFE immediately neutralizes and fences all old commands, but UNSTOP still needs
the consumed latest SafeApplied and coherent confirmed neutral readiness. Neither
initialization, reconnect, fault recovery nor UNSTOP applies a normal setpoint.
Fault/overflow inhibits acceptance; recovery verifies neutral/readiness in a
separate turn, without command replay. See [implementation guarantees and Dev2
extension boundary](HARDWARE_BACKEND_CONTRACT.md#i-03d-minimal-production-implementation-interface-unchanged).

The composition root emits nonsecret change-driven logical-state and network
diagnostics, including applied correlation, arm/mode/reason, ready/faulted/known,
SAFE pending, axes and confirmed fence. These are read-only observations, not
backend callbacks, additional telemetry or an independent safety/sequence machine.
Live diagnostics use an owned nonblocking stderr description and one fixed-buffer
write per line, without retries/queues; slow or unavailable diagnostic sinks may
drop lines but cannot wait in the safety loop. Startup failure text remains stderr.
Live diagnostics are disabled for regular files/arbitrary devices (O_NONBLOCK
cannot bound disk writes); use a pipe/terminal, with an external logger if needed.
Clean SIGTERM/SIGINT still requires the runtime's bounded confirmed-SAFE shutdown.

New deterministic tests use the production backend, actual runtime/application/
safety/parser and existing linker-only clock/I/O seams. A test-only forwarding
delivery impairment exercises missing/stale SafeApplied and delayed delivery of
one genuine pre-SAFE Accepted without duplicating backend logic. Real TCP tests
launch the actual production Agent and canonical Server in
both connection orders, with temporary credentials and a Python **mock Controller**.
They cover correlation/acceptance/telemetry, STOP, timeout, Controller disconnect,
Server loss/retry, Vehicle-only replacement/continued Controller sequence and no
stale replay. This is the I-03D production-backend gate, **not real Controller CLI
E2E**, simulation physics or hardware evidence. Build/run/test procedures are in
[Development workflow — I-03D](DEV_WORKFLOW.md#i-03d-production-logical-simulated-backend).

## 1. Authority, scope and responsibility boundary

Read [VCTL v0.4](PROTOCOL_SPEC_v0.4.md), [shared API contract](SHARED_API_CONTRACT.md)
and `include/vctl/{protocol,frame_parser,transport}.hpp`, then the
[Server](SERVER_SPEC.md), [Controller](CONTROLLER_SPEC.md) and
[DIC-1](DEVELOPMENT_INTEGRATION_CONTRACT.md) contracts. Those authorities remain
locked; this proposal fills their deferred Agent/backend design gate, not their
wire definitions. The companion [backend contract](HARDWARE_BACKEND_CONTRACT.md)
defines one proposed C++ interface, with explicit approval blockers in §8.

The first integration is one **real** Controller CLI, canonical `vctl-server`,
Linux Agent and in-process Simulated Backend over real Controller/Server/Agent
TCP connections. A Python Vehicle mock or direct call to `backend_accepted`
is not this integration. At I-01, the Agent/backend were absent and the
unmerged Controller branch failed the strict build. These observations are
historical, not current availability or tests run by I-02.
There is **one Vehicle Agent executable for both backend kinds**. Selection is
local to that Agent; Server is entirely backend-agnostic. Per-frame scheduling
below introduces no backend-specific network messages, fields or routing.

| Owner | Responsibility | Not its authority |
|---|---|---|
| Controller / Member 2 | Human intent, deliberate UNSTOP, new post-OK input, 50 ms publication, shared command counter, idle STOP | Backend acceptance or local Vehicle SAFE |
| Server / Member 1 | Authentication/identity/pair readiness, routing, receipt barrier and UNSTOP origin-generation correlation | VehicleSafety, actuator acceptance, telemetry fabrication |
| Agent / Member 1 | Client TCP/auth, validation, existing VehicleSafety, immediate receipts, backend adapter, status/telemetry, deadlines and cleanup | Choosing another pair, changing wire/shared APIs |
| Backend / Sim: Member 2; physical: Member 1 | Logical setpoint acceptance, SAFE attempt/confirmation, device progress/faults, bounded resources | Network receipts, Controller sequence allocation, automatic rearming |

Three different milestones must remain observable:
**validated network receipt → backend active-setpoint acceptance → physical
motion (not proven here)**. Even wire CONTROLLED is not measured motion.

## 2. Proposed executable and configuration

DIC-1 names are preserved. Future target `make vehicle` builds
`build/bin/vctl-vehicle-agent`; neither target nor source is added in I-02.

```text
build/bin/vctl-vehicle-agent --host <HOST> --port <PORT> --id <VEHICLE_ID> \
  --backend simulated [--connect-timeout-ms <N>] [--auth-timeout-ms <N>] \
  [--reconnect-ms <N>]
```

- `--host` defaults to `127.0.0.1`, `--port` to `9000` (decimal 1..65535);
  `--id` and explicit `--backend simulated` are required. ID uses the existing
  canonical encoding. No pair/role flag is sent; Server configuration selects them.
- Only initial selector `simulated` is supported. Unknown selectors/flags,
  missing values, invalid numbers/IDs fail before connection (exit 2).
  `esp32` is reserved design scope, not a pretend working CLI option.
- `VCTL_PSK_HEX`: required 64 hex digits decoded to 32 bytes before connecting,
  per DIC-1. No PSK argument, credential file in Git, secret dump or auth hex log.
  No additional config file for the first gate. Logs may show identity,
  connection incarnation, sequence/epoch, SAFE request IDs and nonsecret faults.
- Proposed local defaults: connect timeout 5000 ms; auth timeout 7000 ms from
  successful TCP establishment through AUTH_RESULT; reconnect interval 1000 ms.
  Positive timeouts; reconnect 0 disables retry. These are reviewable local
  defaults, **not new VCTL timers**. Retry transport failures at bounded rate;
  auth rejection/configuration failure exits 2 rather than retrying credentials.
- Resolve host before enabling the network loop; resolution never delays a
  live control watchdog. Resolve once for this minimal runtime. Backend starts
  locked/neutral before connection. Exit 1 for unrecoverable runtime/backend
  failure; clean requested shutdown exits 0 only after bounded SAFE/shutdown
  processing (no physical-stop guarantee on process/kernel failure).

Illustrative future launch (not a command executed in I-02):

```sh
# Supply VCTL_PSK_HEX privately through the environment; do not echo it.
build/bin/vctl-vehicle-agent --host 127.0.0.1 --port 9000 \
  --id vehicle_01 --backend simulated
```

## 3. TCP, authentication and event loop

Use Linux/C++17 and one nonblocking `poll()` owner thread. No blocking terminal
input, DNS, socket send-all, backend wait, sleep, serial transaction or unbounded
callback work in the live loop. Connect on a nonblocking socket, handle
`EINPROGRESS`, and verify `SO_ERROR` on readiness within the connect deadline.
One `UniqueFd` owns the socket. Attach a monotonically increasing local TCP
incarnation to readiness/deadlines; raw reused fd numbers are not identities.

Connection phases: DISCONNECTED → CONNECTING → WAIT_CHALLENGE →
WAIT_AUTH_RESULT → AUTHENTICATED_WAITING → PAIR_ACTIVE. Failure retires all
connection-local RX/TX/auth data; reconnect establishes a new incarnation.

1. Wait for exactly one valid `AuthChallenge`. Build canonical 32-byte ID and
   HMAC-SHA256 over `nonce[32] || client_id_field[32]` using decoded PSK;
   enqueue `AuthResponse`. Never send secret text/raw PSK. Use OpenSSL, not
   a private crypto algorithm. Existing helpers in `src/server/auth/auth.*`
   provide reference semantics/test vectors but are **Server-private**, not
   an approved shared auth API. A small Agent-local OpenSSL adapter or later
   separately approved helper extraction needs owner review; no public-header
   move is implied here.
2. Only `AuthResult{0}` authenticates; peer availability is still unknown/offline.
   Failure/invalid auth ordering or local auth expiry closes safely. AUTH_RESULT
   must precede PEER_STATUS. Server's independent 5000 ms timer starts after
   full challenge TX, not at the Agent's 7000 ms timer origin.
3. Keepalive baseline is VCTL §21: enabled, idle 5 s, interval 2 s, count 3.
   This never substitutes for the 250 ms control watchdog.

Consume **existing** `Message`, `encode_frame`, `decode_payload`,
`FrameParser::feed`, `recv_some`, `send_some`, `UniqueFd`, `TxCursor`.
No raw-struct serialization or private wire model. Parser is per TCP connection;
callback is synchronous, prompt, nonthrowing. It handles arbitrary TCP splits
and coalescing, not semantic authorization. `finish_on_eof()` detects truncation;
never resynchronize bad magic/version/oversize by scanning/resetting a live stream.

Bound RX bytes/frames/syscalls and backend/TX work per turn; initial proposed
budget is at most 4 socket calls per direction and 1024 RX bytes per call, with
timer checks between frame dispatches. These are implementation choices to test,
not protocol constants. A callback after fatal retirement must do nothing even
if `feed()` still emits further frames from that bounded chunk. No decoded-frame
FIFO is needed. Backend service/event draining is also bounded (contract §4).
The inter-frame turns in §5 run inside the synchronous dispatch path, not only
after `FrameParser::feed()` returns; multiple callbacks from one TCP chunk must
not bypass them. Bound the input chunk and the work per callback together.

Use `steady_clock` and nearest actual deadline for connect/auth, active control
freshness, TX progress, backend progress and 100 ms telemetry. Recheck time
before each semantic action and backend acceptance, and after bounded I/O work;
continuous readability must not starve timers. `WouldBlock` waits for readiness;
`Interrupted` consumes a bounded attempt. `Closed`, fatal error, POLLNVAL or
definitive HUP/ERR invokes transport-loss SAFE before further normal dispatch.
Do not actuate buffered controls after definitive loss is known. Broken writes
must not raise process-wide SIGPIPE (`send_some` already uses MSG_NOSIGNAL).

## 4. Peer lifecycle and sequence observation

- Initial OFFLINE means authenticated waiting, not permission to control.
  `PEER_STATUS(ONLINE)` means application-active, including Server receipt-barrier
  retirement rules. On the first ONLINE or OFFLINE→ONLINE, call
  `VehicleSafety::peer_online()`, issue a fresh backend SAFE fence, and emit one
  **fresh current** status; do not infer movement. Repeated ONLINE must not
  reset sequence/correlation or arm.
- OFFLINE calls `peer_offline()` and immediately requests backend SAFE; discard
  backend latest-pending normal control and unsent telemetry, pause periodic
  telemetry, retain meaningful SAFE reasons from the existing core. No offline
  control queue/replay. Preserve already-partial TX framing or close the socket.
- Core observes one greatest positive command sequence shared across control,
  STOP and UNSTOP. Agent validates auth/direction/values first, then delegates
  sequence/safety decisions; do not introduce a competing seq=1 requirement.
  Server authoritatively checks first Controller command=1. A Vehicle-only
  reconnect may first see continued seq 53; it must accept that observation.
- A genuine observed OFFLINE→ONLINE Controller boundary resets core observation
  and `last_applied_control_seq` to 0 via `peer_online()`. Backend old work must
  already be fenced by SAFE. A live Controller counter does not restart on
  Vehicle-only reconnect. TCP reconnect starts Agent telemetry sequence at 1;
  a Controller-only boundary does **not** reset that Vehicle-session counter.
- Prefer one VehicleSafety object for the Agent process lifetime, including
  `transport_lost()` across reconnect, so epoch does not restart accidentally.
  Reconstruct it only after destroying/draining the backend incarnation; never
  accept an old callback whose `(sequence, epoch)` happens to match a new object.

## 5. Incoming commands and existing safety core

Follow VCTL §24 order: framing, known type/exact length, phase, direction,
enums/values, sequence, peer availability, safety/backend state. Accept only
Server-auth-flow messages before auth; afterward expect PeerStatus, ControlState,
Stop, Unstop and Server Error. Validate all raw u8 codes; codec does not do this.
Agent trusts routed identity only on its configured Server connection. A shutdown
STOP exception is valid only on that Server-origin path as `(seq=0, reason=2)`;
a reason byte by itself never authenticates a client.

Proposed client rejection policy: malformed framing/EOF, illegal Server direction,
bad enum/range, stale ordinary control or impossible lifecycle from Server →
local diagnostic, immediate SAFE and close; no receipt and no freshness refresh.
Do **not** send a new Agent-origin generic ERROR (matrix lists Server as sender).
This does not change Server's recoverable ERROR policy. A correctly sourced stale
STOP is the safety exception; a well-formed active UNSTOP receives the core's
correlated negative result rather than fabricated success. Valid Server ERROR is
displayed; flow-desynchronization or inability to maintain correlation closes
safely, never authorizes movement.

### CONTROL_STATE

1. At complete semantic receipt time `now`, enforce overdue timers, dispatch
   `safety.control(input, now)` exactly once. Core range/positive monotonic checks
   remain authoritative integration inputs. If it returns `receipt=false`, reject
   safely as above; do not clamp invalid axes.
2. If `receipt=true`, immediately enqueue **one**
   `ControlReceived{input.control_seq}` as a required event, ahead of unsent
   ordinary telemetry. Receipt means network/application validation only, even
   when SAFE_LOCKED, backend faulty or not ready. Failure to enqueue fails the
   connection and requests SAFE; do not submit a backend command afterward.
3. Only a returned `ControlDecision.command` permits normal submission. Submit
   its exact `{sequence, throttle, steering, epoch}` through the backend contract;
   perform the bounded inter-frame turn below, never wait/spin for acceptance.
   Core retains only the newest candidate. Locked/fault-period controls must
   never be saved for later backend replay, even though receipts are sent.
4. Accepted events call `backend_accepted(sequence, epoch, actual_now)` only after
   adapter-incarnation/fence validation. Only a true result advances core applied
   correlation/mode; not a queueing return value, receipt TX or UNSTOP result.
   Handle superseded genuine acceptance explicitly per backend §8 R1, not by
   silently claiming the older command never became active.

### Bounded inter-frame backend turn (initial simulator proposal)

For two consecutive complete CONTROL_STATE callbacks, the proposed order is:
validate/control(n) → enqueue receipt(n) → submit candidate(n), if any →
`service(actual_now)` → drain relevant events within the backend event budget →
validate/control(n+1). This also applies when both frames are supplied in a
single `feed()` call. Do not dispatch both controls and only then service the
backend: that overwrites the core's pending candidate before acceptance(n).
Process already-pending backend events/deadlines before a normal control action
as well. A STOP action itself takes precedence over accepting old normal work.

`submit_control()` returning Queued does not advance applied correlation. During
the inter-frame turn, only a genuine Accepted event matching the live candidate's
sequence, epoch, axes and backend incarnation may call `backend_accepted()`;
only a true return advances the core. Recheck actual monotonic time first.
If the first control has no eligible candidate (locked/faulted), receipt it but
do not fabricate acceptance. Inter-frame work may make immediate simulator
progress; it must never block network receipt on a future device ACK. The receipt
is enqueued before that work, not held until it succeeds; enqueue is not proof
the Server has received the bytes.

Use one bounded service call and an event drain (at most 16 events plus reserved
fault per turn), not a loop until acceptance/SAFE appears. If relevant work cannot
be resolved within this bounded simulator turn, fail-safe rather than allowing a
later candidate to hide a genuine inconsistent acceptance. Old-episode events
already invalidated by confirmed SAFE are discarded for correlation; a genuine
superseded/newly active stale setpoint, wrong axes/token or inconsistent live
acceptance instead causes `backend_fault()`, invalidation of pending work and a
new backend SAFE request. Neither path restores old motion. This conservative
proposal does not solve arbitrary delayed ESP32 ACKs (backend §8 R1(a)).

### STOP, UNSTOP and required results

- A valid STOP calls `stop()` immediately, including stale/duplicate positive
  Controller STOP. Highest observed sequence must not decrease. Request SAFE
  and clear adapter pending controls **in the same dispatch**, even if the
  visible SAFE status did not change. Core has no automatic backend side effect.
- Only deliberate routed UNSTOP while authenticated and peer-active is eligible.
  Verify confirmed SAFE/readiness as specified below, then call
  `unstop(input, now)` after deadline/backend-event handling; enqueue exactly
  one `UnstopResult{input.command_seq, static_cast<uint8_t>(arm_result)}` using
  existing ArmResult 0..4 mapping. No wait for backend control acceptance.
  This may report BACKEND_FAULT, NOT_READY, INVALID_STATE or STALE_SEQUENCE.
- OK is internal SAFE_ARMED only: no setpoint, no auto replay, no reason rewrite.
  A **newer** ControlState after UNSTOP and current acceptance are required.
  Controller is separately responsible for new human input after matching OK;
  Agent cannot prove human input age from v0.4 fields.
- Results are non-coalescible and echoed, not invented before a request, cached
  across reconnect, or confused with CONTROL_RECEIVED. Keep connection/lifecycle
  metadata with queued events; preserve ordered results for requests already
  received on a live TCP stream, including a result canceled by a later STOP.
  Server owns exact originating Controller/Vehicle generations and late-result
  cancellation. Agent has no wire Controller-generation field to fabricate.
  Do not discard a required result just because Controller OFFLINE arrives;
  Server may consume it as canceled, or retire this socket. On own TCP loss all
  its queued bytes retire. A following STOP always locks, regardless of prior OK.

### Consecutive STOP then UNSTOP (including one receive buffer)

1. Dispatch STOP in stream order: call `safety.stop()` immediately, drop retained
   normal candidate/pending work, and issue the next backend SAFE fence in that
   same callback. Do not postpone locking until end-of-chunk backend servicing.
   The simulator's `request_safe()` immediately makes its logical active axes
   zero and invalidates old work, but that return alone is **not SafeApplied**.
2. Before the following UNSTOP can call the success-capable `safety.unstop()`,
   perform a bounded service/event turn, even if both messages were already
   completely parsed from one `recv()`. Verify a consumed SafeApplied for the
   **latest requested fence in this backend incarnation**, and a coherent
   snapshot: `last_safe_request_id` equals that fence, `safe_pending=false`,
   `applied_known=true`, no active control, axes zero, `ready=true`,
   `faulted=false`. Old fence confirmations/Ready alone are insufficient. A newer
   SAFE request invalidates the previous confirmation. No waiting/spinning,
   postponing UNSTOP for replay, or inventing a second arm latch.
3. On that verified normal simulator path, call the existing `unstop()` exactly
   once and echo its ArmResult. A newer sequence may return OK/SAFE_ARMED;
   backend remains neutral and wire status retains EXPLICIT_STOP. An obsolete
   UNSTOP still returns STALE_SEQUENCE; existing backend-fault/unready/invalid
   state mappings remain unchanged. STOP never lowers the watermark, and no
   STOP/UNSTOP consumes an applied-control correlation.
4. **Proposed fail-closed exception:** if SAFE confirmation/readiness cannot be
   established in the bounded turn for a running simulator, register a local
   backend integration fault with `safety.backend_fault()` first, then
   `set_backend_ready(false)`, clear pending normal work and request a new SAFE
   fence with `SafeCause::BackendFault` (backend fault/recovery latch per §5 of
   the backend contract). Now call `unstop()` exactly once and echo the actual
   result: a fresh, peer-active sequence is consumed and returns BACKEND_FAULT (1), an old sequence
   returns STALE_SEQUENCE (4), never OK. A genuinely unready initial backend
   with no runtime confirmation failure uses its existing NOT_READY (2) path.
   Do not arm and then rewrite an OK result to a negative code.
5. Missing-confirmation fault persists until backend recovery plus verified
   neutral/latest-fence readiness; SafeApplied alone cannot silently clear it.
   Recovery never retries that UNSTOP or restores movement. A fresh deliberate
   higher-sequence UNSTOP and a new control remain necessary.

This gate protects a **possible new arming transition**, not a replacement for
core negative-result checks. After the pre-dispatch tick/event turn, an already
armed healthy core still returns INVALID_STATE (3) for a fresh repeated UNSTOP,
or STALE_SEQUENCE for an old one; a known active setpoint alone is not a reason
to invent a backend fault. Initially unready/faulted core likewise uses its
existing negatives. Use the same checked `now` for the immediate core call so
its internal tick cannot open a previously unchecked rearming opportunity.

The normal STOP→UNSTOP path preserves the STOP reason without toggling readiness
for an ordinary short SAFE turn. The exception deliberately changes it to the
meaningful BACKEND_FAULT reason and needs both owners' approval. **Exact blocker
for non-faulting pending-SAFE rejection:** the core cannot consume a new UNSTOP
as NOT_READY while leaving its prior meaningful reason intact: readiness=false
calls `enter_safe(WAITING_FOR_CONTROL)` unless faulted, while readiness=true can
return OK without knowing a SAFE fence. No public API change or hidden Agent
sequence/arming state machine is authorized to bridge this. Such delayed-SAFE
behavior is deferred; see backend §8 R2(a)–(c).

### Watchdog, loss, readiness and faults

Call `tick(now)` during bounded loop work and before backend-event processing.
Freshness is from complete **valid network receipt**, not backend ACK or TCP
readability. Once a post-UNSTOP eligible control starts an episode, elapsed time
`>=250 ms` forces SAFE_LOCKED and backend SAFE immediately; keep otherwise
healthy TCP connected. New receipt at/after expiry cannot rescue the expired
episode. Core ends the episode on STOP/offline/fault/timeout, so later ticks do
not overwrite that meaningful reason. Valid locked controls remain receipted
without starting another episode.

EOF, fatal socket error, invalid framing, local retirement or definitive Server
TCP loss calls `transport_lost()` and backend SAFE immediately, **without**
waiting for a STOP, PEER_STATUS or 250 ms. Parser/TX/telemetry and auth retire;
backend progress needed to finish SAFE may continue during reconnect backoff.

Fault event or failed control submission calls `backend_fault()`, cancels pending
normal work, requests SAFE, and emits SAFE/BACKEND_FAULT when peer-active.
Continue valid network receipts while faulted. Recovery calls
`backend_recovered()` and `set_backend_ready(true)` only after backend recovery
and confirmed neutral readiness; neither arms, clears the meaningful SAFE reason
or replays controls. Initialization uses backend-ready=false until ready. For
initial simulation, runtime readiness loss/missing SAFE confirmation follows the
explicit fault proposal above; non-faulting delayed SAFE and unknown device
telemetry still require later decisions in backend §8 R2/R3.
Every safety-causing action must request backend SAFE, including SAFE induced
inside `control()`, `unstop()` or `backend_accepted()` by their internal `tick()`.
Pre-tick plus explicit tracking of adapter work avoids relying only on status
changes (armed state and epoch changes are not all visible in wire status).

## 6. Status, telemetry and bounded TX

`safety.status()` is the source of wire SAFE/CONTROLLED and reason. No unconditional
post-auth status while Controller absent. Emit current status once on activation,
then on each mode/reason change; not a 10 Hz status stream. Keep meaningful SAFE
reason through arming/submission until current accepted command permits CONTROLLED.

While pair-active, sample every **100 ms**, including SAFE/fault periods. Build
`Telemetry{telemetry_seq, safety.last_applied_control_seq(), applied_throttle,
applied_steering}` with coherent backend-confirmed logical setpoint per backend
§6/§8 R3. Do not substitute receipt seq, STOP seq or UNSTOP seq. SAFE does not
reset the last accepted control correlation; a new Controller lifecycle does.
No sensors/world model/physical velocity claim. First telemetry seq=1 per Vehicle
auth session, strictly increases with permitted gaps; reserve 0 and never wrap.
Before exhaustion retire safely/re-authenticate. Do not burst missed ticks; keep
one latest snapshot and advance schedule past missed ticks. Pause while offline;
drop unsent old snapshots across boundaries, never replay them on activation.
Before each sample, process relevant backend events and verify a known coherent
applied snapshot. If `applied_known=false` remains after the bounded simulator
turn, do not encode placeholder zero axes, an old desired setpoint, or a new
accepted sequence. Treat it as a simulator integration fault, request SAFE and
publish SAFE/BACKEND_FAULT when deliverable. Allow one further bounded SAFE
service/event turn after that fault/request, not an unbounded recovery wait.
If known truth is still not established, discard unsent telemetry and retire TCP
safely rather than invent a 10 Hz stream. Finish a previously valid partial
sample or close; never splice/rewrite it into guessed zeros. This is a proposed
exceptional fail-closed path,
not normal v0.4 unknown-state telemetry support. Delayed physical-state policy
remains deferred under backend §8 R3; no unknown wire sentinel is introduced.

TX inventory: one `TxCursor`, at most **16 queued required events**, one latest
unsent telemetry slot. Current frame and snapshot slot are excluded from the 16.
AUTH_RESPONSE, CONTROL_RECEIVED, UNSTOP_RESULT and VEHICLE_STATUS are required,
non-coalescible events. Preserve their causal FIFO order; required events outrank
ordinary unsent telemetry. Offset-zero selected telemetry is replaceable;
once any byte was sent finish that frame or close, never splice it. Receipt/result
does not wait for mechanical progress. Required overflow → immediate local SAFE
and connection failure, not silent dropping. TX no-positive-progress **1000 ms**
with unsent current bytes fails the connection; positive bytes reset the timer.
This is not an absolute frame-age/physical-stop guarantee.

## 7. Minimal later acceptance gate — NOT RUN in I-02

All A-tests below require later runnable tests, exact SHA/commands/exit codes and
observable logs. A1–A8 require actual CLI+canonical Server+Agent+Simulated Backend
where applicable, no replacement Vehicle mock. Deterministic clock/I/O/backend
test adapters supplement but do not replace that process integration.

| ID | Required later scenario and assertion |
|---|---|
| A1 | Strict build; real HMAC auth both connection orders; initial OFFLINE then ONLINE; fresh activation status, no movement or control before deliberate UNSTOP and new CLI input |
| A2 | UNSTOP echo/OK only arms; new setpoint and continued 20 Hz publication reach real backend; receipt logged before backend acceptance; first/current accepted seq and axes appear in 100 ms telemetry, not claimed motion |
| A3 | User/idle STOP immediately locks and neutralizes backend; post-STOP valid controls still get receipts but no submission; stale STOP remains safe; new UNSTOP plus new input required |
| A4 | Suppress control publication with TCP healthy; fake-clock boundaries 249/250/251 ms plus live elapsed observation; SAFE at >=250 ms, connection retained, no auto-resume |
| A5 | Controller disconnect/replacement: OFFLINE safe, pause telemetry, new ONLINE fresh status and applied seq0, seq1 allowed; Server retiring receipt barrier respected |
| A6 | Kill/close Server: Agent definitive loss causes immediate local SAFE without waiting 250 ms; reconnect authenticates locked; Vehicle-only reconnect allows continued Controller sequences and resets Vehicle telemetry counter |
| A7 | Backend unready/fault/recovery: valid controls still receipted; correlated NOT_READY/BACKEND_FAULT; no fault-period replay; old/superseded/wrong-epoch ACKs never unlock; recovery requires new deliberate UNSTOP/control |
| A8 | Shutdown/SIGTERM requests SAFE, bounded backend drain, resources close once; simulated neutral confirmation observed; no hardware-safety inference |
| A9 | Agent-focused deterministic negatives: malformed/split/coalesced/truncated/wrong-direction/range/enum/sequence traffic; no invalid freshness/receipt; valid stale STOP exception |
| A10 | Agent-focused forced partial TX, EAGAIN/EINTR/EPIPE; current+16/17th, receipt/result ahead of unsent telemetry, 999/1000 ms progress timer, bounded RX/backend flood and deadlines; no partial splice/busy-loop |
| A11 | Backend-focused delayed/superseded acceptance, safe fence, recovery, teardown/incarnation and repeated seq/epoch values; truthful snapshot or fail-safe policy; R1–R3 choices tested before approval of delayed physical backend |
| A12 | Delayed pre-fault UNSTOP arriving after recovery: exercise/document v0.4 residual risk (no rearm token/time-of-origin proof), never claim production functional safety |

### Precise future ordering scenarios — NOT IMPLEMENTED / NOT RUN

The O-scenarios refine A-tests, not additional claims of executed coverage. Use
deterministic parser/backend adapters and an ordered action trace with a fake
clock; no sleeps/TCP batching assumptions. Keep the live A1–A8 gate separate.

| ID / setup | Required deterministic observations |
|---|---|
| O1 / A2,A9,A11: ready, peer-active, armed core; feed concatenated control(20,10,0) and control(21,20,0) in **one** parser call, clock before expiry | receipt20 enqueued before submit20; Queued alone leaves last_applied unchanged; service produces Accepted20, processed/true backend_accepted before `control(21)`; then receipt21/submit21/service/Accepted21. Final correlation21, axes(20,0); no artificial supersession fault or fabricated acceptance. Repeat locked: two receipts, zero normal submits/Accepted, correlation unchanged. This direct Agent robustness fixture is not evidence the compliant Server may bypass its one-control receipt barrier; ordinary live Server cannot forward the second control before receipt20. |
| O2 / A3,A11: controlled seq20; feed STOP(22,USER_REQUEST) then UNSTOP(23) in one parser call | stop22 locks before any service of old normal work; request_safe fenceF immediately zeros simulator and invalidates pending normal work; service/drain SafeApplied(F) and coherent ready neutral snapshot precede unstop23; result23 OK only arms, status SAFE/EXPLICIT_STOP, axes0, last_applied remains20. No normal submit until new control24 and matching acceptance. Variant UNSTOP(22) returns STALE_SEQUENCE and remains locked; stale STOP still cannot lower prior watermark. |
| O3 / A7,A11: same as O2, but hold matching SafeApplied or keep safe_pending=true through bounded pre-UNSTOP turn; also try an old-fence event or Ready without SafeApplied | zero successful arming, no submit/spin/deferred retry. Proposed exception calls backend_fault before set_backend_ready(false), requests a new SAFE fence, then unstop23 returns actual BACKEND_FAULT; stale unstop22 returns STALE_SEQUENCE. Later SafeApplied alone cannot clear fault or arm. Recover with current fence+neutral readiness, then same23 is stale; new deliberate unstop24 can arm only after recovery. Initial never-ready case separately returns NOT_READY using core's existing path. |
| O4 / A7,A11: inject ACK20 after STOP fenced its episode; separately arrange candidate21 then genuine same-epoch acceptance20 or mismatched live axes/token | retired ACK20 cannot change applied seq/mode or release work; a mere old event after confirmed SAFE is ignored. A genuine superseded/inconsistent live acceptance causes fault+SAFE and clears pending21; neither acceptance is relabeled/replayed, no CONTROLLED resurrection. Acknowledgment at/after freshness expiry cannot rescue the old episode. |
| O5 / A11: telemetry tick with snapshot.applied_known=false, even if numeric axes are0 and core getters are0 | no new telemetry or accepted-correlation advance from those zeros; fault+SAFE, required fault status when deliverable. If bounded SAFE progress restores coherent known neutral, future telemetry uses that truth without automatic rearm; if still unknown, drop unsent telemetry and retire TCP with no fabricated sample. No test may declare physical unknown-state handling solved or add a wire sentinel. |

## 8. Contract-to-code traceability

Paths/line ranges refer to recorded base; these are source consistency references,
not runtime evidence. `VS` below means `src/vehicle/vehicle_safety.cpp`;
`UT` means `tests/test_vehicle_safety.cpp`; backend details are in companion §2–8.

| Required behavior / authority | Existing implementation/input | Proposed Agent responsibility | Proposed backend responsibility | Later tests |
|---|---|---|---|---|
| Shared codec/parser/nonblocking I/O; VCTL §§22–25 | `include/vctl/*.hpp`; `src/common/`; transport SIGPIPE suppression | Per-connection ownership, semantic validation, bounded poll work | Never block loop | A1,A9,A10 |
| Auth/DIC CLI; VCTL §§6–7,11 | `src/server/auth/auth.*` private helpers; no client runtime/vehicle target | Canonical ID/HMAC, deadlines, agreed CLI, no secrets | Initialize SAFE before network | A1,A8,A9 |
| ONLINE/OFFLINE/session; §§12–13 | VS37–66; UT98–118; Server `activate`/`cleanup` | Call core on actual boundaries, no seq1 assumption on Vehicle reconnect | Fence/drop old work | A5,A6,A11 |
| Shared command sequences/STOP exception | VS68–109,114–131; UT54–68 | Validate source before safety delegation; no duplicate sequence allocator | Preserve token, no wire counters | A3,A5,A9 |
| Immediate network receipt; §§8.6,14–15 | VS76–95; UT19–45; Server `handle_vehicle` receipt gate | Enqueue receipt before backend wait, including locked/fault | Submission != acceptance | A2,A3,A7,A10 |
| UNSTOP result and no automatic movement | VS114–131; UT33–45,70–87; Server transaction correlation | Echo result, required ordered event, fresh post-arm control | No autonomous rearm/replay | A1–A3,A7,A12 |
| Acceptance/current seq+epoch; §18 | VS134–151; UT62–68,90–103 | Check backend incarnation; call exact API; R1 review | Honest Accepted events, bounded in-flight/latest | A2,A7,A11 |
| Per-complete-frame acceptance ordering | VS92–94,139–150; synchronous `FrameParser::feed` callbacks; no integrated loop yet | Bounded service/event processing between controls even in one feed, receipt first | Queued is not acceptance; service emits real events | O1,O4 |
| STOP→UNSTOP confirmed SAFE gate | VS100–131,155–169; UT54–87,120–126; no SAFE-fence input to core | Verify latest-fence neutral readiness before possible OK; proposed existing fault path on missing confirmation, no parallel latch | Immediate simulator logical SAFE; service delivers SafeApplied | O2,O3 |
| SAFE actuation/epoch fencing | VS22–33 resets core only; no backend calls or epoch getter | Explicit SAFE side effect even if unchanged status; R4 adapter mapping | SAFE overrides pending normal work, confirmation/failure | A3–A8,A11 |
| 250 ms freshness with healthy TCP retained | VS174–178 and internal tick callers; UT46–52 | Monotonic scheduler/pre-tick, keep socket, request SAFE | Independently service SAFE | A4,A10 |
| Immediate own Server loss | VS63–66; UT98–103 | Detect EOF/error, call transport_lost now | Immediate SAFE attempt, no TCP dependency | A6,A8 |
| Backend readiness/fault/recovery | VS155–169; UT70–87,120–126 | Convert events; preserve lock; R2/R3 review | Ready only on known health/neutral, no replay | A7,A11 |
| Event status, applied state, 100 ms telemetry | VS181–184; getters in `.hpp:67–74`; no publisher | Fresh activation + event status, seq scope, coherent samples; R3 review | Logical active snapshot, not measured motion | A1,A2,A5–A7 |
| Unknown applied state exceptional path | VS22–33 zeros core before backend confirmation; VCTL §8.8 has no unknown bit | Never encode unconfirmed zeros; proposed simulator fault/SAFE then retirement if still unknown | applied_known and actual SAFE confirmation, no guessed snapshot | O5 |
| TX bounded events/partial/priority | `TxCursor`; Server scheduler is reference, not Agent implementation | Current+16+latest, receipt/result priority, 1000 ms progress timer | Separate bounded backend queue/fault latch | A9–A11 |
| Genuine one-pair E2E | No Agent/backend implementation; I-01 blocker | Supply real runtime after approvals | Real logical setpoint/SAFE implementation | A1–A8, NOT RUN |

## 9. Review gate and explicitly deferred work

Both owners must review/approve the companion concrete interface, R1–R4 decisions,
CLI defaults, failure/telemetry policy and acceptance plan **before** dependent
implementation. There is no approval by silence.
Unresolved choices remain proposals; do not edit the locked authorities to hide
them. No current source behavior is changed by these documents.
Recommended initial scope remains **R1(a), R2(a), R3(a) and R4** in backend §8,
including the explicit bounded/fail-closed simulator exceptions above. These are
proposals pending both owners' approval, not proof of physical-backend support.
The shared approval checklist in backend §8 includes O1–O5 and the exact
non-faulting pending-SAFE API blocker; it remains unchecked.

Deferred: Agent/backend/Controller production implementation and build targets;
Controller branch repairs/integration; shared-header/auth-helper changes;
ESP32 serial bytes, bench ACK timeout, watchdog/device-reset proof and hardware;
graphical simulator, world physics, visualizer, multi-pair Agent load gate,
cross-VM deployment, TLS/production security and safety certification. Minimal
Simulated Backend does **not** require graphics/world/visualizer. All Agent/backend
runtime and real E2E acceptance tests remain **NOT TESTED** in I-02.
