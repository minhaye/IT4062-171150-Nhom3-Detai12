#!/usr/bin/env python3
"""Loopback qualification with production Server, Controller and Agent.

HTTP/SSE are the operator and read-only observer, respectively. No mock VCTL
peer, desktop/browser, LAN, or hardware is involved. Run from the repo root:
  python3 tests/test_production_integration.py logical|headless|keys|three|sixteen
"""
import contextlib
import http.client
import json
import os
from pathlib import Path
import secrets
import signal
import socket
import statistics
import subprocess
import sys
import tempfile
import time


LOOPBACK = "127.0.0.1"
BIN = Path("build/bin").resolve()


def wait(probe, label, seconds=4):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if result := probe():
            return result
        time.sleep(0.025)
    raise AssertionError(f"timeout: {label}")


def reserve_ports(count):
    with contextlib.ExitStack() as resources:
        sockets = [resources.enter_context(socket.socket()) for _ in range(count)]
        for sock in sockets:
            sock.bind((LOOPBACK, 0))
        return [sock.getsockname()[1] for sock in sockets]


class Fleet:
    def __init__(self, directory, count, backend, viewer, fleet_world=False):
        ports = iter(reserve_ports(1 + 2 * count))
        self.port = next(ports)
        self.token = secrets.token_urlsafe(24)
        self.fleet_world = fleet_world
        self.children = []
        self.pairs = [Pair(self, i, next(ports), next(ports) if viewer else None, backend)
                      for i in range(count)]
        self.config = Path(directory) / "pairs.tsv"
        fd = os.open(self.config, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        with os.fdopen(fd, "w") as config:
            for pair in self.pairs:
                config.write(f"p{pair.i}\tc{pair.i}\t{pair.keys[0]}\tv{pair.i}\t{pair.keys[1]}\n")

    def spawn(self, binary, args, additions=None, trace=False):
        env = {key: value for key, value in os.environ.items() if not key.startswith("VCTL_")}
        env.update(additions or {})
        process = subprocess.Popen([BIN / binary, *args], env=env, stdout=subprocess.DEVNULL,
                                   stdin=subprocess.DEVNULL,
                                   stderr=subprocess.PIPE if trace else subprocess.DEVNULL)
        self.children.append(process)
        if trace:
            os.set_blocking(process.stderr.fileno(), False)
        return process

    def start(self):
        self.server = self.spawn("vctl-server", ["--listen", LOOPBACK, "--port", str(self.port),
                                                "--pairs-file", str(self.config)])
        def listening():
            assert self.server.poll() is None, "run-owned Server exited"
            with socket.socket() as probe:
                probe.settimeout(0.2)
                return probe.connect_ex((LOOPBACK, self.port)) == 0
        wait(listening, "server listening")
        for pair in self.pairs:
            pair.start_agent()
            pair.start_controller()
        for pair in self.pairs:
            pair.ready()

    def close(self):
        for process in reversed(self.children):
            if process.poll() is None:
                try:
                    process.send_signal(signal.SIGCONT)
                except OSError:
                    pass
                process.terminate()
        end = time.monotonic() + 4
        for process in self.children:
            try:
                process.wait(timeout=max(0, end - time.monotonic()))
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=2)
            if process.stderr:
                process.stderr.close()
        self.config.unlink()
        assert not self.config.exists() and all(p.poll() is not None for p in self.children)
        print(f"cleanup reaped={len(self.children)} credential_file_removed=yes", flush=True)

    def sample_resources(self):
        count = rss = descriptors = 0
        for process in self.children:
            if process.poll() is not None:
                continue
            proc = Path("/proc") / str(process.pid)
            fields = (proc / "status").read_text().splitlines()
            rss += int(next(line for line in fields if line.startswith("VmRSS:")).split()[1])
            descriptors += len(list((proc / "fd").iterdir()))
            count += 1
        server_port = str(self.port)
        proc_tcp = Path("/proc/net/tcp").read_text().splitlines()[1:]
        endpoints = sum(line.split()[3] == "01" and
                        line.split()[2].split(":")[1] == f"{self.port:04X}" for line in proc_tcp)
        print(f"processes={count} established_client_sessions={endpoints} rss_sum_kib={rss} fd_sum={descriptors}",
              flush=True)
        assert count == 2 * len(self.pairs) + 1 and endpoints == 2 * len(self.pairs)
        ss = subprocess.run(["ss", "-Htn", "state", "established", "sport", "=", ":" + server_port],
                            check=True, text=True, capture_output=True, timeout=3)
        assert len(ss.stdout.splitlines()) == endpoints, (len(ss.stdout.splitlines()), endpoints)
        print(f"ss_server_established={endpoints}", flush=True)


