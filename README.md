# IT4062 Topic 12 — Vehicle Control

Đồ án **IT4062 — Lập trình mạng**, Đề 12: **Điều khiển phương tiện mô phỏng**. Repository này chứa source code và kiểm thử dùng chung cho nhóm 2 người; Project Workspace riêng giữ nguồn thiết kế và roadmap chính thức.

## Bắt đầu nhanh (Linux / WSL / VM Linux)

Cần có C++17 (`g++`), GNU Make, Python 3, OpenSSL headers và `libcrypto` (trên Debian/Ubuntu: các gói `g++ make python3 libssl-dev`). Không cần phần cứng để chạy các test hiện có.

```bash
make help
make check-toolchain
make api-check       # Chỉ kiểm tra cú pháp/kiểu public API
make all             # Build các executable và C++ unit tests hiện có
make test            # Stable unit + TCP mock regression
make demo-mocks      # Demo 5 bước với 16 cặp mock; tự khởi động/dừng Server
```

`make` mặc định chỉ hiện hướng dẫn. `make all` không chạy test. I-03D builds an operational Vehicle Agent with a production logical Simulated Backend; no real Controller CLI, physics or hardware backend is supplied. `make test` không chạy stress test backpressure quan sát. Lệnh và giới hạn chi tiết nằm ở [Development workflow](docs/DEV_WORKFLOW.md).

## Trạng thái implementation

Đây là trạng thái **source trên nhánh hiện tại**, không phải tuyên bố PASS các milestone. VCTL **v0.4**, `wire_version = 3`, 12 message types; không đổi wire/API theo README.

| Thành phần | Trạng thái | Source / kiểm thử hiện có |
|---|---|---|
| Codec, incremental FrameParser, nonblocking I/O, RAII fd, TxCursor | Đã triển khai | `src/common/`; `make test-protocol` |
| Server auth và pair presence | Đã triển khai trong listener thử nghiệm | HMAC-SHA256, credential map, identity/generation ownership; `make test-auth` |
| Application guard, receipt gate, TCP routing | Đã triển khai ở mức prototype | STOP/UNSTOP correlation, latest control/telemetry, timeout và reconnect; `make test-m3 test-routing` |
| Multi-pair / backpressure | Một phần | 16 ACTIVE pairs / 32 mock TCP endpoints; bounded TX trong source. Stress test quan sát chưa chứng minh fairness/partial TX/TX stall đầy đủ |
| VehicleSafety / I-03B application integration | Existing core integrated with reusable Agent networking | `src/vehicle/agent_application.*`; deterministic fake-clock/syscall/backend tests and canonical Server smoke; **test-only backend, not production actuation/E2E** |
| Controller CLI | Chưa có trong repository này | Chưa có target `make controller` |
| I-03C Vehicle runtime / telemetry | Production composition and 100 ms confirmed logical telemetry implemented; I-03D supplies production backend | `make vehicle` builds operational `build/bin/vctl-vehicle-agent --backend simulated`; prior runtime suites still use test-only injected backend |
| I-03A Agent networking/authentication core | Reusable TCP/auth; optional I-03B application port | `src/vehicle/agent_network.*`; `make test-vehicle-network test-vehicle-network-real`. Original network-only harness stays fail-closed; application integration is tested separately below |
| I-03B optional application port | Network → dispatch → unchanged VehicleSafety → exact internal backend interface | `make test-vehicle-application test-vehicle-application-real`; fake backend only in `tests/`; I-03C supplies runtime/telemetry separately |
| I-03D logical Simulated Backend | Production C++17 implementation; world/map/visualizer deferred | `src/backends/simulated_backend.*`; `make test-simulated-backend test-vehicle-simulated-real`; real Server+Agent, mock Controller only |
| ESP32 backend, serial, Raspberry Pi/hardware | Chưa có implementation/evidence trong repository này | Chưa test phần cứng |
| Live real Controller CLI + Server + Agent + backend E2E | Chưa có | I-03D tests production Server+Agent+backend with **mock Controller**, not real Controller CLI E2E or full M3/M4 |

### Các executable không tương đương nhau

