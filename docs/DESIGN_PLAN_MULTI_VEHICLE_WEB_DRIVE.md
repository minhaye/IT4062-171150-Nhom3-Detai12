# Kế hoạch thiết kế lại: Điều khiển bàn phím, Vô lăng trực quan, Map siêu rộng & 16 cặp xe

**Tài liệu lịch sử:** các đề xuất phím, lease và vị trí Server dưới đây không phải quy định.
Xem [triển khai ứng viên INTEGRATION-02](INTEGRATION02_DEMO.md).

**Trạng thái:** Bản đề xuất kế hoạch (Draft, đã bổ sung mục 3.6 sau review). Cây làm việc hiện đã có thay đổi chưa commit liên quan Giai đoạn 1–2 (`simulation_bridge.hpp`, `demo_visualizer.cpp`, `web_visualizer.*`, `web_assets.hpp`, `vehicle/main.cpp`); cần đối chiếu mức hoàn thành thực tế với kế hoạch trước khi tiếp tục. Chưa có `WebDrive`, dashboard 16 xe hay script chạy 16 cặp.  
**Nhánh hiện tại:** `feature/dev2-physics-visualizer` (`9c92d34`)  
**Phạm vi:** Phần việc của Thành viên 2 (`src/controller/`, `src/backends/`, `scripts/dev/`, `tests/` liên quan) và cấu hình khởi chạy tùy chọn trong `src/vehicle/main.cpp` (cần phối hợp Thành viên 1 khi ghép `main`).  
**Ràng buộc bất biến:** Giữ nguyên hoàn toàn giao thức **VCTL v0.4** (`wire_version = 3`), `include/vctl/*.hpp`, `src/server/`, và lõi an toàn `VehicleSafety` (`SAFE_LOCKED` / `SAFE_ARMED` / `CONTROLLED`, watchdog 250 ms, `STOP`, receipt barrier).

---

## 1. Tóm tắt sơ lược về dự án

**IT4062 Topic 12 — Vehicle Control** là đồ án Lập trình mạng (C++17, GNU Make, OpenSSL `libcrypto`, Python 3) mô phỏng hệ thống điều khiển phương tiện qua mạng TCP theo kiến trúc 3 thành phần:

```text
[Controller CLI] <--- TCP / VCTL v0.4 ---> [vctl-server] <--- TCP / VCTL v0.4 ---> [vctl-vehicle-agent]
(src/controller/)                         (src/server/)                           (src/vehicle/ + src/backends/)
```

1. **Giao thức & Transport (`include/vctl/`, `src/common/`):**
   - Giao thức **VCTL v0.4** (`wire_version = 3`, 12 message types), đóng gói frame tăng dần (`FrameParser`), I/O non-blocking (`TxCursor`, `UniqueFd`).
   - Xác thực HMAC-SHA256 bằng PSK 32-byte (`VCTL_PSK_HEX`) và `client_id`.
2. **Server (`src/server/`):**
   - Chạy vòng lặp `poll` non-blocking đơn luồng (`vctl-server`).
   - Ghép cặp **1-1** (`PairRegistry`: 1 `Controller ID` ↔ 1 `Vehicle ID`), tối đa `MAX_PEERS = 64` kết nối TCP đồng thời (tương ứng tối đa 32 cặp; `credentials.cpp` hỗ trợ tối đa 64 cặp trong `--pairs-file`). Đã có bài test TCP cho **16 cặp** (`tests/test_routing_16pairs_tcp.py`).
3. **Vehicle Agent & Backend (`src/vehicle/`, `src/backends/`):**
   - `AgentRuntime` + `AgentApplication` + `VehicleSafety` (mặc định `SAFE_LOCKED`, watchdog 250 ms, yêu cầu `UNSTOP` để arm và lệnh `CONTROL_STATE` mới để chạy).
   - `SimulatedBackend` xử lý logic chấp nhận setpoint và `SAFE`.
   - `SimulationBridge` (chỉ đọc `backend::Snapshot`) + `Physics2DModel` (Kinematic Bicycle Model + kiểm tra va chạm SAT) + `WebVisualizer` (HTTP/SSE trên `127.0.0.1`, phát `/stream` 20 Hz cho trình duyệt).