class Pair:
    def __init__(self, fleet, index, drive, visualizer, backend):
        self.fleet, self.i, self.drive, self.visualizer = fleet, index, drive, visualizer
        self.backend = backend
        self.keys = [secrets.token_hex(32), secrets.token_hex(32)]
        self.agent_trace = bytearray()
        self.address = ["--host", LOOPBACK, "--port", str(fleet.port)]

    def start_agent(self):
        env = {"VCTL_PSK_HEX": self.keys[1]}
        if self.backend == "spatial":
            env.update(VCTL_OPEN_ARENA="1", VCTL_SPAWN_INDEX=str(self.i))
            if self.fleet.fleet_world:
                env["VCTL_FLEET_WORLD"] = "1"
        if self.visualizer is not None:
            env["VCTL_VISUALIZER_PORT"] = str(self.visualizer)
        self.agent = self.fleet.spawn("vctl-vehicle-agent", [
            *self.address, "--id", f"v{self.i}", "--backend", self.backend, "--reconnect-ms", "150",
        ], env, trace=True)
        self.agent_trace.clear()

    def start_controller(self):
        self.controller = self.fleet.spawn("vctl-controller", [
            *self.address, "--id", f"c{self.i}", "--drive-port", str(self.drive),
        ], {"VCTL_PSK_HEX": self.keys[0], "VCTL_DRIVE_TOKEN": self.fleet.token})

    def request(self, action=None, **fields):
        conn = http.client.HTTPConnection(LOOPBACK, self.drive, timeout=0.7)
        try:
            if action is None:
                conn.request("GET", "/api/status", headers={"X-VCTL-Token": self.fleet.token})
            else:
                conn.request("POST", "/api/drive", json.dumps({"action": action, **fields}),
                             {"X-VCTL-Token": self.fleet.token, "Content-Type": "application/json"})
            response = conn.getresponse()
            return response.status, json.loads(response.read())
        finally:
            conn.close()

    def status(self):
        if self.controller.poll() is not None:
            raise AssertionError(f"Controller {self.i} exited: {self.controller.returncode}")
        try:
            code, status = self.request()
            if code == 200:
                return status
        except (OSError, http.client.HTTPException):
            pass
        return {}

    def ready(self):
        def probe():
            s = self.status()
            return s if (s.get("conn"), s.get("peer")) == ("authenticated", "online") else None
        return wait(probe, f"authenticated/online pair {self.i}", 8)

    def arm(self, action="unstop"):
        status = self.ready()
        assert status["op"] == "stopped" and not status["stop_pending"], status
        before = time.monotonic()
        code, _ = self.request(action, epoch=status["epoch"])
        assert code == 202, (self.i, code)
        armed = wait(lambda: (s := self.status()).get("op") == "armed_wait_input" and s,
                     f"arm result pair {self.i}")
        assert armed["epoch"] != status["epoch"], armed
        return armed["epoch"], (time.monotonic() - before) * 1000

    def setting(self, epoch, throttle, source="manual"):
        code, result = self.request("set", throttle=throttle, steering=0, epoch=epoch, source=source)
        assert code == 200, (self.i, code, result)

    def ticket(self, epoch):
        code, result = self.request("keys-ticket1", epoch=epoch)
        assert code == 200, (self.i, code, result)
        return result["ticket"]

    def sample(self, epoch, mask, action="keys1"):
        code, result = self.request(action, epoch=epoch, ticket=self.ticket(epoch), mask=mask)
        assert code == 200, (self.i, code, result)

    def buffered_old_keys(self, epoch):
        # Place the complete authenticated HTTP request in the socket while
        # the receiver is suspended, then let its ticket expire before dispatch.
        ticket = self.ticket(epoch)
        conn = http.client.HTTPConnection(LOOPBACK, self.drive, timeout=1.5)
        conn.connect()
        self.controller.send_signal(signal.SIGSTOP)
        try:
            proc_status = Path(f"/proc/{self.controller.pid}/status")
            wait(lambda: any(line.startswith("State:\tT") for line in proc_status.read_text().splitlines()),
                 "Controller stopped before buffered HTTP request", 1)
            conn.request("POST", "/api/drive",
                         json.dumps(dict(action="keys1", epoch=epoch, ticket=ticket, mask=1)),
                         {"X-VCTL-Token": self.fleet.token, "Content-Type": "application/json"})
            time.sleep(0.165)
        finally:
            self.controller.send_signal(signal.SIGCONT)
        try:
            response = conn.getresponse()
            assert response.status == 409 and json.loads(response.read())["error"] == "stale_keys"
        finally:
            conn.close()

    def controlled(self):
        status = self.status()
        vs, tele = status.get("vehicle_status", {}), status.get("telemetry", {})
        if vs.get("valid") and vs.get("control_mode") == 1 and tele.get("valid") and tele.get("applied_throttle"):
            assert vs["reason"] == 3 and tele["last_applied_control_seq"] > 0
            return tele
        return None

    def safe(self, reason):
        def probe():
            s = self.status()
            vs, tele = s.get("vehicle_status", {}), s.get("telemetry", {})
            return s if s.get("op") == "stopped" and vs.get("valid") and vs.get("control_mode") == 0 and \
                vs.get("reason") == reason and tele.get("valid") and tele.get("applied_throttle") == 0 else None
        return wait(probe, f"current SAFE reason={reason} and neutral accepted target pair {self.i}")

    def pose(self):
        with socket.create_connection((LOOPBACK, self.visualizer), timeout=0.8) as client:
            client.sendall(b"GET /stream HTTP/1.1\r\nHost: localhost\r\n\r\n")
            with client.makefile("rb") as stream:
                while line := stream.readline(1024):
                    if line.startswith(b"data: "):
                        pose = json.loads(line[6:])
                        assert pose["valid"] == 1 and pose["age_ms"] < 250, pose
                        return pose
        raise AssertionError("observer closed before snapshot")

    def drain_agent_trace(self):
        while True:
            try:
                chunk = self.agent.stderr.read(65536)
            except BlockingIOError:
                break
            if not chunk:
                break
            self.agent_trace.extend(chunk)
            if len(self.agent_trace) > 262144:
                del self.agent_trace[:-131072]

    def complete_agent_lines(self):
        self.drain_agent_trace()
        last_nl = self.agent_trace.rfind(b"\n")
        if last_nl < 0:
            return []
        return self.agent_trace[:last_nl].decode(errors="replace").splitlines()

    def diagnostic_pose(self, mode, min_speed=0, reason=None, min_fence=None):
        def probe():
            for line in reversed(self.complete_agent_lines()):
                if line.startswith("Spatial pose: ") and " v=" in line:
                    pose = dict(field.split("=") for field in line[14:].split())
                    if (int(pose["mode"]) == mode and float(pose["v"]) >= min_speed and
                            (reason is None or int(pose["reason"]) == reason) and
                            (min_fence is None or int(pose["fence"]) >= min_fence)):
                        return pose
            return None
        return wait(probe, f"Agent diagnostic pose pair {self.i} mode={mode} reason={reason}")

    def safe_after_watchdog(self, watchdog_fence):
        def probe():
            s = self.status()
            vs, tele = s.get("vehicle_status", {}), s.get("telemetry", {})
            if not (s.get("op") == "stopped" and not s.get("stop_pending") and
                    vs.get("valid") and vs.get("control_mode") == 0 and
                    tele.get("valid") and tele.get("applied_throttle") == 0 and
                    tele.get("applied_steering") == 0):
                return None
            reason = vs.get("reason")
            if reason == 5:
                return s, "CONTROL_TIMEOUT(5)"
            if reason == 4:
                for line in reversed(self.complete_agent_lines()):
                    if line.startswith("Spatial pose: ") and " v=" in line:
                        pose = dict(field.split("=") for field in line[14:].split())
                        if (int(pose["fence"]) > watchdog_fence and int(pose["mode"]) == 0 and
                                int(pose["reason"]) == 4 and float(pose["v"]) == 0.0):
                            return s, f"EXPLICIT_STOP(4)_after_watchdog_fence_{watchdog_fence}"
            return None
        return wait(probe, f"post-watchdog SAFE and neutral accepted target pair {self.i}")

    def stationary(self):
        a = wait(lambda: (p := self.pose())["status"] == 0 and p["v"] == 0 and p, "pose after SAFE")
        time.sleep(0.16)
        b = self.pose()
        assert b["v"] == 0 and b["status"] == 0 and b["seq"] > a["seq"], (a, b)
        assert tuple(a[key] for key in ("x", "y", "th")) == tuple(b[key] for key in ("x", "y", "th")), (a, b)
        return b