| Build target | Output | Phạm vi |
|---|---|---|
| `make server` | `build/bin/vctl-server` | Server xác thực, pairing, routing và lifecycle hiện có; **không actuation/backend** |
| `make server-framing` | `build/bin/vctl-framing-server` | M1 framing/isolation listener, **test-only, không auth/routing** |
| `make server-auth` | `build/bin/vctl-auth-server` | Auth + presence + WAITING guard, **không ONLINE/routing** |
| `make server-routing` | `build/bin/vctl-routing-server` | Router prototype phát ONLINE khi đủ readiness, **không actuation** |
| `make vehicle` | `build/bin/vctl-vehicle-agent` | Production CLI/TCP/HMAC/runtime + in-process logical Simulated Backend; no physics/graphics/hardware |
| `make vehicle-runtime-harness` | `build/tests/vehicle-runtime-harness` | **Test-only** fake injected into actual production AgentRuntime, including telemetry; not complete production Agent/E2E |
| `make vehicle-network-harness` | `build/tests/vehicle-network-harness` | **Test-only** Agent network/auth observer; closes on CONTROL_STATE/STOP/UNSTOP, no fabricated receipts/status/results/telemetry |
| `make vehicle-application-harness` | `build/tests/vehicle-application-harness` | **Test-only** actual integrated Agent/Safety + deterministic C++ fake backend, not production simulation or full real E2E |

