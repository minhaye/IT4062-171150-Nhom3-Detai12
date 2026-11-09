# M2-B Authentication-only Server (demo, không điều khiển phương tiện)

Executable test-only: `build/bin/vctl-auth-server`. Listener M1 được giữ ở
`build/bin/vctl-framing-server`; `vctl-server` hiện chạy runtime routing.

## Giới hạn đã triển khai

- TCP VCTL v0.4 frame, AUTH_CHALLENGE(nonce OS), AUTH_RESPONSE(HMAC-SHA256),
  AUTH_RESULT; timeout 5000 ms bắt đầu **sau khi gửi hết challenge**.
- Chỉ chấp nhận canonical client_id và PSK có cấu hình, từ chối unknown/wrong HMAC,
  duplicate identity, pre-auth message không hợp lệ.
- Thành công: `AUTH_RESULT(OK)` rồi `PEER_STATUS(OFFLINE,NONE)`; chưa PAIR_ACTIVE.
- Giữ kết nối và identity ownership, giới hạn 64 socket trong M2-B test harness.
- Chưa triển khai pair activation/ONLINE, routing, VehicleSafety hoặc actuation.

## Cấu hình nội bộ (KHÔNG phải wire format)

Đọc cùng TSV năm cột theo [DIC-1 §4](DEVELOPMENT_INTEGRATION_CONTRACT.md#4-local-development-process-contracts-not-wire-fields), không còn format whitespace bốn cột M2-B cũ.
Mỗi dòng là một cặp đầy đủ Controller/Vehicle, mỗi PSK đúng 32 bytes dạng hex.
Tối đa 128 credentials / 64 cặp; lỗi bất kỳ dòng nào từ chối toàn bộ file.
Cấu hình bắt buộc owner-only (`chmod 600`). **Không commit PSK**.

Tạo cấu hình riêng ngoài repository (ví dụ `~/IT4062/host-file/auth-local.txt`),
không đưa vào ZIP gửi ChatGPT. Nếu chỉ cần demo, tạo random PSK với
`openssl rand -hex 32` rồi cấp cho client test tương ứng bằng đường truyền an toàn.

```bash
make server-auth
./build/bin/vctl-auth-server --listen 127.0.0.1 --port 9001 \
  --credentials "$HOME/IT4062/host-file/auth-local.txt"
```

Không expose chương trình demo này ra Internet: PSK chỉ xác thực phía client,
**TCP payload không được mã hóa**, không có TLS hoặc chống nghe lén ở tầng mạng.

## Test tự động

```bash
make test-auth
make test
```

`tests/test_auth_listener.py` tự tạo credential config tạm thời mode 0600,
kiểm tra thành công, unknown ID, sai HMAC, duplicate, bad frame, sai độ dài,
đúng thứ tự AUTH_RESULT → PEER_STATUS và 32 identity đăng nhập song song.

Khi test M2-B PASS vẫn **chưa được tuyên bố toàn M2 PASS**; cần patch M2-C pair registry,
trạng thái ONLINE/OFFLINE và integration test Controller-first/Vehicle-first.

## Phần mở rộng M2-C

Xem `docs/M2_PAIR_REGISTRY.md`: registry đã biết cả hai owner của 16 cặp,
nhưng demo này vẫn **không routing và không phát ONLINE** trước khi M3 cung
cấp application readiness. Kiểm thử qua `tests/test_pair_registry.cpp` và
`tests/test_pair_registry_tcp.py`.
