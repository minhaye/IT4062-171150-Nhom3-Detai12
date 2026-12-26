#!/usr/bin/env bash
# vctl-physical.sh — VM-side supervisor for the single-vehicle physical BLE demo.
#
# Invoked by scripts/dev/vctl-physical.ps1 over an interactive SSH TTY:
#   1. vctl-server (background, 127.0.0.1:<server-port>)
#   2. vctl-vehicle-agent --backend physical (background, connects to Windows Bridge)
#   3. Wait for bounded confirmed physical startup STOP readiness (not arbitrary sleep)
#   4. vctl-controller --tui (foreground on interactive TTY)
#
# Never touches unrelated processes or any running 16-vehicle fleet.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BIN="${VCTL_BIN_DIR:-$ROOT/build/bin}"
RUN="${VCTL_PHYSICAL_DIR:-${XDG_RUNTIME_DIR:-$HOME/.local/state}/vctl-physical-demo}"
BRIDGE_HOST=""
BRIDGE_PORT=9500
SERVER_PORT=9001
CAL_PORT=0
CAL_TOKEN_FILE=""
STARTUP_TIMEOUT=40
MOCK_MODE=0
CHECK_ONLY=0

usage() {
  cat <<'EOF'
Usage: vctl-physical.sh --bridge-host <IPv4> [options]

Options:
  --bridge-host <IPv4>      Windows Bridge private/loopback IPv4 (required)
  --bridge-port <PORT>      Windows Bridge TCP port (default: 9500)
  --server-port <PORT>      VM vctl-server loopback port (default: 9001)
  --cal-port <PORT>         VM loopback forwarded calibration manager port
  --cal-token-file <PATH>   File containing calibration auth token (deleted after read)
  --runtime-dir <DIR>       Private runtime directory (default: ~/.local/state/vctl-physical-demo)
  --bin-dir <DIR>           Directory containing vctl-* binaries (default: build/bin)
  --startup-timeout <SEC>   Bounded physical readiness timeout (default: 40)
  --mock                    Label session as MOCK (matches bridge --mock)
  --check-only              Verify binaries, port, and lock without starting
  --help                    Show this help
EOF
}

die() { echo "[vctl-physical] ERROR: $*" >&2; exit 1; }

is_port() { [[ "$1" =~ ^[1-9][0-9]{0,4}$ ]] && (( $1 <= 65535 )); }

is_private_ipv4() {
  python3 - "$1" <<'PY' 2>/dev/null
import ipaddress, sys
addr = ipaddress.ip_address(sys.argv[1])
if addr.version != 4:
    sys.exit(1)
nets = (
    ipaddress.ip_network("127.0.0.0/8"),
    ipaddress.ip_network("10.0.0.0/8"),
    ipaddress.ip_network("172.16.0.0/12"),
    ipaddress.ip_network("192.168.0.0/16"),
)
sys.exit(0 if any(addr in n for n in nets) else 1)
PY
}

port_open() { (exec 3<>"/dev/tcp/127.0.0.1/$1") 2>/dev/null; }

die_port_busy() {
  local p="$1" info=""
  if command -v ss >/dev/null 2>&1; then
    info="$(ss -H -ltnp "sport = :$p" 2>/dev/null || true)"
  fi
  if [[ -n "$info" ]]; then
    die "port $p is already in use ($info). Choose another --server-port or stop the conflicting service."
  fi
  die "port $p is already in use. Choose another --server-port."
}

rand_hex() { head -c "$1" /dev/urandom | od -An -tx1 | tr -d ' \n'; }

proc_start() {
  local line
  local -a fields
  { IFS= read -r line < "/proc/$1/stat"; } 2>/dev/null || return 1
  read -r -a fields <<< "${line##*) }"
  [[ ${fields[0]} != Z && ${fields[0]} != X && -n ${fields[19]:-} ]] || return 1
  printf '%s\n' "${fields[19]}"
}

