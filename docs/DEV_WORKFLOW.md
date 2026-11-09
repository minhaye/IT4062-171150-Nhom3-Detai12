# Development workflow (Linux VM là source of truth)

Entrypoint trong repository: `bash scripts/dev/vctl.sh`.

| Lệnh trên VM | Kết quả |
| --- | --- |
| `bash scripts/dev/vctl.sh status` | Branch, HEAD và working tree |
| `bash scripts/dev/vctl.sh export` | ZIP tại `~/IT4062/host-file/IT4062_Topic12_Code_snapshot.zip` |
| `bash scripts/dev/vctl.sh test` | Build sạch + API check + toàn bộ runtime tests |
| `bash scripts/dev/vctl.sh apply-test F2_02_auth_handshake.patch` | Check patch → apply → test |

Patch chỉ được apply lên feature branch không có staged/tracked changes.
Nếu apply thành công nhưng test lỗi, **không apply lại patch**: sửa lỗi trong working tree.

- PASS: chỉ in một dòng tổng kết, không lưu log thành công.
- FAIL: ghi `~/IT4062/host-file/vctl-last-check.log`, có thể SCP về Windows dưới tên `.txt` rồi mở Notepad.
- Windows chỉ cần transfer qua SCP/SSH và xử lý UI (Explorer/Notepad); không phải nơi quản lý Git hay logic build.
- Không để credentials, PSK hoặc file cấu hình chứa secret trong source ZIP, bản vá hoặc Git.

Để dùng các hàm PowerShell đã cài trên Windows, **chưa cần đổi profile**: `vctl-next` / `vctl-test` tiếp tục gọi `vctl-flow.sh`, cùng logic kiểm tra với entrpoint mới.
