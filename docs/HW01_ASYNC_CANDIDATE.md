# HW01-B local asynchronous Agent candidate

This scoped candidate implements the owner's D01–D05 decisions against
`85d24113c2a6a5eeb4d1e1eba42c9a99f897bf85`. It does not amend frozen contracts,
assert both-owner approval, implement a hardware adapter, or establish physical
safety. Review this note alongside the existing Agent/backend contracts and
VCTL v0.4 §§18–20, not as a replacement specification.

## Command and permission ownership

VehicleSafety remains the sole sequence, permission, epoch and network-freshness
authority. `control()` returns an immediate receipt decision. Its optional command
now reserves the **issued** slot only when that slot is empty. Otherwise the core
replaces one latest-unsubmitted record, including its original receipt time.
AgentApplication admits CONTROL_RECEIVED before submission; failed admission
retires the episode instead. Direct core users must submit only returned commands
and explicitly call `release_latest(now)` after issued work resolves.

An exact timely issued acceptance remains valid even with a newer retained input.
It advances accepted correlation for that issued token, never for the latest
network input. After a bounded event turn, at most one latest record is released
if armed, healthy, coherent and fresh, with matching epoch and arm watermark.
Submission does not synchronously wait, drain until success, or release another
command in the same turn. Immediate backends retain per-frame progress.

Every eligible valid network receipt refreshes the 250 ms freshness episode.
Acceptance and promotion do not. The application scheduler reads that deadline
directly from the core, avoiding an independently cached stale deadline.
STOP, watchdog, fault, lifecycle loss and shutdown retire both records. Checked
epoch exhaustion permanently inhibits arming/acceptance without wrap or reuse;
SAFE requests and resource cleanup remain possible.

## SAFE, health and knowledge

Application `ready_` tracks announced backend capability; core readiness is an
arming gate. Each SAFE request closes that gate without erasing STOP, timeout
or fault reason. Ordinary pending SAFE is not itself a fault. Fresh early UNSTOP
is consumed once by the core and returns existing NOT_READY (2), replay returns
STALE_SEQUENCE (4), and confirmation does not replay either request. Actual faults
retain BACKEND_FAULT precedence. SafeApplied alone cannot clear a fault;
Recovered still requires current confirmed neutral. Already-armed negatives
remain unchanged.

Known prior active truth may coexist with a pending ordinary update. Expected
healthy unknown state is tolerated only with an owned issued or unresolved SAFE
transaction; it drops unsent telemetry, never creates a known value. Required
100 ms sampling applies normally. Without physical opt-in, unresolved truth takes the
existing fault and one bounded SAFE restoration turn, followed by truthful neutral or
session retirement. Partially transmitted frames complete without splicing or the connection closes.

For FINAL-DEMO-01, Dev1 approved the opt-in exception only for `--backend physical`.
At a due sample the Agent drops unsent telemetry while healthy and ready with its own
unresolved SAFE fence and a valid ready, non-faulted backend snapshot reporting
`safe_pending`. When backend service confirms the latest fence, the Agent can send
truthful neutral and resumes the prior cadence. A deferred sample wakes for backend
progress or the deadline of the oldest unresolved fence. The earlier of the Agent's
1500 ms confirmation cap and backend deadline applies across repeated STOPs. A fault,
unready/invalid snapshot, or exhausted budget takes the same fail-closed path.
VCTL 250 ms freshness and immediate STOP invalidation still apply. Simulation keeps
a grace of zero. Both owners must review the integrated implementation before merge.

Repeated fault notifications preserve the first unresolved fault SAFE attempt.
Repeated SAFE requests may advance the fence but **the backend must preserve the
oldest unresolved absolute safety deadline**.

## Trusted backend obligations and shared review

VehicleHardwareInterface declarations and Command fields are unchanged. A future
adapter must privately enforce nonreused device sessions, exact request/token/axes
correlation, duplicate/reordered event filtering, temporal snapshot validity,
absolute configurable acceptance/SAFE/knowledge deadlines, cancellation and
fencing. The Agent cannot independently detect a perfectly coherent dishonest
snapshot or a perfectly matching obsolete device event without those guarantees.
Fixture session/expiry tests do not qualify an actual adapter.

D05 preserves the already-CONTROLLED, genuinely confirmed prior target during a
new ordinary update. “Remains SAFE before acceptance” in §20 is interpreted here
as the first acceptance of an episode; changing every update to SAFE would cancel
continuous control. Both owners must review this interpretation and D01–D04
observable semantics before merge. No frozen text was silently changed.
Dev2 physics may evolve independently of active-setpoint acceptance; it must not
mistake accepted normalized axes for achieved speed/steering or measured stopping.

## Reproduction and limits

```bash
make CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O2 -g' test-hw01-async
./build/tests/test_hw01_async --require-async
./build/tests/test_hw01_async --require-delayed-safe
./build/tests/test_hw01_async --require-pending-unknown
make CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O2 -g' test
```

The maintained test uses actual production components and B04 clock/I/O seams,
not another Agent. Test-only backend delays/deadlines are not physical budgets.
The unchanged historical HW01-A instrument and its baseline failures belong to
the external report; the HW01-B report records exact command exits and provenance.
The old overlapping-delay fault and early-UNSTOP fault expectations are deliberately
superseded only in this authorized scope. Wrong tokens/axes, late activation,
lost events, overflow, due-sample unknown and lifecycle negatives remain strict.

No callback preemption or hard realtime guarantee exists. No Linux-only design
can ensure motor shutdown through an unavailable device link. Device watchdog,
authentication/replay/session design, safe-output policy, firmware, measured
actuator response, VM/host pause and power-loss qualification remain future work.
VCTL sender-age/rearm and sustained-unknown telemetry limitations remain explicit.