4. **Controller CLI (`src/controller/`):**
   - `vctl-controller` dùng `ControllerStateMachine`, `ControllerTx` (hàng đợi sự kiện giới hạn `event_limit = 16`), và `ControllerPublicationSchedule` (phát `ControlState` 20 Hz, chu kỳ 50 ms).
   - Mặc định `operator_idle_ms = 2000` ms (quá 2 giây không có thao tác mới sẽ tự gửi `STOP`).

---

## 2. Nguyên nhân thiết kế hiện tại chưa phù hợp để điều khiển xe

Qua rà soát mã nguồn `src/controller/` và `src/backends/`, thiết kế hiện tại gặp **5 vấn đề lớn** về trải nghiệm điều khiển và khả năng trình diễn nhiều xe:

1. **Nhập lệnh bằng dòng văn bản (`stdin`) không thể lái xe thời gian thực:**
   - Trong `src/controller/command.hpp` và `main.cpp`, người dùng phải gõ `unstop` rồi liên tục gõ `set <ga> <lái>` và nhấn `Enter`.
   - Kết hợp với `operator_idle_ms = 2000` ms, nếu không kịp gõ lệnh mới trong 2 giây, xe tự phanh `STOP`. Việc vừa quan sát xe vừa gõ số rời rạc trên terminal không phù hợp với thao tác lái xe.
2. **Terminal không bắt được tổ hợp đa phím và sự kiện nhả phím:**
   - `stdin` trên Linux/WSL (kể cả raw mode `termios`) chỉ nhận luồng byte lặp phím của hệ điều hành, **không có sự kiện `keyup`** và **không bắt chính xác việc giữ đồng thời 2–3 phím** (ví dụ: giữ `W + A + Shift` để vừa tiến, vừa rẽ trái, vừa tăng ga).
3. **Tách rời giữa "nơi nhìn" và "nơi điều khiển":**
   - `WebVisualizer` trên trình duyệt hiện chỉ đọc (read-only), còn `vctl-controller` lại nhận lệnh trên cửa sổ terminal khác. Người dùng phải chuyển qua lại giữa 2 cửa sổ và không có phản hồi trực quan về thao tác tay lái (vô lăng).
4. **Bản đồ hiện tại quá nhỏ và có vật cản cố định cho 1 xe:**
   - `SimulationConfig` mặc định có `arena_width = 20.0 m`, `arena_height = 15.0 m`, `vehicle_length = 0.50 m`, `vehicle_width = 0.25 m`.
   - `SimulationScenario::default_arena()` đặt 2 chướng ngại vật và luôn spawn mọi xe tại `(3.0, 7.5, 0.0)`. Nếu đưa nhiều xe vào cùng lúc, các xe sẽ đè lên nhau ngay tại điểm xuất phát và thiếu không gian di chuyển.
5. **Chưa có cơ chế điều phối nhiều xe trên 1 giao diện:**
   - Mỗi `vctl-controller` chỉ quản lý 1 cặp `Controller ↔ Vehicle`. Khi chạy 16 cặp, chưa có Dashboard hợp nhất để quan sát cả 16 xe trên cùng một bản đồ, chuyển xe đang lái, hoặc phanh khẩn cấp toàn bộ đội xe.

---

## 3. Chi tiết các thay đổi dự định thực hiện

### 3.1. Mở rộng bản đồ siêu rộng & Điểm xuất phát cho 16 cặp xe
- **Kích thước bản đồ mới (`open_arena`):** **`120.0 m × 90.0 m`**, **0 chướng ngại vật** (bãi trống rộng thoáng, chỉ có tường biên `[0, 120] × [0, 90]` và lưới tọa độ mỗi `5 m`).
- **Kích thước xe hiển thị/vật lý trên map rộng:** `vehicle_length = 1.2 m`, `vehicle_width = 0.6 m`, `wheelbase = 0.85 m` (giữ tỉ lệ động học hợp lý và đủ rõ khi quan sát trên sân `120m × 90m`).
- **Spawn Grid 4×4 (16 xe):**
  - Tự động tính tọa độ xuất phát theo chỉ số xe `spawn_index ∈ [0..15]`:
    - 4 hàng × 4 cột quanh khu vực trung tâm (ví dụ `x = 45 + col * 8`, `y = 33 + row * 8`, hướng `theta = 0.0`), đảm bảo các xe cách nhau `8 m` và không va chạm lúc khởi động. **Khoảng cách chốt là `8 m`** (bản trao đổi trước từng ghi `6 m`; lấy file này làm chuẩn). Khi triển khai, lưới được đặt **quanh tâm sân**: với sân `120 × 90` thì `x ∈ [48, 72]`, `y ∈ [33, 57]` (thay cho ví dụ `x = 45 + col * 8`), nằm gọn trong sân.
