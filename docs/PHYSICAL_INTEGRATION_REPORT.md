# FINAL-DEMO-01 physical integration report

**HOLD MERGE.** This candidate has Linux and mock-device evidence and ESP32-S3 build evidence.
Dev1 hardware acceptance (P13) and both owners' review are required before merge. Dev1 approved
the physical-only SAFE exception. Dev2 authored the proposal for joint review, and approval of
this integrated revision by Dev2 remains unrecorded.

## Revisions and scope

| Input | Verified revision |
|---|---|
| Repository and base | `minhaye/IT4062_Topic12_Code`, `main` at `690e9f6c8cb02224d731845f9f169636cf337663` |
| PR #33 physical/bridge/TUI | `11555c0dfda0f7c1032356181685b797dcd3e212`, incorporated as an ancestor |
| PR #32 SAFE-confirmation proposal | `98013bd51c40f0dc29d81eb07fc9d2fee1551765`, incorporated as an ancestor |
| Integrated revision | `feature/final-demo-01`. The draft PR records the exact tested HEAD and its CI status. |

Both dependencies are already in the candidate. Merge review belongs on the integrated draft.
PR #31 is independent. Source provenance for the new 4WD firmware is the supplied reconstructed
BLE V1 reference. The baseline `control_gate.h` and `test_gate.cpp` remain byte-identical to the
supplied files. Their SHA-256 digests are
`7e7d15c74c9c4ad0b2b249cab0ac3c1a9a61a88be7173552ca250a14ba89b877` and
`74267061e4fb352fa5cadc9848e612f2f12e4f053f02702f3ecc0c64cb566efd`. The supplied sketch derives
from a prior archive, with no verified equivalence to the owner's currently flashed binary.

- `firmware/` adds production and calibration sketches, shared output logic, a BLE V1 summary
  and native tests. The runbook records the wiring, output signs, compile and upload procedure.
- `src/vehicle/` and `src/backends/physical_backend.*` integrate physical SAFE grace, strict
  framing/acceptance and stale unsent DRIVE refusal after slow ARM.
- `bridge/` contains the incorporated framed TCP/BLE path and tests. Bridge binds are limited to
  loopback and RFC 1918 private IPv4.
- `src/controller/` adds the incorporated TUI with separate VCTL permission and BLE ARM reporting,
  and fresh accepted neutral feedback required for power adjustment.
- `tests/`, `Makefile`, `README.md` and `docs/` contain verification and handoff changes. Zero
  paths are deleted. Server, VehicleSafety and the shared protocol declarations are unchanged.

## P01–P14

| ID | Result | Evidence and scope |
|---|---|---|
| P01 | PASS | Strict GCC 14.2 C++17 build, API declaration check and stable Linux regression. |
| P02 | PASS | C++ mixer covers the complete 201×201 normalized axes grid, saturation, signs and rounding. Native firmware tests exercise four individual signs and left/right mapping. |
| P03 | PASS | TCP tests cover fragmented/coalesced fixed-size frames, bad opcode/range/ID, EOF and second client. Backend checks reply identity and consistency before acceptance. |
| P04 | PASS (mock) | Simulated BLE GATT client exercises STOP, ARM, DRIVE, neutral and PING with V1 packing, sequence and armed flag. |
| P05 | PASS (mock) | 70/90/140/160 ms replies accepted serially. Lost, wrong, duplicate, rejected and malformed replies fault. ARM taking 280 ms cannot release an aged unsent DRIVE. |
| P06 | PASS (mock) | STOP during ARM or DRIVE cancels pending ordinary work. Oldest-fence deadline and exact SAFE confirmation covered. Ten STOP phases each at 90 and 160 ms survived, with fresh directions accepted after UNSTOP. |
| P07 | PASS (mock) | Actual AgentApplication with unready PhysicalBackend emits exact NOT_READY (2) for early UNSTOP. Backend tests cover startup fence, exact token/axes, fault, recovery and shutdown. |
| P08 | PASS (mock) | 180 s, 20 Hz fixture varied ACK delay across 70/90/140/160 ms. One bridge session, 3,576 inputs, 1,391 DRIVE requests and 1,803 telemetry samples in the first successful run. |
| P09 | PASS (mock) | Production binaries exercise killed Controller, Agent, Server and bridge loss/recovery. Simulated BLE loss and malformed ACKs are covered by bridge/backend tests. Recovery issued confirmed fences with no motion replay. |
| P10 | PASS (pty) | Real TUI covers R, arrows, pulse, Space/X, +/−, Q, SIGTERM and terminal restoration. Physical mock case uses 90 ms ACK and rearm after confirmed STOP. Actual SSH/key-repeat behavior is pending. |
| P11 | PASS (simulation) | Dashboard/map JS, sixteen spatial pairs, plus three-pair fleet start/status/stop (8/8 processes, map HTTP 200 and credential cleanup). |
| P12 | PASS (mock) | Production Server, physical Agent, Controller and bridge over loopback at 160 ms mock BLE ACK. Exact duties, genuine accepted telemetry, STOP survival, fresh rearm and loss cases. |
| P13 | **NOT RUN** | Real Windows/VM route and firewall, BLE, 4WD movement, loaded supply, reset/pulldowns and cutoff/coast still need owner UAT. |
| P14 | PASS (native + compile) | BLE V1 protocol preserved. Native gate/output and calibration tests pass. Both sketches compile with Arduino ESP32 3.3.7, NimBLE-Arduino 2.3.9 and the N16R8 profile. |

