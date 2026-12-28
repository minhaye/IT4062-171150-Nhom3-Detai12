#!/usr/bin/env python3
"""Tests for scripts/dev/vctl-physical.sh, scripts/dev/vctl-physical.ps1, and config template.

Covers:
1. VM supervisor (vctl-physical.sh) against stub binaries in a real PTY:
   startup ordering, readiness gate, real TTY for Controller, port conflict,
   concurrent lock refusal, failed Server/Agent/readiness cleanup, owned-process-only
   cleanup on SIGTERM/SIGHUP, zero PSK exposure, --mock labeling, --check-only.
2. Real-binaries PTY E2E: vctl-physical.sh --mock orchestrating real vctl-server,
   vctl-vehicle-agent --backend physical, vctl-controller --tui, and bridge --mock.
3. Static PowerShell 5.1 compatibility and non-secret config template checks.
"""
import json
import os
from pathlib import Path
import pty
import random
import re
import select
import signal
import socket
import stat
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
SH_SCRIPT = ROOT / "scripts" / "dev" / "vctl-physical.sh"
PS1_SCRIPT = ROOT / "scripts" / "dev" / "vctl-physical.ps1"
CFG_TEMPLATE = ROOT / "scripts" / "dev" / "vctl-physical.config.example.json"

STUB = r'''#!/usr/bin/env python3
import json, os, signal, socket, sys, time
role = os.path.basename(sys.argv[0])
argv = sys.argv[1:]
log_dir = Path = __import__("pathlib").Path(os.environ["STUB_LOG"])
seq_file = log_dir / "order.txt"
with open(seq_file, "a") as f:
    f.write(role + "\n")

def opt(name):
    return argv[argv.index(name) + 1] if name in argv else None

rec = {
    "role": role,
    "argv": argv,
    "psk": os.environ.get("VCTL_PSK_HEX"),
    "isatty_in": sys.stdin.isatty(),
    "isatty_out": sys.stdout.isatty(),
}
(log_dir / f"{role}.json").write_text(json.dumps(rec))

die_role = os.environ.get("STUB_DIE_ROLE", "")
if die_role == role:
    sys.exit(3)

signal.signal(signal.SIGTERM, lambda *a: sys.exit(0))

if role == "vctl-server":
    port = int(opt("--port"))
    s = socket.socket()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("127.0.0.1", port))
    s.listen(4)
    while True:
        time.sleep(0.2)
elif role == "vctl-vehicle-agent":
    mode = os.environ.get("STUB_AGENT_MODE", "ready")
    fail_file = os.environ.get("STUB_AGENT_FAIL_UNTIL", "")
    if fail_file:
        cnt_path = __import__("pathlib").Path(fail_file)
        n = int(cnt_path.read_text()) if cnt_path.exists() else 0
        n += 1
        cnt_path.write_text(str(n))
        target = int(os.environ.get("STUB_AGENT_FAIL_COUNT", "1"))
        if n <= target:
            sys.exit(int(os.environ.get("STUB_AGENT_FAIL_RC", "1")))
    if mode != "no_ready":
        print("[physical] startup STOP confirmed", flush=True)
        print("Vehicle state: applied=0 armed=0 mode=0 reason=4 ready=1 faulted=0 known=1 safe_pending=0 throttle=0 steering=0 fence=1", flush=True)
    if os.environ.get("STUB_AGENT_DIE_AFTER_MS"):
        time.sleep(int(os.environ["STUB_AGENT_DIE_AFTER_MS"]) / 1000.0)
        sys.exit(1)
    while True:
        time.sleep(0.2)
elif role == "vctl-controller":
    if "--tui" not in argv:
        sys.exit(2)
    print("STUB_TUI_READY", flush=True)
    if os.environ.get("STUB_CTL_HOLD") == "1":
        while True:
            time.sleep(0.2)
    time.sleep(0.15)
    sys.exit(0)
'''


