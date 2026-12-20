# Development workflow (Linux)

Entrypoint trong repository: `bash scripts/dev/vctl.sh`.

## Current baseline and commands

DOC-01 baseline: `5de39b45de5c911c2ebb2b9e14e7494a105005c1`. Use an authorized Linux checkout. Production targets are `server`, `controller` and `vehicle`; `all` includes these plus test executables. The Agent accepts only logical `--backend simulated`. The model has a separate `test-physics-2d` target outside `all`/`test`; there is no supported GUI, physics Agent mode or map. For status, ownership and tests planned for B05–B08 see the [roadmap](DEVELOPMENT_ROADMAP.md).

With an owner-only external DIC-1 file and the corresponding private `VCTL_PSK_HEX` supplied in each client's environment:

```bash
make server controller vehicle
# Run in three separate processes, with each client's own matching test PSK.
build/bin/vctl-server --listen 127.0.0.1 --port 9000 --pairs-file "$HOME/.config/vctl/pairs.tsv"
build/bin/vctl-vehicle-agent --host 127.0.0.1 --port 9000 --id vehicle_01 --backend simulated
build/bin/vctl-controller --host 127.0.0.1 --port 9000 --id controller_01
```

Enter `unstop`, then a new `set <throttle> <steering>` when eligible; `stop`, `help` and `quit` are also available. The CLI keeps its existing Enter-based idle policy (default 2000 ms); EOF does not guarantee delivery of STOP. `--input gui-v1`, `--backend physics`, `--world`, `--pose-socket` and the GUI/map launchers are [proposals](B05_IMPLEMENTATION_CONTRACTS.md), not live options.

For authorized implementation, run strict build/API and stable regression. These are existing commands, not DOC-01 test results:

```bash
make -B CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g' check-toolchain api-check all
make CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g' test test-physics-2d
./build/tests/test_hw01_async --require-async
./build/tests/test_hw01_async --require-delayed-safe
./build/tests/test_hw01_async --require-pending-unknown
python3 tests/test_controller_i05b_cli.py build/bin/vctl-controller
python3 tests/test_controller_i05c_cli.py build/bin/vctl-controller
python3 tests/test_controller_i05d_cli.py build/bin/vctl-controller
python3 tests/test_controller_i05e_cli.py build/tests/controller_i05e_cli_fixture build/bin/vctl-controller
python3 tests/test_controller_i06b_e2e.py /path/to/fresh-logical-evidence
python3 tests/test_controller_i07b_cadence.py build/bin/vctl-controller /path/to/fresh-cadence-output
```

