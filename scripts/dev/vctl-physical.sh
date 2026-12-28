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
STARTUP_MAX_ATTEMPTS="${VCTL_AGENT_STARTUP_RETRIES:-3}"
RECOVERY_MAX_CONSECUTIVE="${VCTL_AGENT_MAX_RETRIES:-5}"
RECOVERY_MAX_TOTAL="${VCTL_AGENT_MAX_TOTAL_RESTARTS:-20}"
BACKOFF_BASE_MS="${VCTL_AGENT_BACKOFF_MS:-1000}"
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

proc_alive() {
  proc_start "$1" >/dev/null
}

record_child() {
  local stamp
  stamp="$(proc_start "$1")" || die "$2 exited prematurely (see $LOG_DIR/$2.log)"
  printf '%s %s %s\n' "$1" "$2" "$stamp" >> "$RUN/pids"
}

try_record_child() {
  local stamp
  stamp="$(proc_start "$1")" || return 1
  printf '%s %s %s\n' "$1" "$2" "$stamp" >> "$RUN/pids"
  printf '%s\n' "$stamp"
}

now_ms() {
  awk '{printf "%d\n", $1*1000}' /proc/uptime
}

backoff_ms_for() {
  local n="$1" d="$BACKOFF_BASE_MS" i=1
  while (( i < n )); do
    d=$(( d * 2 ))
    if (( d >= 5000 )); then d=5000; break; fi
    i=$(( i + 1 ))
  done
  printf '%s\n' "$d"
}

sleep_ms() {
  local ms="$1"
  (( ms <= 0 )) && return 0
  python3 - "$ms" <<'PY'
import sys, time
time.sleep(int(sys.argv[1]) / 1000.0)
PY
}

is_recoverable_agent_rc() {
  local rc="$1"
  (( rc == 1 || rc > 128 ))
}

agent_log_ready() {
  local logf="$1"
  [[ -f "$logf" ]] || return 1
  grep -Fq "[physical] startup STOP confirmed" "$logf" &&
    grep -Eq "Vehicle state: .*armed=0 .*ready=1 .*faulted=0 .*known=1 .*safe_pending=0" "$logf"
}