- **Bảo toàn test cũ:**
  - Giữ nguyên `SimulationScenario::default_arena()` (`20m × 15m`, 2 vật cản, spawn `(3.0, 7.5)`) làm mặc định cho `SimulationBridge()` để không làm gãy `test_physics_2d` và `test_simulation_bridge`.
  - Thêm preset `SimulationScenario::open_arena(std::size_t spawn_index, double width = 120.0, double height = 90.0)` và đọc cấu hình tùy chọn qua biến môi trường ở `src/vehicle/main.cpp` (ví dụ `VCTL_OPEN_ARENA=1`, `VCTL_SPAWN_INDEX=0..15`, `VCTL_ARENA_WIDTH`, `VCTL_ARENA_HEIGHT`).

### 3.2. Bộ điều khiển bàn phím trên trình duyệt (thay thế gõ lệnh tay)
Bắt sự kiện `keydown` / `keyup` / `window.blur` bằng JavaScript trên trang Web Dashboard, gửi về `vctl-controller` qua HTTP local (`POST /api/drive`):

- **4 phím di chuyển + kết hợp góc chéo:**
  - `W` / `↑`: Tiến (`+50` throttle)
  - `S` / `↓`: Lùi (`-50` throttle)
  - `A` / `←`: Đánh lái trái (`+75` steering)
  - `D` / `→`: Đánh lái phải (`-75` steering)
  - **Kết hợp 2 phím:** `W+A`, `W+D`, `S+A`, `S+D` → vừa ga vừa bẻ lái đồng thời để chạy góc chéo / vào cua mượt.
  - Bấm đối nghịch (`W+S` hoặc `A+D`) → triệt tiêu về `0`.
  - *Quy ước dấu theo `Physics2DModel::step()` (`theta_dot = (v / L) * tan(delta)`):* `+steering` làm góc `theta` tăng (quay ngược chiều kim đồng hồ = rẽ **trái** trên Canvas), `-steering` quay thuận chiều kim đồng hồ = rẽ **phải**.
- **Phím tăng ga (Boost):**
  - Giữ `Shift` kết hợp với `W` hoặc `S` → nâng mức ga từ `50%` lên **`100%`** (`±100`).
- **Phím chuyển xe & An toàn:**
  - `Tab` / `Shift+Tab` (hoặc phím `1..9`, hoặc click trực tiếp vào xe trên Canvas / danh sách): chọn xe đang điều khiển trong 16 xe.
  - `U`: Gửi `UNSTOP` cho xe đang chọn (kèm nút `UNSTOP ALL` trên giao diện).
  - `Space`: Gửi `STOP` ngay lập tức cho xe đang chọn.
  - `Esc`: Gửi `STOP ALL` tới toàn bộ 16 xe.
  - `V`: Chuyển đổi nhanh góc nhìn Camera (**Follow Camera** ↔ **Overview toàn sân**).

### 3.3. Vô lăng xoay trực quan trên giao diện (Steering Wheel HUD)
Thêm cụm hiển thị buồng lái trực quan ở cột điều khiển bên phải:
- **Vô lăng SVG chi tiết** có vành tay cầm, chấu vô lăng và vạch đánh dấu đỉnh (vị trí 12 giờ).
- **Chuyển động mượt theo góc lái:**
  - Khi bấm `A` (`+steering`): vô lăng xoay **ngược chiều kim đồng hồ** (tỉ lệ trực quan `±120°` trên vô lăng tương ứng góc bánh lái `±30°`).
  - Khi bấm `D` (`-steering`): vô lăng xoay **thuận chiều kim đồng hồ**.
  - Khi nhả phím `A`/`D`: vô lăng **tự xoay trả về `0°`** với hiệu ứng chuyển động mượt (`lerp` 60 FPS).