def _bindable(port):
    with socket.socket() as s:
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            s.bind(("127.0.0.1", port))
            return True
        except OSError:
            return False


def free_port():
    rng = random.Random()
    for _ in range(200):
        p = rng.randrange(20000, 32000)
        if _bindable(p):
            return p
    raise AssertionError("no free port below ephemeral range")


def make_stubs(tmp):
    bindir = Path(tmp) / "bin"
    logdir = Path(tmp) / "stublog"
    bindir.mkdir()
    logdir.mkdir()
    for name in ("vctl-server", "vctl-vehicle-agent", "vctl-controller"):
        p = bindir / name
        p.write_text(STUB)
        p.chmod(0o755)
    return bindir, logdir


def run_in_pty(cmd, env, timeout=15.0, send_after=None):
    master, slave = pty.openpty()
    proc = subprocess.Popen(
        cmd,
        env=env,
        stdin=slave,
        stdout=slave,
        stderr=slave,
        start_new_session=True,
        close_fds=True,
    )
    os.close(slave)
    buf = bytearray()
    sent = False
    end = time.time() + timeout
    try:
        while time.time() < end:
            ready, _, _ = select.select([master], [], [], 0.05)
            if ready:
                try:
                    data = os.read(master, 65536)
                except OSError:
                    data = b""
                if data:
                    buf.extend(data)
            if send_after and not sent:
                trigger, payload = send_after
                if trigger in buf:
                    if callable(payload):
                        payload(proc, master)
                    else:
                        os.write(master, payload)
                    sent = True
            if proc.poll() is not None:
                # drain remaining output
                while True:
                    r, _, _ = select.select([master], [], [], 0.05)
                    if not r:
                        break
                    try:
                        d = os.read(master, 65536)
                    except OSError:
                        break
                    if not d:
                        break
                    buf.extend(d)
                break
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)
            raise AssertionError(f"PTY command timed out; output:\n{buf.decode('utf-8', errors='replace')}")
        return proc.returncode, buf.decode("utf-8", errors="replace")
    finally:
        try:
            os.close(master)
        except OSError:
            pass


def test_stub_normal_ordering_tty_and_secrets():
    with tempfile.TemporaryDirectory() as tmp:
        bindir, logdir = make_stubs(tmp)
        rundir = Path(tmp) / "run"
        srv_port = free_port()
        env = {
            **os.environ,
            "VCTL_BIN_DIR": str(bindir),
            "VCTL_PHYSICAL_DIR": str(rundir),
            "STUB_LOG": str(logdir),
        }
        # 1. --check-only creates no secrets and exits 0.
        chk = subprocess.run(
            ["bash", str(SH_SCRIPT), "--bridge-host", "127.0.0.1", "--bridge-port", "9500",
             "--server-port", str(srv_port), "--check-only"],
            env=env, capture_output=True, text=True, timeout=10,
        )
        assert chk.returncode == 0, chk.stderr
        assert "check-only OK" in chk.stdout
        assert not (rundir / "pairs.tsv").exists()

        # 2. Non-TTY stdin/stdout is refused.
        nontty = subprocess.run(
            ["bash", str(SH_SCRIPT), "--bridge-host", "127.0.0.1", "--bridge-port", "9500",
             "--server-port", str(srv_port)],
            env=env, stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=10,
        )
        assert nontty.returncode != 0 and "TTY" in nontty.stderr

        # 3. Normal run in PTY: order, TTY, no PSK in argv/output, pairs.tsv cleaned up.
        rc, out = run_in_pty(
            ["bash", str(SH_SCRIPT), "--bridge-host", "127.0.0.1", "--bridge-port", "9500",
             "--server-port", str(srv_port)],
            env=env,
        )
        assert rc == 0, out
        assert "MOCK MODE" not in out
        assert "STUB_TUI_READY" in out
        order = (logdir / "order.txt").read_text().splitlines()
        assert order == ["vctl-server", "vctl-vehicle-agent", "vctl-controller"], order
        ctl = json.loads((logdir / "vctl-controller.json").read_text())
        veh = json.loads((logdir / "vctl-vehicle-agent.json").read_text())
        assert ctl["isatty_in"] and ctl["isatty_out"], ctl
        assert re.fullmatch(r"[0-9a-f]{64}", ctl["psk"])
        assert re.fullmatch(r"[0-9a-f]{64}", veh["psk"])
        assert ctl["psk"] != veh["psk"]
        assert ctl["psk"] not in " ".join(ctl["argv"]) + out
        assert veh["psk"] not in " ".join(veh["argv"]) + out
        assert not (rundir / "pairs.tsv").exists()
        assert stat.S_IMODE(rundir.stat().st_mode) == 0o700
        assert not _bindable(srv_port) is False  # server port is free again

        # 4. --mock visibly labeled.
        rc_m, out_m = run_in_pty(
            ["bash", str(SH_SCRIPT), "--bridge-host", "127.0.0.1", "--bridge-port", "9500",
             "--server-port", str(srv_port), "--mock"],
            env=env,
        )
        assert rc_m == 0 and "MOCK MODE" in out_m, out_m