class Aggregate:
    def __init__(self, directory, pairs, world="fleet"):
        self.port = reserve_ports(1)[0]
        self.roster = Path(directory) / "map-roster.tsv"
        self.ids = {f"v{p.i}" for p in pairs}
        self.roster.write_text("map-roster-v1\n" + "".join(
            f"v{p.i}\t{p.visualizer}\t{p.i}\n" for p in pairs))
        self.world = world
        self.process = None

    def start(self):
        self.process = subprocess.Popen([sys.executable, "scripts/dev/vctl-map.py", "--port", str(self.port),
                                         "--roster", self.roster, "--world", self.world],
                                        stdout=subprocess.DEVNULL)

    def request(self, method="GET", path="/poses", headers=None):
        conn = http.client.HTTPConnection(LOOPBACK, self.port, timeout=0.5)
        try:
            conn.request(method, path, headers=headers or {})
            response = conn.getresponse()
            return response.status, response.read()
        finally:
            conn.close()

    def fresh(self, keepalive=None):
        last_keepalive = 0.0
        def probe():
            nonlocal last_keepalive
            if keepalive is not None and time.monotonic() - last_keepalive >= 0.075:
                keepalive()
                last_keepalive = time.monotonic()
            assert self.process.poll() is None, "map exited"
            try:
                status, body = self.request()
                assert status == 200
            except OSError:
                return None
            snapshot = json.loads(body)
            assert set(snapshot["vehicles"]) == self.ids and len(snapshot["obstacles"]) == 2
            if all(v["state"] == "fresh" for v in snapshot["vehicles"].values()):
                return snapshot["vehicles"]
            return None
        return wait(probe, "fresh map pose for every configured Vehicle ID")

    def stop(self):
        if self.process is None:
            return
        self.process.terminate()
        try:
            self.process.wait(timeout=2)
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.wait(timeout=2)
        with socket.socket() as check:
            check.settimeout(0.2)
            assert check.connect_ex((LOOPBACK, self.port)) != 0