record_child() {
  local stamp
  stamp="$(proc_start "$1")" || die "$2 exited prematurely (see $LOG_DIR/$2.log)"
  printf '%s %s %s\n' "$1" "$2" "$stamp" >> "$RUN/pids"
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --bridge-host) BRIDGE_HOST="${2:-}"; shift 2 ;;
    --bridge-port) BRIDGE_PORT="${2:-}"; shift 2 ;;
    --server-port) SERVER_PORT="${2:-}"; shift 2 ;;
    --cal-port)    CAL_PORT="${2:-}"; shift 2 ;;
    --cal-token-file) CAL_TOKEN_FILE="${2:-}"; shift 2 ;;
    --runtime-dir) RUN="${2:-}"; shift 2 ;;
    --bin-dir)     BIN="${2:-}"; shift 2 ;;
    --startup-timeout) STARTUP_TIMEOUT="${2:-}"; shift 2 ;;
    --mock)        MOCK_MODE=1; shift ;;
    --check-only)  CHECK_ONLY=1; shift ;;
    --help|-h)     usage; exit 0 ;;
    *)             die "unknown option: $1" ;;
  esac
done

[[ -n "$BRIDGE_HOST" ]] || die "--bridge-host is required"
is_private_ipv4 "$BRIDGE_HOST" || die "--bridge-host must be a loopback or RFC 1918 IPv4 address (got '$BRIDGE_HOST')"
is_port "$BRIDGE_PORT" || die "invalid --bridge-port '$BRIDGE_PORT'"
is_port "$SERVER_PORT" || die "invalid --server-port '$SERVER_PORT'"
if [[ "$CAL_PORT" != "0" ]]; then
  is_port "$CAL_PORT" || die "invalid --cal-port '$CAL_PORT'"
fi
[[ "$STARTUP_TIMEOUT" =~ ^[1-9][0-9]{0,2}$ ]] || die "invalid --startup-timeout '$STARTUP_TIMEOUT'"
if [[ "$BRIDGE_HOST" == "127.0.0.1" && "$BRIDGE_PORT" == "$SERVER_PORT" ]]; then
  die "--server-port and --bridge-port cannot both be $SERVER_PORT on 127.0.0.1"
fi

for b in vctl-server vctl-vehicle-agent vctl-controller; do
  [[ -x "$BIN/$b" ]] || die "missing executable $BIN/$b — run 'make all' on the VM first"
done
python3 -c 'import os, signal; signal.pidfd_send_signal(os.pidfd_open(os.getpid()), 0)' 2>/dev/null ||
  die "Python 3 with Linux pidfd support is required"

umask 077
[[ ! -L "$RUN" ]] || die "runtime directory must not be a symlink: $RUN"
mkdir -p -m 700 -- "$(dirname -- "$RUN")" 2>/dev/null || true
mkdir -p -m 700 -- "$RUN"
[[ -O "$RUN" && "$(stat -c %a -- "$RUN")" == "700" ]] || die "runtime directory $RUN must be owned by user with mode 700"

exec 9>"$RUN/lock"
flock -n 9 || die "another physical demo instance is already running in $RUN"

! port_open "$SERVER_PORT" || die_port_busy "$SERVER_PORT"

if (( CHECK_ONLY )); then
  head_sha="$(git -C "$ROOT" rev-parse HEAD 2>/dev/null || echo 'unknown')"
  free_cal_port="$(python3 -c "import socket; s=socket.socket(); s.bind(('127.0.0.1', 0)); print(s.getsockname()[1]); s.close()")"
  echo "[vctl-physical] check-only OK: head=$head_sha server_port=$SERVER_PORT bridge=${BRIDGE_HOST}:${BRIDGE_PORT} free_cal_port=$free_cal_port"
  exit 0
fi

[[ -t 0 && -t 1 ]] || die "interactive TTY required on stdin and stdout for Controller TUI"

TS="$(date +%Y%m%d-%H%M%S)-$$"
LOG_DIR="$RUN/logs/$TS"
mkdir -p -m 700 -- "$RUN/logs" "$LOG_DIR"

CLEANED=0
CONTROLLER_EXIT=0
CLEANUP_WARN=0