- **Hiển thị đồng bộ:** Kèm thanh đo Ga/Phanh (`-100% .. +100%`) và cụm phím ảo (`W A S D`, `Shift`, `Space`, `U`) sáng đèn theo trạng thái phím đang nhấn.

### 3.4. Giao diện Web Dashboard hợp nhất 16 xe
- **Canvas 2D hỗ trợ 2 chế độ Camera:**
  1. *Follow Camera (Mặc định):* Phóng to vừa tầm nhìn và bám mượt theo xe đang chọn; kèm **Minimap** ở góc dưới trái hiển thị toàn bộ sân `120m × 90m` và vị trí 16 chấm xe.
  2. *Overview:* Thu phóng vừa khít toàn bộ sân `120m × 90m` để xem cả 16 xe cùng lúc.
- **Kết nối dữ liệu đa xe:**
  - `WebVisualizer` bên Agent bổ sung header `Access-Control-Allow-Origin: *` (chỉ lắng nghe loopback `127.0.0.1`) cho `/obstacles` và `/stream`.
  - Trang Dashboard mở kết nối tới danh sách 16 cặp (`vis_port` để vẽ xe qua SSE, `drive_port` để gửi lệnh điều khiển).
- **Chế độ Auto-Patrol (tùy chọn trên UI):**
  - Cho phép bật chế độ tự chạy vòng tròn/tuần tra cho các xe còn lại (UI gửi lệnh định kỳ qua chính `vctl-controller` của từng xe), giúp quan sát 16 xe chạy đồng thời trên sân trong lúc người dùng tự lái tay xe đang chọn.

### 3.5. Cơ chế an toàn & Tương thích ngược
- **Chống kẹt phím khi mất focus:** Sự kiện `window.blur` / `visibilitychange` lập tức xóa tập phím đang giữ và gửi `(0, 0)` về Controller.
- **Bảo toàn `operator_idle_ms` (2000 ms):** Trình duyệt chỉ gửi heartbeat gia hạn khi người dùng thực sự đang giữ phím (hoặc bật Auto-Patrol). Nếu buông tay hoàn toàn quá 2 giây, `ControllerStateMachine` vẫn tự động gửi `STOP`.
- **Không phá vỡ test CLI cũ:** `vctl-controller` vẫn đọc `stdin` bình thường; chế độ Web Drive chỉ kích hoạt khi truyền cờ `--drive-port <PORT>`.

### 3.6. Rủi ro và quyết định bổ sung (sau review kế hoạch)

1. **Mỗi xe là một mô phỏng độc lập — không có va chạm xe–xe.**
   - Mỗi `vctl-vehicle-agent` chạy `Physics2DModel` riêng; các Agent không biết vị trí nhau. Các xe sẽ đi xuyên và chồng lên nhau trên dashboard.
   - Quyết định: chấp nhận giới hạn này cho demo; ghi rõ trong dashboard (chú thích), tài liệu và báo cáo. Không tuyên bố "mô phỏng giao thông nhiều xe". Nếu cần va chạm xe–xe thì là tính năng riêng (cần nguồn trạng thái chung), ngoài phạm vi kế hoạch này.
2. **CORS cho Controller (không chỉ `WebVisualizer`).**
   - Dashboard được phục vụ từ **một** controller (mặc định controller của `ctrl_1`, `--drive-port` thấp nhất) nhưng phải gửi `POST /api/drive` tới 15 controller khác ở cổng khác ⇒ cross-origin có preflight.
   - Mỗi controller phải trả `OPTIONS` và header CORS đúng với origin dashboard. Không dùng `*` cho các endpoint ghi lệnh.
