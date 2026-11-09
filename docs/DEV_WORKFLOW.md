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
| `make test-routing-backpressure` | Stress quan sát, chạy riêng; không thuộc stable regression |
| `make demo-mocks` | Demo 5 bước tự tạo credentials tạm, khởi động/dừng router trên localhost |

`make test` là stable regression gồm protocol, M1 listener, auth/presence, guard/gate, routing, 16-pair mocks và VehicleSafety. `.github/workflows/ci.yml` build với `-Werror` và chạy các target ổn định này; job backpressure chỉ chạy khi `workflow_dispatch`. Xem [giới hạn mock demo](M3_SERVER_MOCK_DEMO.md) và [backpressure NOT TESTED](M4_BACKPRESSURE_EVIDENCE.md), không suy ra live E2E/hardware PASS.

Để kiểm tra warning nghiêm ngặt mà không xóa output build hiện tại, có thể dùng:

```bash
make -B CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g' check-toolchain api-check all
make CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g' test
```

`-B` buộc rebuild vì Make không tự nhận ra thay đổi CXXFLAGS. Wrapper `test` bên dưới dùng `make clean` trước khi build lại; chỉ chạy khi chấp nhận xóa generated outputs trong `build/`.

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
