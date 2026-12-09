# B05 implementation contracts — proposals

**Status:** Review inputs for [R02–R05](DEVELOPMENT_ROADMAP.md#decisions-before-dependent-work). The architecture and demo define approved product requirements; existing CLI, wire, Agent/Safety and backend contracts govern current behavior. Local interfaces below are proposals, even where the shape is concrete. Use monotonic clocks; proposed local IPC age uses same-host Linux `CLOCK_BOOTTIME` on both ends. Existing network/Safety clocks and deadlines stay unchanged.

## Controller and panel — R02

Proposed `vctl-controller --input gui-v1` uses the existing Controller socket loop, `ControllerStateMachine`, `ControllerTx` and publication schedule. Default CLI keeps Enter, display and idle behavior. Do not synthesize CLI commands or interpret display text as transactions. The panel owns one child through private nonblocking stdin/stdout pipes; use argv without a shell, a per-child private `VCTL_PSK_HEX` environment and closed unrelated descriptors.

Proposed local entrypoints (not available at baseline):

```text
controller_gui.py --controller PATH --host IPV4 --port PORT --id ID --psk-file PATH
demo_gui.py --controller PATH --host IPV4 --port PORT --roster PATH [--seed INT]
```

The Demo roster has `roster-v1` and 1–16 records of unique `pair_id controller_id vehicle_id psk_file`. Resolve secret paths relative to the roster and load one valid hex secret per child privately. The Server pair file remains authoritative. Never include secrets in pipes, argv, output or fixtures.

### Pipe records and resource bounds

ASCII LF records, at most 512 bytes including LF, one writer. `n` is strictly increasing per child; `epoch` scopes input ownership; `ms` is source capture time. `arm` is 0 before eligible OK and thereafter is the echoed completed transaction correlation, not a GUI-chosen wire sequence. Fully parse and range-check numbers before narrowing; no wrap.

```text
V1 SOURCE <n> <new_epoch> <ms> IDLE|MANUAL|AUTO
V1 KEYS <n> <epoch> <ms> <arm> <mask>
V1 AUTO <n> <epoch> <ms> <arm> <throttle> <steering>
V1 ARM <n> <epoch> <ms>
V1 STOP <n>
```

| Input | Proposed admission and effect |
|---|---|
| `SOURCE` | Install a new ownership epoch and role, revoke old input and arm; do not arm. Report actual local commit as specified under transfer. Reject stale role actions, leaving failed transitions disarmed. |
| `KEYS` | Current MANUAL epoch only. Low three bits encode Space, left and right; a valid all-up sample carries liveness but repeated all-up does not renew quiet-idle. Stale/obsolete ordinary samples never renew authority. |
| `AUTO` | Current AUTO epoch only, exact bounded target table below; never replay the previous source's draw. |
| `ARM` | Explicit action on the stable live current epoch, subject to the readiness and keyboard checks below; does not carry a target or a GUI-chosen VCTL sequence. |
| `STOP` | Unconditional local stop on the owned pipe; no epoch, age or arm prerequisite and no deferred wire effect offline. Syntax/framing/record-number faults and partial EOF still retire the session fail-closed. |

Action/sample ages must be nonfuture and <150 ms at processing; obsolete epochs, invalid data and stale input cannot gain authority. The `arm` correlation applies to ordinary motion after eligible OK. R02/R03 still must fix number widths/ranges, whitespace and reserved-bit rules, stage-specific role support, exact epoch/record/arm validity and rejection versus retirement for each invalid input class.

- Verify atomic writes ≤512 bytes with `PIPE_BUF`; fixed partial-line buffers, one replaceable ordinary sample per writer before admission, one pending required GUI action per child. Bound child processing to one 2 KiB read/pass and four admitted inputs/actions per child per 50 ms GUI cycle; cap GUI reads per child/tick and keep latest status. Coalesce superseded ordinary records and process revocation/STOP before publication. Budget violations fail closed.
- Ordinary `EAGAIN` drops the sample; output pressure drops/replaces unsent status. STOP invalidates ordinary intent and supersedes unsent UI actions. Blocked required write, failed confirmation, protocol failure or status stale at ≥500 ms inhibits control and retires/reaps the affected child. Handle SIGPIPE, EPIPE, EOF, GUI exit and child crash without blocking diagnostics or deadline work.
- Start IDLE/STOPPED with zero axes. Restart failed children explicitly with empty input. On exit request STOP best effort, close pipes and bounded TERM/KILL/reap (1 s grace, no blocking UI); pipe/socket loss does not prove STOP delivery. Proposed machine connect bound 3 s; preserve 7 s auth from established TCP and 1 s matched UNSTOP deadline from full local transmit. Correct immediate-success connect and validate wire phase/direction/enum before state changes. Preserve CLI except reviewed defect fixes/necessary compatibility tests.

#### STATUS record — field order for review

One fixed-order full snapshot, ≤512 bytes with LF, numeric enum fields and `-` for unknown. The following is the proposed logical field order; whitespace wraps for readability. The exact token arity and domains are **pending R02/R03**, not a parser contract yet.

```text
V1 STATUS <boot_ms> <serial> <epoch> <mode> <transition> <committed_source_n>
  <connection_auth> <peer> <operator> <desired_throttle> <desired_steering>
  <unstop_seq> <unstop_result_or_timeout> <unstop_full_tx>
  <vehicle_mode> <vehicle_reason> <vehicle_ms>
  <telemetry_seq> <telemetry_applied_seq> <telemetry_throttle> <telemetry_steering> <telemetry_ms>
  <failure>
```

Connection/auth must distinguish rejection from authenticated but peer OFFLINE. UNSTOP fields describe the current or latest completed transaction and its local full-TX state; a timeout must be distinguishable from a validated wire result. The Vehicle and telemetry groups reflect the latest validated wire state for the current peer, separate from local authority and desired axes. Refresh on transitions and every 100 ms, latest only. Scope the cache to fresh child/socket/peer episodes; invalidate retired peer data. Coalescing preserves the latest transition/transaction until superseded. No human strings, secrets or required output queue. Terminal status is best effort; absent output and EOF do not imply success.

**R02/R03 before dependent implementation:** record the final one-line grammar, whether connection and auth are distinct fields, numeric codes for every local enum/flag (including timeout and failure), how validated wire enums are represented, ranges for counters/axes/timestamps and exactly which slots get `-` in each lifecycle state. Decide whether any token can be omitted; do not infer this from a C++ enum ordinal. Agree how a coalesced snapshot carries current transfer commit and revocation. Share positive and negative records across Controller and panel, including startup, rejection, peer retirement, pending/full-TX/timeout/OK, STOP commit and stale status.

### Keyboard, leases and arm

Verify A's actual environment before choosing the simplest supported frontend. The reviewed proposal is Python 3/Tk on local Linux Xorg/X11 with a small X11 focus/key-map binding (`XGetInputFocus`, `XQueryKeymap`, keysym-to-keycode). If selected, verify driving-area and X focus around the query and validate keyboard mapping; mapping change/failure invalidates input. Wayland/XWayland/remote/headless key capture was outside this initial proposal. Test sustained key state on the actual supported desktop.

- Sample every 50 ms on the UI loop (earlier coalesced edge within budget); tag before capture, discard over-age results. Reject motion in editable/unfocused areas or conflicting modifiers. Focus loss immediately requests STOP, with independent periodic focus verification for lost key-up. STOP and deliberate UNSTOP remain usable in the panel; a selector/dialog or pre-arm hold confers no authority.
- During WAITING/ARMED/PUBLISHING, proposed 150 ms source-liveness lease from genuine timestamped samples, including all-up, and 2000 ms MANUAL quiet-idle since deliberate UNSTOP or last genuine driving input. Real all-up edge counts once; repeated all-up, old held state, publication/network traffic and key repeat do not reset idle. Fresh focused pressed state is ongoing activity beyond two seconds; WAITING accepts liveness only (no setpoints/held-key idle extension). Check both deadlines before IPC/RX/TX/publication and again before send; no fresh source means no publication. Expiry cancels arm/intent with one existing `OPERATOR_IDLE` STOP attempt if eligible; focus loss and explicit revocation use `USER_REQUEST`.
- ARM requires stable, fresh current source, authenticated/ONLINE, locally STOPPED and (MANUAL) focused all-up. Only current matching full-TX UNSTOP_OK while live can arm. Then accept only capture after OK dispatch with returned `arm`; MANUAL observes all-up then new press, AUTO takes a fresh draw. Stale keys, pipe bytes, epochs or old OK cannot rearm.
- On current peer loss, failed UNSTOP, fault or newly reported safety STOP/timeout, revoke live input/arm before more output; machine path latches STOP and inhibits AUTO, with no implicit retry. Evaluate fresh validated status in stream order, not cached SAFE on OK. A pre-OK status reflecting the just-ordered explicit STOP is historical, not proof of STOP delivery; fault/loss during WAITING cancels. New relevant SAFE after OK wins, including one read with OK+fault. Fail conservatively if ambiguous; use Agent readiness/fence for rearm, never neutral telemetry as proof.

## Transfer and bounded AUTO — R02/R03

Disable ordinary output for both children; clear their manual/random intent. Send new epochs to departing child → IDLE and incoming child → MANUAL. Each locally STOPs, cancels intent/arm, discards unsent ordinary control and zero-byte old UNSTOP through current TX rules. Finish partial frame and preserve earlier required order before STOP, or close the stream. No next-source UNSTOP while STOP remains in local TX. Commit selection only after both current epoch/role reports are STOPPED with required prior TX drained (or no eligible wire STOP offline). Proposed absolute 1 s handoff/STOP TX budget from request/admission; on uncertainty abort, keep destination disarmed, retire failed child and require new selection. Healthy sessions stay authenticated. An already sent frame may still arrive before STOP; remote behavior depends on existing ordering, SAFE and watchdog, never on map status or remote ACK.

One optional seeded `random.Random` per configured pair (seed plus stable index). Only explicitly enabled nonselected AUTO and deliberate matched UNSTOP permit it. Every 500 ms choose equally from `(40,0)`, `(40,+35)`, `(40,-35)`, `(0,0)` and sample intent every 50 ms via `AUTO` with the same short lease, no human quiet-idle credit or catch-up. No pose feedback or navigation. Explicit STOP_ALL/GUI exit revoke all; focus loss revokes MANUAL; collision, safety STOP/fault, EOF, offline or expiry inhibit the affected source. Deliberate re-enable/arm and new draw or key after recovery; unaffected AUTO continues. Staging may keep unselected pairs IDLE; final demo includes AUTO.

## Physics and Agent composition — R04

Concrete proposed `vctl::backend::PhysicsBackend` implements the existing [`VehicleHardwareInterface`](../src/backends/vehicle_hardware_interface.hpp) and owns one [`Physics2DModel`](../src/backends/physics_2d_model.hpp), one accepted target snapshot, one pending SAFE fence, one staging slot and fixed 16-event FIFO plus reserved overflow Fault. Proposed `pose() const noexcept` returns existing `VehicleStateSnapshot` by value; it is not a virtual interface change. Prepare validated immutable dimensions/dynamics/obstacles and the selected spawn before networking; no I/O, allocation, callback or external worker in backend service. The constructor signature, config ownership/lifetime and invalid-pose exposure must be reviewed and documented under R04 before implementation or Agent composition relies on them. Leave logical `SimulatedBackend` and HW01 unchanged.

| Operation | Proposed contract |
|---|---|
| Startup | Unready/unknown, SAFE pending. After startup fence, reserve both events and emit known-neutral `SafeApplied(F)` before `Ready` on bounded service. Neither arms the Agent. |
| Submit | `Queued` only for validated exact nonzero `{sequence,epoch}` and normalized axes with healthy known readiness. One stage, next bounded service turn (normally that Agent per-frame turn), not artificial waiting or another latest queue. Occupied slot refuses/fails closed. Reserve event before updating target/snapshot and emitting exact `Accepted`; never on submit. |
| Step | Fixed 50 ms; first at first acceptance +50 ms; another target never postpones it. If step and acceptance due, step prior target first; collision/invalidity faults before acceptance. At most one step/turn; arithmetic skip, fault neutral if ≥50 ms late, no backlog/large `dt`. `next_deadline` includes due event/SAFE/acceptance or next step, null when quiet. Existing Agent freshness checks win at coincident deadlines. |
| SAFE | New positive increasing fence immediately clears staged/active work, cancels tick and emergency-stops without changing pose. Ignore obsolete/duplicate IDs. Reserve event, then confirm only latest fence with known zero axes and no resurrection. Overflow explicitly faults/quarantines. Retired events retain old identity; ordinary causal order maintained and fault before later fault SAFE confirmation. |
| Fault and end | Collision, invalid state or severe lateness inhibit work and latch fault (`DeviceFault`, `EventOverflow` for capacity). Confirm SAFE if known, suppress invalid nonfinite pose, no `Recovered` or reinitialize; deliberate restart. Existing runtime 1 s shutdown failure path if current SAFE unconfirmed. Idempotent teardown neutralizes without fabricating confirmation. Pending ordinary SAFE alone is not an HW01 fault. |

Accepted normalized axes/sequence (including genuine accepted zero) are distinct from achieved velocity, position and wheel angle. Neutral coasts; emergency stop zeros velocity, freezes pose and leaves the last simulated wheel angle.

Proposed `--backend physics --world PATH [--pose-socket PATH]` loads valid immutable world and checks `--id` spawn before network; reject mismatched options, retain `--backend simulated` and existing waits. `main.cpp` transfers unique ownership to `AgentRuntime`; any borrowed `const PhysicsBackend*` is scoped to runtime ownership. Sample after `runtime.step()` outside backend service; when enabled cap poll wait to next 100 ms observation deadline, with one final best-effort sample. No map dependency or runtime thread.

## World file — R04

Proposed bounded ASCII `world-v1` file (≤8 KiB):

```text
world-v1
ARENA width height
VEHICLE length width wheelbase max_speed max_accel friction_decel max_steer
OBSTACLE min_x min_y max_x max_y
SPAWN vehicle_id x y heading
```

Exactly one ARENA and VEHICLE, zero to 32 OBSTACLE records, one to 16 SPAWN records. Canonical unique Vehicle IDs per [VCTL identity rules](PROTOCOL_SPEC_v0.4.md#61-client_id); complete decimal tokens, finite bounded geometry/dynamics, positive valid dynamics, nondegenerate obstacles, in-bounds collision-free spawn footprints and normalized heading. Baseline model defaults use a 20 × 15 m arena. Model validates footprints; position in metres, heading in radians, +X right, +Y up, positive heading CCW, Canvas inverts Y. No hardcoded JS geometry.

**R04 before world implementation:** document accepted line order, spacing/decimal syntax and inclusivity, per-field numeric/precision bounds, geometry relationships, collision policy at boundaries and normalization; do not infer validation limits from model defaults. Both implementations hash the exact file bytes with SHA-256. Approve one shared nonsecret world fixture with expected hash, coordinates and spawns plus rejected cases; the Agent-side parser lands with A and map-side parity with D.

## Local observation — R05

- **Publisher:** one best-effort nonblocking close-on-exec `AF_UNIX/SOCK_DGRAM` `sendto` per 100 ms; no disk I/O in service or relay. Private same-UID 0700 run directory, configured socket path and per-ID nonblocking startup lock. Missing socket, dropped/truncated packet or receiver pressure do not affect core behavior. One ≤512-byte ASCII `POSE1 world_sha256 vehicle_id incarnation_start_ms run_id sample_seq source_ms auth peer fault valid x y heading velocity wheel_angle`. Use random incarnation ID and nonwrapping positive sequence; represent invalid pose explicitly absent. Status observation gives no control authority.
- **Receiver:** bound by roster/world; same UID via `SO_PASSCRED`, reject unknown IDs/hash, malformed/truncated, future/expired, wrong writer and nonincreasing sequence. Recognize newer incarnation only with newer start time/sample, reject old and mark contradictory identity unknown. Starts empty; reset slot on restart and mark stale at source age ≥300 ms including queue time. Rebind known stale socket only in private run directory under map singleton lock. Observer restart independent of Agent.
- **Map:** proposed one Python stdlib selectors loop on B with loopback fixed GET routes/assets, `GET /poses` polling at 10 Hz, one outstanding request, no SSE/CORS. Bound to four clients, 4 KiB request header, ≤32 KiB response, absolute 1 s read/write limits, partial cursors and fair budgets (e.g. 32 datagrams/four client visits per pass); close after response. No detached worker, shared double buffer, blocking client send or mutation route. Mark stale/unknown without extrapolation; browser timing observational. Reuse suitable drawing code; agree with Dev2 before retiring legacy web code.

**R05 before producer/consumer implementation:** fix delimiter/end-of-record and exact field count, hash representation and run ID serialization/width, timestamp and counter ranges, status/valid encodings, valid decimal pose syntax/precision/ranges, and whether invalid pose omits the five pose slots or uses placeholders. Invalid data must never look like known zero pose. Specify duplicate/incarnation handling (including equal boot milliseconds) and the stale/unknown snapshot format the browser consumes. Share byte-level packet fixtures for fresh, invalid, stale, future, malformed, wrong UID/ID/world, duplicate and replaced-incarnation cases; publisher and receiver must agree. Pose uses existing model coordinates, velocity in m/s and wheel angle in radians.

## Approval deliverables

Record the approved details and common fixture expectations in this repository before editing dependent code. B05 package authorization and any required contract amendments are separate.

| Gate | Required record | Holds |
|---|---|---|
| R02 | Both owners approve machine grammar/validation, enum and unknown tables, pipe/status budgets, verified desktop assumptions and GUI-only idle/AUTO policy. Coordinate reviewed behavior amendments using [DIC-1](DEVELOPMENT_INTEGRATION_CONTRACT.md#8-change-control-and-when-a-conversation-is-necessary); stop for the originating protocol update where required. | C1/C2 machine/panel behavior and E AUTO. |
| R03 | Both owners approve SOURCE/epoch and commit semantics, status fields, exact handoff budget start and fault/ordering cases; Dev1 reviews local TX ordering and remote limits. | Transfer-dependent C1/driver work and E. |
| R04 | Both owners approve the concrete constructor/config ownership and pose boundary, service/fault policy, exact world grammar/bounds and shared world fixture; review build/test changes. | A and corresponding composition/world use in B/D. |
| R05 | Both owners approve exact POSE1 and map snapshot schema, fixtures, trust/locking/lifecycle model, observation limits and legacy disposition. | B publisher and D observer work that relies on those interfaces. |
