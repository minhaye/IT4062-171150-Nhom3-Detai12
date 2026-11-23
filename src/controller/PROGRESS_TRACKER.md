# SỔ TAY TIẾN ĐỘ & HƯỚNG DẪN DÀNH CHO AI (THÀNH VIÊN 2)
> **Dự án:** IT4062 — Lập trình mạng (Đề tài 12: Điều khiển phương tiện mô phỏng / VCTL v0.4)  
> **Người sở hữu file:** Thành viên 2 (Client Controller, Simulated Backend, Visualizer)  
> **Cập nhật lần cuối:** 2026-11-16  
> **Mục đích:** File này lưu trữ toàn bộ trạng thái công việc, kiến trúc đã làm, và lộ trình tiếp theo của Thành viên 2 để người dùng và các AI hỗ trợ sau này có thể đọc và tiếp tục công việc ngay lập tức mà không bị nhầm lẫn hay làm xáo trộn code của Thành viên 1.

---

## 1. QUY TẮC BẤT DI BẤT DỊCH (DÀNH CHO AI ĐỌC TRƯỚC KHI LÀM)

1. **Phân định quyền sở hữu (Ownership Boundary):**
   - **Thành viên 2 sở hữu:** Toàn bộ thư mục `src/controller/`, `src/backends/` (xe mô phỏng), và các file test liên quan `tests/test_controller*.cpp`, `tests/test_simulated_backend*.cpp`.
   - **Thành viên 1 sở hữu:** `src/server/`, `src/vehicle/`, và physical backend (ESP32). **TUYỆT ĐỐI KHÔNG TỰ Ý CHỈNH SỬA.**
   - **Khu vực chung:** `include/vctl/`, `Makefile`, `docs/PROTOCOL_SPEC_v0.4.md`. Bất kỳ sửa đổi nào ở khu vực chung phải được sự đồng thuận của cả 2 thành viên và không được phá vỡ test của Thành viên 1.
2. **Quy tắc an toàn mạng (Safety Invariants):**
   - Giao thức VCTL v0.4 (`wire_version = 3`), 8-byte header nhị phân big-endian, tối đa 256 byte payload.
   - Luôn tuân thủ quy trình 4 nấc an toàn: `STOPPED` -> `WAITING_UNSTOP_RESULT` -> `ARMED_WAIT_INPUT` -> `PUBLISHING`.
   - Lệnh lái (`set`) chỉ có hiệu lực khi đã mở khóa an toàn thành công.
   - Operator Idle Watchdog: Mặc định 2000ms không có thao tác hợp lệ từ người dùng -> Tự động dừng xe khẩn cấp `Stop(OPERATOR_IDLE)`.
   - `command_seq`: Bộ đếm tăng đơn điệu chung cho `ControlState`, `Stop`, `Unstop` trong cùng phiên Controller, bắt đầu từ 1. Không bao giờ quay đầu (roll back) hay wrap.
3. **Quy trình Git:**
   - Làm việc trên nhánh riêng `feature/controller-cli` (hoặc các nhánh con tương ứng).
   - Khi `main` có cập nhật từ Thành viên 1, dùng lệnh `git pull origin main` (khi đang ở nhánh của mình) để đồng bộ.

---

## 2. NHỮNG VIỆC ĐÃ HOÀN THÀNH (CURRENT DELIVERABLES)

Toàn bộ phần việc cốt lõi của **Controller CLI** đã hoàn thành, tích hợp và kiểm thử:

### Các file đã triển khai trong `src/controller/`:
- **`command.hpp`**: Bộ phân tích cú pháp dòng lệnh từ STDIN:
  - Nhận diện 5 lệnh chuẩn: `help`, `set <throttle> <steering>`, `stop`, `unstop`, `quit`.
  - Kiểm tra dải giá trị nghiêm ngặt $[-100, 100]$. Bỏ qua dòng trống, báo lỗi cú pháp rõ ràng, không làm sai lệch đồng hồ idle nếu nhập sai.
- **`state_machine.hpp`**: Bộ máy trạng thái an toàn:
  - Quản lý 4 trạng thái: `STOPPED`, `WAITING_UNSTOP_RESULT`, `ARMED_WAIT_INPUT`, `PUBLISHING`.
  - Quản lý trạng thái kết nối: `DISCONNECTED`, `CONNECTING`, `AUTHENTICATING`, `AUTHENTICATED`.
  - Quản lý trạng thái xe đối tác: `OFFLINE`, `ONLINE` (từ `PeerStatus`).
  - Quản lý 3 Watchdog Timers:
    - Auth Timeout (7000ms từ lúc kết nối TCP).
    - UNSTOP Result Timeout (1000ms tính từ lúc gửi xong toàn bộ frame vào socket).
    - Operator Idle Timeout (2000ms từ lần cuối người dùng bấm Enter lệnh hợp lệ).
  - Quản lý bộ đếm `command_seq` đơn điệu.