## SAFE and firmware qualification

| Gate | Evidence |
|---|---|
| Default HW01 | H01–H42 and H43 grace=0 retain fail-closed behavior, frame ordering and normal sampling. |
| Physical grace | H43 checks dropped telemetry, no expired polling deadline during deferral, bad/faulted snapshots, repeated STOP, exact expiry and late confirmation. Existing frame cursors complete started frames or close the stream. |
| STOP outcomes | #33 baseline reproduced **10/10** retirements at each of 90/160 ms. The candidate has **0/10** at each delay and accepts fresh throttle 40 after UNSTOP at each phase. Lost, wrong and 1750 ms STOP replies retire with no SAFE claim. |
| Firmware gate | Tests cover startup, exact frames, range, malformed STOP, neutral, mailbox age, watchdog, DRIVE lease and sequence/time wrap. |
| Firmware outputs | Tests cover sign/range, all eight inputs, independent zero attempts, partial PWM attach/write faults, GPIO fallback, timer wrap, reversal/dwell, ramp, session replacement, overflow and ACK failure. |
| Calibration | Tests cover strict parsing, single-motor selection, all-zero stop, bounded pulse and reversal dwell. |
| Board compile | ESP32 core 3.3.7 exposes eight S3 LEDC channels. Both sketches compile under the documented ESP32S3 Dev Module 16 MB/OPI PSRAM/USB CDC configuration. Actual boot levels and loaded behavior remain P13. |

The physical Agent caps unresolved, healthy SAFE confirmation at 1500 ms. The backend can fail
sooner. STOP retires ordinary work immediately. The earliest deadline follows the oldest unresolved
fence across repeated STOP. The physical-only exception suppresses due telemetry until confirmation
or fail-closed handling. VCTL freshness is 250 ms, so a single short press can expire before two
serial exchanges complete. The adapter rejects an unsent setpoint that ages during ARM. Setpoints,
vehicle status and bridge RTT carry no measurements of wheel speed or coast time.

## Commands and retained evidence

Linux x86-64, GCC 14.2, GNU Make 4.4.1, Python 3.12.14 and Node 24.22.3.

```bash
flags='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g'
mkdir -p /tmp/opencode  # Same fixture setup as the existing CI workflow
make clean
make -j4 CXXFLAGS="$flags" check-toolchain api-check all test test-dashboard-js test-firmware-native qualify-spatial-sixteen
make -j2 CXXFLAGS="$flags" test-physical-backend probe-physical-agent
timeout 220s build/tests/test_physical_agent --soak
```

| Command | Exit / observed wall time |
|---|---|
| Base `make -j3 CXXFLAGS="$flags" check-toolchain api-check all test` | First run 2 / 84.5 s, missing `/tmp/opencode`. After the CI fixture setup, 0 / 44.2 s for the incremental recheck. |
| #33 `make -j2 CXXFLAGS="$flags" probe-physical-agent test-bridge test-physical-backend` | 0 / 106.9 s. The probe reported the historical STOP retirements. |
| Integrated strict regression, native, dashboard JS and spatial sixteen | 0 / 65.7 s in the initial regression. Final clean-head results are recorded in the draft PR. |
| Integrated `make -j4 CXXFLAGS="$flags" test-hw01-async test-firmware-native probe-physical-agent` | 0 / 54.6 s, includes 20 normal STOP phases and three failed-ACK cases. |
| Integrated `make -j2 CXXFLAGS="$flags" test-physical-e2e test-controller-tui` | 0 / 30.1 s after fixing the readiness fixture to identify the positive TCP ID of the Agent STOP. The bridge's internal startup STOP has no TCP request ID. |
| 180 s scripted soak as above | 0 / 180.7 s on the first run. |
| `bash scripts/dev/vctl-fleet.sh start 3`, `status`, `stop` | 0 / 0.70 s, 0 / 0.02 s, 0 / 0.04 s on isolated ports. `curl -fsS` to map returned 200. |
| Two Arduino CLI builds in runbook | Both exit 0. Initial build exposed that pinned NimBLE Server's `start()` returns void. The fixed build checks service registration and assigned GATT handles. |

```text
Early UNSTOP result=2
STOP delay=90ms phase=90ms healthy=1 accepted_after_rearm=40
STOP delay=160ms phase=90ms healthy=1 accepted_after_rearm=40
STOP fault=late retired=1
STOP fault=lost retired=1
STOP fault=wrong retired=1
SOAK seconds=180 input=3576 DRIVE requests=1391 telemetry=1803 sessions=1
PASS sixteen: 16 actual spatial pairs on loopback
```

The task workspace retains the baseline and integrated logs, including the initial fixture
and Arduino failures. Test credentials, build artifacts and raw logs are excluded from Git.
The draft PR records final exact-head checks and CI status.

## Independent QA and owner UAT

Review the two incorporated revisions and the integration diff. Re-run the mock suite and Arduino
builds. Check STOP fencing and partial frames, oldest deadline, no replay, EEP-high cutoff and
requested versus accepted setpoints. Dev1 then follows the [runbook](PHYSICAL_DEMO_RUNBOOK.md)
on the Windows host and VM, verifies each direction sign, and records P13. The owner decides
merge after joint review and real-device acceptance.
