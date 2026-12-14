# Kế hoạch thực hiện DEV2-FINAL-01 (phạm vi Dev2)

**Căn cứ:** `docs/DEV2_FINAL_01.md` (trên `origin/main`). **Nhánh làm việc:** `feature/dev2-physics-visualizer` (PR #26), baseline `727b52a`.
**Trạng thái:** kế hoạch kỹ thuật + nhật ký thực hiện; không phải chấp thuận đổi hợp đồng chung.
**Ghi chú INTEGRATION-02:** các mục phím, lease, map và runbook A/B dưới đây phản ánh kế hoạch cũ.
Xem [runbook của bản ứng viên](INTEGRATION02_DEMO.md) và [các quyết định đang chờ duyệt](INTEGRATION02_DECISIONS.md).
**Ràng buộc:** không sửa `src/server/`, `src/common/`, `include/vctl/`, wire VCTL v0.4. Không commit/push/merge khi chưa được owner cho phép.

## 1. Thứ tự thực hiện

| # | Mục | Phát hiện | Module | Kiểm thử chính |
|---|---|---|---|---|
| 1 | Parse số an toàn | F05 | `controller/command.hpp`, `controller/main.cpp` | `test_controller` (biên 2^32, token dở, port/idle) |
| 2 | Lược đồ HTTP chặt | F08 | `controller/web_drive.hpp` | `test_web_drive` (JSON lạ, số lẻ, khóa trùng) |
| 3 | Quyền nhập liệu + lease + epoch | F02, F03, F04 (phía Controller) | `controller/input_authority.hpp`, `state_machine.hpp`, `main.cpp` | `test_input_authority`, `test_controller_web_drive.py` |
| 4 | Dashboard: bỏ UNSTOP tự động, STOP ưu tiên, hàng đợi có giới hạn | F02, F03, F04 (phía trình duyệt) | `controller/web_dashboard_assets.hpp` | kiểm tra JS tĩnh (node) + test API |
| 5 | Trạng thái tách bạch, RX hợp lệ | F07, F09 | `controller/main.cpp` | mock Server (Python) |
| 6 | Backend không gian duy nhất | F01 | `backends/spatial_backend.hpp`, `backends/simulated_backend.*`, `vehicle/main.cpp`, `vehicle/agent_runtime.cpp` | `test_spatial_backend`, Agent+Server thật |
| 7 | Visualizer an toàn vòng đời | F06 (+ quan sát có tuổi/hợp lệ của F01) | `backends/web_visualizer.*` | `test_web_visualizer` (client treo, teardown) |
| 8 | Script fleet | F12, F13 | `scripts/dev/vctl-fleet.sh` | `test_fleet_script.py` |
| 9 | Build strict + hồi quy + báo cáo | mục 6 của file gốc | toàn bộ | `make ... all test` |

F10, F14 là việc chung; F11 thuộc Dev1; F15 tùy chọn (sandbox physics-only vẫn được gắn nhãn rõ).

## 2. Quyết định kỹ thuật (đề xuất, cần hai owner duyệt)

Các giá trị dưới đây là **đề xuất mặc định có thể cấu hình**, không phải yêu cầu mới.

- **Epoch quyền lái** (`uint32`, Controller sở hữu): tăng mỗi khi STOP, UNSTOP phát đi, kết quả UNSTOP, peer offline/online, mất kết nối, hoặc chuyển Publishing→Stopped. Mọi `set` khác 0 và `unstop` từ HTTP phải mang đúng epoch hiện tại, nếu không bị `409 stale_epoch`. Phím giữ qua lúc arm mang epoch cũ nên không thể khởi động xe.
- **Lease đầu vào** `--input-lease-ms` (mặc định 300, khoảng 100..1000; B05 đề xuất 150): hết lease mà setpoint web còn khác 0 thì Controller tự đưa về (0,0) **mà không làm mới đồng hồ idle 2000 ms** và không gửi STOP thừa.
- **Nguồn** `manual` / `auto`: nguồn khác chỉ được giành quyền khi setpoint hiện tại đã trung tính hoặc lease hết hạn. `set (0,0)` luôn được nhận (an toàn).
- **Phím**: giữ nguyên ánh xạ hiện tại (WASD/mũi tên, Shift = boost, Space = STOP, Esc = STOP ALL, U = arm); cần hai owner xác nhận vì tài liệu và PR khác nhau.
- **STOP**: STOP của trình duyệt không chờ request đang bay; epoch ở Controller làm mất hiệu lực UNSTOP tới muộn.
- **Backend không gian** `--backend spatial`: `SpatialBackend` = `SimulatedBackend` (giữ nguyên logic acceptance/SAFE/HW01) + `Physics2DModel`. Request SAFE dừng xe ngay (v=0) trước khi SAFE được xác nhận; va chạm đi vào đường lỗi `DeviceFault` hiện có. `--backend simulated` giữ nguyên hành vi logic.

## 3. Nhật ký thực hiện

Xem mục "Kết quả" ở cuối tệp này (cập nhật sau khi chạy kiểm thử).

## Kết quả (kiểm tra lại ngày 2026-12-13, WSL Ubuntu, g++ C++17)

**Đính chính:** lần báo cáo trước (2026-12-12) ghi `make … test` exit 0, nhưng mã thoát khi đó lấy qua lệnh nhiều dòng truyền vào `wsl`, bị tách lệnh nên không đáng tin. Kiểm tra lại cho thấy `test-fleet-script` hỏng chập chờn (stub bị `EADDRINUSE` vì test chọn cổng trong dải ephemeral của Linux). Lỗi đã được sửa (xem "Sửa trong lần kiểm tra lại"). Các mã thoát dưới đây đọc trực tiếp từ một script chạy trong WSL.

Lệnh nghiêm ngặt: `make CXXFLAGS="-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g" check-toolchain api-check all test` → **exit 0 ở cả 3 lần chạy liên tiếp** (mỗi lần 270 dòng PASS, 0 dòng `make: ***`). Lần chạy thêm qua `verify_all.sh` cũng exit 0.
Lưu ý môi trường (không phải thay đổi của tác vụ này): `tests/test_vehicle_application_real.py` hard-code `dir='/tmp/opencode'`; cần `mkdir -p /tmp/opencode` trước khi chạy `make test`.

Chạy riêng (chưa nằm trong Makefile — xem đề xuất bên dưới), mỗi lệnh exit 0:

| Kiểm thử | Phạm vi | Ghi chú |
|---|---|---|
| `tests/test_spatial_backend.cpp` (9 test) | F01: SAFE ⇒ pose đứng yên (kể cả bước thời gian lớn/nhỏ), setpoint đã chấp nhận là chuyển động duy nhất, va chạm ⇒ `Fault`, chốt, SAFE fence mới mới reset | Đồng hồ giả; negative control: đột biến "SAFE không dừng mô hình" và "va chạm không vào đường lỗi" đều làm test FAIL |
| `tests/test_spatial_real.py` (2 test) | Server + Agent `--backend spatial` + Controller thật trên loopback: arm có chủ đích, STOP ⇒ đứng yên, va chạm ⇒ SAFE `BACKEND_FAULT`, không tự arm lại | Mô phỏng, **không phải phần cứng** |
| `tests/test_dashboard_logic.js` (8 kịch bản, Node trên Windows) | F02/F03/F04 logic JS | DOM/fetch giả, **không phải trình duyệt thật**; đột biến "UNSTOP tự động" và "phím cũ hồi sinh" làm test FAIL |
| `tests/test_web_visualizer.cpp` (13 test, build `-fsanitize=address,undefined`) | F06: client treo/slow-loris/vượt giới hạn, hủy khi client còn mở, `valid`/`age_ms` | |
| `vctl-fleet.sh start 3` với **binary thật** + kiểm tra lái | F12/F13: 3 cặp `authenticated`/`online`; lái xe 2 (1,73 m) thì xe 1 và 3 đứng yên (0,00 m); STOP ⇒ SAFE lý do 4 và pose đứng yên; `stop` ⇒ không còn tiến trình `vctl-` nào và không còn PSK/token/URL | Loopback, mô phỏng |

`tests/test_vehicle_visualizer.py` (9 test), `tests/test_controller_web_drive.py` (4 kịch bản) và `tests/test_fleet_script.py` nằm trong `make test` ở trên.

### Sửa trong lần kiểm tra lại

- `src/controller/main.cpp`: cổng chặn RX theo pha đã bỏ qua cả `ERROR` khi đang xác thực, trong khi PROTOCOL §25.2 cho phép Server gửi `ERROR` trước khi xác thực rồi đóng. Nay `ERROR` được nhận ở cả pha xác thực; các bản tin ứng dụng khác trước khi xác thực vẫn bị bỏ qua. Test mới: `scenario_preauth_rx_phase`. Đột biến bỏ phần sửa này làm test FAIL.
- `tests/test_fleet_script.py`: chọn khối cổng dưới dải ephemeral (20000–31680) và kiểm tra trước rằng mọi cổng đều bind được (`free_base()`). Thêm `FLEET_TEST_DEBUG=1` để in log stub khi start thất bại.

**NOT RUN / chưa chứng minh**: trình duyệt thật (focus/phím/pagehide; riêng `fetch(keepalive)` có preflight CORS khi thoát trang là hành vi phụ thuộc trình duyệt — lease phía Controller vẫn chặn trong ≤ 300 ms); phần cứng; chạy A/B trên hai máy LAN thật; F10/F14 (việc chung), F11 (Dev1), F15 (tùy chọn).

## Đề xuất thay đổi Makefile (tệp chung — chưa áp dụng, cần hai owner duyệt)

```make
build/tests/test_spatial_backend: tests/test_spatial_backend.cpp src/backends/spatial_backend.hpp src/backends/simulated_backend.hpp $(SIMULATED_BACKEND) src/backends/physics_2d_model.cpp
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/test_spatial_backend.cpp $(SIMULATED_BACKEND) src/backends/physics_2d_model.cpp -o $@
test-spatial-backend: build/tests/test_spatial_backend
	@./build/tests/test_spatial_backend
test-spatial-real: server vehicle controller
	@python3 tests/test_spatial_real.py build/bin/vctl-server build/bin/vctl-vehicle-agent build/bin/vctl-controller
test-dashboard-logic:
	@if command -v node >/dev/null 2>&1; then node tests/test_dashboard_logic.js; else echo "test-dashboard-logic: SKIPPED (node not found) - NOT TESTED"; fi
test: test-spatial-backend test-spatial-real test-dashboard-logic
```
(`vehicle` target hiện đã biên dịch `spatial_backend.hpp` qua `src/vehicle/main.cpp`; nên thêm header này vào danh sách phụ thuộc của `build/bin/vctl-vehicle-agent`.)

## Runbook A/B (hai máy LAN) — F13

1. Máy A chạy Server và Controller; máy B chạy Agent. Server bind địa chỉ LAN của A (`--listen <ip_A>`), tường lửa chỉ mở cổng Server cho IP của B. **Không** mở cổng drive/visualizer ra LAN: chúng luôn bind 127.0.0.1.
2. Tạo `pairs.tsv` (chmod 600) trên A; chỉ chép **PSK của Vehicle** sang B qua kênh riêng (không qua chat/commit), đặt vào biến môi trường `VCTL_PSK_HEX` của Agent; PSK Controller ở lại máy A.
3. B: `VCTL_PSK_HEX=… build/bin/vctl-vehicle-agent --host <ip_A> --port <p> --id veh_01 --backend spatial` (viewer chỉ đọc nếu đặt `VCTL_VISUALIZER_PORT`).
4. A: `VCTL_PSK_HEX=… VCTL_DRIVE_TOKEN=… build/bin/vctl-controller --host <ip_A> --port <p> --id ctl_01 --drive-port <d>`; chỉ coi là sẵn sàng khi `/api/status` báo `conn=authenticated` và `peer=online`.
5. Không có đường bypass từ xa tới actuator: mọi điều khiển đi qua Controller → Server → Agent với STOP/epoch/lease như trên. Trạng thái này chưa được chạy trên hai máy thật (**NOT RUN**).
