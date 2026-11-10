# Development workflow (Linux VM là source of truth)

Entrypoint trong repository: `bash scripts/dev/vctl.sh`.

Đọc [README](../README.md) để xem architecture, inventory và bản đồ tài liệu; đọc [Team engineering rules](TEAM_ENGINEERING_RULES.md) trước khi sửa file. Các lệnh dưới chạy từ repository root trên Linux; cần `g++` C++17, GNU Make, Python 3 và OpenSSL development headers/`libcrypto`.

## Build và test trực tiếp

```bash
make check-toolchain
make api-check
make all
make test
make demo-mocks
```

`make` chỉ hiện help. `make all` build Server routing chính, bản routing dành cho test, listener auth/presence, listener framing M1 và các C++ tests hiện có; không build CLI/Agent/backend chưa tồn tại. CLI/config Server theo [DIC-1 §4](DEVELOPMENT_INTEGRATION_CONTRACT.md#4-local-development-process-contracts-not-wire-fields). `api-check` là compile-only, không phải runtime evidence.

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
| `make demo-mocks` | Demo 5 bước tự tạo credentials tạm, khởi động/dừng router trên localhost |

`make test` là stable regression gồm protocol, M1 listener, auth/presence, guard/gate, routing, 16-pair mocks và VehicleSafety. `.github/workflows/ci.yml` build với `-Werror` và chạy các target ổn định này; job backpressure chỉ chạy khi `workflow_dispatch`. Xem [giới hạn mock demo](M3_SERVER_MOCK_DEMO.md) và [backpressure NOT TESTED](M4_BACKPRESSURE_EVIDENCE.md), không suy ra live E2E/hardware PASS.

I-03A adds both Agent network test targets to `make test` (and therefore the
development wrapper); the existing CI's explicitly listed test targets are not
changed. `make all` also builds the separate harness and deterministic test.
The production `make vehicle` / `build/bin/vctl-vehicle-agent` remain reserved.
See the [Dev1 scoped authorization and network boundary](VEHICLE_AGENT_SPEC.md#i-03a-scoped-implementation-authorization).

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
both application targets below. No `make vehicle`/`vctl-vehicle-agent`, production
Simulated/ESP32 Backend, periodic TELEMETRY or new production CLI is introduced.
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
ACK handling, production runtime/retry/shutdown and telemetry remain deferred.

## Helper trên VM

| Lệnh trên VM | Kết quả |
| --- | --- |
| `bash scripts/dev/vctl.sh status` | Branch, HEAD và working tree |
| `bash scripts/dev/vctl.sh export` | ZIP tại `~/IT4062/host-file/IT4062_Topic12_Code_snapshot.zip` |
| `bash scripts/dev/vctl.sh test` | Build sạch + API check + toàn bộ runtime tests |
| `bash scripts/dev/vctl.sh apply-test F2_02_auth_handshake.patch` | Check patch → apply → test |

Patch chỉ được apply lên feature branch không có staged/tracked changes.
Nếu apply thành công nhưng test lỗi, **không apply lại patch**: sửa lỗi trong working tree.

- PASS: chỉ in một dòng tổng kết, không lưu log thành công.
- Trường `suites=` của wrapper chỉ đếm dòng `PASS`, không phải số suite độc lập. Khi handoff, ghi exact command, exit code, SHA và phạm vi test; giữ runtime evidence riêng nếu cần.
- FAIL: ghi `~/IT4062/host-file/vctl-last-check.log`, có thể SCP về Windows dưới tên `.txt` rồi mở Notepad.
- Windows chỉ cần transfer qua SCP/SSH và xử lý UI (Explorer/Notepad); không phải nơi quản lý Git hay logic build.
- Không để credentials, PSK hoặc file cấu hình chứa secret trong source ZIP, bản vá hoặc Git.

Để dùng các hàm PowerShell đã cài trên Windows, **chưa cần đổi profile**: `vctl-next` / `vctl-test` tiếp tục gọi `vctl-flow.sh`, cùng logic kiểm tra với entrpoint mới.
