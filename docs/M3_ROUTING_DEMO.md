# M3-A3 — TCP application routing prototype (Linux)

**Phạm vi:** `build/bin/vctl-server` và executable test `build/bin/vctl-routing-server`
đều build runtime routing này. CLI/config theo [DIC-1 §4](DEVELOPMENT_INTEGRATION_CONTRACT.md#4-local-development-process-contracts-not-wire-fields):
`--pairs-file PATH` bắt buộc, mặc định `--listen 127.0.0.1 --port 9000`.
M2 listener `vctl-auth-server` được giữ riêng để test WAITING vẫn có ý nghĩa. Code này
không kết nối phần cứng, không mô phỏng VehicleSafety hoặc chứng minh 250 ms
freshness; **không dùng trên mạng không tin cậy** (VCTL không mã hóa TCP).

## Luồng đã triển khai

1. AUTH_CHALLENGE → AUTH_RESPONSE → AUTH_RESULT(OK) → PEER_STATUS(OFFLINE).
2. Khi cả Controller và Vehicle thuộc cùng pair đã xác thực, và không còn
   **retiring receipt barrier**, phát `PEER_STATUS(ONLINE,AUTHENTICATED)` cho cả hai.
   Các event trước đó được gửi xong trước ONLINE, không cho frame control vượt qua.
3. Controller gửi `CONTROL_STATE`: kiểm tra role/range/sequence của Controller
   hiện tại, lưu snapshot vào `ControlGate`, forward tối đa một frame có barrier,
   gộp các control mới thành **latest pending**. Bắt đầu 500 ms receipt timer chỉ
   sau full local send. Receipt đúng và đúng hạn mở đường cho snapshot mới nhất.
4. Controller gửi STOP: kiểm tra reason, chấp nhận STOP được ủy quyền kể cả seq
   cũ, không hạ watermark; loại bỏ control chưa phát byte, forward STOP như event
   bắt buộc (không splice giữa chừng frame đang gửi), giữ receipt barrier cũ.
5. Một UNSTOP có thể được forward và correlate bằng seq + hai connection
   generations. STOP hủy UNSTOP chưa bắt đầu hoặc giữ correlation cho kết quả
   muộn; late OK bị drop, không forward/được xem là lệnh rearm. UNSTOP đã hủy
   mà không có kết quả đến đúng hạn sẽ fail-close Vehicle.
6. Telemetry latest-only và VehicleStatus forward tới đúng Controller khi ACTIVE.
   Khi Vehicle chỉ còn một mình, telemetry/status không cache/replay cho phiên mới.
7. Khi Controller disconnect, chưa gửi xong control giữ barrier; Controller mới
   vẫn WAITING đến khi `CONTROL_RECEIVED` đúng hoặc Vehicle disconnect. Khi Vehicle
   disconnect hoặc receipt timeout, reset barrier và báo Controller OFFLINE.

## Giới hạn quan trọng

- Đây là **router prototype** cho TCP integration tests, không phải demo xe chạy.
  Agent và VehicleSafety thực sự sẽ nằm ở M3-C/M3-D.
- M3-B phải tiếp tục hardened STOP/UNSTOP transaction, fairness/backpressure,
  các race liên quan nhiều control/event và test fault injection.
- Do `vctl-auth-server` vẫn giữ chính sách WAITING, các test M2/A1 vẫn có thể
  kiểm tra đúng logic chưa activation; `vctl-server` và `vctl-routing-server` phát ONLINE.
- Không ghi PSK vào repo. Credential config phải chmod 600.

## Chạy test

```bash
bash scripts/dev/vctl.sh test
# Hoặc nhanh cho router:
make test-routing
```

`tests/test_routing_tcp.py` dùng fake Controller/Vehicle TCP client (Python)
kiểm tra activation, 2 pair độc lập, snapshot/receipt/coalescing, STOP, một
UNSTOP transaction, telemetry/status, reconnect, retiring barrier và timeout.
Điểm PASS ở đây **không thay thế** test Agent SAFE và hardware ở milestone sau.