3. **Bảo mật loopback cho endpoint điều khiển.**
   - Chỉ bind `127.0.0.1`; kiểm tra `Host` và `Origin` (từ chối origin lạ, chống DNS rebinding và trang web khác gọi vào localhost).
   - Script khởi chạy sinh **token ngẫu nhiên** mỗi lần chạy; mọi `POST /api/drive` phải kèm token (header `X-VCTL-Token`). Token truyền qua tham số khởi chạy hoặc biến môi trường, không ghi vào repo hay log; sai/thiếu token ⇒ `403`.
   - `GET` chỉ-đọc (`/stream`, `/obstacles`, `/api/status`) có thể dùng CORS `*` vì không đổi trạng thái.
4. **Một luồng, không thread nền.** `WebDrive` tích hợp vào vòng `poll` đơn luồng của `vctl-controller`. Không dùng thread nền chạm `ControllerStateMachine`/`ControllerTx` để tránh race ở phần liên quan an toàn.
5. **STOP có ưu tiên và có xác nhận.**
   - STOP/STOP ALL không được xếp sau `set` trong hàng đợi; STOP thay thế/loại bỏ `set` chưa xử lý.
   - `STOP ALL` (Esc) gửi tới cả 16 controller song song; dashboard hiển thị kết quả theo từng xe (đã nhận / lỗi / timeout) và thử lại xe lỗi. Dù HTTP lỗi, `operator_idle_ms` vẫn là lớp bảo vệ cuối.
   - Tab nền bị trình duyệt giảm tần số timer ⇒ heartbeat chậm ⇒ xe tự STOP sau 2 giây (an toàn); Auto-Patrol cũng sẽ dừng. Ghi rõ trong tài liệu sử dụng: giữ tab ở foreground.
6. **Kiểm chứng số liệu trước khi code.** Đối chiếu miền giá trị throttle/steering trong protocol và giới hạn trong `Physics2DModel` (`+50/±100`, `+75`, tỉ lệ vô lăng ±120° ↔ bánh ±30°); tính bán kính quay với `wheelbase = 0.85 m` để chắc xe đủ chỗ quay đầu trên sân. Nếu lệch, chỉnh hằng số, không đổi protocol.
7. **Giới hạn trình duyệt/hiệu năng.** Kiểm tra 16 kết nối SSE + 16 điểm POST đồng thời, và khả năng phục vụ nhiều client của `WebVisualizer` (đơn luồng/poll). Nếu cần, giới hạn số client SSE trên mỗi Agent hoặc giảm tần số vẽ.
8. **Phạm vi sở hữu.** `src/vehicle/main.cpp` và `Makefile` là vùng của Member 1 hoặc dùng chung: gửi diff cho Member 1 review trước khi merge; không sửa `include/vctl/`, `src/server/`, `VehicleSafety`.
9. **Ghi nhãn bằng chứng.** Chạy 16 cặp bằng Server + Agent + Controller **thật** trên cùng máy với backend mô phỏng là E2E mô phỏng, **không** phải kiểm thử phần cứng hay xe thật. Báo cáo phải ghi lệnh chạy, exit code, và mục `NOT TESTED` (phần cứng, mạng thật, nhiều máy). Sau khi xong cần cập nhật README (hiện còn ghi Controller CLI "chưa có").
10. **Môi trường.** Chạy trong WSL/Linux; trình duyệt mở từ Windows qua localhost chuyển tiếp của WSL2. Cần thử trước khi demo; ghi cách xử lý nếu cổng không chuyển tiếp.

---

## 4. Kế hoạch triển khai chi tiết theo từng giai đoạn

### Giai đoạn 1: Mở rộng Mô hình Vật lý 2D & `SimulationBridge`
- **File:** `src/backends/physics_2d_model.hpp`, `src/backends/simulation_bridge.hpp`, `src/vehicle/main.cpp`.
- **Công việc:**
  1. Thêm `SimulationConfig::open_arena_defaults()` (`120m × 90m`, xe `1.2m × 0.6m`, `wheelbase = 0.85m`) và `SimulationScenario::open_arena(std::size_t spawn_index)`.
  2. Trong `src/vehicle/main.cpp`: đọc `VCTL_OPEN_ARENA`, `VCTL_ARENA_WIDTH`, `VCTL_ARENA_HEIGHT`, `VCTL_SPAWN_INDEX` để khởi tạo `SimulationBridge` phù hợp mà không làm thay đổi hành vi mặc định khi không đặt biến môi trường.
