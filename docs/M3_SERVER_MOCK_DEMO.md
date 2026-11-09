# M3-A4 — Server mock endpoints / 16 ACTIVE pairs

**Phạm vi chủ sở hữu:** Đây là integration test **Server** của Member 1. Hai
endpoint Controller/Vehicle được giả lập bằng Python **chỉ phục vụ test**;
không phải sản phẩm Controller CLI của Member 2, không phải Simulated Backend,
không thay thế Vehicle Agent hoặc ESP32.

## Chạy

```bash
make test-routing-mocks   # Kiểm tra tự động, stdout chỉ có PASS/FAIL
bash scripts/dev/vctl.sh demo-mocks  # 5 bước ngắn; lỗi lưu log trên VM
make demo-mocks           # Chạy trực tiếp, hiện build output nếu cần
bash scripts/dev/vctl.sh test  # Stable regression; không gồm stress backpressure
```

Test tự tạo 16 pair IDs và file chứa 32 test secrets **deterministic, test-only**
trong thư mục tạm (file owner-only 0600; không phải khóa random/production),
khởi động `vctl-routing-server` trên `127.0.0.1` với port được chọn động,
đăng nhập 32 TCP endpoints, sau đó:

1. Xác thực và nhận `PEER_STATUS(ONLINE)` ở cả 16 cặp.
2. Gửi 16 `CONTROL_STATE` cùng `seq=1` nhưng throttle/steering riêng từng pair;
   xác minh routing và `CONTROL_RECEIVED` đúng socket.
3. Gửi 16 bản `TELEMETRY` riêng, xác minh trả đúng Controller.
4. Kiểm tra STOP qua receipt barrier, UNSTOP_RESULT correlation (NOT_READY).
5. Đóng Vehicle pair 03, xác nhận Controller 03 nhận OFFLINE trong khi pair 04
   vẫn nhận CONTROL_STATE, không có cross-pair forwarding.

**Không chứng minh:** actuation, 250 ms VehicleSafety freshness, simulator,
Raspberry Pi/ESP32, tương thích Controller CLI thật, fairness và backpressure
under saturation. `16 ACTIVE pairs` ở đây là 16 cặp **mock TCP** cùng lúc;
không được gọi là 16 phương tiện điều khiển vật lý hoặc M4 hoàn tất.

**Evidence khi báo cáo:** giữ nguyên commit SHA, chạy `make demo-mocks`
và `bash scripts/dev/vctl.sh test` trước buổi báo cáo. Không đưa test secrets,
file credentials tạm hay output HMAC vào slide.
