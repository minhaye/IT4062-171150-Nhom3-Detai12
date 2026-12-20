#!/usr/bin/env bash
# vctl-fleet.sh — chạy N cặp (Controller + Vehicle Agent mô phỏng) qua MỘT vctl-server, cùng dashboard Web Drive.
#
#   scripts/dev/vctl-fleet.sh start [N]   # N = 1..16 (mặc định 4)
#   scripts/dev/vctl-fleet.sh status
#   scripts/dev/vctl-fleet.sh stop
#
# Biến môi trường tùy chọn: VCTL_BIN_DIR (build/bin), VCTL_FLEET_DIR (thư mục chạy),
#   VCTL_SERVER_PORT (9000), VCTL_VIS_BASE (8101), VCTL_DRIVE_BASE (8201),
#   VCTL_MAP_PORT (unset = individual viewers only; e.g. 8301 starts one fleet map),
#   VCTL_AUTO_SEED (optional non-negative integer seed appended to dashboard URL for reproducible Random AUTO),
#   VCTL_DEMO_AUTO (0|1, mặc định 0; 1 = chế độ trình diễn mô phỏng tự khởi tạo AUTO cho xe phụ và chuyển quyền tự động giữa xe khỏe mạnh).
# Mọi cổng HTTP chỉ bind 127.0.0.1. PSK và token sinh ngẫu nhiên mỗi lần start, nằm trong
# thư mục chạy (chmod 700/600, ngoài git). URL có token chỉ ghi vào dashboard_url.txt.
# Backend mô phỏng không gian (--backend spatial): KHÔNG phải xe/hardware thật; mỗi Agent chỉ mô phỏng xe của mình
# nên xe không va chạm nhau. Chạy bằng bash (không phải sh): `bash scripts/dev/vctl-fleet.sh start 4`.
# Sẵn sàng = Controller của từng cặp báo conn=authenticated VÀ peer=online qua /api/status có token (không chỉ cổng mở).
# Chạy A/B trên LAN: xem docs/INTEGRATION02_DEMO.md.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BIN="${VCTL_BIN_DIR:-$ROOT/build/bin}"
RUN="${VCTL_FLEET_DIR:-${XDG_RUNTIME_DIR:-/tmp}/vctl-fleet-$(id -u)}"
SERVER_PORT="${VCTL_SERVER_PORT:-9000}"
VIS_BASE="${VCTL_VIS_BASE:-8101}"
DRIVE_BASE="${VCTL_DRIVE_BASE:-8201}"
MAP_PORT="${VCTL_MAP_PORT:-}"
AUTO_SEED="${VCTL_AUTO_SEED:-}"
DEMO_AUTO="${VCTL_DEMO_AUTO:-0}"
MAX_N=16

die() { echo "[vctl-fleet] LỖI: $*" >&2; exit 1; }

die_port_busy() {
  local p="$1" info=""
  if command -v ss >/dev/null 2>&1; then
    info="$(ss -H -ltnp "sport = :$p" 2>/dev/null || true)"
  fi
  if [[ -n "$info" ]]; then
    die "cổng $p đang bị chiếm ($info). Không tự ý kill tiến trình đang chạy; hãy đổi cổng bằng: VCTL_SERVER_PORT=<port> VCTL_VIS_BASE=<port> VCTL_DRIVE_BASE=<port>"
  fi
  die "cổng $p đang bị chiếm. Hãy đổi cổng bằng: VCTL_SERVER_PORT=<port> VCTL_VIS_BASE=<port> VCTL_DRIVE_BASE=<port>"
}

rand_hex() { head -c "$1" /dev/urandom | od -An -tx1 | tr -d ' \n'; }

is_port() { [[ "$1" =~ ^[1-9][0-9]{0,4}$ ]] && (( $1 <= 65535 )); }

port_open() { (exec 3<>"/dev/tcp/127.0.0.1/$1") 2>/dev/null; }

# GET /api/status của Controller (cổng $1) với token $2; in phản hồi. Token chỉ đi qua header, không qua argv.
http_status() {
  local port="$1" token="$2"
  ( exec 3<>"/dev/tcp/127.0.0.1/$port" || exit 1
    printf 'GET /api/status HTTP/1.1\r\nHost: 127.0.0.1:%s\r\nX-VCTL-Token: %s\r\nConnection: close\r\n\r\n' "$port" "$token" >&3
    timeout 2 cat <&3 ) 2>/dev/null
}