Server chính dùng CLI/config [DIC-1 §4](docs/DEVELOPMENT_INTEGRATION_CONTRACT.md#4-local-development-process-contracts-not-wire-fields):

```bash
make server
build/bin/vctl-server --listen 127.0.0.1 --port 9000 --pairs-file "$HOME/.config/vctl/pairs.tsv"
```

Mặc định listen `127.0.0.1`, port `9000`; bắt buộc có `--pairs-file`. File TSV theo DIC-1 đặt ngoài repository, owner-only (`chmod 600`); không hỗ trợ format bốn cột cũ. `--port 0` dành cho test với cổng do OS cấp. `vctl-routing-server` giữ nguyên runtime routing và dùng cùng CLI/config này; `vctl-auth-server` chỉ là test auth/presence, vẫn dùng cờ riêng `--credentials` nhưng đọc cùng TSV DIC-1.

Demo nên dùng `make demo-mocks`, không cần tạo credentials thủ công. Xem [M2 auth demo](docs/M2_AUTH_DEMO.md) và [M3 routing demo](docs/M3_ROUTING_DEMO.md). Không expose lên mạng không tin cậy: VCTL TCP **không mã hóa**. Canonical Server không đồng nghĩa hoàn tất live Agent/backend hoặc các audit finding khác.

## Kiến trúc

### Hiện có: Server được kiểm thử bằng mock TCP

```mermaid
flowchart LR
    C["Python mock Controller (test-only)"] <-->|"TCP / VCTL v0.4"| R
    subgraph Server["vctl-routing-server: one nonblocking poll loop"]
        R["runtime/server_runtime.cpp + Server methods"] --> A["auth/: nonce, HMAC, credentials"]
        R --> P["pairing/: generation-owned registry"]
        R --> G["control/: validation, receipt gate"]
        R --> T["Per-peer bounded TX and latest snapshots"]
    end
    R <-->|"TCP / VCTL v0.4"| V["Python mock Vehicle (test-only)"]
    R --> Common["src/common/: codec, parser, transport"]
    S["VehicleSafety core: unit-tested separately, not connected to TCP mocks"]
```

Mỗi connection sở hữu parser và TX cursor riêng. Pair registry dùng generation thay vì coi raw fd là identity bền vững. Router giữ tối đa một normal-control receipt barrier và một latest pending control, một latest telemetry, hàng đợi required events tối đa 16 (không tính current frame/snapshot slots). STOP không xóa receipt barrier và không splice partial frame. Xem [Server spec](docs/SERVER_SPEC.md) và [receipt gate](docs/M3_RECEIPT_GATE.md).

```mermaid
sequenceDiagram
    participant C as Mock Controller
    participant S as Routing Server
    participant V as Mock Vehicle
    Note over C,V: Both authenticated; ONLINE only after readiness and old barrier retirement
    C->>S: CONTROL_STATE(seq=n)
    S->>V: CONTROL_STATE(seq=n)
    Note over S: 500 ms receipt deadline starts after full local send
    V->>S: CONTROL_RECEIVED(seq=n)
    Note over S,V: Receipt is validation, NOT backend acceptance
    V->>S: TELEMETRY (mock-generated)
    S->>C: TELEMETRY
```

### I-03B application + I-03C runtime + I-03D production logical backend

```mermaid
flowchart LR
    S["Canonical Server"] <-->|"VCTL v0.4"| N["AgentNetwork: socket/auth/parser/current TX"]
    N --> P["Non-reentrant application port"]
    P --> A["AgentApplication: bounded required FIFO / backend events"]
    R["AgentRuntime: lifetime / reconnect / bounded shutdown"] --> N
    R --> A
    A --> V["Unchanged VehicleSafety: sequence / arm / freshness / epoch"]
    A --> T["100 ms confirmed telemetry / one latest unsent slot"]
    A --> I["Exact internal VehicleHardwareInterface"]
    I --> B["Production SimulatedBackend: logical acceptance / SAFE / snapshots"]
    I -. "prior test suites only" .-> F["Deterministic TEST-ONLY fake in tests/"]
```

The application enqueues validated receipts before backend submission; only genuine
matching acceptance advances applied correlation. STOP/loss/fault fences normal
work immediately. A current confirmed neutral SAFE fence is required before new
arming. I-03C adds periodic confirmed logical TELEMETRY, bounded runtime/retry/
shutdown. I-03D wires the genuine logical Simulated Backend into the production
entrypoint; real TCP integration uses a Python **mock Controller**, not real CLI
E2E or physical motion proof. Dev1 independently authorized this minimal foundation
as a scoped ownership adjustment; no Dev2/joint approval is asserted. See
[I-03C architecture and Dev2 boundary](docs/VEHICLE_AGENT_SPEC.md#i-03c-scoped-runtime-and-telemetry-implementation)
and [current production commands/limitations](docs/DEV_WORKFLOW.md#i-03d-production-logical-simulated-backend).

### Kiến trúc đích (chưa tích hợp đầy đủ)

```mermaid
flowchart LR
    C["Controller CLI (missing)"] <-->|"TCP / VCTL"| S["Server (prototype exists)"]
    S <-->|"TCP / VCTL"| V["Vehicle Agent (production simulated runtime exists)"]
    V --> Safety["VehicleSafety (core exists)"]
    V --> I["Internal hardware interface (I-03B unchanged exact declarations)"]
    I --> Sim["Logical Simulated Backend exists; World missing"]
    Sim --> View["Read-only Visualizer (missing)"]
    I --> E["ESP32 Backend (missing)"]
    E -->|"UART / USB serial, not VCTL TCP"| H["ESP32 + motor/sensors (not tested)"]
```

Server không sở hữu SAFE/actuation. VehicleSafety mặc định SAFE_LOCKED; UNSTOP chỉ arm, không gây chuyển động; cần control mới và backend acceptance hợp lệ. I-03B connects that unchanged core to the reusable TCP loop, 250 ms watchdog and bounded required TX. I-03D adds genuine production logical acceptance/SAFE through the existing interface; real Controller CLI E2E remains separate. See [Agent architecture and scoped authorization](docs/VEHICLE_AGENT_SPEC.md#i-03d-production-simulated-backend-integration) and [test commands/limits](docs/DEV_WORKFLOW.md#i-03d-production-logical-simulated-backend).

## Bố cục repository

```text
include/vctl/           Shared protocol, FrameParser, Transport public API
src/common/            protocol.cpp, frame_parser.cpp, transport.cpp
src/server/
  auth/                auth.*, credentials.*
  pairing/             pair_registry.*
  control/             application_guard.*, control_gate.*
  runtime/             main.cpp, auth_listener.cpp (legacy test listeners)
                       routing_listener.cpp (routing CLI entrypoint)
                       server_state.*, server_runtime.*, server_rx.cpp,
                       server_tx.cpp, server_application.cpp, server_lifecycle.cpp
src/vehicle/           vehicle_safety.*; agent_network.*; agent_application.*; agent_runtime.*; main.cpp
src/backends/          Exact internal interface; production logical simulated_backend.*
tests/                 C++ unit/compile checks và Python TCP mock tests
scripts/dev/           Linux workflow, test/demo/export helpers
docs/                  Specs, contracts, workflow và module/demo evidence
ai-docs/               AI collaboration notes (không thay specs)
.github/workflows/     Stable CI và backpressure thủ công
build/                 Generated binaries/tests (không commit)
```

`src/controller/` là **đường dẫn dự kiến**, chưa có source trong checkout này. `src/backends/` contains the unchanged interface and I-03D minimal production foundation independently authorized by Dev1; Dev2 can extend simulation world/visualizer through that boundary. Sau refactor, tìm Server entrypoints trong `src/server/runtime/`, không phải trực tiếp `src/server/main.cpp`; include nội bộ dùng các subfolder `auth/`, `pairing/`, `control/` tương ứng.

## Test và giới hạn bằng chứng

- Python mocks dùng socket TCP thật trên localhost và frame VCTL thật; không phải mock transport trong process. Nhưng endpoint Controller/Vehicle, receipt và telemetry đều do test tạo, không phải sản phẩm CLI/Agent/backend.
- 16 ACTIVE pairs chứng minh các kịch bản routing/isolation được assert; không chứng minh 16 xe chạy, 250 ms freshness trên Agent thật, 20 Hz publication/operator-idle của CLI, hoặc hardware safety.
- `make test-routing-backpressure` chạy riêng, phụ thuộc scheduling/TCP batching; không thuộc `make test` hay required stable CI. Chưa có bằng chứng deterministic Server partial-TX STOP, TX stall/EAGAIN 1000 ms hoặc fairness với nhiều slow peers. Chi tiết: [M4 evidence và NOT TESTED](docs/M4_BACKPRESSURE_EVIDENCE.md).
- Không đếm số dòng PASS là số suite độc lập. Mỗi báo cáo cần SHA, exact command, exit code và runtime output của lần chạy đó; README không phải test evidence.

## Đọc tài liệu theo nhu cầu

| Mục đích | Tài liệu hiện có |
|---|---|
| Bắt đầu đóng góp / AI agent | [AGENTS.md](AGENTS.md), [Team engineering rules](docs/TEAM_ENGINEERING_RULES.md), [Development workflow](docs/DEV_WORKFLOW.md) |
| Wire/lifecycle authority | [Protocol v0.4](docs/PROTOCOL_SPEC_v0.4.md) — snapshot từ Project Workspace `project/PROTOCOL_SPEC.md` |
| Shared C++ API | [Shared API contract](docs/SHARED_API_CONTRACT.md), `include/vctl/*.hpp` |
| Module behavior và acceptance | [Server spec](docs/SERVER_SPEC.md), [Controller spec](docs/CONTROLLER_SPEC.md) |
| Ownership, integration, reserved CLI/backend gates | [Development & integration contract](docs/DEVELOPMENT_INTEGRATION_CONTRACT.md) |
| Auth/presence | [M2 auth demo](docs/M2_AUTH_DEMO.md), [Pair registry](docs/M2_PAIR_REGISTRY.md) |
| Validation / scheduling | [WAITING guard](docs/M3_WAITING_GUARD.md), [Receipt gate](docs/M3_RECEIPT_GATE.md) |
| Router / mock demo | [M3 routing](docs/M3_ROUTING_DEMO.md), [16-pair Server mock demo](docs/M3_SERVER_MOCK_DEMO.md) |
| Standalone safety / stress limits | [VehicleSafety core](docs/M3_VEHICLE_SAFETY_CORE.md), [Backpressure evidence](docs/M4_BACKPRESSURE_EVIDENCE.md) |

Các spec/contract có ghi **pre-M1/pre-code** hoặc “patch này” mô tả thời điểm ban hành và yêu cầu thiết kế, không phải inventory hiện tại. Dùng source, Makefile, tests và workflow cho lệnh/trạng thái hiện có; không dùng README để sửa nghĩa wire/API/CLI contract. Khi có mâu thuẫn contract, dừng và xin hai owner review, không tự chọn hành vi thuận tiện.

## Quy trình nhóm và roadmap

Owner A/Member 1: core transport, Server, VehicleSafety/Agent và physical backend. Owner B/Member 2: Controller CLI, simulated backend/world/visualizer. Shared headers, Makefile, tests/integration và contract cần phối hợp review. Làm việc trên nhánh ngắn, PR để người còn lại review; không commit/push/merge/reset hoặc sửa module của owner khác khi chưa được phép. Không đưa PSK, binary, private logs vào Git hoặc export.

Roadmap đích: `M1 Transport → M2 Auth/Pair → M3 One-pair E2E/SimBackend → M4 Multi-pair & Backpressure → M5 Visualizer → M6 ESP32/Pi → M7 Evidence/Core Freeze → M8 Report/Demo`. Tiêu chí nghiệm thu chính thức ở Project Workspace; các implementation/test riêng lẻ ở đây không tự đóng milestone.