def drive_fleet(fleet, duration, aggregate=None):
    pairs = fleet.pairs
    origin = [pair.pose() for pair in pairs] if pairs[0].visualizer else None
    arms = [p.arm("arm-keys1" if duration > 2 else "unstop") for p in pairs]
    if duration > 2:
        for pair, (epoch, _) in zip(pairs, arms):
            pair.sample(epoch, 0)
    ticks = 0
    start = time.monotonic()
    while time.monotonic() - start < duration:
        for pair, (epoch, _) in zip(pairs, arms):
            if duration > 2:
                pair.sample(epoch, 1)
            else:
                pair.setting(epoch, 30 + 3 * pair.i + ticks % 2)
        ticks += 1
        if aggregate and ticks % 15 == 0:
            assert all(v["pose"]["v"] > 0 for v in aggregate.fresh().values())
        time.sleep(0.085)
    elapsed = time.monotonic() - start
    accepted = [p.controlled() for p in pairs]
    assert all(accepted), accepted
    assert all(t["applied_throttle"] == 40 if duration > 2 else
               t["applied_throttle"] in (30 + 3 * i, 31 + 3 * i) for i, t in enumerate(accepted)), accepted
    if aggregate:
        mapped = aggregate.fresh()
        assert all(mapped[f"v{i}"]["pose"]["x"] > start["x"] + 0.1 and mapped[f"v{i}"]["pose"]["v"] > 0
                   for i, start in enumerate(origin))
        print(f"aggregate moving by Vehicle ID: {', '.join(mapped)}", flush=True)
    for pair, tele in zip(pairs, accepted):
        if origin:
            pose = pair.pose()
            assert pose["x"] > origin[pair.i]["x"] + 0.1 and pose["v"] > 0.1, (origin[pair.i], pose)
        elif pair.backend == "spatial":
            pose = pair.diagnostic_pose(1, min_speed=0.1)
        else:
            pose = None
        print(f"pair={pair.i} applied_seq={tele['last_applied_control_seq']} "
              f"accepted={tele['applied_throttle']} pose={pose}", flush=True)
    latencies = sorted(ms for _, ms in arms)
    print(f"workload={elapsed:.3f}s per_pair_manual_updates={ticks} "
          f"arm_HTTP_to_observed_OK_ms min={latencies[0]:.2f} median={statistics.median(latencies):.2f} "
          f"max={latencies[-1]:.2f} (one 25ms poll interval resolution)", flush=True)
    return arms


