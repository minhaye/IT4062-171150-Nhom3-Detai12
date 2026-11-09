# M3 — VehicleSafety Core (C++17)

Đây là phần **thuật toán an toàn thuần C++**, chưa nối TCP hoặc backend vật lý. Không có motor nào được điều khiển bởi patch này.

## Invariant

- Mặc định `SAFE_LOCKED`; PEER_STATUS(ONLINE) chỉ mở phiên mới, tuyệt đối không tự arm.
- `CONTROL_STATE` hợp lệ tạo quyền gửi `CONTROL_RECEIVED` **ngay** (không chờ backend). Khi locked, không tạo backend command.
- `UNSTOP` thành công chỉ đưa vào trạng thái internal `SAFE_ARMED`; chỉ CONTROL_STATE **mới hơn UNSTOP** mới được submit.
- Chỉ ACK backend hợp lệ của current epoch/current snapshot mới chuyển `CONTROLLED`, cập nhật telemetry last_applied.
- Sau 250 ms không có valid fresh control của episode active, chuyển `SAFE_LOCKED` với `CONTROL_TIMEOUT`; giữ TCP sống nếu không có lỗi khác.
- STOP hợp lệ kể cả seq stale buộc SAFE ngay và không giảm watermark. TCP mất, Controller OFFLINE, backend fault cũng khóa SAFE ngay.
- Backend fault phục hồi **không** tự arm. Late backend ACK của episode cũ không thể hồi sinh CONTROLLED.
- Mọi timestamp do caller cung cấp bằng `std::chrono::steady_clock`, giúp unit test ở biên 250 ms không cần `sleep`.

## Giới hạn và trách nhiệm patch tiếp theo

- `ControlDecision.command` chỉ là một **candidate** cho lớp backend. Khi thêm backend bất đồng bộ, phải bảo đảm một lệnh backend in-flight + một latest pending; tuyệt đối không FIFO vô hạn. Nếu backend ACK về sau khi candidate không còn hiện hành thì VehicleSafety sẽ không cho phép đổi trạng thái, nhưng backend thật vẫn phải quản lý an toàn nội bộ.
- `set_backend_ready(true)` là cấu hình/đánh giá trạng thái backend từ lớp hardware; không phải giấy phép tự arm.
- Module này không tự tạo frame `CONTROL_RECEIVED`, `UNSTOP_RESULT`, `VEHICLE_STATUS`, không gọi socket; Vehicle Agent TCP sẽ nối các decision và snapshot với codec/transport trong patch tiếp theo.
- Chưa test interop end-to-end bằng Controller/Vehicle process; không tuyên bố M3 E2E PASS từ unit test này.

## Build / test

```bash
make test-vehicle-safety
bash scripts/dev/vctl.sh test
```