- **`hmac_sha256.hpp`**:
  - Triển khai thuật toán SHA-256 và HMAC-SHA256 chuẩn FIPS 180-4 / RFC 2104 viết bằng C++17 thuần, không phụ thuộc OpenSSL.
  - Phục vụ handshake xác thực với Server: `HMAC-SHA256(PSK, nonce[32] || client_id_field[32])`.
- **`main.cpp`**:
  - Chương trình thực thi Controller CLI.
  - Phân tích cờ tham số: `--id <CLIENT_ID>` (bắt buộc), `--host` (mặc định 127.0.0.1), `--port` (mặc định 9000), `--operator-idle-ms` (mặc định 2000).
  - Đọc mật khẩu PSK từ biến môi trường `VCTL_PSK_HEX` (64 ký tự hex = 32 raw bytes).
  - Vòng lặp sự kiện đơn luồng sử dụng POSIX `poll()` trên `STDIN_FILENO` (non-blocking) và TCP socket:
    - Vừa nhận lệnh người dùng gõ từ bàn phím mượt mà, vừa nhận các frame từ Server (`AuthChallenge`, `AuthResult`, `PeerStatus`, `Telemetry`, `UnstopResult`, `VehicleStatus`, `ErrorMessage`).
    - Ưu tiên lệnh `Stop` ngay lập tức, loại bỏ frame control cũ chưa gửi.
    - Phát chu kỳ `ControlState` ở tần số 20Hz (mỗi 50ms) khi ở trạng thái `PUBLISHING`.

### Kiểm thử và nghiệm thu:
- **`tests/test_controller.cpp`**:
  - Bộ 8 ca kiểm thử đơn vị độc lập đạt **8/8 PASS**:
    - Parser test: Kiểm tra nhận diện 5 lệnh, bắt lỗi vượt biên $[-100, 100]$.
    - Ca C03: Chặn đứng lệnh `set` khi xe đang STOPPED/WAITING.
    - Ca C05: Xử lý xe từ chối mở khóa (`UNSTOP_RESULT` fail) -> Về STOPPED an toàn.
    - Ca C06: Bỏ qua kết quả mở khóa sai số thứ tự sequence.
    - Ca C08: Mở khóa thành công -> Chuyển ARMED -> Nhận lệnh `set` -> Phát 20Hz với seq tăng dần.
    - Ca C09: Buông tay quá 2000ms -> Tự động phát `Stop(OPERATOR_IDLE)` đúng 1 lần duy nhất.
    - Ca C13: Buông tay quá hạn ngay khi đang đợi UNSTOP_RESULT -> Hủy giao dịch mở khóa.
    - Crypto test: Khớp 100% với vector chuẩn quốc tế RFC 4231.
- **`Makefile`**:
  - Đã tích hợp target `make controller` (tạo `build/bin/vctl-controller`).
  - Đã tích hợp target `make test-controller` (chạy toàn bộ test Controller độc lập).
  - Đã resolve conflict mượt mà với các target Server M2/M3 của Thành viên 1.
- **Git status:** Nhánh `feature/controller-cli` đã được đồng bộ với `main` mới nhất (commit `3c869b1 merge main`).

---

## 3. TIẾN ĐỘ SO VỚI TOÀN BỘ ĐỒ ÁN (MILESTONES OVERVIEW)

| Milestone | Nội dung | Trạng thái Thành viên 1 | Trạng thái Thành viên 2 (Bạn) |
|:---:|---|:---:|:---:|
| **M1** | TCP Transport Core (Socket, FrameParser, Codec nhị phân) | ✅ Hoàn thành | ✅ Đã sử dụng API chung |
| **M2** | Authentication & Pairing Registry | ✅ Hoàn thành (`vctl-auth-server`) | ✅ Hoàn thành (`vctl-controller` auth + tests) |
| **M3** | Routing Server & 1-Pair End-to-End | ✅ Hoàn thành (`vctl-routing-server`) | 🔄 Đang sẵn sàng tích hợp E2E |
| **M3 (Backend)** | **Simulated Backend (Mô hình xe ảo 2D)** | *(Không phụ trách)* | ✅ **Hoàn thành** (`src/backends/simulated_backend.*` + Unit tests) |
| **M4** | Multi-pair & Backpressure | ✅ Đã có test 16 pairs | ⏳ Hỗ trợ kiểm thử tải |
| **M5** | **Visualizer (Giao diện hiển thị xe chạy)** | *(Không phụ trách)* | ✅ **Hoàn thành** (`web_visualizer.*` + Canvas 60fps) |
| **M6** | ESP32 Hardware Integration | ⏳ Phụ trách chính | ⏳ Phối hợp kiểm thử tính tương đương |

