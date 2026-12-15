# Physical-vehicle integration — implementation and evidence report

**Branch:** `feature/dev2-physical-vehicle-demo` (not committed or pushed; no PR opened). **Base:** `main` at
`690e9f6c8cb02224d731845f9f169636cf337663` (merge of PR #30). **Status:** software implemented and qualified against
a **mock** BLE device only. Real Windows/BLE operation and the physical car are **NOT TESTED**; a mock PASS is
enough to review the implementation but does not make the vehicle demo physically complete. Runbook:
[PHYSICAL_DEMO_RUNBOOK.md](PHYSICAL_DEMO_RUNBOOK.md). Companion proposal for a core issue found on the way:
PROPOSAL_SAFE_CONFIRMATION_GRACE.md (`docs/PROPOSAL_SAFE_CONFIRMATION_GRACE.md` on branch `proposal/hw01-safe-confirmation-grace`; not part of this branch) (separate branch, **not** applied here).

## 1. What was added

| Path | Purpose |
|---|---|
| `bridge/vctl_ble_bridge.py`, `bridge/README.md` | Windows TCP→BLE bridge (one client, one BLE exchange in flight, latest-only, STOP priority, `--mock`); wire format in the README |
| `bridge/ble_car.py` | Dev1's BLE V1 transport, **unmodified** (SHA-256 `a302b4c0…689a`) |
| `src/backends/physical_backend.{hpp,cpp}` | `PhysicalBackend`: the Agent's `VehicleHardwareInterface` over the bridge link |
| `src/vehicle/{main.cpp,agent_runtime.*}` | `--backend physical`, `--bridge-host`, `--bridge-port` (rejected for other backends) |
| `src/controller/tui_{input,view,terminal}.hpp`, `main.cpp` | `--tui` terminal UI (separate mode; legacy CLI/web paths unchanged) |
| `tests/` | `test_physical_backend.cpp`, `fake_physical_bridge.hpp`, `test_physical_agent.cpp` (observational), `test_physical_e2e.py`, `test_tui.cpp`, `test_controller_tui_pty.py`, additions to `test_vehicle_cli.py`; `bridge/tests/test_bridge.py` |
| `Makefile` | targets `test-bridge`, `test-physical-backend`, `test-physical-e2e`, `test-tui`, `test-controller-tui`, `probe-physical-agent` (observational, not in `test`); the first five are part of `make test` |

Not changed: VCTL wire format, `include/vctl/*.hpp`, the Server, VehicleSafety, the HW01 Agent core, the web
dashboard and `vctl-fleet.sh`. No firmware, GPIO, motor-count or 4WD knowledge exists host-side: the only
vehicle abstraction is logical left/right signed duty (grep of the new host files finds none; only comments
mention firmware).

## 2. Design decisions and deviations

1. **Fixed-size binary bridge frames** (10-byte request, 13-byte reply) instead of JSON: no parser on the C++ side, exact
   bounds. The handoff allowed either.
2. **ARM mapping:** ARM is sent only for the first normal command after a confirmed SAFE fence; `UNSTOP OK` is network
   permission, not a BLE ARM. Reconnect, recovery and the bridge idle watchdog never ARM or replay.
3. **One request outstanding** between backend and bridge; a late reply to a SAFE-retired DRIVE cannot become `Accepted`.
4. **Mixing** `L=clamp(t+s)`, `R=clamp(t−s)`, duty `|v|·255/100`, ties toward zero (the handoff's own example 70 → 178 fixes this).
5. **TUI** reuses the existing command gate (`apply_command` for STOP/UNSTOP, the state machine for setpoints); stdout/stderr
   are redirected into an on-screen event list; no second wire implementation.
6. **Demo 1 not redesigned.** The existing fleet/dashboard/map demo already meets the required networking proof;
   only a runbook entry and re-verification were added (no behaviour change).
7. **Core issue found, not fixed here:** see section 5. A separate proposal exists; nothing in the Agent core changed.

## 3. Test matrix P01–P14

Labels: PASS = executed, exit 0, mock/simulated evidence only; PARTIAL = part executed; NOT RUN = needs hardware or
an environment not available. Physical evidence for every row is **NOT RUN**.

| ID | Result | Evidence (exact commands in section 4) | Gap / disclosure |
|---|---|---|---|
| P01 | PASS | Strict build (`-Wall -Wextra -Wpedantic -Werror`, GCC 15.2) and the full existing regression pass on base and on the branch | simulator/spatial/CLI/web paths unchanged |
| P02 | PASS | `test_physical_backend`: four directions, neutral, saturation, ties toward zero, full 201×201 range with odd symmetry | |
| P03 | PASS | `bridge/tests` over real TCP: split byte-by-byte, coalesced, bad magic/op/range, non-increasing id, EOF, second client; backend: split STATUS and replies | frames are fixed size, so "oversize length" cannot occur; buffers are 10/13 bytes |
| P04 | PASS (mock) | `SimBleClient` with firmware-like ACKs: startup STOP, ARM, DRIVE, neutral, PING, STOP; identity, armed flag, BLE sequence | real BLE: **NOT RUN** |
| P05 | PASS (mock) | ACK delays 70/90/140/160 ms accepted serially; over budget (500 ms), silent, wrong-sequence, duplicate, rejected, link-loss → session fault, STOP, no retry; backend equivalents | |
| P06 | PASS | STOP/SAFE during pending ARM or DRIVE: no stale DRIVE reaches the device, no late `Accepted`, latest fence only, oldest SAFE deadline not restarted | |
| P07 | PARTIAL | Backend-level: startup SafeApplied→Ready, exact `Accepted` token/axes, known/unknown snapshot, Fault/Recovered, initialization fault, shutdown. Agent-level: `test_hw01_async` (existing) and the end-to-end test | early UNSTOP rejection while the backend is unready is not asserted by a dedicated test |
| P08 | PASS (short) | Latest-only under a 20 Hz stream against an ~11 Hz device (one reply per request, fewer device writes than requests); 2 s steady driving with the real Agent at 20/90 ms ACK: 40 controls sent, last applied control seq 41/38, 20–21 telemetry samples | no multi-minute soak |
| P09 | PARTIAL | Lost ACK, bridge kill, link loss: Fault, reconnect, real STOP fence, Recovered, **no ARM/DRIVE replay**, new UNSTOP required (backend, bridge and end-to-end tests); bridge disappearing fails the Agent closed | Server kill, Controller kill and Agent `kill -9` with the physical backend: NOT TESTED; physical checklist pending |
| P10 | PASS (pty) | Pure logic (keys, fragments, lease, conflict, power, event capture, rendering) and the real Controller in a pty: R, arrows, STOP (Space/X), Q, +/-, fragments, expiry, conflict, terminal restore on Q/SIGTERM/errors | real SSH/VM terminals and key-repeat feel: NOT RUN |
| P11 | PASS | Existing regression includes the three-pair spatial/map fixtures; `make qualify-spatial-sixteen` (16 pairs); a manual 3-pair `vctl-fleet.sh start/status/stop` (8/8 processes, map HTTP 200, credentials removed) | simulation only; the dashboard was not re-driven in a browser |
| P12 | PASS (mock) | Real Server + Agent (`--backend physical`) + Controller + real bridge `--mock`; exact duties on the device, telemetry back, STOP disarms, re-arm needs ARM again, bridge loss fails closed and never resumes; TUI variant over a pty | **no claim of actual motion** |
| P13 | NOT RUN | Dev1 hardware acceptance; checklist in the runbook | |
| P14 | PASS (inspection) | Host code only knows logical left/right duty and the BLE V1 frame; the mock and any V1-compatible 2WD/4WD device are indistinguishable; no firmware compile in the Linux build | |

## 4. Commands and exit codes

Environment: Linux x86-64 (WSL2) with GCC 15.2.0, GNU Make 4.4.1, Python 3.14.4; Node v24.15.0 for the dashboard JS
(CI uses Node 22). Flags `-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g`. All loopback; no secrets recorded.

| Command | Exit |
|---|---|
| `make … check-toolchain api-check all test` on `main` before any change (base `690e9f6`) | 0 / 0 |
| `make … check-toolchain api-check all` on the branch | 0 |
| `make … -j1 -k all test` on the branch (final; 248 `PASS` lines, no `***`) | 0 |
| `node tests/test_dashboard_logic.js`; `node tests/test_map_logic.js` (equivalent of `make test-dashboard-js`) | 0; 0 |
| `make qualify-spatial-sixteen` | 0 |
| `bash scripts/dev/vctl-fleet.sh start 3 / status / stop` (manual) | 0 / 0 / 0 |
| `make test-bridge` (18 tests, ×4 runs); `make test-physical-backend` (13 groups, ×5 runs and `-O2`) | 0 |
| `make test-physical-e2e` (×≥8 runs); `make test-controller-tui` (4 scenarios, ×≥8 runs) | 0 |
| `make test-tui` (6 groups) | 0 |
| `make probe-physical-agent` (observational) | 0 |
| Proposal branch: `make … -j1 -k test` (includes new H43) | 0 |

Test sensitivity was checked by deliberately breaking the code. Of three backend mutations two were caught and one (stale
`Accepted` after SAFE) proved equivalent because a second guard also covers it; all five mutations of the key-decoder/intent logic and all three of the
Controller integration were caught; one initially missed mutation ("SPACE sends no STOP") exposed that the 2 s
operator-idle STOP could mask it, so those assertions now require STOP within 1.2 s.

## 5. Core issue: SAFE confirmation over a slow device ends the Agent

`AgentApplication::sample_telemetry()` (every 100 ms) requires a coherent snapshot. An unresolved SAFE at that
moment takes the HW01 fault path and then **fails the Agent application**; `AgentRuntime` reconnects only a healthy
application, so the Agent **process exits with code 1**. A physical STOP is confirmed by a device round trip
(measured 89–104 ms, up to 158 ms), so STOP and Controller ONLINE straddle a sample. Measured with the real Agent and a
scripted bridge (`make probe-physical-agent`, STOP at ten phases of the 100 ms cycle):

| ACK delay | STOPs that ended the Agent (unchanged core) | with the proposed opt-in grace |
|---|---|---|
| 0 ms | 0 / 10 | 0 / 10 |
| 20 ms | 2 / 10 | 0 / 10 |
| 40 ms | 3–4 / 10 | 0 / 10 |
| 90 ms | 10 / 10 | 0 / 10 |
| 160 ms | 10 / 10 (also at ONLINE) | 0 / 10 |

It is fail-closed (safe), but a real BLE demo will need the Agent restarted after most STOPs until the proposal is
approved. The end-to-end tests therefore treat an Agent exit after STOP as the known limitation (restart, then the
same safety invariants). Start order also matters: the Controller must go ONLINE only after the backend is ready.

## 6. Residual risks

* BLE latency, Windows Bleak behaviour, the VM→host route and the firewall rule were never exercised; the bridge was
  run on Linux only. Windows asyncio signal handling is untested.
* The bridge has no authentication and a bench-only trust model; the car's firmware lease (300 ms) and heartbeat
  (600 ms) are the last fallback and have not been qualified under load.
* `PhysicalBackend` timeouts (exchange 600 ms, SAFE 1500 ms, reconnect 500 ms) are configurable in code only and were
  chosen above the 350 ms BLE ACK timeout; they were not tuned on hardware.
* Timing-sensitive tests use the real clock; they passed repeatedly but are not deterministic. The pty and end-to-end
  tests are in `make test` and add about 75 s.
* Measured numbers in section 5 come from one machine and are indicative, not a distribution.

## 7. Needed from the owners

1. Review and decide the SAFE-confirmation proposal (`docs/PROPOSAL_SAFE_CONFIRMATION_GRACE.md` on branch `proposal/hw01-safe-confirmation-grace`; not part of this branch) (changes observable HW01 behaviour for an opt-in backend).
2. Dev1 hardware acceptance (P13) with the runbook checklist, then update this report.
3. Review of the branch (shared files touched: `Makefile`, `src/vehicle/main.cpp`, `src/vehicle/agent_runtime.*`, `src/controller/main.cpp`).
