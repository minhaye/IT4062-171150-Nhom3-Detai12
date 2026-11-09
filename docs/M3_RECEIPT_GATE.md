# M3-A2 — Normal CONTROL_STATE receipt gate (nền tảng scheduler)

**Ghi chú hiện tại:** Nội dung “chưa routing” dưới đây mô tả riêng patch M3-A2.
Gate hiện đã được tích hợp vào `src/server/runtime/routing_listener.cpp`;
xem [M3 routing demo](M3_ROUTING_DEMO.md). Listener auth riêng vẫn giữ WAITING.

Đây là patch chuẩn bị cho M3 routing; **chưa bật application-active, chưa phát
`PEER_STATUS(ONLINE)`, chưa forward control tới Vehicle**.

## Nội dung đã triển khai

`ControlGate` (`src/server/control/control_gate.hpp/.cpp`) là state machine độc lập TCP:

- `Idle` → `Selected`: một snapshot có thể thay thế khi **chưa gửi byte nào**.
- `Selected` → `PartialTx`: chỉ sau `send()` thực sự ghi số byte dương;
  snapshot không được thay/huỷ khi một phần frame đã ra TCP stream.
- `PartialTx` → `AwaitReceipt`: chỉ khi **toàn bộ frame** được gửi xong;
  lúc này mới bắt đầu deadline **500 ms** bằng `steady_clock`.
- `AwaitReceipt` → `Selected`/`Idle`: chỉ khi nhận đúng `CONTROL_RECEIVED(seq)`
  **trước deadline**; lấy **một latest pending**, không tồn tại FIFO controls.
- Controller disconnect: hủy zero-byte selected và pending; nếu có partial
  hoặc awaiting receipt của phiên cũ, giữ barrier đến khi receipt hợp lệ hoặc
  Vehicle teardown. Controller mới chưa được đi vào barrier cũ.
- STOP: loại bỏ zero-byte selected/pending normal control nhưng không hủy
  frame partial hay receipt barrier.
- Vehicle disconnect: reset toàn bộ gate; không carry state sang socket mới.

`tests/test_control_gate.cpp` kiểm tra các bước và negative tests tương ứng.

## Giới hạn và giao diện tích hợp patch kế tiếp

State machine chưa sở hữu `TxCursor`, `poll()` hay fd. Caller phải:

1. Chỉ `offer()` với authenticated **ACTIVE** Controller và sequence đã validate.
2. Đồng bộ `Selected` với `TxCursor`: nếu frame ở offset zero được thay hoặc
   hủy do STOP, phải thay/hủy **chính current frame** trước khi gửi byte.
3. Gọi `on_positive_tx(bytes)` sau send positive, không gọi khi EAGAIN/EINTR.
4. Gọi `on_full_tx(now)` sau khi toàn bộ CONTROL_STATE frame được gửi hết.
5. Xử lý `acknowledge()` không phải `Matched` bằng cách đóng Vehicle khi đó
   là lỗi receipt và notify peer `OFFLINE(CONNECTION_FAILED)`.
6. Gọi `retire_controller(generation)` khi Controller disconnect; không
   `ONLINE` replacement Controller khi `has_retiring_barrier()` còn true.
7. Dùng `receipt_expired(now)` để đóng Vehicle ngay cả khi socket vẫn readable.

Các quy tắc này được lấy từ `docs/SERVER_SPEC.md` §6 và
`docs/PROTOCOL_SPEC_v0.4.md` §16/§24. Nền tảng này không tự tạo
`CONTROL_RECEIVED`, không chứng minh an toàn cơ cấu chấp hành.

## Test

```sh
bash scripts/dev/vctl.sh test
# Hoặc nhanh cho module này:
make test-control-gate
```

Mục tiêu kế tiếp: nối gate vào scheduler/event-loop cùng STOP priority,
UNSTOP correlation, telemetry routing và ONLINE activation sau khi readiness
thực sự an toàn. Cho đến lúc đó listener M2/M3-A1 giữ nguyên chế độ WAITING.
