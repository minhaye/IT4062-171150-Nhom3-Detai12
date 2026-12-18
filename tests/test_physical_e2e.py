#!/usr/bin/env python3
"""P12: REAL vctl-server + REAL vctl-vehicle-agent (--backend physical) + REAL vctl-controller + the REAL bridge
process in --mock mode (simulated BLE device). Everything talks over real loopback TCP.

This is NOT a vehicle or Bluetooth test: nothing can move. It shows that the production Controller -> Server ->
Agent -> PhysicalBackend -> bridge path carries exact mixed duties to the (mock) device, reports accepted axes
back as telemetry, STOP disarms the device, and neither a STOP nor a lost bridge ever re-arms or replays motion.

The physical Agent joins the Server only after the startup STOP confirms. A running Controller sees the Vehicle
offline during delayed startup. The bounded runtime grace allows confirmed STOP to cross telemetry ticks, with
no output sample inferred while awaiting confirmation.

Run: python3 tests/test_physical_e2e.py build/bin/vctl-server build/bin/vctl-vehicle-agent \
         build/bin/vctl-controller bridge/vctl_ble_bridge.py
"""
import json
import os
from pathlib import Path
import re
import secrets
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

SERVER, AGENT, CONTROLLER, BRIDGE = sys.argv[1:5]
TOKEN = secrets.token_hex(16)
ACK_MS = os.environ.get("PHYSICAL_E2E_ACK_MS", "160")
EXCHANGE = re.compile(r"exchange op=(\d+) id=(\d+) left=(-?\d+) right=(-?\d+) armed=(\d)")


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def wait_until(pred, what, timeout=10.0, step=0.05):
    end, last = time.time() + timeout, None
    while time.time() < end:
        try:
            last = pred()
            if last:
                return last
        except Exception as e:  # noqa: BLE001 - dev test: surface the last observation
            last = repr(e)
        time.sleep(step)
    raise AssertionError(f"timeout waiting for {what}; last={last}")


