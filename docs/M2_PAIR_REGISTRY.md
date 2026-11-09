# M2-C — Pair Registry / Authenticated Presence

## Phạm vi đã có

- Cấu hình `client_id -> (role, pair_id, PSK)` vẫn là authority. Client **không**
  tự chọn role hoặc pair khi kết nối.
- `PairRegistry` giữ hai owner generation (Controller và Vehicle) theo `pair_id`.
  Raw OS fd không dùng làm identity ổn định vì có thể bị tái sử dụng.
- Không cho một role của pair bị chiếm hai lần. Teardown chỉ được release đúng
  generation, không giải phóng owner mới do callback/cleanup tới muộn.
- Khi cả hai đã xác thực, log `PAIR_PRESENT_WAITING pair_id` để phục vụ
  quan sát/test. Không log PSK hay HMAC.
- Khi một endpoint bị mất kết nối sạch, counterpart còn sống nhận
  `PEER_STATUS(OFFLINE, DISCONNECTED)`; nếu stream lỗi nhận
  `PEER_STATUS(OFFLINE, CONNECTION_FAILED)` khi có thể gửi.
- Test: 16 pair IDs / 32 authenticated identities, Controller/Vehicle login
  trước/sau, duplicate, reconnect và không cross-pair.

## Giới hạn an toàn bắt buộc

**Cả hai kết nối xác thực KHÔNG đồng nghĩa PAIR_ACTIVE.** Ở M2-C chưa có routing
`CONTROL_STATE`, barrier `CONTROL_RECEIVED` hoặc VehicleSafety. Vì vậy Server
chỉ phát `PEER_STATUS(OFFLINE,NONE)` lúc auth thành công, **không phát ONLINE**
dù log xác nhận cả hai identity đã có mặt. Gửi `ONLINE` ngay ở M2-C sẽ sai
định nghĩa application-ready của `PROTOCOL_SPEC_v0.4.md` và `SERVER_SPEC.md`.

M3 bổ sung kiểm soát routing và receipt barrier rồi mới có thể kích hoạt
`PEER_STATUS(ONLINE,AUTHENTICATED)` theo đúng thứ tự trên mỗi TCP stream.
Không sử dụng executable này để điều khiển actuator hoặc cho truy cập Internet.

## Chạy và kiểm tra

```bash
bash scripts/dev/vctl.sh test
make test-auth
```

Thông báo `PASS M2-C ...` chỉ xác nhận các trường hợp đã triển khai trong
bộ test; chưa xác nhận 16 pair **active/routing**.