def test_stub_failures_port_lock_and_owned_cleanup():
    with tempfile.TemporaryDirectory() as tmp:
        bindir, logdir = make_stubs(tmp)
        rundir = Path(tmp) / "run"
        env = {
            **os.environ,
            "VCTL_BIN_DIR": str(bindir),
            "VCTL_PHYSICAL_DIR": str(rundir),
            "STUB_LOG": str(logdir),
        }

        # Port conflict refused without killing blocker.
        busy_port = free_port()
        with socket.socket() as blocker:
            blocker.bind(("127.0.0.1", busy_port))
            blocker.listen(1)
            rc, out = run_in_pty(
                ["bash", str(SH_SCRIPT), "--bridge-host", "127.0.0.1", "--server-port", str(busy_port)],
                env=env,
            )
            assert rc != 0 and "already in use" in out, out
            assert blocker.fileno() >= 0

        # Early exit of server and agent + readiness timeout.
        for extra_env, expected in [
            ({"STUB_DIE_ROLE": "vctl-server"}, "vctl-server"),
            ({"STUB_DIE_ROLE": "vctl-vehicle-agent"}, "vctl-vehicle-agent"),
            ({"STUB_AGENT_MODE": "no_ready"}, "timed out"),
        ]:
            srv_port = free_port()
            rc, out = run_in_pty(
                ["bash", str(SH_SCRIPT), "--bridge-host", "127.0.0.1", "--server-port", str(srv_port),
                 "--startup-timeout", "1"],
                env={**env, **extra_env},
            )
            assert rc != 0 and expected in out, (extra_env, rc, out)
            assert not (rundir / "pairs.tsv").exists()
            time.sleep(0.2)
            assert _bindable(srv_port), f"port {srv_port} leaked after failure"

        # Owned-process-only cleanup on SIGTERM, and concurrent lock refusal.
        sibling = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(30)"])
        try:
            srv_port = free_port()

            def on_tui(proc, _master):
                # Verify concurrent invocation is refused while running.
                dup = subprocess.run(
                    ["bash", str(SH_SCRIPT), "--bridge-host", "127.0.0.1", "--server-port", str(free_port()), "--check-only"],
                    env=env, capture_output=True, text=True, timeout=5,
                )
                assert dup.returncode != 0 and "already running" in dup.stderr, dup.stderr
                os.kill(proc.pid, signal.SIGTERM)

            rc, out = run_in_pty(
                ["bash", str(SH_SCRIPT), "--bridge-host", "127.0.0.1", "--server-port", str(srv_port)],
                env={**env, "STUB_CTL_HOLD": "1"},
                send_after=(b"STUB_TUI_READY", on_tui),
            )
            assert rc != 0
            assert "cut motor power" in out.lower()
            assert sibling.poll() is None, "unrelated sibling process was killed!"
            assert _bindable(srv_port), "server port still occupied after SIGTERM"
            assert not (rundir / "pairs.tsv").exists()
        finally:
            sibling.terminate()
            sibling.wait(timeout=5)