- **Kiểm tra:** Đảm bảo `test_physics_2d` và `test_simulation_bridge` vẫn pass 100% với `default_arena()`, đồng thời bổ sung test kiểm tra `open_arena` 16 vị trí spawn không giao nhau.

### Giai đoạn 2: Cập nhật `WebVisualizer` & `demo_visualizer`
- **File:** `src/backends/web_visualizer.cpp`, `src/backends/web_assets.hpp`, `src/backends/demo_visualizer.cpp`.
- **Công việc:**
  1. Thêm header `Access-Control-Allow-Origin: *` và xử lý `OPTIONS` preflight trong `WebVisualizer` (vì server chỉ bind `127.0.0.1`).
  2. Cập nhật `web_assets.hpp` và `demo_visualizer.cpp` (chế độ demo 1 tiến trình không cần Server) hỗ trợ luôn vô lăng SVG + điều khiển bàn phím `W A S D` + `Shift` + `Space` + map rộng để test nhanh UX.
- **Kiểm tra:** Chạy `test_web_visualizer` và `test_vehicle_visualizer.py` đảm bảo `/`, `/obstacles`, `/stream` và CORS header hoạt động đúng.

### Giai đoạn 3: Thêm `WebDrive` vào `vctl-controller`
- **File mới:** `src/controller/web_drive.hpp` (hoặc `.hpp/.cpp`).
- **File sửa:** `src/controller/main.cpp`, `Makefile`.
- **Công việc:**
  1. Xây dựng HTTP server loopback **non-blocking, tích hợp vào vòng `poll` đơn luồng** của `vctl-controller` (không dùng thread nền, xem 3.6 mục 4), kèm kiểm tra token/`Origin`/`Host` và CORS cho `OPTIONS` (3.6 mục 2–3), nhận:
     - `GET /`: trả về trang Dashboard hợp nhất (nhận tham số danh sách cặp qua query string hoặc config mặc định 16 cặp).
     - `POST /api/drive`: parse JSON đơn giản (`action`: `set` / `stop` / `unstop`, `throttle`, `steering`) và đẩy vào hàng đợi thread-safe để vòng lặp chính của `vctl-controller` xử lý qua `ControllerStateMachine` + `ControllerTx`.
     - `GET /api/status`: trả về trạng thái kết nối & `OperatorState` hiện tại của Controller để Dashboard hiển thị.
  2. Thêm cờ CLI `--drive-port <PORT>` (mặc định tắt = `0`) trong `src/controller/main.cpp`. Nếu `stdin` đóng (ví dụ chạy nền trong script 16 xe) nhưng `--drive-port` đang bật, giữ vòng lặp chạy thay vì thoát ngay theo EOF của `stdin`.