proc_start() {
  local line
  local -a fields
  { IFS= read -r line < "/proc/$1/stat"; } 2>/dev/null || return 1
  read -r -a fields <<< "${line##*) }"
  [[ ${fields[0]} != Z && ${fields[0]} != X && -n ${fields[19]:-} ]] || return 1
  printf '%s\n' "${fields[19]}"
}

is_ours() {
  [[ "$1" =~ ^[1-9][0-9]*$ && -n "$2" && "$(proc_start "$1")" == "$2" ]]
}

record_child() {
  local stamp
  stamp="$(proc_start "$1")" || die "$2 đã thoát sớm (xem log trong $RUN)"
  printf '%s %s %s\n' "$1" "$2" "$stamp" >> "$RUN/pids"
  (( ! interrupted )) || exit 130
}

stop_all() {
  [[ -f "$RUN/pids" ]] || { echo "[vctl-fleet] không có phiên nào đang chạy"; return 0; }
  [[ -f "$RUN/boot-id" ]] || die "phiên cũ không có định danh khởi động; dùng launcher đã tạo phiên để dừng"
  # Pin each process before inspecting its start time, then signal by pidfd.
  # Checking /proc and later calling kill(pid) would race PID reuse.
  python3 - "$RUN" <<'PY' || return 1
from pathlib import Path
import os
import select
import signal
import sys
import time

run = Path(sys.argv[1])
if (run / "boot-id").read_text() != Path("/proc/sys/kernel/random/boot_id").read_text():
    sys.exit(0)

with (run / "pids").open() as records:
    children = []
    for line in records:
        pid, _, stamp = line.split()
        fd = None
        try:
            fd = os.pidfd_open(int(pid))
            fields = Path(f"/proc/{pid}/stat").read_text().rsplit(") ", 1)[1].split()
            if fields[19] == stamp and Path(f"/proc/{pid}").stat().st_uid == os.getuid():
                signal.pidfd_send_signal(fd, signal.SIGTERM)
                children.append(fd)
                fd = None
        except (FileNotFoundError, ProcessLookupError):
            pass
        finally:
            if fd is not None:
                os.close(fd)
    deadline = time.monotonic() + 3
    for fd in children:
        poll = select.poll()
        poll.register(fd, select.POLLIN)
        if not poll.poll(max(0, int((deadline - time.monotonic()) * 1000))):
            try:
                signal.pidfd_send_signal(fd, signal.SIGKILL)
                if not poll.poll(1000):
                    sys.exit(1)
            except ProcessLookupError:
                pass
        os.close(fd)
PY
  rm -f "$RUN/pairs.tsv" "$RUN/pids" "$RUN/boot-id" "$RUN/dashboard_url.txt" "$RUN/token" \
    "$RUN/map-roster.tsv" "$RUN/map_url.txt"
  echo "[vctl-fleet] đã dừng và xóa PSK/token tạm"
}

status() {
  [[ -f "$RUN/pids" ]] || { echo "[vctl-fleet] không chạy"; return 0; }
  [[ -f "$RUN/boot-id" ]] || die "phiên cũ không có định danh khởi động"
  local boot saved_boot
  boot="$(</proc/sys/kernel/random/boot_id)"
  saved_boot="$(<"$RUN/boot-id")"
  local pid role stamp total=0 live=0
  while read -r pid role stamp; do
    total=$((total + 1))
    if [[ "$boot" == "$saved_boot" ]] && is_ours "$pid" "$stamp"; then
      live=$((live + 1))
    else echo "  ĐÃ THOÁT: $role (pid $pid)"; fi
  done < "$RUN/pids"
  echo "[vctl-fleet] $live/$total tiến trình đang chạy (thư mục: $RUN)"
  [[ -f "$RUN/dashboard_url.txt" ]] && echo "[vctl-fleet] URL dashboard: $RUN/dashboard_url.txt"
  [[ ! -f "$RUN/map_url.txt" ]] || echo "[vctl-fleet] Map: $(<"$RUN/map_url.txt")"
  (( live == total ))
}