stop_pid_verified() {
  local pid="${1:-}" stamp="${2:-}"
  [[ -n "$pid" && -n "$stamp" ]] || return 0
  python3 - "$pid" "$stamp" <<'PY'
from pathlib import Path
import os, select, signal, sys

pid = int(sys.argv[1])
stamp = sys.argv[2]
fd = None
try:
    fd = os.pidfd_open(pid)
    fields = Path(f"/proc/{pid}/stat").read_text().rsplit(") ", 1)[1].split()
    if fields[19] != stamp or Path(f"/proc/{pid}").stat().st_uid != os.getuid():
        sys.exit(0)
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
[[ "$STARTUP_MAX_ATTEMPTS" =~ ^[1-9][0-9]*$ ]] && (( STARTUP_MAX_ATTEMPTS <= 10 )) ||
  die "invalid VCTL_AGENT_STARTUP_RETRIES '$STARTUP_MAX_ATTEMPTS'"
[[ "$RECOVERY_MAX_CONSECUTIVE" =~ ^[0-9]+$ ]] && (( RECOVERY_MAX_CONSECUTIVE <= 20 )) ||
  die "invalid VCTL_AGENT_MAX_RETRIES '$RECOVERY_MAX_CONSECUTIVE'"
[[ "$RECOVERY_MAX_TOTAL" =~ ^[0-9]+$ ]] && (( RECOVERY_MAX_TOTAL <= 100 )) ||
  die "invalid VCTL_AGENT_MAX_TOTAL_RESTARTS '$RECOVERY_MAX_TOTAL'"
[[ "$BACKOFF_BASE_MS" =~ ^[1-9][0-9]*$ ]] && (( BACKOFF_BASE_MS >= 50 && BACKOFF_BASE_MS <= 5000 )) ||
  die "invalid VCTL_AGENT_BACKOFF_MS '$BACKOFF_BASE_MS'"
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
SHUTTING_DOWN=0
SUP_LOG="$LOG_DIR/supervisor.log"
: > "$SUP_LOG"

sup_log() {
  printf '%s %s\n' "$(date +%H:%M:%S)" "$*" >> "$SUP_LOG"
}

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
  SHUTTING_DOWN=1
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

AGENT_ATTEMPT=0
AGENT_PID=""
AGENT_STAMP=""
AGENT_ATTEMPT_LOG=""

start_agent_attempt() {
  AGENT_ATTEMPT=$((AGENT_ATTEMPT + 1))
  AGENT_ATTEMPT_LOG="$LOG_DIR/agent.attempt-${AGENT_ATTEMPT}.log"
  : > "$AGENT_ATTEMPT_LOG"
  # Use a FIFO (process substitution) so DiagnosticOutput stays enabled while logging to disk.
  VCTL_PSK_HEX="$PSK_VEH" \
    "$BIN/vctl-vehicle-agent" --host 127.0.0.1 --port "$SERVER_PORT" --id veh_01 \
    --backend physical --bridge-host "$BRIDGE_HOST" --bridge-port "$BRIDGE_PORT" \
    > >(tee -a "$LOG_DIR/agent.log" > "$AGENT_ATTEMPT_LOG") 2>&1 < /dev/null 9>&- &
  AGENT_PID=$!
  AGENT_STAMP="$(try_record_child "$AGENT_PID" agent || true)"
}

echo "[vctl-physical] Starting vctl-vehicle-agent (--backend physical -> ${BRIDGE_HOST}:${BRIDGE_PORT})..."
startup_ok=0
for (( attempt=1; attempt<=STARTUP_MAX_ATTEMPTS; attempt++ )); do
  start_agent_attempt
  sup_log "startup attempt=${attempt}/${STARTUP_MAX_ATTEMPTS} pid=$AGENT_PID"
  echo "[vctl-physical] Waiting for physical backend startup STOP confirmation (attempt ${attempt}/${STARTUP_MAX_ATTEMPTS}, up to ${STARTUP_TIMEOUT}s)..."
  deadline_ms=$(( $(now_ms) + STARTUP_TIMEOUT * 1000 ))
  attempt_ready=0
  attempt_died=0
  attempt_rc=0
  while (( $(now_ms) < deadline_ms )); do
    if ! proc_alive "$SERVER_PID"; then
      echo "[vctl-physical] ERROR: vctl-server exited unexpectedly" >&2
      die "physical backend failed readiness check (see $LOG_DIR)"
    fi
    if ! proc_alive "$AGENT_PID"; then
      set +e
      wait "$AGENT_PID" 2>/dev/null
      attempt_rc=$?
      set -e
      attempt_died=1
      break
    fi
    if agent_log_ready "$AGENT_ATTEMPT_LOG"; then
      attempt_ready=1
      break
    fi
    sleep 0.1
  done

  if (( attempt_ready )); then
    startup_ok=1
    sup_log "startup confirmed attempt=${attempt} pid=$AGENT_PID"
    break
  fi

  if (( attempt_died )); then
    sup_log "startup attempt=${attempt} exited rc=${attempt_rc}"
    if is_recoverable_agent_rc "$attempt_rc" && (( attempt < STARTUP_MAX_ATTEMPTS )); then
      delay_ms="$(backoff_ms_for "$attempt")"
      echo "[vctl-physical] Agent startup failed (exit=$attempt_rc); retrying in ${delay_ms}ms (${attempt}/${STARTUP_MAX_ATTEMPTS})..." >&2
      sup_log "startup backoff=${delay_ms}ms"
      sleep_ms "$delay_ms"
      continue
    fi
    echo "[vctl-physical] ERROR: vctl-vehicle-agent exited during startup (exit=$attempt_rc):" >&2
    tail -n 8 "$AGENT_ATTEMPT_LOG" >&2 || true
    die "physical backend failed readiness check (see $LOG_DIR)"
  fi

  sup_log "startup attempt=${attempt} timed out after ${STARTUP_TIMEOUT}s"
  stop_pid_verified "$AGENT_PID" "$AGENT_STAMP"
  set +e
  wait "$AGENT_PID" 2>/dev/null || true
  set -e
  echo "[vctl-physical] ERROR: timed out after ${STARTUP_TIMEOUT}s waiting for startup STOP confirmation." >&2
  tail -n 8 "$AGENT_ATTEMPT_LOG" >&2 || true
  die "physical backend failed readiness check (see $LOG_DIR)"
done
(( startup_ok )) || die "physical backend failed readiness check (see $LOG_DIR)"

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

AGENT_STATE="ready"
AGENT_START_DEADLINE_MS=0
AGENT_RETRY_AT_MS=0
CONSECUTIVE_FAILS=0
TOTAL_RESTARTS=0

schedule_agent_recovery() {
  local reason="$1"
  CONSECUTIVE_FAILS=$((CONSECUTIVE_FAILS + 1))
  if (( CONSECUTIVE_FAILS > RECOVERY_MAX_CONSECUTIVE || TOTAL_RESTARTS >= RECOVERY_MAX_TOTAL )); then
    AGENT_STATE="exhausted"
    sup_log "recovery exhausted (${reason}) consecutive=${CONSECUTIVE_FAILS} total=${TOTAL_RESTARTS}"
  else
    local delay_ms
    delay_ms="$(backoff_ms_for "$CONSECUTIVE_FAILS")"
    AGENT_RETRY_AT_MS=$(( $(now_ms) + delay_ms ))
    AGENT_STATE="backoff"
    sup_log "scheduled recovery (${reason}) consecutive=${CONSECUTIVE_FAILS}/${RECOVERY_MAX_CONSECUTIVE} total=${TOTAL_RESTARTS}/${RECOVERY_MAX_TOTAL} backoff=${delay_ms}ms"
  fi
}

while true; do
  if ! proc_alive "$CTL_PID"; then
    SHUTTING_DOWN=1
    wait "$CTL_PID" 2>/dev/null
    CONTROLLER_EXIT=$?
    sup_log "controller exited rc=${CONTROLLER_EXIT}; shutting down"
    break
  fi
  if ! proc_alive "$SERVER_PID"; then
    SHUTTING_DOWN=1
    sup_log "server exited unexpectedly; shutting down"
    break
  fi

  if [[ "$AGENT_STATE" == "ready" || "$AGENT_STATE" == "starting" ]]; then
    if [[ -n "$AGENT_PID" ]] && ! proc_alive "$AGENT_PID"; then
      wait "$AGENT_PID" 2>/dev/null
      agent_rc=$?
      AGENT_PID=""
      AGENT_STAMP=""
      if (( SHUTTING_DOWN )); then
        break
      fi
      if ! is_recoverable_agent_rc "$agent_rc"; then
        AGENT_STATE="exhausted"
        sup_log "agent exited non-recoverable rc=${agent_rc}"
      else
        schedule_agent_recovery "exit=${agent_rc}"
      fi
    elif [[ "$AGENT_STATE" == "starting" ]]; then
      if agent_log_ready "$AGENT_ATTEMPT_LOG"; then
        AGENT_STATE="ready"
        CONSECUTIVE_FAILS=0
        sup_log "recovered agent ready pid=${AGENT_PID} attempt=${AGENT_ATTEMPT}"
      elif (( $(now_ms) >= AGENT_START_DEADLINE_MS )); then
        sup_log "recovery startup timed out pid=${AGENT_PID} attempt=${AGENT_ATTEMPT}"
        stop_pid_verified "$AGENT_PID" "$AGENT_STAMP"
        wait "$AGENT_PID" 2>/dev/null || true
        AGENT_PID=""
        AGENT_STAMP=""
        schedule_agent_recovery "startup-timeout"
      fi
    fi
  fi

  if [[ "$AGENT_STATE" == "backoff" ]] && (( ! SHUTTING_DOWN )) && (( $(now_ms) >= AGENT_RETRY_AT_MS )); then
    if ! proc_alive "$CTL_PID" || ! proc_alive "$SERVER_PID"; then
      SHUTTING_DOWN=1
      break
    fi
    TOTAL_RESTARTS=$((TOTAL_RESTARTS + 1))
    start_agent_attempt
    AGENT_STATE="starting"
    AGENT_START_DEADLINE_MS=$(( $(now_ms) + STARTUP_TIMEOUT * 1000 ))
    sup_log "respawned agent pid=${AGENT_PID} attempt=${AGENT_ATTEMPT} total_restarts=${TOTAL_RESTARTS}"
  fi

  sleep 0.1
done
set -e

if (( CONTROLLER_EXIT != 0 )); then
  echo "[vctl-physical] Controller exited with status $CONTROLLER_EXIT" >&2
fi
exit "$CONTROLLER_EXIT"