cleanup() {
  local rc=$?
  (( CLEANED == 0 )) || return 0
  CLEANED=1
  set +e
  if [[ -f "$RUN/pids" && -f "$RUN/boot-id" ]]; then
    python3 - "$RUN" <<'PY' || CLEANUP_WARN=1
from pathlib import Path
import os, select, signal, sys, time

run = Path(sys.argv[1])
if (run / "boot-id").read_text().strip() != Path("/proc/sys/kernel/random/boot_id").read_text().strip():
    sys.exit(0)

# Stop in safe order: controller -> agent -> server.
order = {"controller": 0, "agent": 1, "server": 2}
entries = []
for line in (run / "pids").read_text().splitlines():
    parts = line.split()
    if len(parts) == 3:
        entries.append((order.get(parts[1], 9), int(parts[0]), parts[1], parts[2]))
entries.sort()

for _, pid, role, stamp in entries:
    fd = None
    try:
        fd = os.pidfd_open(pid)
        fields = Path(f"/proc/{pid}/stat").read_text().rsplit(") ", 1)[1].split()
        if fields[19] != stamp or Path(f"/proc/{pid}").stat().st_uid != os.getuid():
            continue
        signal.pidfd_send_signal(fd, signal.SIGTERM)
        poll = select.poll()
        poll.register(fd, select.POLLIN)
        if not poll.poll(2500):
            signal.pidfd_send_signal(fd, signal.SIGKILL)
            poll.poll(1000)
    except (FileNotFoundError, ProcessLookupError, IndexError):
        pass
    finally:
        if fd is not None:
            os.close(fd)
PY
  fi
  rm -f -- "$RUN/pairs.tsv" "$RUN/pids" "$RUN/boot-id"
  if [[ -n "$CAL_TOKEN_FILE" ]]; then
    rm -f -- "$CAL_TOKEN_FILE"
  fi
  if (( rc != 0 || CONTROLLER_EXIT != 0 || CLEANUP_WARN != 0 )); then
    echo "[vctl-physical] Shutdown incomplete or abnormal (exit=$rc). If motor output state is uncertain, cut motor power immediately." >&2
  fi
  echo "[vctl-physical] Logs saved in: $LOG_DIR" >&2
}

on_signal() {
  CLEANUP_WARN=1
  exit 130
}

trap cleanup EXIT
trap on_signal INT TERM HUP

cat /proc/sys/kernel/random/boot_id > "$RUN/boot-id"
: > "$RUN/pids"

PSK_CTL="$(rand_hex 32)"
PSK_VEH="$(rand_hex 32)"
: > "$RUN/pairs.tsv"
chmod 600 "$RUN/pairs.tsv"
printf 'pair_01\tctl_01\t%s\tveh_01\t%s\n' "$PSK_CTL" "$PSK_VEH" > "$RUN/pairs.tsv"

if (( MOCK_MODE )); then
  echo "============================================================"
  echo "  *** MOCK MODE: no Bluetooth, no physical vehicle ***"
  echo "============================================================"
fi

echo "[vctl-physical] Starting vctl-server on 127.0.0.1:$SERVER_PORT..."
"$BIN/vctl-server" --listen 127.0.0.1 --port "$SERVER_PORT" --pairs-file "$RUN/pairs.tsv" \
  > "$LOG_DIR/server.log" 2>&1 < /dev/null 9>&- &
SERVER_PID=$!
record_child "$SERVER_PID" server

for _ in $(seq 1 50); do
  if port_open "$SERVER_PORT"; then break; fi
  kill -0 "$SERVER_PID" 2>/dev/null || die "vctl-server exited during startup (see $LOG_DIR/server.log)"
  sleep 0.1
done
port_open "$SERVER_PORT" || die "vctl-server did not listen on 127.0.0.1:$SERVER_PORT (see $LOG_DIR/server.log)"

