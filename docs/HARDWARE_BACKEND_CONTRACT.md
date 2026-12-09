# Hardware backend contract — I-02 review proposal

**Original I-02 status: PROPOSED SHARED INTERFACE; BOTH OWNERS' APPROVAL REQUIRED.** Base:
`b250fc0a880f27b655855b0a95718aa856d3220c`. No header or backend implementation
is added. Read the [Agent specification](VEHICLE_AGENT_SPEC.md), locked
[VCTL v0.4 §18](PROTOCOL_SPEC_v0.4.md), [shared API contract §4](SHARED_API_CONTRACT.md)
and [DIC-1 §§2,4,8](DEVELOPMENT_INTEGRATION_CONTRACT.md).
**I-02-R1 revision:** final initial-simulator ordering clarifications only; all
recommended choices remain proposals pending both owners' approval.

**I-03A scope clarification:** Dev1, as project owner, authorizes independent
implementation of the networking/authentication subset recorded in
[Vehicle Agent specification — scoped authorization](VEHICLE_AGENT_SPEC.md#i-03a-scoped-implementation-authorization),
against base `c4f434f7231417f5165160ca059c8b096e2ed1d9`. Dev2 approval is not a
prerequisite for I-03A; the earlier joint-approval attribution was inaccurate and
is withdrawn. This changes scoped development coordination only, not VCTL v0.4,
public shared APIs, component ownership or the approved technical architecture.
It authorizes no backend implementation/interface or VehicleSafety integration.
The proposal status, R1–R4 decisions and unchecked §8 approval gates below remain
unchanged; network/auth test results cannot establish backend or full E2E readiness.

**Current navigation:** The existing internal interface is declared in
[`vehicle_hardware_interface.hpp`](../src/backends/vehicle_hardware_interface.hpp).
I-03B–D below record scoped implementation; use the [workflow](DEV_WORKFLOW.md#current-baseline-and-commands)
and [HW01](HW01_ASYNC_CANDIDATE.md) for the logical Agent and async readiness.
The [B05 adapter proposal](B05_IMPLEMENTATION_CONTRACTS.md#physics-and-agent-composition--r04)
does not amend this interface. Allocation is tracked in the [responsibility register](DEVELOPMENT_ROADMAP.md#responsibility-register).

### I-03B scoped interface implementation

Dev1 independently authorizes I-03B application/safety integration against merged
I-03A base `2848413b6ebf6b17302f3f84e9172d6d340d7c20`. Dev2 approval is not an
implementation prerequisite; **no joint/Dev2 approval is asserted**. Under that
scoped decision, §2's exact internal declarations are materialized at
`src/backends/vehicle_hardware_interface.hpp`; no public `include/vctl/` API,
wire, VehicleSafety or DIC-1 change is made. `AgentApplication` uniquely owns the
backend instance, with no hot replacement/external callback injection. Destroyed
instances cannot transfer events to a replacement. Detailed implemented ordering,
ownership, failure policy and interface obligations are documented in the
[Agent I-03B section](VEHICLE_AGENT_SPEC.md#i-03b-scoped-implementation-authorization-and-current-integration).

I-03B applies conservative R1(a)/R2(a)/R4 at the application integration boundary;
it defers all telemetry publication (R3) and production backend implementations.
The only implementation of this interface in this task is the deterministic
**test-only** fake in `tests/fake_vehicle_backend.hpp`. It is not a production
Simulated Backend, ESP32 backend or proof of physical actuation. Member 2 retains
ownership of production simulation. The historical proposal and unchecked joint
review gates below remain visible for later collaboration; this is not whole-
contract joint approval. Delayed physical ACK/SAFE/unknown-state behavior remains
unsupported/unverified and must not be inferred from the fast test fixture.

### I-03C implementation boundary (interface unchanged)

Dev1 independently authorizes I-03C runtime and initial fast-backend telemetry
against base `032e7812eb2a9a28d921ed9f7cb01107ae7c2d87`; no Dev2/joint approval
is asserted. Exact §2 declarations/header and semantics remain unchanged. Initial
R3(a) coherent confirmed snapshots and §6's bounded exceptional unknown-truth
fault/SAFE/retirement path are implemented in AgentApplication. This does not
resolve delayed physical R3(b)/(c), R1/R2 physical limitations or approve an
unknown-state wire representation. Details and Dev2 factory integration boundary:
[Agent I-03C](VEHICLE_AGENT_SPEC.md#i-03c-scoped-runtime-and-telemetry-implementation).

Only the existing test fake is extended in tests; **no production Simulated or
ESP32 Backend is supplied**. Latest consumed SafeApplied and coherent neutral
snapshot are mandatory for neutral telemetry. Zero defaults, `request_safe()`
return, old pre-fault/SAFE snapshots and core getters are not confirmation. A
known neutral snapshot may be published during a fault only while the current
fence is confirmed and state remains coherent; reconnect/new activation requests
a fresh fence instead of replaying old truth. Dev2 must preserve ownership,
bounds and event/snapshot/fault consistency in production simulation. Historical
proposal checkboxes below are not newly claimed joint approval or hardware proof.

### I-03D minimal production implementation (interface unchanged)

**Dev1 independently authorized the minimal production backend foundation** against
merged I-03A/B/C base `9c8094e9aa2e3dfcac4b9b0dbf0e87034c6a0ce1`. This is a scoped
implementation ownership adjustment, **not historical Dev2 or joint approval**.
Dev2 can extend simulation/world/visualizer work through this unchanged boundary.
The historical proposal/checklists below are retained, not silently approved or
rewritten. No VCTL/public API, VehicleSafety, Server or Controller change is made.

Production files: `src/backends/simulated_backend.{hpp,cpp}` implement the exact
`vctl::backend::VehicleHardwareInterface`; `production_backend()` in
`src/vehicle/main.cpp` constructs it for `--backend simulated` and transfers unique
ownership to the existing AgentRuntime → AgentApplication. Production never links
`tests/fake_vehicle_backend.hpp`. All methods remain single-owner-thread/noexcept.

- Construct/initialize: unready, applied unknown, SAFE pending, no accepted token.
  Agent startup SAFE immediately assigns logical neutral; the next service queues
  SafeApplied(F) before Ready. Confirmation advances `last_safe_request_id` only
  when its required event capacity has been reserved. Ready is not permission to
  move; only the unchanged Agent/core can arm and submit an eligible control.
- Submit validates readiness, pending SAFE, fault, positive sequence/nonzero epoch
  and normalized axes without clamp/rewrite. Queued copies the exact command into
  one in-flight + one replaceable latest-pending slot, not the applied snapshot.
  Service accepts at most one command, updates actual logical setpoint/token and
  queues exact Accepted. A promoted pending command gets the next service turn.
  Agent's existing per-frame turn prevents latest-only core supersession in normal
  runtime operation; general delayed physical ACK handling remains deferred.
- SAFE immediately zeros both logical axes, removes the active token and clears
  both command slots. No reentrant events/callbacks exist. Unresolved requests
  combine at the newest positive increasing ID; obsolete/duplicate IDs cannot
  replace it. Already-queued events retain their true old identity and never
  mutate applied state when taken. SafeApplied(F) is delivered by service/drain;
  old confirmations cannot satisfy the Agent's latest-fence confirmed-SAFE gate.
- Snapshot is authoritative logical truth: `applied_known=false` at initialization
  despite numeric zeros; immediate SAFE assignment is known but `safe_pending=true`
  until event admission. Confirmed SAFE has zero axes/no token/current confirmed
  fence; accepted zero-axis normal control still has its exact active token.
  Ready can remain true during the ordinary bounded SAFE turn, but submissions
  cannot pass `safe_pending`. Telemetry construction/counters belong only to Agent.
- Storage is fixed: two command slots, one latest SafeRequest, 16 FIFO events and
  a reserved Fault slot. Before any required event overflow, fail neutral/unready,
  explicitly quarantine the undelivered FIFO at an EventOverflow fault fence and
  deliver that reserved Fault before further progress. Do not silently continue
  acceptance after losing an event. This exceptional invalidation is not normal
  event coalescing. All ordinary required events preserve causal order.
  Ordinary Fault notifications use that FIFO after earlier retired notifications;
  the reserved priority slot is used only for the explicit overflow fault fence.
- BackendFault SAFE cause latches/reports a logical DeviceFault once per fault
  episode. Fault inhibits controls immediately and neutralizes old work. Deliver
  Fault, confirm the latest SAFE fence, then on a **separate** service turn after
  event drain verify known neutral/no old work and emit Recovered/ready. No device
  reconnect/ACK exists in this logical backend. Recovery never arms/replays.
  Event saturation is an actual internal fault source; tests also exercise the
  existing BackendFault cause. There is no public fault-injection CLI.
- Service does constant work: either SAFE (+ optional Ready), recovery, or one
  acceptance; no I/O, allocation, loops, threads, sleeps or blocking waits.
  `next_deadline()` schedules prompt outstanding work/events/recovery, nullopt
  when quiescent. Shutdown/destructor are idempotent, neutral/unready, discard
  delivery and inhibit reinitialization. Shutdown itself emits no confirmation
  and sets SAFE pending while retaining the last genuinely confirmed fence;
  runtime obtains confirmation *before* final shutdown.

Tests/procedures: [Development workflow — I-03D](DEV_WORKFLOW.md#i-03d-production-logical-simulated-backend).
The new C++ tests exercise production logic, including real AgentRuntime ownership;
only negative delivery tests wrap it to suppress/substitute SafeApplied or hold
one genuine Accepted event across a SAFE fence.
Existing Fake Backend tests remain explicitly separate. The production TCP test
launches actual `build/bin/vctl-server` and `build/bin/vctl-vehicle-agent`; only the
Controller is a Python mock, not real Controller CLI E2E or hardware proof.

Dev2 extension point: extend this backend's internal logical/simulation resources
and add a local read-only world/visualizer boundary without changing this interface,
Agent policy, VCTL, or Server. Visualization must not block service/SAFE. Explicitly
deferred: physics, x/y position, speed, heading, environment boundaries, rendering,
ESP32 serial/ACK/reset and hardware watchdog implementation. Logical neutral does
not prove physical stopping, and delayed physical R1–R3 issues remain unresolved.

## 1. Scope and authority

One Agent-facing C++17 interface serves the first **in-process logical Simulated
Backend** and a future ESP32 transport adapter. Agent/VehicleSafety owns network
validation, receipts, arm latch, freshness, Controller lifecycle, status and
correlation. Backend owns actual setpoint acceptance, device progress, SAFE
execution/confirmation, health/readiness and resource lifetime. It does not own
Controller policy or generate VCTL. Backend safety interlocks complement, never
replace, VehicleSafety. Server is not involved in the device interface.

The first Simulated Backend is real code to be implemented later: normalized
logical active setpoint, SAFE neutral state and asynchronous events through this
interface. It is not a Python Vehicle mock or unconditional acceptance fabricated
by the Agent. No graphics, spatial world, physics, sensors, visualizer, separate
backend TCP service or ESP32 byte protocol is needed for the first E2E gate.
Its `request_safe` immediately sets the logical axes to zero and fences old work;
SafeApplied is delivered on service/event drain, never by inline callback.
Its `submit_control` only queues; the next service activates the setpoint and
emits Accepted. This explicit simulator ordering is part of the proposed first
gate, not an assumption that future serial hardware behaves synchronously.
Both backends use **one Vehicle Agent executable**, selected locally. Server
remains entirely backend-agnostic; these internal service turns require no new
VCTL message, field or backend-specific network behavior.

## 2. Concrete proposed C++ interface (documentation only)

Candidate location after approval: `src/backends/vehicle_hardware_interface.hpp`
(jointly reviewed internal cross-owner API, **not** a change to `include/vctl/`).
Factories/config parsing construct the selected backend before initialization;
backend-specific serial settings are deferred. The declaration deliberately
reuses the current core's exact command type; it is not an independently evolving
copy of its fields. Examples/types below require normal C++17 includes as shown.

```cpp
#include "vehicle/vehicle_safety.hpp"
#include <chrono>
#include <cstdint>
#include <optional>
#include <variant>

namespace vctl::backend {
using Clock = vehicle::VehicleSafety::Clock;
using TimePoint = Clock::time_point;
using Command = vehicle::VehicleSafety::BackendCommand;

struct Token {
    std::uint32_t sequence;
    std::uint64_t epoch;       // exact VehicleSafety command epoch, not wire data
};
enum class SubmitResult { Queued, NotReady, Faulted, InvalidCommand };
enum class SafeCause { Startup, SessionChange, Stop, PeerOffline, TransportLost,
                       ControlTimeout, BackendFault, Shutdown };
struct SafeRequest {
    std::uint64_t request_id;  // Agent-owned monotonic fence, not safety epoch
    SafeCause cause;
};
enum class FaultCode { Initialization, LinkLost, AcceptanceTimeout,
                       SafeTimeout, DeviceFault, EventOverflow,
                       InconsistentAcceptance };
struct Ready {};              // initialization completed, known neutral
struct Recovered {};          // prior fault cleared, known neutral; never arm
struct Accepted {
    Token token;
    std::int16_t throttle;
    std::int16_t steering;     // setpoint accepted as active, NOT physical motion
};
struct SafeApplied { std::uint64_t request_id; };
struct Fault { FaultCode code; };
using Event = std::variant<Ready, Recovered, Accepted, SafeApplied, Fault>;

struct Snapshot {
    bool ready = false;
    bool faulted = false;
    bool applied_known = false;
    bool safe_pending = true;
    std::optional<Token> active_control; // empty in confirmed neutral SAFE
    std::int16_t throttle = 0;
    std::int16_t steering = 0;
    std::uint64_t last_safe_request_id = 0; // latest confirmed fence, initially 0
};

class VehicleHardwareInterface {
public:
    virtual ~VehicleHardwareInterface() = default;
    virtual void initialize(TimePoint now) noexcept = 0;
    virtual SubmitResult submit_control(const Command& command,
                                        TimePoint now) noexcept = 0;
    virtual void request_safe(SafeRequest request, TimePoint now) noexcept = 0;
    virtual void service(TimePoint now) noexcept = 0;
    virtual std::optional<Event> take_event() noexcept = 0;
    virtual Snapshot snapshot() const noexcept = 0;
    virtual std::optional<TimePoint> next_deadline() const noexcept = 0;
    virtual void shutdown(TimePoint now) noexcept = 0;
};
} // namespace vctl::backend
```

All methods are invoked sequentially by the Agent's one event-loop thread.
No inline callback/reentrancy, retained references to commands, background call
into VehicleSafety, socket owner sharing or cross-thread mutation. Return values
and events are owned values. The Agent holds a unique backend instance (normally
`std::unique_ptr<VehicleHardwareInterface>`); instances must not be copied.
`noexcept` means implementations must contain allocation/OS failures and turn
them into bounded faults, not terminate or throw through FrameParser callbacks.

This minimal interface has no borrowed poll-fd list. `service()` performs bounded
nonblocking progress; `next_deadline()` schedules its next needed turn. A future
serial adapter can poll/read its own nonblocking fd during service and request a
bounded next service deadline. A later readiness-fd extension is possible only
through joint review, not an assumed method in the current interface.

## 3. Initialization, readiness and lifecycle

- `initialize(now)` is called once per fresh instance and returns promptly. It
  starts device initialization/neutralization; it does not imply Ready. Agent
  issues an initial `request_safe({1, Startup}, now)` before connecting and before
  any normal submission. Backend initialization performs no blocking device wait.
- Start unready, applied unknown, SAFE pending. Emit SafeApplied for the startup
  request and Ready only after known logical neutral, health checks and event
  capacity are established. SafeApplied precedes Ready. A ready snapshot must
  agree with those processed events. No normal command is accepted at startup.
- Initialization fault emits Fault; Agent remains network-capable but locked if
  recovery can be serviced safely. A permanent unsupported configuration fails
  startup. Recovery is backend-local progress via `service()`, never resubmission
  of a previous normal control. Recovered means ready and neutral again, with
  pending SAFE fence satisfied; no implicit normal command/arm.
- `ready` describes ability to service commands safely, not Controller online or
  Agent armed. `faulted` is latched until actual recovery, not until a successful
  network receipt. Runtime readiness loss is surfaced as Fault (R2).
- After a safety request, SAFE pending must resolve before starting any new
  normal device command. Agent must not positively arm on unconfirmed/unknown
  backend state. For the initial simulator, use the confirmed-SAFE gate and
  existing-fault fallback in §5 below. Non-faulting delayed-SAFE readiness remains
  an exact current-API blocker under R2, not a new hidden public safety method.

## 4. Submission, asynchronous events and boundedness

`submit_control(command, now)` validates positive sequence, nonzero epoch and
normalized axes defensively, copies the exact candidate, and returns promptly.
`Queued` means admission to bounded backend work, **never acceptance**. Other
results cause Agent fail-safe handling, not unbounded retries. Only a candidate
returned by current VehicleSafety may be submitted. Backend does not allocate,
increment, clamp or rewrite its token. Different sessions may reuse sequence
numbers; compare the full token and adapter incarnation, not seq alone.

Backend owns at most **one in-flight normal command + one latest pending normal
command**. New same-episode submission replaces only the unsent pending slot.
An already-issued device command cannot be presumed retractable. A superseded
unsent pending command generates no Accepted. A real acceptance of an issued
command generates one Accepted even if newer pending work exists; it must not be
falsified/silently relabeled as that newer command (R1). Acceptance copies the
actual normalized axes so Agent can check equality with its bounded submitted
record. Do not infer acceptance from local serial write completion.

Backend preserves acceptance/fault/SAFE causal order. Agent drains events before
new submissions and checks time before each `backend_accepted(seq, epoch, now)`.
Agent retains only the newest eligible candidate plus current SAFE fence and
instance metadata; backend alone owns the in-flight/latest-pending transport
slots. Exact-current Accepted axes must match that retained candidate; a genuine
older acceptance uses the explicit R1 fail-safe policy, not an invented Agent
history of all submissions. Core likewise stores only newest pending.

**Initial-simulator inter-frame rule (proposal):** after receipt and submission
for control(n), Agent performs bounded `service()` and processes relevant events
**before dispatching the next complete CONTROL_STATE**, even if both callbacks
occur within the same `FrameParser::feed()` of one TCP chunk. Queued never means
Accepted; the service-produced valid event and true `backend_accepted()` result
are the only applied-correlation advancement point. Do not batch both core
`control()` calls ahead of acceptance processing. A locked control still gets
its immediate network receipt, not a fake backend event. STOP locks/fences first,
before old normal acceptance processing. See Agent §5 and planned O1/O4.

Proposed event capacity: 16 queued events plus one reserved latched Fault slot;
this is a separate local bound, **not** the VCTL network event queue. Never
silently drop an acceptance, fault, Ready/Recovered or SAFE confirmation. When
capacity cannot be guaranteed, refuse further normal progress, latch EventOverflow,
attempt SAFE and expose the fault before any further acceptance is delivered.
Quarantine/discard pre-fault acceptance events only under that explicit fault
fence; they can no longer authorize state changes. Agent drains at most 16 events
per service turn plus a latched fault; remaining work schedules another turn.
In the initial simulator, the relevant acceptance/SAFE confirmation must be
resolved within the bounded inter-frame turn before a success-dependent action.
Do not drain until success: unresolved/inconsistent simulator progress invokes
the documented fault/SAFE fallback. Budget exhaustion is not license to skip
the gate while parser callbacks continue; faulted subsequent valid controls may
be receipted, but no normal backend work is released.

`service(now)` does bounded work (proposed maximum four nonblocking device I/O
attempts); it never waits for an ACK or loops until a device is ready. A ready
event can be returned through `take_event()` on a later drain, including the
same outer Agent turn, but not through a callback inside submit/request_safe.
`next_deadline()` returns the next required progress/timeout instant, `now` if
events need prompt draining, or nullopt if quiescent. No idle busy polling.

Every admitted command must resolve through acceptance, replacement before
issue, SAFE invalidation or explicit fault. Serial/device acceptance and SAFE
timeouts are mandatory for the future ESP32 backend and configurable; numeric
values remain deferred to M6 bench measurement per VCTL §18/§26. The first
simulator accepts on its next bounded service call (no artificial ACK wait).
Test-only delayed/fault adapters may exercise races without adding a production
fault-injection CLI or claiming physical-device evidence.

## 5. SAFE fencing and fault recovery

Agent calls `request_safe()` **at every safety-causing action**, not only when
wire status changes: startup, valid STOP (even duplicate), peer OFFLINE, own
TCP loss, new peer lifecycle, timeout, backend fault, shutdown. First lock core
and invalidate normal eligibility, then request backend SAFE in the same dispatch;
never wait for TX.
`request_id` is an Agent monotonic uint64 fence; no wrap. It is distinct from
VehicleSafety's private epoch, which has no getter and may change while status
remains SAFE. The Agent must not guess or synthesize that private epoch.

On SAFE request, backend immediately invalidates its latest pending normal work,
marks in-flight work canceled for future normal release, and prioritizes SAFE
ahead of not-yet-issued ordinary work. Multiple unresolved SAFE calls may combine
into one latest monotonic **local SAFE fence**, reporting SafeApplied for the
newest fence; this is not coalescing wire STOP/status/result events. Older calls
are covered only by a confirmed newer fence. Do not append a FIFO of SAFE work.

If device bytes were partially issued, preserve that device framing or reset the
link safely, then attempt SAFE. Serial framing/reset/watchdog behavior needs its
own later contract. No late normal ACK may cause a new device command to start
after the SAFE fence, regardless of whether Agent rejects the ACK. Epoch checking
alone prevents erroneous software transitions; it cannot physically undo old
bytes. SafeApplied means neutral active logical setpoint is confirmed and no old
work can later become active. It is not a physical brake/velocity measurement.

Faults stop normal release immediately, latch health failure and attempt SAFE.
Backend fault reporting must not depend on network connectivity. SAFE failure
emits Fault/SafeTimeout and `applied_known=false` where state is unknown; never
emit SafeApplied or Ready on a merely successful write. Recovery drains/discards
old transactions and establishes neutral state before Recovered. Agent remains
SAFE_LOCKED with meaningful reason and requires deliberate new UNSTOP/control.
Never replay fault-period inputs or reconstruct an old desired setpoint.

Agent verifies active backend instance/incarnation, exact candidate token and
axes, current SAFE fence and core result on every event. Old-instance/old-fence
events cannot update a new safety object or new TCP session. Keep one core object
through reconnect, or fully destroy/drain old backend before rebuilding it;
core epoch restarts at 1 on construction and is not globally unique. Sequence,
epoch, SAFE request IDs and local object incarnations are all internal; none
adds a VCTL payload field.

### Confirmed-SAFE gate for STOP followed by UNSTOP (proposal)

STOP and the next UNSTOP must be dispatched in byte-stream order, including when
both are complete in one receive buffer. STOP immediately calls core `stop()`,
invalidates pending normal candidates, and issues latest SAFE fence F. Simulator
logical neutral takes effect inside `request_safe`; SafeApplied(F) is delivered
only through bounded service/event processing, not as an inline acceptance.

Before a following UNSTOP may successfully arm, Agent does a bounded service/
event turn and requires a consumed SafeApplied(F) from the live backend instance
plus a coherent snapshot with `last_safe_request_id==F`, `safe_pending=false`,
`applied_known=true`, empty active_control, zero axes, ready and not faulted.
F is the **latest requested** fence, not just any older confirmed fence. Ready,
the return from request_safe, or a zero-filled unknown snapshot is insufficient.
The matching event confirms device/logical state, not Controller intent; core
still decides sequence/result/arming. The ordinary ready simulator can satisfy
this without toggling core readiness or erasing EXPLICIT_STOP.

If it cannot establish this gate within the bounded turn for the running
simulator, the proposed conservative integration-fault path is:
`backend_fault()` → `set_backend_ready(false)` → clear normal work/request new
SAFE fence → `unstop(input, now)` once → echo actual ArmResult. A fresh active
sequence is consumed and returns BACKEND_FAULT (1), stale returns STALE_SEQUENCE
(4); never OK or an OK rewritten by Agent. Existing initial-unready behavior
can return NOT_READY (2) without inventing another result. No deferred UNSTOP
replay, hidden arm latch, duplicate sequence validator or busy wait is permitted.
Recovery needs current-fence confirmed neutral readiness and backend recovery,
not just a late SafeApplied; it still requires a **new** deliberate UNSTOP.
The new SAFE request uses `SafeCause::BackendFault`: backend records that
Agent-detected integration fault in its existing fault latch, confirms neutral
separately, and emits Recovered only after its recovery checks, never just
because SafeApplied was consumed. This uses the existing proposed interface.

The confirmed-SAFE gate protects possible **new arming**, not known negative
core outcomes. A healthy already-armed core uses its existing INVALID_STATE
(fresh repeated UNSTOP) or STALE_SEQUENCE result; an active known setpoint alone
must not be relabeled a backend fault. Perform the pre-call tick/check and pass
that same `now` directly to unstop, without a blocking gap. Do not add another
sequence validator to choose results outside VehicleSafety.

Returning non-faulting NOT_READY for pending SAFE while preserving the previous
meaningful SAFE reason cannot be obtained cleanly from the current API (R2).
The existing-fault fallback above is a specific approval proposal for a violated
initial-simulator progress contract, not a claim of a general delayed-SAFE design.

## 6. Snapshots and honest telemetry

`snapshot()` returns a coherent value of the backend's **confirmed active
logical setpoint**, not a network desired value and not measured motion.
`applied_known=false` means the backend cannot currently prove its active state;
the numeric defaults are not proof of zero. In known neutral SAFE, active_control
is empty and axes zero. In known active control it contains exact token and axes.
`last_safe_request_id` advances only on confirmed SAFE. It is not telemetry's
`last_applied_control_seq`, which core retains through SAFE and resets on new peer.

Agent uses core for mode/reason/accepted-control correlation and backend snapshots
for device truth, checking consistency before publication. In the initial
simulator, process pending events before telemetry sampling; after normal
acceptance core/snapshot axes agree, and after SAFE confirmation both are zero.
Generate 100 ms telemetry and event status per Agent spec, not in backend.
Do not copy an obsolete backend token into wire correlation or expose its epoch.

Core currently zeros its applied getters on SAFE **before** backend confirmation.
For a delayed/unreachable device those getters cannot prove neutral actuation.
VCTL telemetry has no unknown-state bit. R3 is an explicit publication-policy
decision: no document approval should accidentally turn those optimistic getters
into physical/backend-confirmed truth. Status SAFE describes software safety
state/attempt; it does not guarantee hardware achieved neutral.

For the initial simulator, `applied_known=false` at a telemetry tick must first
trigger a bounded event/service check, never serialization of its default zeros.
If still unknown, use fault+SAFE; if known neutral cannot be established in that
subsequent single bounded SAFE service/event turn, drop unsent telemetry and
retire Agent TCP safely (Agent §6/O5). At most one pre-sample check turn and one
post-fault SAFE turn are allowed here, never a loop until known.
Emit SAFE/BACKEND_FAULT when deliverable; do not require successful status TX to
act locally. If truthful neutral is restored, later sampling can continue, still
locked. This proposed exceptional fail-closed simulator path does not settle
unknown-state telemetry for physical devices; R3(b)/(c) remain deferred.

## 7. Resource ownership, shutdown and call-order examples

Backend exclusively owns its optional device fd, private cursor, timers, bounded
queues and logical state. It never owns Agent TCP fd, parser, VehicleSafety or
Controller input. No worker is required for simulation or first serial adapter;
if added later, its messages must be bounded and joined before destruction, with
all safety callbacks still dispatched on Agent thread. Destructor closes owned
resources exactly once and never waits indefinitely; destructor is not a
guaranteed physical-stop mechanism.

Shutdown: Agent locks via `transport_lost()` (or already-applicable safety action),
issues `request_safe({next_id, Shutdown}, now)` and services until confirmed SAFE
or bounded shutdown deadline/fault. Proposed simulated shutdown deadline 1000 ms
is local teardown budget, not ESP32 ACK timeout. Then `shutdown(now)` is
idempotent, nonblocking: inhibit all new normal work, release resources and
invalidate event delivery. After it, no submit/initialize is legal; snapshot
remains unready, take_event empty, next_deadline nullopt; repeat shutdown is safe.
Force-kill/OS/device failure requires independent future hardware watchdog proof.

Illustrative ordering, **not implementation/test evidence**:

```text
startup:
  construct unique backend + VehicleSafety(false)
  initialize(t0); request_safe({1, Startup}, t0)
  service(t1); drain SafeApplied(1), Ready; safety.set_backend_ready(true)
  connect/authenticate; PEER_STATUS(ONLINE) -> safety.peer_online()
  request_safe({++id, SessionChange}, now); service/drain SAFE confirmation
  enqueue fresh current VEHICLE_STATUS (still SAFE)

normal (fast initial simulator):
  UNSTOP(1) -> safety.unstop -> enqueue UNSTOP_RESULT(1, OK)
  CONTROL(2, 30, -10) -> safety.control -> enqueue CONTROL_RECEIVED(2) FIRST
  submit_control(exact decision.command, now) -> Queued
  service; take Accepted({2, epoch}, 30, -10)
  safety.backend_accepted(2, epoch, actual_now) -> true
  enqueue changed status; next 100 ms sample reports last_applied=2
  service/drain simulator before dispatching next complete control frame

STOP then UNSTOP, even within one TCP chunk (proposed R2(a)):
  STOP(22) -> safety.stop immediately; clear normal work; request_safe(F)
  logical simulator axes are now zero; request return is not confirmation
  bounded service/drain -> consume SafeApplied(F); verify ready neutral snapshot
  UNSTOP(23) -> safety.unstop once -> OK only if verified, still no movement
  missing confirmation -> backend_fault; set_backend_ready(false); request SAFE
  then safety.unstop(23) -> BackendFault, sequence consumed, no automatic retry
  recovery/confirmation alone never arms; deliberate newer UNSTOP required

stop/loss/fault:
  safety.stop(...) / transport_lost() / tick(now) / backend_fault()
  clear adapter normal pending; request_safe({++id, cause}, now)
  late Accepted(old token) cannot revive CONTROLLED; service SAFE, confirm fence
  recovered backend -> safety.backend_recovered(); set_backend_ready(true)
  STILL LOCKED; new deliberate UNSTOP then new CONTROL required

supersession (review R1; do not pretend this is a successful application):
  submit control 20; safety.control(21) replaces core pending; submit latest 21
  actual backend accepts 20 -> Accepted(20, epoch); core rejects 20
  recommended conservative adapter response: fault + SAFE, no false telemetry
  resolving this with uninterrupted delayed-device control requires joint design
```

## 8. Conflicts, alternatives and recommended review resolutions

No VCTL message/encoding/shared API/DIC-1 change is needed simply to propose this
interface. DIC-1 explicitly reserves these two documents, selector and API for
joint review. The following **actual current-core integration mismatches** must
not be silently redesigned. Recommendations are proposals, not approvals.

### R1 — Latest-only core versus delayed in-flight acceptance (approval blocker)

`vehicle_safety.cpp:92–94` replaces `pending_backend_` on each eligible control;
`:139–150` accepts only that exact newest pending token. Unit test `:90–96`
explicitly rejects ACK20 after control21. VCTL §18 permits asynchronous
one-in-flight+latest pending, and telemetry describes backend active acceptance.
A genuine ACK20 may mean real setpoint20 became active even though core rejects
it. Dropping that event without handling physical/backend truth is not general
compatibility with a delayed ESP32 adapter; high-rate controls may starve ACKs.

Alternatives:

1. **(a) Recommended initial gate, pending both owners' approval:** preserve core
   unchanged; simulator accepts on next service, Agent drains after each
   candidate before dispatching another
   complete command. If a genuine superseded acceptance nevertheless occurs,
   fail-safe (core backend_fault + backend SAFE), not normal uninterrupted
   operation. Invalid old-epoch ACK after confirmed SAFE is ignored, not a new
   fault by itself; distinguish a retired event from newly active stale work.
2. **(b)** Later dedicated reviewed core change: track actual submitted/in-flight
   acceptance separately from latest network candidate, maintaining all SAFE
   epoch/freshness/session invariants and exact receipt timing. This changes
   existing tested behavior and must precede delayed physical operation.
3. **(c)** Require a backend/device that can provably suppress obsolete commands
   before activation. Do not assume serial cancellation exists or hold network receipts
   until device acceptance. Reuse of the same C++ shape alone cannot prove this.

**Decision requested:** approve conservative simulated scope and explicit fail-safe
fallback, select a later general asynchronous solution before ESP32 implementation.
No claim of efficient sustained delayed-backend operation is made in I-02.
The inter-frame rule in §4 is required even for coalesced parser callbacks; fast
simulation is not a solution to arbitrary delayed ESP32 acknowledgments. Genuine
superseded/inconsistent live acceptance triggers fault+SAFE, never old motion.

### R2 — Readiness loss/pending SAFE and meaningful reason (approval blocker)

`set_backend_ready(false)` at `vehicle_safety.cpp:167–169` calls `enter_safe`
with WAITING_FOR_CONTROL unless fault flag is active. Unlike `peer_offline`, it
can overwrite prior EXPLICIT_STOP/CONTROL_TIMEOUT/BACKEND_FAULT-after-recovery.
Using it mechanically for every asynchronous SAFE-pending interval contradicts
the requirement to preserve meaningful SAFE reason. There is also no public
non-mutating `set_ready(false)` or reason-preserving readiness setter.

Alternatives: (a) **recommended** initial simulator confirms SAFE promptly before
the next UNSTOP through the explicit gate in §5; do not toggle core readiness
merely for its short service turn. Missing confirmation by the bounded running-
simulator gate is a local integration fault: backend_fault first, then unready,
new SAFE request and core unstop once (fresh seq→BACKEND_FAULT, stale→STALE_SEQUENCE).
Runtime real readiness loss likewise uses explicit backend_fault first; the
reason becomes meaningful BACKEND_FAULT. Recovery is ready only after confirmed
neutral and never retries the rejected UNSTOP;
(b) later reviewed core readiness API/behavior preserving the reason; or (c)
keep ready while async SAFE is pending and reject UNSTOP outside the core, which
needs deliberate sequence-consumption design and is **not recommended** as an
untracked parallel safety state machine.

**Decision requested:** approve (a) for initial simulation; delayed SAFE/rearm
gating needs (b) or another explicitly reviewed adapter before physical work.
Existing UT120–126 covers initial unready→ready, not reason preservation across
runtime readiness loss or pending SAFE. Add later regression coverage.
The exact blocker is at `unstop():117–125`: with ready=true the fresh request can
arm without knowing any fence; ready=false prevents arming and consumes a fresh
active-peer sequence, but its setter has already overwritten the prior reason.
The current API has no reason-preserving readiness gate. Do not return a made-up
NOT_READY without consuming the core's sequence, or call unstop expecting OK and
hide that arm afterward. R2(a)'s explicit integration-fault exception is proposed,
not approval to redesign VehicleSafety or resolve ordinary delayed physical SAFE.

### R3 — Core zero-on-SAFE versus confirmed device telemetry (approval blocker)

`enter_safe` at `vehicle_safety.cpp:22–33` zeros applied axes immediately while
retaining historical last_applied_seq. There is no backend SAFE confirmation in
the core API. A future device can be delayed/unknown, while VCTL §8.8 defines axes
as backend active accepted setpoint and offers no unknown value.

Alternatives: (a) **recommended initial gate:** simulator SAFE is a real immediate
logical operation, event drained before telemetry; publish only coherent known
snapshots. (b) For an unknown backend active setpoint, emit SAFE/BACKEND_FAULT immediately,
suppress untruthful normal telemetry and fail/retire the TCP session if a truthful
snapshot cannot be established; this deliberately trades 100 ms telemetry/session
availability for honesty and requires both owners' explicit policy approval.
(c) A dedicated future protocol/core design for unknown applied state, requiring
originating protocol review if wire semantics change. Never invent an unused
axis value or treat SAFE request success as measured motion.

**Decision requested:** approve (a); decide (b)/(c) before delayed/failing physical
backend acceptance. Regular 100 ms telemetry during fault is feasible in the
minimal simulator because neutral state remains known; unknown device behavior
is not silently declared v0.4-complete by these documents.
Proposed R3(a) additionally treats unexpected unknown state in the simulator as
an integration fault with the bounded fail-closed path in §6/O5. This is not an
unknown-state wire representation or approval of physical R3(b)/(c).

### R4 — Private safety epoch and incarnation (adapter decision, no core edit)

Core exposes command epoch but not its current epoch; repeated SAFE operations
increment it even if wire status is unchanged. Reconstructing core resets epoch
to 1. **Recommendation:** forward exact command epoch in Accepted, introduce
independent monotonic SAFE fence IDs, request SAFE on every safety-causing action,
and retain one core object across reconnect. A backend incarnation owns/drains
its events before destruction, preventing cross-object token collision. Alternative
is a separately reviewed epoch accessor/lifecycle API, not required for the first
gate. No backend may derive epoch from status or make Server own it.

### Approval checklist

- [ ] Member 1 approves Agent lifecycle, unchanged core use and proposed CLI.
- [ ] Member 2 approves simulated implementation ownership and this one interface.
- [ ] Both approve exact signatures, value ownership, event ordering, bounds,
      SAFE fence/instance rules and shutdown.
- [ ] Both decide R1/R2/R3, record scope and required regressions; R4 accepted.
- [ ] Both explicitly approve initial **R1(a), R2(a), R3(a) and R4** as proposals,
      including per-complete-control backend turns inside one parser feed.
- [ ] Both approve STOP→latest-fence SafeApplied/readiness verification before
      UNSTOP success, and the bounded missing-confirmation fault→unready→SAFE→
      core-unstop negative-result fallback with sequence consumption.
- [ ] Both acknowledge the exact blocker to non-faulting pending-SAFE NOT_READY
      without overwriting meaningful reason; no hidden arm/sequence machine.
- [ ] Both approve simulator unknown-snapshot fail-closed behavior and keep
      delayed physical ACK/SAFE/unknown-state telemetry/serial issues deferred.
- [ ] Review contract-to-source consistency and unresolved limitations independently.
- [ ] No public header/code edit until approval; any future core/protocol change
      has its own authorized reviewed task.
- [ ] Later tests A1–A12 and deterministic O1–O5 in Agent spec assigned;
      O1–O5 are **NOT IMPLEMENTED / NOT RUN** by I-02-R1. Real Controller integration
      remains a separate prerequisite, not supplied by backend contract approval.

**Explicitly deferred:** implementation, commits/PRs, public-header changes,
ESP32 serial protocol/bench timeouts/physical watchdog, graphical simulator/world,
visualizer, multi-pair load, production safety/security. Agent/backend runtime,
genuine E2E and hardware are **NOT TESTED** by I-02.