def test_real_binaries_mock_pty_e2e():
    """Run real vctl-physical.sh --mock with real Server, Physical Agent, Controller --tui, and Bridge --mock."""
    bins = [ROOT / "build" / "bin" / n for n in ("vctl-server", "vctl-vehicle-agent", "vctl-controller")]
    if not all(b.is_file() for b in bins):
        raise AssertionError("build/bin/vctl-* missing; run make all before test-physical-launcher")

    bridge_port = free_port()
    srv_port = free_port()
    with tempfile.TemporaryDirectory() as tmp:
        bridge_log = Path(tmp) / "bridge.log"
        with open(bridge_log, "wb") as blog:
            bridge = subprocess.Popen(
                [sys.executable, "-u", str(ROOT / "bridge" / "vctl_ble_bridge.py"),
                 "--mock", "--mock-ack-ms", "40", "--listen-host", "127.0.0.1",
                 "--listen-port", str(bridge_port), "--log-level", "DEBUG"],
                stdin=subprocess.DEVNULL, stdout=blog, stderr=blog,
            )
        try:
            deadline = time.time() + 5.0
            while time.time() < deadline:
                if "listening on 127.0.0.1" in bridge_log.read_text(errors="replace"):
                    break
                time.sleep(0.05)
            else:
                raise AssertionError("mock bridge did not start listening")

            rundir = Path(tmp) / "run"
            env = {**os.environ, "VCTL_PHYSICAL_DIR": str(rundir), "TERM": "xterm-256color"}
            rc, out = run_in_pty(
                ["bash", str(SH_SCRIPT), "--bridge-host", "127.0.0.1",
                 "--bridge-port", str(bridge_port), "--server-port", str(srv_port), "--mock"],
                env=env,
                timeout=20.0,
                send_after=(b"VEHICLE AGENT   : ONLINE", b"q"),
            )
            assert rc == 0, out
            assert "MOCK MODE" in out
            assert "VCTL - PHYSICAL VEHICLE" in out
            assert not (rundir / "pairs.tsv").exists()
            assert _bindable(srv_port)
        finally:
            bridge.terminate()
            bridge.wait(timeout=5)


