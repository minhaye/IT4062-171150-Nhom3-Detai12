# Proposal: opt-in SAFE confirmation grace for slow device backends

**Status:** Proposal for joint review. It changes the observable behaviour of the HW01 Agent core
(telemetry sampling while a SAFE confirmation is outstanding) **only for a backend that opts in**. It is
not merged anywhere, and it does not amend the frozen contracts. Both owners must approve it (see
[TEAM_ENGINEERING_RULES §2](TEAM_ENGINEERING_RULES.md)).

## 1. Problem

[`HW01_ASYNC_CANDIDATE.md`](HW01_ASYNC_CANDIDATE.md) (Required 100 ms sampling) and
`AgentApplication::sample_telemetry()` apply this rule: at a due 100 ms telemetry sample the snapshot must
be coherent; an unresolved SAFE takes the fault path, one bounded SAFE turn, then session retirement.

That is correct for a backend that confirms SAFE within one turn. A physical backend behind a BLE hop
cannot: a STOP confirmation is one acknowledged exchange (measured Windows DRIVE ACK 89–104 ms, outliers up
to 158 ms), plus up to one exchange already in flight. Every STOP, and every Controller ONLINE (which issues
a SAFE fence), therefore sits unresolved across a 100 ms sample and the Agent application becomes unhealthy.
This is fail-closed but makes normal operation (STOP, then deliberate UNSTOP) unusable. "Unhealthy" is
severe: `AgentRuntime::disconnected()` reconnects only a healthy application, so otherwise the Agent
**process exits with code 1** (`failure=resource`, then shutdown) and must be restarted by the operator.
In the tables below "retired" means exactly this.

Start order is related: a Controller that goes ONLINE before the backend has confirmed its first SAFE fence
(for example while the bridge is still connecting to the car) triggers the same exit even with this proposal,
because the grace is bounded (1500 ms) and a real BLE scan and connect can take longer. The runbook therefore
starts the Controller only after the backend is ready.

## 2. Evidence (observational, scripted fake bridge over loopback TCP; not BLE hardware)

Probe: `tests/test_physical_agent.cpp` (production `AgentApplication` + `PhysicalBackend` + scripted bridge
with a fixed ACK delay, real steady clock, 20 Hz CONTROL_STATE stream, STOP issued at ten phases of the
100 ms telemetry cycle). `make probe-physical-agent` on the physical-backend branch; the "with grace" rows
build the same probe with `-DVCTL_SAFE_GRACE_MS=1500` against this patch.

| ACK delay | Unchanged core: Controller ONLINE | Unchanged core: STOP retires session | With grace 1500 ms |
|---|---|---|---|
| 0 ms (control) | survives | 0 / 10 | 0 / 10 |
| 20 ms | survives | **2 / 10** | **0 / 10** |
| 40 ms | survives | **3–4 / 10** (two runs) | **0 / 10** |
| 90 ms | survives (borderline) | **10 / 10** | **0 / 10** |
| 160 ms | **retired** | 10 / 10 | **0 / 10** (ONLINE also survives) |

With grace, steady driving at 90 and 160 ms delay is identical to the baseline (38 and 37 of 40 controls
applied, 21 telemetry samples in 2 s, applied throttle 60). NOT TESTED: real BLE/Windows latency, the
production Server and Controller binaries against a grace-enabled Agent.

## 3. Change

`AgentApplication` gains an optional constructor argument `safe_confirmation_grace` (default `0 ms` =
exactly the current behaviour) and `RuntimeConfig::safe_grace` plumbs it through `AgentRuntime`.

When a sample is due, the snapshot is not coherent, **and** all of the following hold, the sample is dropped
(never encoded from unknown values) and retried on the next service turn:

* grace > 0 and the Agent has no fault (`faulted_` false);
* a SAFE fence owned by the Agent is unresolved (`confirmed_fence_ != fence_`);
* the oldest unresolved SAFE is younger than the grace (a newer fence never restarts it);
* the backend snapshot is `ready`, not `faulted`, and reports `safe_pending`.

Otherwise the unchanged path runs (fault, one bounded SAFE turn, retirement). The consumed
`telemetry_seq` is unchanged by a dropped sample (Server allows gaps; the sequence stays strictly
increasing). A backend must still bound its own SAFE confirmation and report `SafeTimeout` (the physical
backend does: default 1500 ms), which immediately returns to the unchanged retirement path.

Files: `src/vehicle/agent_application.{hpp,cpp}`, `src/vehicle/agent_runtime.{hpp,cpp}`. Nothing in
`include/vctl/`, the wire protocol, VehicleSafety, `VehicleHardwareInterface`, the Server or the Controller
changes. Enabling it for the physical backend is one line at the composition root
(`config.safe_grace = 1500ms` when `--backend physical`) in the physical-backend branch.

## 4. Safety argument and what does not change

* STOP/SAFE ordering, receipt ordering, generation/epoch ownership, bounded queues and the SAFE state are
  untouched. The core still reports unresolved truth as unknown, never as zero or neutral.
* `shutdown_safe()`, `coherent_snapshot()`, `confirmed_neutral()` and fault handling are unchanged. Nothing
  is armed or released earlier: grace affects only the telemetry sample decision.
* Telemetry is not produced during the grace, so the Controller sees no new sample rather than a false one.
  Its length is bounded by the grace and, in practice, by the SAFE confirmation (~100–200 ms).
* A backend that is `faulted`, not ready, or not reporting `safe_pending` gets no grace.

## 5. Risks and open questions for the owners

1. Decision: accept an Agent-side grace constant (1500 ms proposed) or move the bound entirely to the
   backend's reported SAFE deadline? The patch keeps both (Agent cap + backend `SafeTimeout`).
2. No stale-telemetry timer was found in the Server or Controller sources/specs reviewed (Server allows
   `telemetry_seq` gaps). A review of Controller display behaviour with a ≤ 200 ms gap is still needed.
3. This reinterprets "Required 100 ms sampling is not postponed" for opt-in backends. The HW01 text and
   test H29/H30 describe the default and are unchanged; H43 covers the opt-in variant.
4. Real BLE latency was not measured by this proposal.

## 6. Tests

* `tests/test_hw01_async.cpp`: **H43** (new) — grace keeps the session through a 150 ms SAFE; sample after
  confirmation is genuine neutral; grace expiry retires without extension; a fault is not tolerated;
  grace 0 keeps the old retirement; repeated STOPs do not restart the oldest deadline.
* All previous groups (H01–H42, including "lost SAFE retires at 100 ms" and "unknown at 100 retires") pass
  unchanged.
* Full `make test` on this branch: exit 0 (strict `-Wall -Wextra -Wpedantic -Werror -O0 -g`, GCC 15.2).
  `make test-dashboard-js` was not run here (no Node in the build environment).