def held_keys(fleet, baseline=False):
    pair = fleet.pairs[0]
    origin = pair.pose()
    epoch, _ = pair.arm("unstop" if baseline else "arm-keys1")
    if baseline:
        pair.setting(epoch, 40)
    else:
        assert pair.request("keys1", epoch=epoch, ticket=pair.ticket(epoch), mask=1)[0] == 409
        ticket = pair.ticket(epoch)
        assert pair.request("auto1", epoch=epoch, ticket=ticket, mask=0)[0] == 409
        assert pair.request("keys1", epoch=epoch, ticket=ticket, mask=8)[0] == 400
        assert pair.request("keys1", epoch=epoch, ticket=ticket, mask=0)[0] == 200
        assert pair.request("keys1", epoch=epoch, ticket=ticket, mask=1)[0] == 409
        superseded = pair.ticket(epoch)
        delayed = pair.ticket(epoch)
        assert pair.request("keys1", epoch=epoch, ticket=superseded, mask=1)[0] == 409
        time.sleep(0.165)
        assert pair.request("keys1", epoch=epoch, ticket=delayed, mask=1)[0] == 409
        pair.buffered_old_keys(epoch)
        assert pair.status()["op"] == "armed_wait_input"
        assert pair.pose()["v"] == 0
        print("ticket replay: wrong source, duplicate, superseded, delayed arrival and delayed dispatch rejected")
    start = time.monotonic()
    while time.monotonic() - start < 3.4:
        if baseline:
            code, result = pair.request("renew", epoch=epoch, throttle=40, steering=0, source="manual")
            assert code == 200, (round(time.monotonic() - start, 3), code, result, pair.status())
        else:
            pair.sample(epoch, 1)
        time.sleep(0.065)
    drive = pair.controlled()
    pose = pair.pose()
    assert drive["applied_throttle"] == 40 and drive["applied_steering"] == 0 and pose["x"] > origin["x"] + 0.1
    print(f"held 3.4s: actual applied {drive}, pose moved from {origin['x']} to {pose['x']}", flush=True)
    if baseline:
        return
    assert pair.request("renew", epoch=epoch, throttle=40, steering=0, source="manual")[0] == 409
    for mask, axes in [(3, (40, 35)), (7, (40, 0)), (5, (40, -35)), (4, (0, -35)), (0, (0, 0))]:
        pair.sample(epoch, mask)
        state = pair.status()
        assert (state["throttle"], state["steering"]) == axes and state["op"] == "publishing"
    assert pair.pose()["v"] > 0, "release must coast"
    start = time.monotonic()
    while time.monotonic() - start < 1.75:
        pair.sample(epoch, 0)
        time.sleep(0.065)
    assert pair.status()["op"] == "publishing"
    pair.safe(4)
    pair.stationary()
    assert 1.85 < time.monotonic() - start < 2.7
    assert pair.request("keys1", epoch=epoch, ticket=1, mask=1)[0] == 409
    print("release: zero throttle retained right steering, then neutral/coast and quiet idle despite all-up samples")

    epoch, _ = pair.arm("arm-keys1")
    pair.sample(epoch, 0)
    pair.sample(epoch, 1)
    assert wait(pair.controlled, "initial held sample")
    start = time.monotonic()
    pair.safe(4)
    assert time.monotonic() - start < 0.65
    pair.stationary()
    print("loss of key samples: receiver lease stopped and authoritative pose stationary")

    epoch, _ = pair.arm("arm-auto1")
    start = time.monotonic()
    while time.monotonic() - start < 1.75:
        pair.sample(epoch, int((time.monotonic() - start) * 2) % 4, "auto1")
        assert pair.status()["source"] == "auto"
        time.sleep(0.065)
    code = 200
    while code == 200 and time.monotonic() - start < 2.7:
        code, payload = pair.request("keys-ticket1", epoch=epoch)
        if code == 200:
            code, _ = pair.request("auto1", epoch=epoch, ticket=payload["ticket"], mask=0)
        time.sleep(0.05)
    assert code == 409 and 1.8 < time.monotonic() - start < 2.7
    pair.safe(4)
    pair.stationary()
    print("explicit AUTO arm: finite expiry during a continuous stream of current generated targets")


