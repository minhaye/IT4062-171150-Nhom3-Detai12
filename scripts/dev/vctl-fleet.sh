#!/usr/bin/env bash
# vctl-fleet.sh — chạy N cặp (Controller + Vehicle Agent mô phỏng) qua MỘT vctl-server, cùng dashboard Web Drive.
#
#   scripts/dev/vctl-fleet.sh start [N]   # N = 1..16 (mặc định 4)
#   scripts/dev/vctl-fleet.sh status
#   scripts/dev/vctl-fleet.sh stop
#
# Biến môi trường tùy chọn: VCTL_BIN_DIR (build/bin), VCTL_FLEET_DIR (thư mục chạy),
#   VCTL_SERVER_PORT (9000), VCTL_VIS_BASE (8101), VCTL_DRIVE_BASE (8201).
# Mọi cổng HTTP chỉ bind 127.0.0.1. PSK và token sinh ngẫu nhiên mỗi lần start, nằm trong
# thư mục chạy (chmod 700/600, ngoài git), không bao giờ in ra màn hình trừ URL dashboard (chứa token
# trong phần #fragment) in một lần và lưu ở dashboard_url.txt (chmod 600).
# Backend mô phỏng không gian (--backend spatial): KHÔNG phải xe/hardware thật; mỗi Agent chỉ mô phỏng xe của mình
# nên xe không va chạm nhau. Chạy bằng bash (không phải sh): `bash scripts/dev/vctl-fleet.sh start 4`.
# Sẵn sàng = Controller của từng cặp báo conn=authenticated VÀ peer=online qua /api/status có token (không chỉ cổng mở).
# Chạy A/B trên LAN: xem docs/DEV2_FINAL_01_PLAN.md mục "Runbook A/B".
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BIN="${VCTL_BIN_DIR:-$ROOT/build/bin}"
RUN="${VCTL_FLEET_DIR:-${XDG_RUNTIME_DIR:-/tmp}/vctl-fleet-$(id -u)}"
SERVER_PORT="${VCTL_SERVER_PORT:-9000}"
VIS_BASE="${VCTL_VIS_BASE:-8101}"
DRIVE_BASE="${VCTL_DRIVE_BASE:-8201}"
MAX_N=16

die() { echo "[vctl-fleet] LỖI: $*" >&2; exit 1; }

rand_hex() { head -c "$1" /dev/urandom | od -An -tx1 | tr -d ' \n'; }

is_port() { [[ "$1" =~ ^[0-9]+$ ]] && (( $1 >= 1 && $1 <= 65535 )); }

port_open() { (exec 3<>"/dev/tcp/127.0.0.1/$1") 2>/dev/null; }

# GET /api/status của Controller (cổng $1) với token $2; in phản hồi. Token chỉ đi qua header, không qua argv.
http_status() {
  local port="$1" token="$2"
  ( exec 3<>"/dev/tcp/127.0.0.1/$port" || exit 1
    printf 'GET /api/status HTTP/1.1\r\nHost: 127.0.0.1:%s\r\nX-VCTL-Token: %s\r\nConnection: close\r\n\r\n' "$port" "$token" >&3
    timeout 2 cat <&3 ) 2>/dev/null
}

# Chỉ kill tiến trình mà cmdline thật sự là binary của dự án (tránh kill nhầm khi PID bị tái sử dụng).
is_ours() {
  local pid="$1" cmd
  [[ -r "/proc/$pid/cmdline" ]] || return 1
  cmd="$(tr '\0' ' ' < "/proc/$pid/cmdline")"
  [[ "$cmd" == *"/vctl-server "* || "$cmd" == *"/vctl-vehicle-agent "* || "$cmd" == *"/vctl-controller "* ]]
}

stop_all() {
  [[ -f "$RUN/pids" ]] || { echo "[vctl-fleet] không có phiên nào đang chạy"; return 0; }
  local pid
  while read -r pid _; do
    [[ -n "$pid" ]] && is_ours "$pid" && kill "$pid" 2>/dev/null || true
  done < "$RUN/pids"
  local i
  for i in 1 2 3 4 5 6 7 8 9 10; do
    local alive=0
    while read -r pid _; do [[ -n "$pid" ]] && is_ours "$pid" && alive=1; done < "$RUN/pids"
    (( alive == 0 )) && break
    sleep 0.3
  done
  while read -r pid _; do [[ -n "$pid" ]] && is_ours "$pid" && kill -9 "$pid" 2>/dev/null || true; done < "$RUN/pids"
  rm -rf "$RUN/psk"
  rm -f "$RUN/pairs.tsv" "$RUN/pids" "$RUN/dashboard_url.txt" "$RUN/token"
  echo "[vctl-fleet] đã dừng và xóa PSK/token tạm"
}