echo "[vctl-physical] Starting vctl-vehicle-agent (--backend physical -> ${BRIDGE_HOST}:${BRIDGE_PORT})..."
# Use a FIFO (process substitution) so DiagnosticOutput stays enabled while logging to disk.
VCTL_PSK_HEX="$PSK_VEH" \
  "$BIN/vctl-vehicle-agent" --host 127.0.0.1 --port "$SERVER_PORT" --id veh_01 \
  --backend physical --bridge-host "$BRIDGE_HOST" --bridge-port "$BRIDGE_PORT" \
  > >(cat > "$LOG_DIR/agent.log") 2>&1 < /dev/null 9>&- &
AGENT_PID=$!
record_child "$AGENT_PID" agent

echo "[vctl-physical] Waiting for physical backend startup STOP confirmation (up to ${STARTUP_TIMEOUT}s)..."
python3 - "$LOG_DIR/agent.log" "$LOG_DIR/server.log" "$AGENT_PID" "$SERVER_PID" "$STARTUP_TIMEOUT" <<'PY' || die "physical backend failed readiness check (see $LOG_DIR)"
import re, sys, time
from pathlib import Path

agent_log = Path(sys.argv[1])
server_log = Path(sys.argv[2])
agent_pid = int(sys.argv[3])
server_pid = int(sys.argv[4])
timeout_s = float(sys.argv[5])

def alive(pid):
    try:
        st = Path(f"/proc/{pid}/stat").read_text().rsplit(") ", 1)[1].split()[0]
        return st not in ("Z", "X")
    except (FileNotFoundError, IndexError):
        return False

deadline = time.monotonic() + timeout_s
state_re = re.compile(r"Vehicle state: .*armed=0 .*ready=1 .*faulted=0 .*known=1 .*safe_pending=0")
while time.monotonic() < deadline:
    if not alive(server_pid):
        print("[vctl-physical] ERROR: vctl-server exited unexpectedly", file=sys.stderr)
        sys.exit(1)
    if not alive(agent_pid):
        txt = agent_log.read_text(errors="replace") if agent_log.exists() else ""
        last_lines = "\n".join(txt.strip().splitlines()[-8:])
        print(f"[vctl-physical] ERROR: vctl-vehicle-agent exited during startup:\n{last_lines}", file=sys.stderr)
        sys.exit(1)
    if agent_log.exists():
        txt = agent_log.read_text(errors="replace")
        if "[physical] startup STOP confirmed" in txt and state_re.search(txt):
            sys.exit(0)
    time.sleep(0.1)

txt = agent_log.read_text(errors="replace") if agent_log.exists() else ""
last_lines = "\n".join(txt.strip().splitlines()[-8:])
print(f"[vctl-physical] ERROR: timed out after {timeout_s:.0f}s waiting for startup STOP confirmation.\n"
      f"Last agent log lines:\n{last_lines}", file=sys.stderr)
sys.exit(1)
PY

echo "[vctl-physical] Physical backend ready and startup STOP confirmed. Launching Controller TUI..."
CAL_ARGS=()
if [[ "$CAL_PORT" != "0" ]]; then
  CAL_ARGS+=(--cal-port "$CAL_PORT")
  if [[ -n "$CAL_TOKEN_FILE" && -f "$CAL_TOKEN_FILE" ]]; then
    VCTL_CAL_TOKEN="$(< "$CAL_TOKEN_FILE")"
    export VCTL_CAL_TOKEN
    rm -f -- "$CAL_TOKEN_FILE"
  fi
fi
set +e
VCTL_PSK_HEX="$PSK_CTL" \
  "$BIN/vctl-controller" --host 127.0.0.1 --port "$SERVER_PORT" --id ctl_01 --tui "${CAL_ARGS[@]}" \
  <&0 2>"$LOG_DIR/controller.stderr.log" 9>&- &
CTL_PID=$!
record_child "$CTL_PID" controller
wait "$CTL_PID"
CONTROLLER_EXIT=$?
set -e

if (( CONTROLLER_EXIT != 0 )); then
  echo "[vctl-physical] Controller exited with status $CONTROLLER_EXIT" >&2
fi
exit "$CONTROLLER_EXIT"