def three_fault_paths(fleet, aggregate):
    a, b, c = fleet.pairs
    epochs = [p.arm()[0] for p in (a, b, c)]
    sockets = []
    try:
        for _ in range(2):
            # An active non-reading SSE connection and an incomplete request.
            sockets.append(socket.create_connection((LOOPBACK, a.visualizer), timeout=0.5))
        sockets[0].sendall(b"GET /stream HTTP/1.1\r\nHost: localhost\r\n\r\n")
        sockets[1].sendall(b"GET /stream")
        until = time.monotonic() + 0.7
        while time.monotonic() < until:
            a.setting(epochs[0], 60)
            b.setting(epochs[1], 40, source="auto")
            c.setting(epochs[2], 55)
            time.sleep(0.075)
        assert all(p.controlled() and p.pose()["v"] > 0 for p in (a, b, c))
        aggregate.stop()
        for p, epoch in zip((a, b, c), epochs):
            p.setting(epoch, 40, source="auto" if p is b else "manual")
        assert all(p.controlled() and p.pose()["v"] > 0 for p in (a, b, c))
        aggregate.start()
        def keep_active():
            for p, epoch in zip((a, b, c), epochs):
                p.setting(epoch, 40, source="auto" if p is b else "manual")
        assert all(v["pose"]["v"] > 0 for v in aggregate.fresh(keepalive=keep_active).values())
        keep_active()
        pre_watchdog = a.diagnostic_pose(1, min_speed=0.1)
        pre_fence = int(pre_watchdog["fence"])
        start = time.monotonic()
        a.controller.send_signal(signal.SIGSTOP)
        try:
            # Keep independent pairs active while the stopped Controller sends no VCTL.
            for _ in range(5):
                b.setting(epochs[1], 40, source="auto")
                c.setting(epochs[2], 55)
                time.sleep(0.067)
            watchdog_diag = a.diagnostic_pose(0, reason=5, min_fence=pre_fence + 1)
            watchdog_fence = int(watchdog_diag["fence"])
            assert float(watchdog_diag["v"]) == 0 and int(watchdog_diag["reason"]) == 5, watchdog_diag
            b.setting(epochs[1], 40, source="auto")
            c.setting(epochs[2], 55)
            watchdog_pose = a.stationary()
            assert b.controlled() and c.controlled()
        finally:
            a.controller.send_signal(signal.SIGCONT)
        _, reason_detail = a.safe_after_watchdog(watchdog_fence)
        resumed_pose = a.stationary()
        assert tuple(resumed_pose[k] for k in ("x", "y", "th")) == tuple(watchdog_pose[k] for k in ("x", "y", "th")), (
            watchdog_pose, resumed_pose)
        print(f"watchdog via Controller SIGSTOP: pre_fence={pre_fence} watchdog_fence={watchdog_fence} "
              f"post_resume={reason_detail}, observation_ms={(time.monotonic()-start)*1000:.1f} "
              f"pose={watchdog_pose}, healthy AUTO/manual peers continued", flush=True)
        assert a.request("set", throttle=60, steering=0, source="manual", epoch=epochs[0])[0] == 409
        for pair in (b, c):
            assert pair.request("stop")[0] == 200
        for pair in (b, c):
            pair.safe(4)
    finally:
        for client in sockets:
            client.close()

    new_epoch, _ = a.arm()
    end = time.monotonic() + 0.50
    while time.monotonic() < end:
        a.setting(new_epoch, 58)
        time.sleep(0.070)
    assert a.controlled() and a.pose()["v"] > 0.1
    a.controller.kill()
    a.controller.wait(timeout=2)
    pose = a.stationary()
    a.start_controller()
    replacement = a.ready()
    assert replacement["op"] == "stopped" and replacement["epoch"] != new_epoch, replacement
    assert a.request("set", throttle=58, steering=0, source="manual", epoch=new_epoch)[0] == 409
    assert a.stationary()["x"] == pose["x"]
    print(f"abrupt Controller loss then different authenticated Controller session: no replay; pose={pose}", flush=True)

    a.agent.kill()
    a.agent.wait(timeout=2)
    offline = wait(lambda: (s := a.status()).get("peer") == "offline" and s, "Agent loss")
    assert not offline["telemetry"]["valid"] and not offline["vehicle_status"]["valid"], offline
    wait(lambda: json.loads(aggregate.request()[1])["vehicles"]["v0"]["state"] == "stale",
         "map expires missing Agent")
    a.start_agent()
    assert a.ready()["op"] == "stopped"
    assert a.stationary()["v"] == 0
    epoch, _ = a.arm()
    a.setting(epoch, 60)
    assert wait(a.controlled, "fresh acceptance after Agent replacement")
    assert a.request("stop")[0] == 200
    a.safe(4)
    wait(lambda: aggregate.fresh()["v0"]["pose"]["v"] == 0, "map observes replacement stationary after STOP")
    print("Agent replacement cleared feedback; fresh deliberate arm and input accepted", flush=True)