status() {
  [[ -f "$RUN/pids" ]] || { echo "[vctl-fleet] không chạy"; return 0; }
  local pid role total=0 live=0
  while read -r pid role; do
    total=$((total + 1))
    if is_ours "$pid"; then live=$((live + 1)); else echo "  ĐÃ THOÁT: $role (pid $pid)"; fi
  done < "$RUN/pids"
  echo "[vctl-fleet] $live/$total tiến trình đang chạy (thư mục: $RUN)"
  [[ -f "$RUN/dashboard_url.txt" ]] && echo "[vctl-fleet] URL dashboard: $RUN/dashboard_url.txt"
  (( live == total ))
}

start() {
  local n="${1-4}"                               # vắng mặt => 4; chuỗi rỗng là lỗi, không đoán
  [[ "$n" =~ ^[0-9]+$ ]] && (( n >= 1 && n <= MAX_N )) || die "N phải từ 1 đến $MAX_N (nhận '$n')"
  is_port "$SERVER_PORT" && is_port "$VIS_BASE" && is_port "$DRIVE_BASE" || die "cổng cấu hình không hợp lệ"
  (( VIS_BASE + n - 1 <= 65535 && DRIVE_BASE + n - 1 <= 65535 )) || die "dải cổng vượt 65535"
  (( VIS_BASE + n - 1 < DRIVE_BASE || DRIVE_BASE + n - 1 < VIS_BASE )) || die "dải cổng visualizer và drive bị chồng nhau"
  for b in vctl-server vctl-vehicle-agent vctl-controller; do
    [[ -x "$BIN/$b" ]] || die "thiếu $BIN/$b — chạy 'make all' (cần libssl-dev) trước"
  done
  if [[ -f "$RUN/pids" ]]; then
    local pid alive=0
    while read -r pid _; do is_ours "$pid" && alive=1; done < "$RUN/pids"
    (( alive )) && die "đã có phiên đang chạy ($RUN); chạy 'stop' trước"
    rm -f "$RUN/pids"
  fi
  # Cổng phải trống: nếu không, một tiến trình lạ có thể trả lời thay (hoặc start lỗi khó hiểu).
  local p
  for p in "$SERVER_PORT" $(seq "$VIS_BASE" $((VIS_BASE + n - 1))) $(seq "$DRIVE_BASE" $((DRIVE_BASE + n - 1))); do
    ! port_open "$p" || die "cổng $p đang bị chiếm"
  done

  umask 077
  mkdir -p "$RUN"; chmod 700 "$RUN"
  : > "$RUN/pids"
  # Mọi đường thoát lỗi (die, lệnh lỗi) sau điểm này đều dừng tiến trình đã chạy và xóa PSK/token.
  trap 'echo "[vctl-fleet] start thất bại, dọn dẹp..." >&2; stop_all >/dev/null 2>&1 || true' EXIT
  trap 'exit 130' INT TERM HUP                   # Ctrl-C/kill giữa chừng cũng đi qua trap EXIT ở trên

  local token; token="$(rand_hex 24)"            # 48 ký tự hex
  printf '%s' "$token" > "$RUN/token"
  : > "$RUN/pairs.tsv"; chmod 600 "$RUN/pairs.tsv"
  local i id psk_c psk_v
  mkdir -p "$RUN/psk"; chmod 700 "$RUN/psk"
  for ((i = 0; i < n; i++)); do
    id="$(printf '%02d' $((i + 1)))"
    psk_c="$(rand_hex 32)"; psk_v="$(rand_hex 32)"
    printf 'pair_%s\tctl_%s\t%s\tveh_%s\t%s\n' "$id" "$id" "$psk_c" "$id" "$psk_v" >> "$RUN/pairs.tsv"
    printf '%s' "$psk_c" > "$RUN/psk/ctl_$id"; printf '%s' "$psk_v" > "$RUN/psk/veh_$id"
  done

  "$BIN/vctl-server" --listen 127.0.0.1 --port "$SERVER_PORT" --pairs-file "$RUN/pairs.tsv" \
      > "$RUN/server.log" 2>&1 < /dev/null &
  echo "$! server" >> "$RUN/pids"
  local t
  for t in $(seq 1 50); do port_open "$SERVER_PORT" && break; sleep 0.1; done
  port_open "$SERVER_PORT" || die "server không lắng nghe trên cổng $SERVER_PORT (xem $RUN/server.log)"

  for ((i = 0; i < n; i++)); do
    id="$(printf '%02d' $((i + 1)))"
    psk_v="$(cat "$RUN/psk/veh_$id")"   # đọc TRƯỚC khi chạy nền: "A=$(...) cmd &" chạy cả phần mở rộng trong tiến trình con
    VCTL_PSK_HEX="$psk_v" VCTL_OPEN_ARENA=1 VCTL_SPAWN_INDEX="$i" \
      VCTL_VISUALIZER_PORT=$((VIS_BASE + i)) \
      "$BIN/vctl-vehicle-agent" --host 127.0.0.1 --port "$SERVER_PORT" --id "veh_$id" --backend spatial \
      > "$RUN/agent_$id.log" 2>&1 < /dev/null &
    echo "$! agent_$id" >> "$RUN/pids"
  done
  for ((i = 0; i < n; i++)); do
    id="$(printf '%02d' $((i + 1)))"
    psk_c="$(cat "$RUN/psk/ctl_$id")"
    VCTL_PSK_HEX="$psk_c" VCTL_DRIVE_TOKEN="$token" \
      "$BIN/vctl-controller" --host 127.0.0.1 --port "$SERVER_PORT" --id "ctl_$id" \
      --drive-port $((DRIVE_BASE + i)) --drive-allow-origin "http://127.0.0.1:$DRIVE_BASE" \
      > "$RUN/controller_$id.log" 2>&1 < /dev/null &
    echo "$! controller_$id" >> "$RUN/pids"
  done
  rm -rf "$RUN/psk"                              # PSK đã nằm trong pairs.tsv/tiến trình; không giữ bản thừa

  # Chờ mọi cổng HTTP mở; nếu tiến trình chết sớm thì báo ngay thay vì treo.
  local deadline=$((SECONDS + 15)) pid role
  for p in $(seq "$VIS_BASE" $((VIS_BASE + n - 1))) $(seq "$DRIVE_BASE" $((DRIVE_BASE + n - 1))); do
    until port_open "$p"; do
      (( SECONDS < deadline )) || die "cổng $p không mở sau 15 giây (xem log trong $RUN)"
      while read -r pid role; do is_ours "$pid" || die "$role đã thoát sớm (xem $RUN/${role}.log)"; done < "$RUN/pids"
      sleep 0.2
    done
  done
  # Sẵn sàng thật: mỗi Controller đã xác thực với Server VÀ thấy Vehicle online (cổng mở chưa đủ).
  local resp
  for ((i = 0; i < n; i++)); do
    until resp="$(http_status $((DRIVE_BASE + i)) "$token")" &&
          [[ "$resp" == *'"conn":"authenticated"'* && "$resp" == *'"peer":"online"'* ]]; do
      (( SECONDS < deadline + 15 )) || die "cặp $((i + 1)) chưa sẵn sàng (xác thực/peer online) sau 30 giây (xem $RUN/controller_$(printf '%02d' $((i + 1))).log)"
      while read -r pid role; do is_ours "$pid" || die "$role đã thoát sớm (xem $RUN/${role}.log)"; done < "$RUN/pids"
      sleep 0.3
    done
  done
  trap - EXIT

  local url="http://127.0.0.1:$DRIVE_BASE/#token=$token&n=$n&vis=$VIS_BASE&drive=$DRIVE_BASE"
  printf '%s\n' "$url" > "$RUN/dashboard_url.txt"; chmod 600 "$RUN/dashboard_url.txt"
  echo "[vctl-fleet] đã chạy $n xe (backend mô phỏng). Mở URL sau trong trình duyệt:"
  echo "  $url"
  echo "[vctl-fleet] URL chứa token điều khiển — không chia sẻ/chụp màn hình. Dừng: $0 stop"
}

case "${1:-}" in
  start)  start "${2-4}" ;;
  stop)   stop_all ;;
  status) status ;;
  *) echo "usage: $0 {start [N]|status|stop}" >&2; exit 2 ;;
esac