def test_stub_startup_retry_exhaustion_and_no_respawn_on_quit():
    with tempfile.TemporaryDirectory() as tmp:
        bindir, logdir = make_stubs(tmp)
        rundir = Path(tmp) / "run"
        base_env = {
            **os.environ,
            "VCTL_BIN_DIR": str(bindir),
            "VCTL_PHYSICAL_DIR": str(rundir),
            "STUB_LOG": str(logdir),
            "VCTL_AGENT_STARTUP_RETRIES": "3",
            "VCTL_AGENT_BACKOFF_MS": "50",
        }
        # 1. Transient startup failure (rc=1 once, then ready on attempt 2) succeeds.
        srv_port = free_port()
        fail_state = Path(tmp) / "startup_fail_count"
        rc, out = run_in_pty(
            ["bash", str(SH_SCRIPT), "--bridge-host", "127.0.0.1", "--server-port", str(srv_port)],
            env={**base_env, "STUB_AGENT_FAIL_UNTIL": str(fail_state), "STUB_AGENT_FAIL_COUNT": "1"},
        )
        assert rc == 0, out
        assert int(fail_state.read_text()) == 2
        assert "STUB_TUI_READY" in out
        assert not (rundir / "pairs.tsv").exists()
        assert _bindable(srv_port)

        # 2. Exhausted startup retries (all 3 fail with rc=1) fail closed and release port/secrets.
        srv_port = free_port()
        fail_state2 = Path(tmp) / "startup_fail_exhaust"
        rc, out = run_in_pty(
            ["bash", str(SH_SCRIPT), "--bridge-host", "127.0.0.1", "--server-port", str(srv_port)],
            env={**base_env, "STUB_AGENT_FAIL_UNTIL": str(fail_state2), "STUB_AGENT_FAIL_COUNT": "99"},
        )
        assert rc != 0 and "vctl-vehicle-agent" in out, out
        assert int(fail_state2.read_text()) == 3
        assert not (rundir / "pairs.tsv").exists()
        assert _bindable(srv_port)

        # 3. Controller exit during recovery backoff prevents respawning and cleans up.
        srv_port = free_port()
        fail_state3 = Path(tmp) / "runtime_fail_count"

        def kill_ctl_during_backoff(proc, _master):
            time.sleep(0.25)
            pids_text = (rundir / "pids").read_text()
            ctl_pid = next(int(l.split()[0]) for l in pids_text.splitlines() if l.split()[1] == "controller")
            os.kill(ctl_pid, signal.SIGTERM)

        rc, out = run_in_pty(
            ["bash", str(SH_SCRIPT), "--bridge-host", "127.0.0.1", "--server-port", str(srv_port)],
            env={
                **base_env,
                "VCTL_AGENT_BACKOFF_MS": "600",
                "STUB_CTL_HOLD": "1",
                "STUB_AGENT_DIE_AFTER_MS": "100",
                "STUB_AGENT_FAIL_UNTIL": str(fail_state3),
                "STUB_AGENT_FAIL_COUNT": "0",
            },
            send_after=(b"STUB_TUI_READY", kill_ctl_during_backoff),
        )
        assert rc == 0, out
        assert int(fail_state3.read_text()) == 1, "agent respawned during/after controller shutdown!"
        assert not (rundir / "pairs.tsv").exists()
        assert _bindable(srv_port)


def test_real_binaries_agent_recovery_safe_locked():
    """Kill real vctl-vehicle-agent mid-session; verify supervisor recovers it SAFE_LOCKED without restarting Server/TUI."""
    bins = [ROOT / "build" / "bin" / n for n in ("vctl-server", "vctl-vehicle-agent", "vctl-controller")]
    if not all(b.is_file() for b in bins):
        raise AssertionError("build/bin/vctl-* missing; run make all before test-physical-launcher")

    bridge_port = free_port()
    srv_port = free_port()
    with tempfile.TemporaryDirectory() as tmp:
        bridge_log = Path(tmp) / "bridge.log"
        with open(bridge_log, "wb") as blog:
            bridge = subprocess.Popen(
                [sys.executable, "-u", str(ROOT / "bridge" / "vctl_ble_bridge.py"),
                 "--mock", "--mock-ack-ms", "40", "--listen-host", "127.0.0.1",
                 "--listen-port", str(bridge_port), "--log-level", "DEBUG"],
                stdin=subprocess.DEVNULL, stdout=blog, stderr=blog,
            )
        try:
            deadline = time.time() + 5.0
            while time.time() < deadline:
                if "listening on 127.0.0.1" in bridge_log.read_text(errors="replace"):
                    break
                time.sleep(0.05)
            else:
                raise AssertionError("mock bridge did not start listening")

            rundir = Path(tmp) / "run"
            env = {
                **os.environ,
                "VCTL_PHYSICAL_DIR": str(rundir),
                "TERM": "xterm-256color",
                "VCTL_AGENT_BACKOFF_MS": "200",
            }
            state = {"killed": False, "old_agent": None, "server": None, "ctl": None, "new_agent": None}

            def on_online(_proc, master):
                if not state["killed"]:
                    lines = (rundir / "pids").read_text().splitlines()
                    roles = {l.split()[1]: int(l.split()[0]) for l in lines}
                    state["server"] = roles["server"]
                    state["ctl"] = roles["controller"]
                    state["old_agent"] = roles["agent"]
                    state["killed"] = True
                    os.kill(state["old_agent"], signal.SIGKILL)
                    # Wait for supervisor to respawn a new agent and confirm startup STOP.
                    end = time.time() + 10.0
                    while time.time() < end:
                        cur_lines = (rundir / "pids").read_text().splitlines()
                        agents = [int(l.split()[0]) for l in cur_lines if l.split()[1] == "agent"]
                        if len(agents) >= 2:
                            sup_logs = list((rundir / "logs").glob("*/supervisor.log"))
                            if sup_logs and "recovered agent ready" in sup_logs[0].read_text(errors="replace"):
                                state["new_agent"] = agents[-1]
                                break
                        time.sleep(0.05)
                    assert state["new_agent"] is not None, "supervisor did not recover agent"
                    # Give Controller TUI a moment to process PEER_STATUS ONLINE, then quit cleanly.
                    time.sleep(0.3)
                    os.write(master, b"q")

            rc, out = run_in_pty(
                ["bash", str(SH_SCRIPT), "--bridge-host", "127.0.0.1",
                 "--bridge-port", str(bridge_port), "--server-port", str(srv_port), "--mock"],
                env=env,
                timeout=25.0,
                send_after=(b"VEHICLE AGENT   : ONLINE", on_online),
            )
            assert rc == 0, out
            assert state["killed"] and state["new_agent"] != state["old_agent"]
            # Server and Controller stayed the same processes; no automatic ARM/DRIVE happened.
            blog_text = bridge_log.read_text(errors="replace")
            assert "exchange op=1" not in blog_text and "exchange op=2" not in blog_text, blog_text
            assert not (rundir / "pairs.tsv").exists()
            assert _bindable(srv_port)
        finally:
            bridge.terminate()
            bridge.wait(timeout=5)