---

## 4. CÁC ĐẦU VIỆC CẦN LÀM TIẾP THEO (NEXT ACTIONS FOR AI/USER)

Khi AI tiếp tục làm việc cùng Thành viên 2, hãy chọn và triển khai theo thứ tự ưu tiên sau:

### Nhiệm vụ 1: Kiểm thử tích hợp mạng thật (Live TCP E2E Test)
- **Mục tiêu:** Chạy thực tế giữa Controller CLI (`build/bin/vctl-controller`) và Router Server (`build/bin/vctl-routing-server`) của Thành viên 1 trên cổng 9000.
- **Các bước thực hiện:**
  1. Tạo file cấu hình mẫu `dev_pairs.tsv` chứa 1 cặp (`pair_01`, `controller_01`, PSK controller, `vehicle_01`, PSK vehicle).
  2. Chạy `vctl-routing-server --listen 127.0.0.1 --port 9000 --pairs-file dev_pairs.tsv`.
  3. Đặt `export VCTL_PSK_HEX=<key>` và khởi động `vctl-controller --id controller_01 --host 127.0.0.1 --port 9000`.
  4. Xác nhận Controller nhận được `AuthChallenge`, gửi `AuthResponse`, nhận `AuthResult(OK)`.
  5. Viết một mock client nhỏ (bằng Python hoặc C++) đóng vai `vehicle_01` để kích hoạt `PeerStatus(ONLINE)` và phản hồi `UnstopResult(OK)` cùng `Telemetry`.

### Nhiệm vụ 2: Xây dựng Xe mô phỏng 2D (`src/backends/simulated_backend`) — Trọng tâm Milestone 3
- **Mục tiêu:** Tạo backend mô phỏng chuyển động học xe ảo để cắm vào Vehicle Agent.
- **Kiến trúc cần thiết kế:**
  1. Xác định giao diện chung `VehicleHardwareInterface` (trao đổi/thống nhất cùng Thành viên 1).
  2. Triển khai lớp `SimulatedBackend` trong `src/backends/`:
     - Mô hình động học xe đạp 2D (Kinematic Bicycle Model):
       $$\dot{x} = v \cos(\theta), \quad \dot{y} = v \sin(\theta), \quad \dot{\theta} = \frac{v}{L} \tan(\delta)$$
     - Nhận đầu vào: $throttle \in [-100, 100]$, $steering \in [-100, 100]$.
     - Tính toán vị trí $(x, y)$, góc hướng $\theta$, vận tốc dài $v$ theo bước thời gian $dt = 50\text{ms}$.
     - Bản đồ ảo (Virtual Map) và kiểm tra va chạm tường (Collision Detection). Khi va chạm biên sân khấu -> Kích hoạt `BACKEND_FAULT` và rơi vào `SAFE_LOCKED`.
     - Cung cấp dữ liệu viễn trắc `Telemetry` (vận tốc thực, góc lái thực) gửi ngược lại cho Controller.

### Nhiệm vụ 3: Visualizer (Milestone 5)
- Hiển thị trực quan vị trí xe $(x, y, \theta)$ trên bản đồ (Terminal ASCII hoặc Web/Canvas nhẹ).

---

## 5. CẨM NANG LỆNH NHANH CHO THÀNH VIÊN 2 (CHEATSHEET)

```bash
# 1. Kiểm tra trạng thái git hiện tại
git branch --show-current
git status --short

# 2. Cập nhật code mới nhất từ main của nhóm (không bao giờ mất code)
git pull origin main

# 3. Biên dịch Controller CLI
make controller

# 4. Chạy toàn bộ 8 bài Unit Test của Controller
make test-controller

# 5. Chạy thử Controller với cờ help
./build/bin/vctl-controller --help

# 6. Chạy thử Controller với khóa PSK giả lập
export VCTL_PSK_HEX=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
./build/bin/vctl-controller --id controller_01 --host 127.0.0.1 --port 9000
```

