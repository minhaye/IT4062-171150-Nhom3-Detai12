# IT4062 Topic 12 — Simulated Vehicle Control

Đồ án **IT4062 — Lập trình mạng**, Đề 12: **Điều khiển phương tiện mô phỏng**.

The repository contains the shared C++17 implementation, test fixtures and development documentation. The separate Project Workspace holds the originating VCTL specification and official milestone criteria.

## Start here

| Read | For |
|---|---|
| [Project architecture](docs/PROJECT_ARCHITECTURE.md) | Product structure, backend boundary and academic scope |
| [Demo specification](docs/DEMO_SPEC.md) | Standalone panel, two-computer demo and required qualification |
| [Development roadmap](docs/DEVELOPMENT_ROADMAP.md) | Baseline, ownership proposal, B05–B08 packages and approvals |
| [Dev2 tasks](docs/DEV2_TASKS.md) | Repository-only batch map and [AI coding assistant starter prompt](docs/DEV2_TASKS.md#ai-coding-assistant--starter-prompt) |
| [Development workflow](docs/DEV_WORKFLOW.md) | Current commands and evidence limits |
| [Physical demo runbook](docs/PHYSICAL_DEMO_RUNBOOK.md) | Multi-pair simulation demo and the one-car BLE demo: commands, start order, hardware checklist |
| [Physical integration report](docs/PHYSICAL_INTEGRATION_REPORT.md) | Implementation, P01–P14 evidence matrix, limits (mock only; hardware NOT TESTED) |

## Current implementation

Reviewed baseline: `5de39b45de5c911c2ebb2b9e14e7494a105005c1` (PR #23). Inventory reflects the source at that revision.

| Component | Current entry point |
|---|---|
| VCTL codec, incremental framing and nonblocking transport | [`include/vctl/`](include/vctl/) and [`src/common/`](src/common/); `make test-protocol` |
| Production Server: HMAC auth, pairing and bounded routing | [`src/server/`](src/server/); `make server` → `build/bin/vctl-server` |
| Production Controller: CLI, TCP client, sequencing and telemetry | [`src/controller/`](src/controller/); `make controller` → `build/bin/vctl-controller` |
| Production Agent: client session, VehicleSafety and logical backend | [`src/vehicle/`](src/vehicle/) and [`src/backends/`](src/backends/); `make vehicle` → `build/bin/vctl-vehicle-agent --backend simulated` (plus normal identity/credential args) |
| Standalone `Physics2DModel` (not linked into Agent) | [`src/backends/physics_2d_model.cpp`](src/backends/physics_2d_model.cpp); `make test-physics-2d` |
| Spatial Agent, Controller Web Drive dashboard, Fleet Map | Implemented (`--backend spatial`, `--drive-port`, `scripts/dev/vctl-fleet.sh`, `scripts/dev/vctl-map.py`). See [INTEGRATION-02 demo](docs/INTEGRATION02_DEMO.md). |
| Server TCP benchmark | [`tests/benchmark_server_tcp.py`](tests/benchmark_server_tcp.py) and [`docs/SERVER_BENCHMARK_REPORT.md`](docs/SERVER_BENCHMARK_REPORT.md) |
| Physical vehicle path (BLE V1 car): `--backend physical`, Windows bridge, Controller `--tui` | [`src/backends/physical_backend.cpp`](src/backends/physical_backend.cpp), [`bridge/`](bridge/), [`src/controller/tui_*.hpp`](src/controller/); `make test-bridge test-physical-backend test-physical-e2e test-tui test-controller-tui`. Mock evidence only; the car is NOT TESTED. |
| Linux ESP32 backend and firmware | Optional; HW02–HW06 deferred. No hardware prerequisite for software acceptance. |

## Quick start (Linux)

Required: C++17 (`g++`), GNU Make, Python 3, OpenSSL headers and `libcrypto`. Start at the repository root:

```bash
make help
make check-toolchain
make api-check
make all
make test
make test-physics-2d
make demo-mocks
```

`api-check` is compile-only. `make all` builds; `make test` runs the stable suite. `test-physics-2d` is separate. `demo-mocks` uses real TCP/VCTL with test endpoints on localhost and starts/stops its own routing Server. It does not run the production Controller and Agent or demonstrate movement. Use the [workflow](docs/DEV_WORKFLOW.md#current-baseline-and-commands) for production logical commands and exact test entrypoints. VCTL TCP is not encrypted; use private test credentials and an isolated network.

16-pair mock evidence is distinct from real logical, spatial and LAN evidence. The observational [backpressure target](docs/M4_BACKPRESSURE_EVIDENCE.md) is separate from stable regression. A test status needs the exact SHA, command, exit and scope.

## Contracts and contribution

- **Existing behavior:** follow [VCTL v0.4](docs/PROTOCOL_SPEC_v0.4.md), [Shared API](docs/SHARED_API_CONTRACT.md) and the [Server](docs/SERVER_SPEC.md), [Controller](docs/CONTROLLER_SPEC.md), [Agent](docs/VEHICLE_AGENT_SPEC.md), [backend](docs/HARDWARE_BACKEND_CONTRACT.md) and [HW01](docs/HW01_ASYNC_CANDIDATE.md) contracts for their applicable scopes. Source and Makefile establish what is implemented.
- **Approved product requirements:** [Architecture](docs/PROJECT_ARCHITECTURE.md) and [demo](docs/DEMO_SPEC.md) define the intended product and acceptance scope.
- **Proposals and pending gates:** use the [B05 implementation contracts](docs/B05_IMPLEMENTATION_CONTRACTS.md#approval-deliverables), [decision register](docs/DEVELOPMENT_ROADMAP.md#decisions-before-dependent-work) and [responsibility register](docs/DEVELOPMENT_ROADMAP.md#responsibility-register). Check package approval before editing.
- **Historical evidence:** dated statuses and handoffs record their original revision and evidence limits; they do not replace current commands or contracts.

Routine authorized work uses the shared repository alone. If a protocol amendment is needed, stop and follow [originating-spec change control](docs/DEVELOPMENT_INTEGRATION_CONTRACT.md#8-change-control-and-when-a-conversation-is-necessary). Read [AGENTS.md](AGENTS.md) and the [team rules](docs/TEAM_ENGINEERING_RULES.md) before editing. Work on a scoped branch, coordinate shared changes and review via PR.