- **Kiểm tra:** Chạy `make controller`, `make test-controller`, và các test Python `test_controller_i05*.py`, `test_controller_i06b_e2e.py` để xác nhận không hồi quy.
- **Đã triển khai (Giai đoạn 3):**
  - `src/controller/web_drive.hpp` (parser HTTP tăng dần, xác thực Host/Origin/token, định tuyến, JSON), `src/controller/web_drive_server.hpp` (socket không chặn trong vòng `poll`), và đoạn `apply_command()` dùng chung cho stdin và web trong `main.cpp`.
  - Cờ `--drive-port`, `--drive-allow-origin`; token lấy từ biến môi trường `VCTL_DRIVE_TOKEN` (16–128 ký tự), không nhận qua argv.
  - `POST /api/drive` trả kết quả thật: `200` (`publishing`/`updated`/`stopped`), `202` (`unstop_sent`), `409` (`not_armed`, `offline`, `not_stopped`, `not_authenticated`, `sequence_exhausted`); `GET /api/status` trả trạng thái và telemetry gần nhất. Chế độ web không in telemetry ra stdout.
  - Quy tắc `operator_idle_ms = 2000` giữ nguyên: sau UNSTOP phải có lệnh lái trong 2 giây, nếu không controller tự STOP (lý do `OPERATOR_IDLE`). Đây là quyết định đã chốt, không có heartbeat `set 0 0` tự động.
  - `GET /` hiện là trang giữ chỗ; dashboard thật thuộc Giai đoạn 4.
  - **Giai đoạn 4 (dashboard):** `src/controller/web_dashboard_assets.hpp` được phục vụ ở `GET /` (kèm CSP). Cấu hình qua URL fragment `#token=…&n=…&vis=…&drive=…`. Có camera Follow/Overview (V), minimap click chọn xe, chọn xe bằng Tab/1–9/click, vô lăng, đếm ngược 2 giây sau khi mở khóa, STOP ALL (Esc) báo kết quả từng xe và thử lại 1 lần, Auto-Patrol (P). Đã kiểm tra trong trình duyệt với 5 xe giả lập (controller thật + mock Server + visualizer giả): mở khóa, lái W/A, đổi xe, Patrol, STOP ALL 5/5 đều chạy. Chưa thử với 16 xe, Agent thật hay hardware.
  - **Giai đoạn 5 (script khởi chạy):** `scripts/dev/vctl-fleet.sh start [N]|status|stop` (N=1..16, mặc định 4) chạy 1 `vctl-server`, N Agent mô phỏng (`VCTL_OPEN_ARENA=1`, `VCTL_SPAWN_INDEX=i`, cổng visualizer 8101+i) và N controller (`--drive-port` 8201+i). PSK 32 byte và token sinh ngẫu nhiên mỗi lần chạy, chỉ truyền qua biến môi trường (không qua argv), `pairs.tsv` chmod 600 trong thư mục chạy 0700 (ngoài git); `stop` xóa chúng. Script từ chối khi N ngoài 1..16, thiếu binary, cổng bị chiếm, dải cổng chồng nhau, hoặc tiến trình thoát sớm (và dọn dẹp). `make test-fleet-script` kiểm tra script bằng **binary giả** (không cần OpenSSL); chưa chạy với server/agent/controller thật.
  - Test: `make test-web-drive` (10 test đơn vị + socket loopback), `make test-controller-web-drive` (controller thật + mock Server, kiểm tra frame trên dây). Đây không phải E2E với Server/Agent thật.

### Giai đoạn 4: Giao diện Dashboard 16 xe + Vô lăng + Camera
- **File:** `src/controller/web_dashboard_assets.hpp` (hoặc nhúng trong `web_drive.hpp`).
- **Công việc:**
  1. Xây dựng giao diện Canvas 2D với Follow Camera + Overview + Minimap.
  2. Kết nối 16 nguồn SSE `/stream` từ 16 `WebVisualizer` (có tự động reconnect nếu 1 Agent khởi động chậm).
  3. Hoàn thiện cụm Vô lăng SVG xoay mượt theo góc lái, thanh Ga/Phanh, bảng chọn 16 xe, phím `Tab`/`1..9`/`WASD`/`Shift`/`Space`/`U`/`Esc`/`V`, và tùy chọn Auto-Patrol cho các xe phụ.

### Giai đoạn 5: Script khởi chạy 16 cặp & Kiểm thử tích hợp
- **File mới:** `scripts/dev/run_16_vehicles_demo.py` (hoặc `.sh`), `tests/test_web_drive.cpp` (hoặc kiểm thử Python tích hợp).
- **Công việc:**
  1. Viết script tự động sinh file `pairs.tsv` tạm (16 cặp `ctrl_1..16` ↔ `veh_1..16` với PSK ngẫu nhiên an toàn, `chmod 600`), khởi chạy:
     - 1 `vctl-server` (port `9000`)
     - 16 `vctl-vehicle-agent` (`VCTL_VISUALIZER_PORT=8101..8116`, `VCTL_OPEN_ARENA=1`, `VCTL_SPAWN_INDEX=0..15`)
     - 16 `vctl-controller` (`--drive-port 8201..8216`)
  2. In ra đúng 1 đường dẫn Dashboard duy nhất trên terminal để mở trình duyệt, và tự động dọn dẹp toàn bộ tiến trình con khi nhấn `Ctrl+C`.
  3. Viết test tự động kiểm tra luồng `POST /api/drive` → `ControllerStateMachine` → `vctl-server` → `vctl-vehicle-agent` → `WebVisualizer`.
  4. Test bảo mật/an toàn bắt buộc: sai/thiếu token ⇒ `403`; `Origin` lạ bị từ chối; `OPTIONS` preflight đúng; ngừng heartbeat ⇒ `STOP` trong khoảng `operator_idle_ms`; `STOP` ưu tiên hơn `set` đang chờ; `STOP ALL` báo kết quả từng xe.
  5. Script nhận số xe `N` (mặc định 16, `1..16`) để chạy nhẹ khi test; sinh token ngẫu nhiên mỗi lần chạy, không ghi ra repo hay log.