def run(scenario):
    count = {"logical": 1, "headless": 1, "keys": 1, "baseline-keys": 1, "three": 3, "sixteen": 16}[scenario]
    backend = "simulated" if scenario == "logical" else "spatial"
    with tempfile.TemporaryDirectory(prefix="vctl-integration-") as directory:
        mapped = scenario in ("three", "sixteen")
        fleet = Fleet(directory, count, backend, mapped or scenario.endswith("keys"), fleet_world=mapped)
        aggregate = Aggregate(directory, fleet.pairs) if mapped else None
        try:
            fleet.start()
            fleet.sample_resources()
            if scenario.endswith("keys"):
                held_keys(fleet, baseline=scenario == "baseline-keys")
                return
            if aggregate:
                aggregate.start()
                observed = aggregate.fresh()
                assert len({(v["pose"]["x"], v["pose"]["y"]) for v in observed.values()}) == count
                for i in range(count):
                    pose = observed[f"v{i}"]["pose"]
                    assert (pose["x"], pose["y"], pose["v"]) == (48 + (i % 4) * 8, 33 + (i // 4) * 8, 0)
                assert aggregate.request("POST", "/api/drive")[0] == 405
                assert aggregate.request(headers={"Origin": "http://invalid.local"})[0] == 403
                assert aggregate.request(path="/")[0] == 200
                assert aggregate.request(path="/map.js")[0] == 200
            duration = 10 if scenario == "sixteen" else 0.65
            arms = drive_fleet(fleet, duration, aggregate)
            # Same parallel independent STOP actions as the dashboard's STOP_ALL.
            from concurrent.futures import ThreadPoolExecutor
            with ThreadPoolExecutor(max_workers=count) as workers:
                assert all(reply[0] == 200 for reply in workers.map(lambda p: p.request("stop"), fleet.pairs))
            for pair, (epoch, _) in zip(fleet.pairs, arms):
                pair.safe(4)
                if pair.visualizer:
                    print(f"pair={pair.i} SAFE stopped_pose={pair.stationary()}", flush=True)
                elif scenario == "headless":
                    pose = pair.diagnostic_pose(0)
                    assert float(pose["v"]) == 0 and int(pose["reason"]) == 4, pose
                    print(f"SAFE without an HTTP observer: {pose}", flush=True)
                assert pair.request("set", throttle=99, steering=0, source="manual", epoch=epoch)[0] == 409
            if aggregate:
                poses = aggregate.fresh()
                time.sleep(0.2)
                assert all(v["pose"]["v"] == 0 for v in poses.values())
                assert all(v["pose"] == poses[k]["pose"] for k, v in aggregate.fresh().items())
            if scenario == "three":
                three_fault_paths(fleet, aggregate)
        finally:
            try:
                if aggregate:
                    aggregate.stop()
            finally:
                fleet.close()
    print(f"PASS {scenario}: {count} actual {backend} pairs on loopback", flush=True)


if __name__ == "__main__":
    run(sys.argv[1])