Choose fresh external output paths. I06B uses already available `strace`/`stdbuf` and production logical endpoints; I07B also has a [deterministic actual-main fixture](CONTROLLER_I07B_HANDOFF.md#reproduction-and-evidence-conventions). `test-vehicle-simulated-real` uses a mock Controller. Current CI runs `check-toolchain api-check`, `all` and `test` with warnings as errors; it does not run the standalone physics target, all manual Controller scripts or desktop/LAN qualification. For the specific fixture directory required by some stable tests, follow the [B04 prerequisites](B04_BACKEND_REGRESSION.md). Keep `test-routing-backpressure` separate and observational.

Đọc [README](../README.md) để xem architecture, inventory và bản đồ tài liệu; đọc [Team engineering rules](TEAM_ENGINEERING_RULES.md) trước khi sửa file. Các lệnh dưới chạy từ repository root trên Linux; cần `g++` C++17, GNU Make, Python 3 và OpenSSL development headers/`libcrypto`.

## Build và test trực tiếp

```bash
make check-toolchain
make api-check
make all
make test
make demo-mocks
```

`make` prints help. Server CLI/config follows [DIC-1 §4](DEVELOPMENT_INTEGRATION_CONTRACT.md#4-local-development-process-contracts-not-wire-fields). `api-check` is compile-only. The targets below are a subset; see the current Makefile for complete dependencies.

| Target | Phạm vi |
| --- | --- |
| `make test-protocol` | DTO metadata, encode/decode, golden vectors, parser và socket primitives |
| `make test-server` | DIC-1 loader, CLI/startup, auth/pair/routing qua Server chính và M1 framing isolation qua `vctl-framing-server` |
| `make test-server-config` | Riêng kiểm thử DIC-1; TCP endpoints là mocks, không phải CLI/Agent thật |
| `make test-auth` | Auth crypto, pair registry, auth/presence TCP mocks |
| `make test-m3` | Application guard unit/TCP + control gate unit tests; không phải M3 E2E |
| `make test-control-gate` | Receipt gate độc lập socket |
| `make test-routing` | Router TCP integration với mock Controller/Vehicle |
| `make test-routing-mocks` | 16 ACTIVE mock pairs / 32 TCP endpoints |
| `make test-vehicle-safety` | Safety core, fake monotonic clock; không TCP/backend |
| `make vehicle-network-harness` | I-03A test-only executable `build/tests/vehicle-network-harness`, not `vctl-vehicle-agent` |
| `make test-vehicle-network` | Actual Agent network core, deterministic fake clock/syscalls/Server, partial I/O/deadlines/session cleanup |
| `make test-vehicle-network-real` | Canonical `vctl-server` + actual Agent networking via harness; Python **mock Controller** for readiness; no safety/backend/E2E |
| `make test-routing-backpressure` | Stress quan sát, chạy riêng; không thuộc stable regression |
| `make qualify-spatial-sixteen` | 16 real spatial pairs / 32 TCP endpoints + Fleet Map qualification |
| `python3 tests/test_demo_fleet_e2e.py` | Real-binary Demo 1 (1 pair) & Demo 2 (3 pairs + Map) E2E via `vctl-fleet.sh` |
| `python3 tests/benchmark_server_tcp.py` | Reproducible `vctl-server` TCP benchmark (1, 3, 8, 16 pairs); see [SERVER_BENCHMARK_REPORT.md](SERVER_BENCHMARK_REPORT.md) |
| `make demo-mocks` | Demo 5 bước tự tạo credentials tạm, khởi động/dừng router trên localhost |

See [mock demo limits](M3_SERVER_MOCK_DEMO.md) and [backpressure evidence](M4_BACKPRESSURE_EVIDENCE.md).

The I-03A–D procedures below retain their historical scope, tool assumptions and CI/ownership notes. Use the current commands above for the reviewed baseline.

### I-03A network/auth procedures for Dev2

Dev1's project-owner decision authorizes independent I-03A implementation;
Dev2 approval is not a prerequisite. This is not backend/safety authorization.
The internal interface, observer lifetime/threading rules, event field meanings
and integration assumptions are documented in the existing
[Agent specification](VEHICLE_AGENT_SPEC.md#i-03a-interface-and-integration-notes-for-dev2).

Dependencies: Linux/POSIX sockets and poll, C++17 compiler, GNU Make, Python 3
for process tests, OpenSSL development headers (`openssl/{crypto,evp,hmac}.h`)
and `libcrypto` linked with `-lcrypto`. On Debian/Ubuntu the existing dependency
names are `g++ make python3 libssl-dev`; installing packages is an owner action,
not part of running these tests. Agent builds use `-Iinclude -Isrc`,
`src/vehicle/agent_network.cpp` and existing `src/common/` implementations, not
Server-private auth helpers. The focused deterministic binary additionally uses
GNU linker `--wrap` seams for syscall/steady-clock injection; the live harness
has no wrappers. Valgrind is optional for the resource check below.

The test harness accepts `--host` (default `127.0.0.1`), `--port` (9000), required
`--id`, `--connect-timeout-ms` (5000), `--auth-timeout-ms` (7000), and test-only
`--run-ms` (10000). All numbers are positive, port <=65535; `VCTL_PSK_HEX` must
contain 64 hex digits before any DNS/connect. It has no backend selector or
automatic reconnect. Exit 2 means invalid config/auth rejection, 1 means runtime
failure or observation ended before auth, 0 means authenticated observation ended
on the run limit or requested signal. Exit 0 never means full Agent readiness.
Never supply a PSK on the command line or include credentials in evidence.

| Harness setting | Implemented default / boundary |
| --- | --- |
| `--host HOST` | `127.0.0.1`; resolves once before connect, first usable address, no failover |
| `--port PORT` | `9000`; decimal 1..65535 |
| `--id VEHICLE_ID` | Required canonical 1..32 ASCII bytes, allowed characters per existing VCTL spec |
| `--connect-timeout-ms N` | `5000`; monotonic deadline starts at nonblocking connect, excludes startup DNS |
| `--auth-timeout-ms N` | `7000`; established TCP through AUTH_RESULT, distinct from Server's 5000 ms after full challenge TX |
| `--run-ms N` | `10000`; test-only observation cap starts after `connect()` returns, can end before auth if too short |
| `VCTL_PSK_HEX` | Required environment variable, 64 hex digits decoded before DNS/connect; never an argument |
| TX progress / keepalive | 1000 ms no-positive-progress deadline; keepalive 5 s idle / 2 s interval / 3 probes; not harness flags |
| Not implemented | `--backend`, `--reconnect-ms`, automatic retry and production `make vehicle`; the proposed 1000 ms reconnect interval is pending future runtime, not an active I-03A option |

All numeric flags must be positive and fit a signed int, with the stricter port
range above. Duplicate recognized flags currently use the last supplied value;
unknown flags/missing values fail startup. For manual network-only observation,
with the matching Vehicle PSK already supplied privately in the environment:

```bash
build/tests/vehicle-network-harness --host 127.0.0.1 --port 9000 \
  --id vehicle_01 --connect-timeout-ms 5000 --auth-timeout-ms 7000 --run-ms 10000
```

Reproducible checks from repository root (no manually shared credentials needed):

```bash
make -B CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g' check-toolchain api-check all
make CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g' test-vehicle-network test-vehicle-network-real
make CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g' test
bash scripts/dev/vctl.sh test
bash scripts/dev/vctl.sh demo-mocks
git diff --check
# Optional, if Valgrind is already available:
valgrind --leak-check=full --show-leak-kinds=definite,indirect --errors-for-leak-kinds=definite,indirect --track-fds=yes --error-exitcode=99 ./build/tests/test_vehicle_network
```

`test-vehicle-network` is actual Agent core plus deterministic fake Server/I/O/clock.
`test-vehicle-network-real` starts canonical `build/bin/vctl-server` with random,
temporary, owner-only credentials outside Git; actual unwrapped Agent networking
authenticates over TCP. Its Python Controller is **mock-only**, for peer lifecycle
and deliberate unsupported-control injection. Do not infer backend readiness,
SAFE handling or full application E2E. Test commands return nonzero on assertion
or process failure; preserve exact output/exit status rather than counting PASS
lines. Backend signatures, R1–R4, VehicleSafety integration, status/telemetry and
production runtime remain pending their separate authorization/review.

Để kiểm tra warning nghiêm ngặt mà không xóa output build hiện tại, có thể dùng:

```bash
make -B CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g' check-toolchain api-check all
make CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g' test
```

`-B` buộc rebuild vì Make không tự nhận ra thay đổi CXXFLAGS. Wrapper `test` bên dưới dùng `make clean` trước khi build lại; chỉ chạy khi chấp nhận xóa generated outputs trong `build/`.

### I-03B application/safety integration

Dev1 authorizes independent scoped I-03B implementation; no Dev2/joint approval is
asserted. Current architecture/ownership and the exact internal backend interface
are documented in [Agent spec](VEHICLE_AGENT_SPEC.md#i-03b-scoped-implementation-authorization-and-current-integration)
and [backend contract](HARDWARE_BACKEND_CONTRACT.md#i-03b-scoped-interface-implementation).

`make all` additionally builds `build/tests/test_vehicle_application` and the
separate **test-only** `build/tests/vehicle-application-harness`. `make test` adds
both application targets below. I-03B introduced no production executable/backend
or telemetry; I-03C now adds runtime/telemetry and the fail-closed entrypoint below.
Dependencies remain Linux C++17, OpenSSL/libcrypto and Python 3; deterministic
tests reuse I-03A's linker-only syscall/clock fixture, actual production parser,
codec/network/application/safety code and a controlled test-only C++ backend.
The fake uses bounded value event storage, not a second Agent/safety state machine.

```bash
make -B -j2 CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g' check-toolchain api-check all
make CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g' test-vehicle-application test-vehicle-application-real
make CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g' test
bash scripts/dev/vctl.sh test
bash scripts/dev/vctl.sh demo-mocks
git diff --check
# Repeat deterministic regression, without sleep-based scheduling:
for i in $(seq 1 10); do ./build/tests/test_vehicle_application || break; done
# Optional, only if already installed:
valgrind --leak-check=full --show-leak-kinds=definite,indirect --errors-for-leak-kinds=definite,indirect --track-fds=yes --error-exitcode=99 ./build/tests/test_vehicle_application
```

`test-vehicle-application-real` exercises both Vehicle-first and Controller-first
connection orders, starts canonical `build/bin/vctl-server` and the
unwrapped integrated application harness on localhost, creates random owner-only
temporary credentials outside Git, and uses a Python **mock Controller**. It
checks real HMAC/pair activation/current status, actual receipt-barrier release,
locked control/no submission, correlated UNSTOP, controlled acceptance, STOP,
deliberate rearm and Controller-OFFLINE immediate neutral. There is no Vehicle
mock, but the backend is a **test fixture**, not the production simulator. Do not
claim full real E2E, physical movement or telemetry acceptance from this smoke.
Run logs/exit codes belong in task evidence, not implied by these instructions.

The application harness accepts only `--host`, `--port`, `--id` plus environment
PSK; its backend is always the explicitly labeled test fixture. It has a 20-second
test cap, a 10 ms poll cap and bounded signal cleanup, no production selector or
automatic reconnect. Do not use it to operate a vehicle. Later real backend work
must honor latest-fence SafeApplied-before-Ready/Recovered, truthful current
Accepted/snapshots, bounded service/events and fault latching. Missing confirmation
faults rather than inventing NOT_READY/replaying UNSTOP; general delayed-hardware
ACK handling remains deferred; I-03C now implements runtime/retry/shutdown and
confirmed logical telemetry without supplying a production backend.

### I-03C runtime and telemetry

Dev1 authorizes implementation independently; no Dev2/joint approval is asserted.
Architecture, snapshot validity, session sequence, 100 ms cadence, coalescing,
bounded retry/shutdown and future backend injection:
[Agent I-03C](VEHICLE_AGENT_SPEC.md#i-03c-scoped-runtime-and-telemetry-implementation).
Wire/public/backend API, VehicleSafety and Server remain unchanged.

| Target | Output / meaning |
| --- | --- |
| `make vehicle` | `build/bin/vctl-vehicle-agent`; config validation then refusal, **no production backend available** |
| `make vehicle-runtime-harness` | `build/tests/vehicle-runtime-harness`; TEST ONLY existing Fake Backend injected into production runtime |
| `make test-vehicle-runtime` | Deterministic actual runtime/telemetry plus separate production CLI refusal/validation |
| `make test-vehicle-runtime-real` | Real canonical Server/runtime + test-only Fake Backend + Python mock Controller, both connection orders |

`all`/`test` include these new outputs/tests. Existing CI's explicit target list
still excludes Agent tests; use `make test`/the development wrapper for full local
regression. Dependencies are unchanged (Linux C++17, OpenSSL/libcrypto, Python 3;
GNU ld wrappers for deterministic tests). No package installation is needed.
Valgrind is optional if already available.

Production CLI requires `--id VEHICLE_ID --backend simulated` and private
environment `VCTL_PSK_HEX` (64 hex digits). `simulated` is a recognized reserved
selector, **not operational**: valid config exits 1 with an unavailable-backend
diagnostic before DNS/connect; invalid config exits 2. Defaults: host 127.0.0.1,
port 9000, connect 5000 ms, auth 7000 ms, reconnect 1000 ms. Optional
`--connect-timeout-ms`/`--auth-timeout-ms` are positive; `--reconnect-ms 0` disables
retry. Unknown selectors including `esp32`/`fake` fail validation. No operational
production launch exists until a genuine backend factory is integrated in
`src/vehicle/main.cpp`; never wire the test fake into it.

```bash
make -B -j2 CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g' check-toolchain api-check all
make CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g' test-vehicle-runtime test-vehicle-runtime-real
make CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g' test
bash scripts/dev/vctl.sh test
bash scripts/dev/vctl.sh demo-mocks
git diff --check
for i in $(seq 1 20); do ./build/tests/test_vehicle_runtime || exit 1; done
# Optional, already-installed tool only:
valgrind --leak-check=full --show-leak-kinds=definite,indirect --errors-for-leak-kinds=definite,indirect --track-fds=yes --error-exitcode=99 ./build/tests/test_vehicle_runtime
```

Deterministic tests use fake monotonic time, actual production scheduler, forced
partial telemetry offsets 1..19, EAGAIN/EINTR/errors, unknown state/SAFE/fault/
recovery, reconnect and ownership counters, not a scheduler model. I-03B's exact
required-event assertions tolerate new periodic telemetry; I-03C asserts the
entire serialized event+telemetry stream and priority.

The live smoke creates temporary random owner-only credentials outside Git and
starts actual `build/bin/vctl-server` plus `build/tests/vehicle-runtime-harness`.
It checks auth/ONLINE, correlated UNSTOP, genuine receipt-gate release/backend
acceptance, routed telemetry, STOP/SAFE, Controller replacement and signal cleanup.
Live cadence is observational; exact 99/100 ms and 249/250 ms checks are deterministic.
Vehicle reconnect is deterministic-only in this smoke. A harness is not a complete
production vehicle executable, real Controller CLI, production simulation, physical
actuation or full real E2E. Delayed physical ACK/SAFE/unknown truth and v0.4's
delayed-UNSTOP residual risk remain unverified for hardware.

### I-03D production logical Simulated Backend

Dev1 independently authorized this minimal foundation against merged I-03A/B/C base
`9c8094e9aa2e3dfcac4b9b0dbf0e87034c6a0ce1`; this is a scoped ownership adjustment,
**not Dev2/joint approval**. Production implementation, lifecycle/event/snapshot
guarantees, fixed bounds and extension boundaries:
[backend implementation status](HARDWARE_BACKEND_CONTRACT.md#i-03d-minimal-production-implementation-interface-unchanged).
No wire, public/shared backend interface, Server, Controller or VehicleSafety edit.

| Target | Backend and evidence boundary |
| --- | --- |
| `make vehicle` | `build/bin/vctl-vehicle-agent`, production `src/backends/simulated_backend.{hpp,cpp}`; factory in `src/vehicle/main.cpp`, unique AgentRuntime ownership |
| `make test-simulated-backend` | Actual production backend + deterministic actual Agent application/runtime, controlled time/I/O; no Fake Backend |
| `make test-vehicle-simulated-real` | Actual production Agent + canonical Server over real TCP; Python **mock Controller** only, both connection orders |
| `make test-vehicle-runtime` | Existing I-03C deterministic **Fake Backend** tests preserved; CLI checks now assert production neutral startup/TCP instead of obsolete refusal |
| `make test-vehicle-runtime-real` | Existing **test-only Fake Backend** harness smoke unchanged; not production-backend evidence |

`all` builds the new deterministic test; `test` includes both new targets in addition
to all prior regressions. Existing CI's explicit target list still does not run
Agent tests; use the full local command below. Dependencies unchanged: Linux/POSIX,
C++17, Make, OpenSSL/libcrypto, Python3; GNU ld wrappers only in deterministic tests.
No package installation, graphical runtime, Python Vehicle or separate backend
process is needed. Valgrind/strace are optional preinstalled evidence tools.

```bash
make -B -j2 CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g' check-toolchain api-check all
make CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g' test-simulated-backend test-vehicle-simulated-real
make CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g' test
bash scripts/dev/vctl.sh test
bash scripts/dev/vctl.sh demo-mocks
for i in $(seq 1 20); do ./build/tests/test_simulated_backend || exit 1; done
valgrind --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=definite,indirect --track-fds=yes --error-exitcode=99 ./build/tests/test_simulated_backend
git diff --check
```

Manual launch, with private `VCTL_PSK_HEX` already supplied in the Agent environment
and matching random owner-only external DIC-1 pair file for the Server:

```bash
build/bin/vctl-server --listen 127.0.0.1 --port 9000 --pairs-file "$HOME/.config/vctl/pairs.tsv"
# Separate terminal/environment; never echo/pass the PSK on command line:
build/bin/vctl-vehicle-agent --host 127.0.0.1 --port 9000 --id vehicle_01 --backend simulated
```

Defaults remain host127.0.0.1/port9000, connect5000ms/auth7000ms/reconnect1000ms;
optional `--connect-timeout-ms`, `--auth-timeout-ms`, `--reconnect-ms` are unchanged.
Backend starts neutral/locked before connecting; ONLINE is not movement authority.
Live nonsecret diagnostics are best effort to a pipe/terminal through a separate
nonblocking descriptor, with no retries/queue. Full/closed sinks cannot stall/kill
the loop. Regular-file/arbitrary-device live logging is disabled because O_NONBLOCK
does not bound disk writes; pipe to an external logger instead.
Use deliberate UNSTOP then a fresh control; Queued and CONTROL_RECEIVED are not
acceptance. Normal successful shutdown exits0 after confirmed SAFE; configuration
and preparation failures exit2, terminal runtime failures exit1. Invalid selectors
(`esp32`, `fake`) still fail clearly, without a fake fallback.

Reproducible production integration (no manually shared credentials):

```bash
python3 tests/test_vehicle_simulated_real.py build/bin/vctl-server build/bin/vctl-vehicle-agent
```

The test generates two different random keys, writes an owner-only temporary file
in Python's standard temporary directory (honoring `TMPDIR`), and removes it
afterward. No harness-specific directory is required. It launches the actual production
binaries, authenticates a mock Controller, observes application ACTIVE, correlated
UNSTOP_RESULT, genuine accepted axes/sequence in telemetry, STOP/latest SAFE,
timeout without STOP, Controller loss and replacement, forced Server loss and actual
Agent retry/auth, and Vehicle-only process replacement with the Controller session
surviving and continued command53/54/55. It asserts fresh neutral/correlation0 and
telemetry1 after Vehicle authentication, continued telemetry sequence after only
Controller replacement, no automatic actuation/replay, and clean signal shutdown.
Receipt2→control3 progress through the real Server barrier demonstrates actual
CONTROL_RECEIVED (this message is **not forwarded to the Controller**). Optional
strace `sendto` decoding can additionally witness the actual Agent receipt frames;
raw traces contain auth material and must remain temporary/private, not handoff
contents. Live timing is observational; exact249/250ms boundaries use fake time.

Fault limitations: only logical integration faults/EventOverflow, not an elaborate
device-failure simulator. No public fault CLI; deterministic tests exercise the
existing BackendFault cause and event saturation. Missing/stale confirmation tests
use a **test-only event-delivery impairment forwarding to the production backend**;
it also holds one genuine Accepted across SAFE, not a second implementation.
Existing Fake Backend remains solely in prior test
fixtures for delayed/unknown/I/O-negative scenarios, never in production.

Dev2 can extend this backend internally and add local read-only world/visualizer
snapshots while preserving bounded service/SAFE, interface and ownership. Explicitly
deferred: simulation physics, x/y, speed, heading, environment boundaries, rendering,
ESP32 serial, hardware watchdog, general delayed physical ACK/SAFE/unknown-state
design, real Controller CLI E2E, multi-pair production Agent load and cross-VM tests.
Logical accepted setpoints/neutral are not measured motion or hardware safety proof;
the existing delayed-UNSTOP residual risk and lack of TLS remain.

## Helper trên VM

| Lệnh trên VM | Kết quả |
| --- | --- |
| `bash scripts/dev/vctl.sh status` | Branch, HEAD và working tree |
| `bash scripts/dev/vctl.sh export` | Snapshot ZIP in the legacy helper's configured transfer directory; see [`vctl-sync.sh`](../scripts/dev/vctl-sync.sh). |
| `bash scripts/dev/vctl.sh test` | Build sạch + API check + toàn bộ runtime tests |
| `bash scripts/dev/vctl.sh apply-test F2_02_auth_handshake.patch` | Check patch → apply → test |

Patch chỉ được apply lên feature branch không có staged/tracked changes.
Nếu apply thành công nhưng test lỗi, **không apply lại patch**: sửa lỗi trong working tree.

- PASS: chỉ in một dòng tổng kết, không lưu log thành công.
- Trường `suites=` của wrapper chỉ đếm dòng `PASS`, không phải số suite độc lập. Khi handoff, ghi exact command, exit code, SHA và phạm vi test; giữ runtime evidence riêng nếu cần.
- FAIL: the helper writes `vctl-last-check.log` in the transfer directory defined by [`vctl-flow.sh`](../scripts/dev/vctl-flow.sh). Use the direct commands above when that legacy directory layout is unavailable.
- Không để credentials, PSK hoặc file cấu hình chứa secret trong source ZIP, bản vá hoặc Git.