---

## 5. Danh sách file dự kiến tác động

| File | Hành động | Mục đích |
|---|---|---|
| `src/backends/physics_2d_model.hpp` | Sửa | Thêm cấu hình/hỗ trợ map rộng & kích thước xe cho `open_arena` |
| `src/backends/simulation_bridge.hpp` | Sửa | Thêm `SimulationScenario::open_arena(spawn_index)` (0 vật cản, lưới 4×4) |
| `src/vehicle/main.cpp` | Sửa nhỏ | Đọc env cấu hình `open_arena` & `spawn_index` cho `SimulationBridge` |
| `src/backends/web_visualizer.cpp` | Sửa | Thêm CORS loopback + `OPTIONS` cho `/stream`, `/obstacles` |
| `src/backends/web_assets.hpp` | Sửa | Cập nhật vô lăng + bàn phím + map rộng cho chế độ standalone/demo |
| `src/backends/demo_visualizer.cpp` | Sửa | Hỗ trợ lái phím + `open_arena` khi chạy demo độc lập |
| `src/controller/web_drive.hpp` | Thêm mới | HTTP server loopback + Dashboard 16 xe + vô lăng SVG |
| `src/controller/main.cpp` | Sửa | Thêm `--drive-port`, tích hợp `WebDrive` vào vòng lặp `poll` |
| `Makefile` | Sửa | Bổ sung target test mới (nếu tách `.cpp`) |
| `scripts/dev/run_16_vehicles_demo.py` | Thêm mới | Script chạy 1 Server + 16 Agent + 16 Controller bằng 1 lệnh |
| `tests/` | Thêm/Sửa | Test unit & tích hợp cho `WebDrive`, `open_arena`, CORS `WebVisualizer` |

---

## 6. Tiêu chí nghiệm thu (Acceptance Checklist)
- [ ] Build sạch với `-std=c++17 -Wall -Wextra -Wpedantic -Werror` trên Linux/WSL.
- [ ] Toàn bộ test cũ (`make test`, `test-controller`, `test-physics-2d`, `test-simulation-bridge`, `test-web-visualizer`, `test-vehicle-visualizer`) pass.
- [ ] Mở 1 tab trình duyệt duy nhất: thấy đủ 16 xe xếp lưới trên map `120m × 90m` không vật cản.
- [ ] Bấm `U` → giữ `W+A` / `W+D` / `S+A` / `S+D` + `Shift`: xe di chuyển mượt theo góc chéo, vô lăng xoay đúng hướng trái/phải và tự trả thẳng khi nhả phím.
- [ ] Bấm `Tab` / `1..9` / click xe: chuyển quyền lái giữa các xe tức thì; bấm `Space` phanh xe đang chọn; bấm `Esc` phanh toàn bộ 16 xe.
- [ ] Đóng tab hoặc mất focus cửa sổ (`blur`): xe tự nhả ga về `0` và tự `STOP` sau `operator_idle_ms` (2000 ms).
- [ ] Endpoint điều khiển từ chối request thiếu/sai token hoặc `Origin` lạ (test tự động).
- [ ] `STOP ALL` dừng cả 16 xe và dashboard hiển thị kết quả từng xe (test tự động, có ghi lệnh và exit code).
- [ ] Chạy script với `N = 16` đưa cả 16 cặp vào trạng thái `CONTROLLED` trên Server + Agent + Controller thật (E2E mô phỏng, ghi `NOT TESTED` cho phần cứng).
- [ ] Tài liệu/dashboard ghi rõ: các xe không va chạm nhau; README được cập nhật theo trạng thái thực tế.
- [ ] Diff `src/vehicle/main.cpp` và `Makefile` được Member 1 review.