class Stack:
    def __init__(self, directory, start_stack=True):
        self.dir, self.procs, self.runs = directory, [], {"bridge": 0, "agent": 0, "controller": 0, "server": 0}
        self.keys = [secrets.token_hex(32), secrets.token_hex(32)]
        self.pairs = os.path.join(directory, "pairs.tsv")
        fd = os.open(self.pairs, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        with os.fdopen(fd, "w") as f:
            f.write(f"pair_01\tctl_01\t{self.keys[0]}\tveh_01\t{self.keys[1]}\n")
        self.srv_port, self.bridge_port, self.drive_port = free_port(), free_port(), free_port()
        if not start_stack:
            return
        try:
            self.start_server()
            self.start_bridge()
            self.start_agent()
            self.wait_backend_ready()
            self.start_controller()
        except BaseException:
            self.close()
            raise

    def start_server(self):
        self.server = self.spawn(self._run_name("server"),
                                 [SERVER, "--listen", "127.0.0.1", "--port", str(self.srv_port),
                                  "--pairs-file", self.pairs], {})
        wait_until(lambda: self._listening(self.srv_port), "server listening")

    @staticmethod
    def _listening(port):
        try:
            socket.create_connection(("127.0.0.1", port), timeout=0.3).close()
            return True
        except OSError:
            return False

    def spawn(self, name, argv, env):
        with open(os.path.join(self.dir, name + ".log"), "wb") as log:
            p = subprocess.Popen(argv, env={**os.environ, **env}, stdin=subprocess.DEVNULL, stdout=log, stderr=log)
        self.procs.append((name, p))
        return p

    def _run_name(self, kind):
        self.runs[kind] += 1
        return f"{kind}{self.runs[kind]}"

    def start_bridge(self, start_ms=0, ack_ms=ACK_MS):
        name = self._run_name("bridge")
        self.bridge = self.spawn(name, [sys.executable, "-u", BRIDGE, "--mock", "--mock-ack-ms", str(ack_ms),
                                        "--mock-start-ms", str(start_ms),
                                        "--listen-port", str(self.bridge_port), "--log-level", "DEBUG"], {})
        self.bridge_log = os.path.join(self.dir, name + ".log")
        # Wait for the banner, never connect to the port: the bridge accepts exactly one client.
        wait_until(lambda: "listening on" in open(self.bridge_log, errors="replace").read(), "bridge listening")

    def stop_bridge(self):
        self.bridge.terminate()
        self.bridge.wait(timeout=5)

    def start_agent(self):
        self.ready_mark = len(self.exchanges())            # only exchanges after this point prove readiness
        self.agent = self.spawn(self._run_name("agent"),
                                [AGENT, "--host", "127.0.0.1", "--port", str(self.srv_port), "--id", "veh_01",
                                 "--backend", "physical", "--bridge-host", "127.0.0.1",
                                 "--bridge-port", str(self.bridge_port), "--reconnect-ms", "200"],
                                {"VCTL_PSK_HEX": self.keys[1]})

    def wait_backend_ready(self):
        """A positive TCP request ID marks the Agent's STOP, after the internal BLE startup STOP."""
        wait_until(lambda: any(op == 3 and ident > 0 and armed == 0
                               for op, ident, _, _, armed in self.exchanges()[self.ready_mark:]),
                   "backend SAFE fence confirmed")
        time.sleep(0.1)

    def start_controller(self):
        self.controller = self.spawn(self._run_name("controller"),
                                     [CONTROLLER, "--host", "127.0.0.1", "--port", str(self.srv_port), "--id", "ctl_01",
                                      "--drive-port", str(self.drive_port)],
                                     {"VCTL_PSK_HEX": self.keys[0], "VCTL_DRIVE_TOKEN": TOKEN})
        wait_until(lambda: self.status().get("conn") == "authenticated", "controller authenticated")

    def stop_controller(self):
        self.controller.terminate()
        self.controller.wait(timeout=5)

    def exchanges(self):
        """(op, id, left, right, armed) of every device-acknowledged exchange of the current bridge run."""
        with open(self.bridge_log, errors="replace") as f:
            return [tuple(int(x) for x in m.groups()) for m in map(EXCHANGE.search, f) if m]

    def close(self):
        for _, p in self.procs:
            if p.poll() is None:
                p.terminate()
        for _, p in self.procs:
            try:
                p.wait(timeout=5)
            except subprocess.TimeoutExpired:
                p.kill()
                p.wait(timeout=2)

    def api(self, path, body=None):
        req = urllib.request.Request(f"http://127.0.0.1:{self.drive_port}{path}", method="GET" if body is None else "POST",
                                     data=None if body is None else json.dumps(body).encode(),
                                     headers={"X-VCTL-Token": TOKEN, "Content-Type": "application/json"})
        try:
            with urllib.request.urlopen(req, timeout=2) as r:
                return r.status, json.loads(r.read())
        except urllib.error.HTTPError as e:
            return e.code, json.loads(e.read() or b"{}")

    def status(self):
        return self.api("/api/status")[1]

    def wait(self, pred, what, timeout=10.0):
        return wait_until(lambda: (lambda s: s if pred(s) else None)(self.status()), what, timeout)

    def drive_for(self, seconds, throttle, steering=0):
        end = time.time() + seconds
        while time.time() < end:
            epoch = self.status().get("epoch")
            self.api("/api/drive", {"action": "set", "throttle": throttle, "steering": steering,
                                    "epoch": epoch, "source": "manual"})
            time.sleep(0.05)

    def arm(self, attempts=20):
        """Deliberate UNSTOP, retried while the backend is not yet ready (NOT_READY is a legitimate refusal)."""
        self.wait(lambda s: s.get("conn") == "authenticated" and s.get("peer") == "online", "authenticated + online")
        for _ in range(attempts):
            self.api("/api/drive", {"action": "unstop", "epoch": self.status()["epoch"]})
            end = time.time() + 1.0
            while time.time() < end:
                if self.status().get("op") in ("armed_wait_input", "publishing"):
                    return
                time.sleep(0.05)
        raise AssertionError(f"never armed: {self.status()}")


def safe(s):
    vs = s.get("vehicle_status", {})
    return bool(vs.get("valid") and vs["control_mode"] == 0)


def controlled(s, throttle=None):
    vs, t = s.get("vehicle_status", {}), s.get("telemetry", {})
    return bool(vs.get("valid") and vs["control_mode"] == 1 and t.get("valid") and
                (throttle is None or t["applied_throttle"] == throttle))


def test_slow_startup_fence(d):
    st = Stack(d, start_stack=False)
    try:
        st.start_server()
        st.start_controller()
        st.start_bridge(start_ms=4500)
        st.start_agent()
        wait_until(lambda: "BLE startup beginning" in Path(st.bridge_log).read_text(), "BLE startup began")
        for delay in (1.6, 1.55):
            time.sleep(delay)
            state = st.status()
            assert st.agent.poll() is None and state.get("peer") != "online", state
            assert not safe(state) and not state.get("telemetry", {}).get("valid"), state
            assert not st.exchanges(), st.exchanges()
        st.wait_backend_ready()
        st.wait(lambda state: safe(state) and state.get("telemetry", {}).get("valid"), "confirmed neutral telemetry")
        assert {e[0] for e in st.exchanges()} == {3}, st.exchanges()
        st.arm()
        st.drive_for(0.8, 100)
        st.wait(lambda state: controlled(state, 100), "fresh full duty")
        assert (2, 255, 255) in [(op, left, right) for op, _, left, right, _ in st.exchanges()]
        st.api("/api/drive", {"action": "stop"})
        st.wait(lambda state: safe(state) and state["telemetry"].get("applied_throttle") == 0, "neutral after STOP")
        assert st.agent.poll() is None
    finally:
        st.close()


def test_failed_startup_fence(d):
    st = Stack(d, start_stack=False)
    try:
        st.start_server()
        st.start_controller()
        st.start_bridge(ack_ms=400)   # startup STOP ACK misses the real BLE adapter's 350 ms cap
        st.start_agent()
        assert st.agent.wait(timeout=6) == 1
        state = st.status()
        assert state.get("peer") != "online" and not safe(state), state
        assert not state.get("telemetry", {}).get("valid") and not st.exchanges()
        assert "phase=startup STOP ACK" in Path(st.bridge_log).read_text()
        st.stop_bridge()
        st.start_bridge()
        st.start_agent()
        st.wait_backend_ready()
        st.wait(lambda state: safe(state) and state.get("telemetry", {}).get("valid"), "recovered neutral")
        assert {e[0] for e in st.exchanges()} == {3}, st.exchanges()
    finally:
        st.close()


def test_exact_duties_telemetry_stop_and_rearm(d):
    st = Stack(d)
    try:
        st.wait(lambda s: s.get("conn") == "authenticated" and s.get("peer") == "online", "online")
        time.sleep(0.5)
        # No motion and no ARM/DRIVE before a deliberate UNSTOP: only SAFE fences (STOP) reached the device.
        assert {e[0] for e in st.exchanges()} <= {3}, st.exchanges()
        code, _ = st.api("/api/drive", {"action": "set", "throttle": 60, "steering": 0,
                                        "epoch": st.status()["epoch"], "source": "manual"})
        assert code == 409, code
        assert {e[0] for e in st.exchanges()} <= {3}, st.exchanges()

        st.arm()
        st.drive_for(1.0, 60)
        s = st.wait(lambda s: controlled(s, 60), "CONTROLLED with accepted throttle 60 in telemetry")
        assert s["telemetry"]["applied_steering"] == 0, s
        st.drive_for(0.8, 0, 50)
        st.wait(lambda s: controlled(s) and s["telemetry"]["applied_steering"] == 50, "accepted steering 50")
        st.drive_for(0.6, 0, -50)

        first = st.exchanges()
        ops = [e[0] for e in first]
        assert ops.count(1) == 1 and ops.index(2) > ops.index(1), ops   # exactly one ARM, before the first DRIVE
        drives = {(e[2], e[3]) for e in first if e[0] == 2}
        assert (153, 153) in drives, drives                              # throttle 60 -> 153/153 exactly
        assert (127, -127) in drives and (-127, 127) in drives, drives   # steering +-50 (127.5 ties toward zero)
        assert all(e[4] == 1 for e in first if e[0] in (1, 2)), first    # device reported armed for ARM/DRIVE

        # STOP must preserve the original Agent and confirm a real zero setpoint.
        epoch = st.status()["epoch"]
        code, body = st.api("/api/drive", {"action": "stop"})
        assert code == 200, (code, body)
        st.wait(lambda s: s.get("op") == "stopped", "Controller locally STOPPED")
        wait_until(lambda: st.exchanges()[-1][0] == 3 and st.exchanges()[-1][4] == 0, "device disarmed", 3.0)
        time.sleep(0.5)
        assert st.agent.poll() is None, "healthy STOP unexpectedly retired the Agent"
        st.wait(lambda s: safe(s) and s["telemetry"].get("valid") and
                s["telemetry"]["applied_throttle"] == s["telemetry"]["applied_steering"] == 0, "confirmed neutral telemetry")
        after_stop = st.exchanges()
        n = len(after_stop)

        # No resurrection: a late set is refused, nothing new reaches the device, a new UNSTOP is required.
        code, _ = st.api("/api/drive", {"action": "set", "throttle": 60, "steering": 0,
                                        "epoch": epoch, "source": "manual"})
        time.sleep(0.5)
        assert code == 409, code
        assert not [e for e in st.exchanges()[n:] if e[0] in (1, 2)], st.exchanges()[n:]   # no ARM, no DRIVE
        m = len(st.exchanges())

        # Re-arm: fresh ARM then DRIVE again (no replay of the earlier command).
        st.arm()
        st.drive_for(0.8, 40)
        st.wait(lambda s: controlled(s, 40), "CONTROLLED again with throttle 40")
        ops2 = [e[0] for e in st.exchanges()[m:]]
        assert ops2.count(1) == 1 and ops2.index(1) < ops2.index(2), ops2
        assert {(e[2], e[3]) for e in st.exchanges()[m:] if e[0] == 2} == {(102, 102)}, st.exchanges()[m:]
    finally:
        st.close()


def test_bridge_loss_fails_closed_and_never_resumes(d):
    st = Stack(d)
    try:
        st.arm()
        st.drive_for(0.8, 50)
        st.wait(lambda s: controlled(s, 50), "CONTROLLED")
        st.stop_bridge()                                    # the device link is lost mid-drive
        # An actual device-link fault never gets the pending-SAFE grace.
        assert wait_until(lambda: st.agent.poll() is not None, "Agent fails closed after bridge loss", 8.0) == 1
        wait_until(lambda: st.status().get("peer") == "offline", "peer offline")
        st.stop_controller()
        st.start_bridge()                                   # brand-new bridge process: disarmed session
        st.start_agent()                                    # operator restarts the Agent
        st.wait_backend_ready()
        st.start_controller()
        st.wait(lambda s: s.get("peer") == "online", "online again")
        time.sleep(1.0)
        assert {e[0] for e in st.exchanges()} <= {3}, st.exchanges()   # only STOP fences: no ARM, no replayed DRIVE
        assert st.status()["op"] == "stopped", st.status()
        st.arm()                                            # an explicit new UNSTOP is required
        st.drive_for(0.8, 30)
        st.wait(lambda s: controlled(s, 30), "CONTROLLED after explicit re-arm")
        ops = [e[0] for e in st.exchanges()]
        assert ops.index(1) < ops.index(2), ops
        assert {(e[2], e[3]) for e in st.exchanges() if e[0] == 2} == {(76, 76)}, st.exchanges()   # only the new command
    finally:
        st.close()


def test_process_loss(d, victim):
    st = Stack(d)
    try:
        st.arm()
        st.drive_for(0.8, 55)
        st.wait(lambda status: controlled(status, 55), "pre-loss accepted motion")
        before = len(st.exchanges())
        proc = getattr(st, victim)
        proc.kill()
        assert proc.wait(timeout=5) < 0

        if victim == "agent":
            wait_until(lambda: "client closed the connection" in Path(st.bridge_log).read_text(),
                       "bridge sees Agent EOF")
            st.wait(lambda status: status.get("peer") == "offline", "Controller observes Agent offline")
            # Closing TCP cancels an uncertain in-flight BLE command. Teardown STOP
            # can be best effort, so verify a fresh confirmed STOP after restart.
            st.stop_controller()
            no_replay_mark = len(st.exchanges())
            st.start_agent()
            st.wait_backend_ready()
            st.start_controller()
        else:
            wait_until(lambda: any(e[0] == 3 and e[4] == 0 for e in st.exchanges()[before:]),
                       "device confirmed disarmed on peer/transport loss")
            assert st.agent.poll() is None, "healthy Agent failed on normal loss fence"
            no_replay_mark = len(st.exchanges())
            if victim == "server":
                st.stop_controller()
                st.start_server()
            st.start_controller()

        st.wait(lambda status: status.get("peer") == "online" and status.get("op") == "stopped",
                "reconnected stack stays locked")
        time.sleep(0.5)
        assert all(e[0] == 3 for e in st.exchanges()[no_replay_mark:]), st.exchanges()[no_replay_mark:]
        st.arm()
        st.drive_for(0.8, 35)
        st.wait(lambda status: controlled(status, 35), "fresh direction accepted after rearm")
    finally:
        st.close()


def main():
    cases = [(test_slow_startup_fence, ()), (test_failed_startup_fence, ())]
    cases += [(test_exact_duties_telemetry_stop_and_rearm, ()), (test_bridge_loss_fails_closed_and_never_resumes, ())]
    cases += [(test_process_loss, (victim,)) for victim in ("controller", "agent", "server")]
    logs = os.environ.get("PHYSICAL_E2E_LOGS")
    for test, args in cases:
        label = "-".join((test.__name__, *args))
        if logs:
            directory = Path(logs) / label
            directory.mkdir(parents=True, mode=0o700)
            try:
                test(directory, *args)
            finally:
                (directory / "pairs.tsv").unlink(missing_ok=True)
        else:
            with tempfile.TemporaryDirectory(prefix="vctl-p12-") as d:
                test(d, *args)
        print(f"PASS {label} (mock bridge; no BLE, no vehicle)")


if __name__ == "__main__":
    main()
