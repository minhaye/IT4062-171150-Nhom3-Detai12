# M3-A1 — Application guard khi pair chưa ACTIVE

**Ghi chú hiện tại:** Đây là mô tả patch guard cho listener auth/WAITING.
Router riêng tại `src/server/runtime/routing_listener.cpp` đã có activation và
routing; xem [M3 routing demo](M3_ROUTING_DEMO.md), không áp dụng giới hạn
“không ONLINE/routing” của listener auth cho toàn bộ repository.

Patch này thêm tầng application validation cho Server đã hoàn thành M2-C:

- Sau authentication, role luôn lấy từ credential map đã khóa; client không tự nhận role.
- Kiểm tra sai direction, range điều khiển, `seq=0`, STOP reason=2 (Server-only),
  unknown bounded type và known wrong payload size; trả đúng mã `ERROR` VCTL.
- `CONTROL_STATE`, STOP và UNSTOP hợp lệ khi pair WAITING đều trả `PEER_OFFLINE`;
  không lưu để phát lại cho Vehicle kết nối sau.
- Vehicle telemetry/status hợp lệ khi WAITING được bỏ qua, không cache hoặc forward.
- `CONTROL_RECEIVED` / `UNSTOP_RESULT` không có barrier/transaction là desync:
  trả `ERROR(INVALID_SEQUENCE)` best-effort rồi đóng Vehicle; Server vẫn chạy.
- Mỗi cặp giữ `PEER_STATUS(OFFLINE)`. **Không phát ONLINE, không routing/actuation.**

Giới hạn: Đây là patch chuẩn bị cho M3, **không phải** M3 one-pair E2E.
Patch kế tiếp phải hoàn thiện state, TX scheduler và receipt barrier trước khi
cho phép `ONLINE` và chuyển control. Không dùng Server này để điều khiển phần cứng.

Chạy trên VM:

```bash
make test-m3
# Hoặc stable regression (không apply lại patch đã có trong source):
bash scripts/dev/vctl.sh test
```