start() {
  local n="${1-4}"                               # vắng mặt => 4; chuỗi rỗng là lỗi, không đoán
  [[ "$n" =~ ^[1-9][0-9]?$ ]] && (( n <= MAX_N )) || die "N phải từ 1 đến $MAX_N (nhận '$n')"
  is_port "$SERVER_PORT" && is_port "$VIS_BASE" && is_port "$DRIVE_BASE" || die "cổng cấu hình không hợp lệ"
  (( VIS_BASE + n - 1 <= 65535 && DRIVE_BASE + n - 1 <= 65535 )) || die "dải cổng vượt 65535"
  (( VIS_BASE + n - 1 < DRIVE_BASE || DRIVE_BASE + n - 1 < VIS_BASE )) || die "dải cổng visualizer và drive bị chồng nhau"
  (( (SERVER_PORT < VIS_BASE || SERVER_PORT >= VIS_BASE + n) &&
     (SERVER_PORT < DRIVE_BASE || SERVER_PORT >= DRIVE_BASE + n) )) || die "cổng server bị chồng nhau"
  if [[ -n "$AUTO_SEED" ]]; then
    [[ "$AUTO_SEED" =~ ^[0-9]{1,10}$ ]] || die "VCTL_AUTO_SEED phải là số nguyên không âm (0..9999999999)"
  fi
  if [[ "$DEMO_AUTO" != "0" && "$DEMO_AUTO" != "1" ]]; then
    die "VCTL_DEMO_AUTO phải là 0 hoặc 1 (nhận '$DEMO_AUTO')"
  fi
  for b in vctl-server vctl-vehicle-agent vctl-controller; do
    [[ -x "$BIN/$b" ]] || die "thiếu $BIN/$b — chạy 'make all' (cần libssl-dev) trước"
  done
  if [[ -f "$RUN/pids" ]]; then
    die "đã có phiên ($RUN); chạy 'stop' trước"
  fi
  python3 -c 'import os, signal; signal.pidfd_send_signal(os.pidfd_open(os.getpid()), 0)' ||
    die "cần Python 3/Linux hỗ trợ pidfd để dọn đúng tiến trình"
  # Cổng phải trống: nếu không, một tiến trình lạ có thể trả lời thay (hoặc start lỗi khó hiểu).
  local p
  for p in "$SERVER_PORT" $(seq "$VIS_BASE" $((VIS_BASE + n - 1))) $(seq "$DRIVE_BASE" $((DRIVE_BASE + n - 1))); do
    ! port_open "$p" || die_port_busy "$p"
  done
  if [[ -n "$MAP_PORT" ]]; then
    is_port "$MAP_PORT" || die "cổng map không hợp lệ"
    (( MAP_PORT != SERVER_PORT && (MAP_PORT < VIS_BASE || MAP_PORT >= VIS_BASE + n) &&
       (MAP_PORT < DRIVE_BASE || MAP_PORT >= DRIVE_BASE + n) )) || die "cổng map bị chồng nhau"
    ! port_open "$MAP_PORT" || die_port_busy "$MAP_PORT"
  fi

  cat /proc/sys/kernel/random/boot_id > "$RUN/boot-id"
  : > "$RUN/pids"
  # Mọi đường thoát lỗi (die, lệnh lỗi) sau điểm này đều dừng tiến trình đã chạy và xóa PSK/token.
  trap 'echo "[vctl-fleet] start thất bại, dọn dẹp..." >&2; stop_all >/dev/null 2>&1 || true' EXIT
  local interrupted=0
  trap 'interrupted=1' INT TERM HUP

  local token; token="$(rand_hex 24)"            # 48 ký tự hex
  printf '%s' "$token" > "$RUN/token"
  : > "$RUN/pairs.tsv"; chmod 600 "$RUN/pairs.tsv"
  local i id
  local -a psk_c psk_v
  for ((i = 0; i < n; i++)); do
    id="$(printf '%02d' $((i + 1)))"
    psk_c[i]="$(rand_hex 32)"; psk_v[i]="$(rand_hex 32)"
    printf 'pair_%s\tctl_%s\t%s\tveh_%s\t%s\n' "$id" "$id" "${psk_c[i]}" "$id" "${psk_v[i]}" >> "$RUN/pairs.tsv"
  done

  "$BIN/vctl-server" --listen 127.0.0.1 --port "$SERVER_PORT" --pairs-file "$RUN/pairs.tsv" \
      > "$RUN/server.log" 2>&1 < /dev/null 9>&- &
  record_child "$!" server
  local t
  for t in $(seq 1 50); do port_open "$SERVER_PORT" && break; sleep 0.1; done
  port_open "$SERVER_PORT" || die "server không lắng nghe trên cổng $SERVER_PORT (xem $RUN/server.log)"

  if [[ -n "$MAP_PORT" ]]; then
    printf 'map-roster-v1\n' > "$RUN/map-roster.tsv"
  fi
  for ((i = 0; i < n; i++)); do
    id="$(printf '%02d' $((i + 1)))"
    if [[ -n "$MAP_PORT" ]]; then
      printf 'veh_%s\t%d\t%d\n' "$id" "$((VIS_BASE + i))" "$i" >> "$RUN/map-roster.tsv"
    fi
    (
      if [[ -n "$MAP_PORT" ]]; then
        export VCTL_FLEET_WORLD=1 VCTL_ARENA_WIDTH=120 VCTL_ARENA_HEIGHT=90
      fi
      VCTL_PSK_HEX="${psk_v[i]}" VCTL_OPEN_ARENA=1 VCTL_SPAWN_INDEX="$i" \
        VCTL_VISUALIZER_PORT=$((VIS_BASE + i)) \
        exec "$BIN/vctl-vehicle-agent" --host 127.0.0.1 --port "$SERVER_PORT" --id "veh_$id" --backend spatial
    ) > "$RUN/agent_$id.log" 2>&1 < /dev/null 9>&- &
    record_child "$!" "agent_$id"
  done
  for ((i = 0; i < n; i++)); do
    id="$(printf '%02d' $((i + 1)))"
    VCTL_PSK_HEX="${psk_c[i]}" VCTL_DRIVE_TOKEN="$token" \
      "$BIN/vctl-controller" --host 127.0.0.1 --port "$SERVER_PORT" --id "ctl_$id" \
      --drive-port $((DRIVE_BASE + i)) --drive-allow-origin "http://127.0.0.1:$DRIVE_BASE" \
      > "$RUN/controller_$id.log" 2>&1 < /dev/null 9>&- &
    record_child "$!" "controller_$id"
  done
  # Chờ mọi cổng HTTP mở và mỗi Controller xác thực + thấy Vehicle online trong một tiến trình Python duy nhất
  # (tránh fork hàng trăm subprocess bash/python gây nghẽn trên CI khi N=16). Token đọc từ file, không qua argv.
  python3 - "$RUN" "$n" "$VIS_BASE" "$DRIVE_BASE" <<'PY' || exit $?
import http.client
import json
from pathlib import Path
import signal
import socket
import sys
import time

run = Path(sys.argv[1])
n = int(sys.argv[2])
vis_base = int(sys.argv[3])
drive_base = int(sys.argv[4])

interrupted = False
def on_sig(_sig, _frame):
    global interrupted
    interrupted = True
signal.signal(signal.SIGINT, on_sig)
signal.signal(signal.SIGTERM, on_sig)

boot_id = (run / "boot-id").read_text().strip()
token = (run / "token").read_text().strip()
children = []
for line in (run / "pids").read_text().splitlines():
    parts = line.split()
    if len(parts) == 3:
        children.append((int(parts[0]), parts[1], parts[2]))

def check_children():
    if interrupted:
        sys.exit(130)
    if Path("/proc/sys/kernel/random/boot_id").read_text().strip() != boot_id:
        sys.exit(1)
    for pid, role, stamp in children:
        try:
            fields = Path(f"/proc/{pid}/stat").read_text().rsplit(") ", 1)[1].split()
            if fields[0] in ("Z", "X") or fields[19] != stamp:
                raise FileNotFoundError
        except (FileNotFoundError, IndexError, ProcessLookupError):
            print(f"[vctl-fleet] LỖI: {role} đã thoát sớm (xem {run}/{role}.log)", file=sys.stderr)
            sys.exit(1)

start_ts = time.monotonic()
port_deadline = start_ts + 15.0
ready_deadline = start_ts + 30.0

pending_ports = [vis_base + i for i in range(n)] + [drive_base + i for i in range(n)]
while pending_ports:
    check_children()
    still = []
    for p in pending_ports:
        try:
            with socket.create_connection(("127.0.0.1", p), timeout=0.25):
                pass
        except OSError:
            still.append(p)
    pending_ports = still
    if pending_ports:
        if time.monotonic() >= port_deadline:
            print(f"[vctl-fleet] LỖI: cổng {pending_ports[0]} không mở sau 15 giây (xem log trong {run})", file=sys.stderr)
            sys.exit(1)
        time.sleep(0.05)

pending_pairs = list(range(n))
while pending_pairs:
    check_children()
    still = []
    for i in pending_pairs:
        port = drive_base + i
        ready = False
        try:
            conn = http.client.HTTPConnection("127.0.0.1", port, timeout=1.5)
            try:
                conn.request("GET", "/api/status", headers={"X-VCTL-Token": token})
                resp = conn.getresponse()
                body = resp.read()
                if resp.status == 200:
                    st = json.loads(body)
                    ready = st.get("conn") == "authenticated" and st.get("peer") == "online"
            finally:
                conn.close()
        except (OSError, ValueError, http.client.HTTPException):
            ready = False
        if not ready:
            still.append(i)
    pending_pairs = still
    if pending_pairs:
        if time.monotonic() >= ready_deadline:
            i = pending_pairs[0]
            print(f"[vctl-fleet] LỖI: cặp {i + 1} chưa sẵn sàng (xác thực/peer online) sau 30 giây (xem {run}/controller_{i + 1:02d}.log)", file=sys.stderr)
            sys.exit(1)
        time.sleep(0.1)
PY
  local deadline=$((SECONDS + 3)) pid role stamp
  local dashboard_vis="$VIS_BASE"
  if [[ -n "$MAP_PORT" ]]; then
    # Dashboard WASD đọc vị trí xe từ viewer của từng Agent (SSE), nên vẫn cần cổng VIS_BASE khi bật map.
    python3 "$ROOT/scripts/dev/vctl-map.py" --port "$MAP_PORT" --roster "$RUN/map-roster.tsv" \
      > "$RUN/map.log" 2>&1 < /dev/null 9>&- &
    local map_pid=$!
    record_child "$map_pid" map
    local map_stamp
    map_stamp="$(proc_start "$map_pid")" || die "map đã thoát sớm"
    deadline=$((SECONDS + 3))
    until port_open "$MAP_PORT"; do
      (( SECONDS < deadline && ! interrupted )) && is_ours "$map_pid" "$map_stamp" ||
        die "map không lắng nghe (xem $RUN/map.log)"
      sleep 0.1
    done
    printf 'http://127.0.0.1:%s/\n' "$MAP_PORT" > "$RUN/map_url.txt"
    echo "[vctl-fleet] Map: $(<"$RUN/map_url.txt")"
  fi
  local url="http://127.0.0.1:$DRIVE_BASE/#token=$token&n=$n&vis=$dashboard_vis&drive=$DRIVE_BASE"
  if [[ -n "$AUTO_SEED" ]]; then
    url+="&seed=$AUTO_SEED"
  fi
  if [[ "$DEMO_AUTO" == "1" ]]; then
    local demo_session
    demo_session="$(rand_hex 16)"
    url+="&demo=1&demo_session=$demo_session"
  fi
  printf '%s\n' "$url" > "$RUN/dashboard_url.txt"; chmod 600 "$RUN/dashboard_url.txt"
  (( ! interrupted )) || exit 130
  trap - EXIT INT TERM HUP
  if [[ "$DEMO_AUTO" == "1" ]]; then
    echo "[vctl-fleet] đã chạy $n xe (backend mô phỏng, VCTL_DEMO_AUTO=1). URL riêng: $RUN/dashboard_url.txt"
  else
    echo "[vctl-fleet] đã chạy $n xe (backend mô phỏng). URL riêng: $RUN/dashboard_url.txt"
  fi
  echo "[vctl-fleet] Dừng: bash $0 stop"
}

case "${1:-}" in
  start|stop|status)
    umask 077
    [[ ! -L "$RUN" ]] || die "không dùng symlink làm thư mục chạy"
    mkdir -p -m 700 -- "$RUN"
    [[ -O "$RUN" && "$(stat -c %a -- "$RUN")" == 700 ]] || die "thư mục chạy phải thuộc người dùng và có mode 700"
    exec 9>"$RUN/lock"
    flock -n 9 || die "đang có thao tác khác với phiên này"
    ;;
esac

case "${1:-}" in
  start)  start "${2-4}" ;;
  stop)   stop_all ;;
  status) status ;;
  *) echo "usage: $0 {start [N]|status|stop}" >&2; exit 2 ;;
esac