def test_ps1_and_config_template():
    cfg = json.loads(CFG_TEMPLATE.read_text(encoding="utf-8"))
    for key in ("sshHost", "remoteRepo", "serverPort", "bridgePort", "bleDevice", "windowsBridgeIp", "vmPrivateIp"):
        assert key in cfg, f"missing {key} in config template"
    assert cfg["bleDevice"] == "IT4062-CAR"
    assert cfg["serverPort"] == 9001
    assert cfg["bridgePort"] == 9500
    assert cfg["windowsBridgeIp"] == "" and cfg["vmPrivateIp"] == ""

    ps1 = PS1_SCRIPT.read_text(encoding="utf-8")
    # PowerShell 5.1 compatibility & safety hygiene checks
    assert "??" not in ps1, "PS7-only null-coalescing ?? used"
    assert "?." not in ps1, "PS7-only null-conditional ?. used"
    assert "-AsHashtable" not in ps1, "PS6+-only -AsHashtable used"
    assert "pkill" not in ps1 and "killall" not in ps1
    assert "IT4062-CAR" in ps1 and "IT4062-BENCH" in ps1
    assert "vctl-physical.sh" in ps1 and "vctl_ble_bridge.py" in ps1
    assert "'\\\\''" not in ps1, "double-escaped backslash in single-quote replacement"
    assert "$ErrorActionPreference = 'Continue'" in ps1
    assert "teardown STOP not confirmed" in ps1
    assert "motor_calibration.h" in ps1 and "shutdown_sync" in ps1


if __name__ == "__main__":
    test_ps1_and_config_template()
    test_stub_normal_ordering_tty_and_secrets()
    test_stub_failures_port_lock_and_owned_cleanup()
    test_stub_startup_retry_exhaustion_and_no_respawn_on_quit()
    test_real_binaries_mock_pty_e2e()
    test_real_binaries_agent_recovery_safe_locked()
    print("PASS test_physical_launcher (stubs + real-binaries PTY mock + recovery + PS5.1/config checks)")
