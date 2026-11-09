# IT4062 Topic 12 — Vehicle Control (Code Repository)

Đồ án môn **IT4062 — Lập trình mạng**, Đề 12: **Điều khiển phương tiện mô phỏng**. Đây là repository **source code dùng chung cho nhóm 2 người**; repository Project Workspace riêng giữ tài liệu kiến trúc, roadmap và source-of-truth chính thức.

## Trạng thái

- **AR1–AR9:** PASS ở mức review thiết kế/tài liệu.
- **Protocol:** VCTL **v0.4**, `wire_version = 3`, 12 message types.
- **Milestone tiếp theo:** **M1 — TCP Transport Core**; chưa có chương trình hoặc test runtime được xác nhận.
- Repo hiện có **shared C++ API declarations** nhưng chưa có codec/parser/transport implementation. Không coi API compilation là M1 PASS.

## Kiến trúc

```text
Controller CLI  --TCP/VCTL v0.4--  Vehicle Control Server
                                         |
                                     TCP/VCTL v0.4
                                         |
                                    Vehicle Agent
                                         |
                                Vehicle Hardware Interface
                                  /                    \
                        Simulated Backend          ESP32 Backend
                          + World/Map                 | UART/USB serial
                          + Visualizer               ESP32 + motor/sensors
```

Backend simulation và backend ESP32 sử dụng **cùng interface do nhóm thống nhất**. VCTL chỉ áp dụng cho Controller ↔ Server ↔ Vehicle Agent; không dùng VCTL TCP trực tiếp giữa Vehicle Agent và ESP32.

## Công nghệ và yêu cầu

- Linux, C++17, `g++`, POSIX sockets, `poll()`, Makefile.
- Build mục tiêu với `-Wall -Wextra -Wpedantic`, không warning.
- Protocol framing xử lý TCP như **byte stream**, bao gồm split/coalesced frames và partial I/O.
- Server sau này phục vụ **ít nhất 16 active pairs / 32 TCP connections** ở bài kiểm thử nghiệm thu.
- Không dùng networking framework cấp cao cho course core.

## Bố cục code (được bổ sung dần theo milestone)

```text
include/vctl/       Protocol, FrameParser, Transport API (khai báo đã chốt)
src/common/        Protocol / Transport dùng chung
src/server/        Server, auth, pair registry, routing
  auth/            auth.*, credentials.*
  pairing/         pair_registry.*
  control/         application_guard.*, control_gate.*
  runtime/         main.cpp, auth_listener.cpp, routing_listener.cpp
src/controller/    Controller CLI
src/vehicle/       Vehicle Agent + VehicleSafety
src/backends/      Simulated Backend, ESP32 Backend
tests/             Unit và integration tests
docs/              Snapshot đặc tả liên quan implementation
```

Các file `.gitkeep` còn lại chỉ nhằm giữ thư mục skeleton trong Git; xóa khi thêm source thực tế. **Đã có 3 public API headers và tài liệu contract, nhưng chưa có `.cpp` implementation.**

## Đặc tả và nguồn quyền hạn

`docs/PROTOCOL_SPEC_v0.4.md` là bản sao **nguyên văn** từ `project/PROTOCOL_SPEC.md` đã duyệt AR6–AR9 tại thời điểm bootstrap. Đây là **implementation reference**, không phải nguồn thiết kế độc lập. Mọi thay đổi wire/safety phải được hai người review, cập nhật source-of-truth tại Project Workspace trước, rồi đồng bộ bản sao này; không tự ý sửa protocol ở từng module.

**Quy tắc safety nền tảng:** STOP, UNSTOP và CONTROL_STATE cùng Controller-session sequence; Vehicle có SAFE_LOCKED/SAFE_ARMED/CONTROLLED nội bộ; backend fault từ chối UNSTOP; UNSTOP không tự gây chuyển động; control timeout 250ms; Controller operator-idle mặc định 2000ms; UNSTOP_RESULT timeout 1000ms. Xem chi tiết trong spec, không triển khai theo riêng README.

## Build / Test

Chạy trong Linux/WSL/VM Linux:

```bash
make help
make check-toolchain
make api-check
```

`make` chỉ hiển thị hướng dẫn; `make api-check` kiểm tra **cú pháp và kiểu dữ liệu public API**. Target `make all` và `make test` **cố ý chưa hoạt động** vì M1 chưa implement codec/parser/transport. Đừng diễn giải `make api-check` là runtime test PASS.

## Quy trình Git cho nhóm

1. Commit/push skeleton này trên `main`.
2. Cả hai dùng **shared Protocol/FrameParser/Transport API** đã chốt trong `docs/SHARED_API_CONTRACT.md`; M1 hiện thực hàm và kiểm thử runtime trước khi ứng dụng phụ thuộc sử dụng thực tế.
3. Mỗi người làm nhánh ngắn từ `main`, ví dụ `feature/transport-core`, `feature/controller-cli`; push và mở Pull Request để review/merge.
4. Thành viên 1: shared protocol/transport, Server, Vehicle Agent/VehicleSafety, ESP32 backend và tích hợp.
5. Thành viên 2: Controller CLI, Simulated Backend, Simulation World, Visualizer và kiểm thử liên quan.
6. Trước khi code backend, cùng khóa `VehicleHardwareInterface` về `submit_control`, `request_safe`, acceptance/fault, telemetry. Giao thức serial bên dưới ESP32 là hợp đồng nội bộ khác.
7. Tránh commit secrets (PSK thật), binary hay dữ liệu cấu hình máy cá nhân. Cả hai phải hiểu luồng auth/framing/receipt/SAFE để bảo vệ đồ án.

## Shared API (pre-M1)

- `include/vctl/protocol.hpp`: 12 DTOs, `Message` variant, encode/decode declarations.
- `include/vctl/frame_parser.hpp`: incremental frame parser API, per-connection bounded buffer.
- `include/vctl/transport.hpp`: nonblocking POSIX I/O, `UniqueFd` and partial-TX cursor APIs.
- `docs/SHARED_API_CONTRACT.md`: chính sách dùng API, chia lớp và test requirements.
- `tests/api_contract_compile.cpp`: **compile-only**, không phải unit test chạy runtime.

Để bắt đầu lập trình Controller hoặc Server trên branch, hãy đọc hai tài liệu trong `docs/` và dùng chung các headers này. Bất kỳ đề xuất thay đổi public API phải được review trước khi merge.

## Roadmap

`M1 Transport → M2 Auth/Pair → M3 One-pair E2E/SimBackend → M4 Multi-pair & Backpressure → M5 Visualizer → M6 ESP32/Pi → M7 Evidence/Core Freeze → M8 Report/Demo`.

Tiêu chí nghiệm thu từng mốc và trạng thái thực tế nằm trong **Project Workspace**, không suy ra từ sự tồn tại của thư mục hoặc branch.
