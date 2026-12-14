#!/usr/bin/env python3
"""Loopback qualification with production Server, Controller and Agent.

HTTP/SSE are the operator and read-only observer, respectively. No mock VCTL
peer, desktop/browser, LAN, or hardware is involved. Run from the repo root:
  python3 tests/test_production_integration.py logical|headless|three|sixteen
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
    def __init__(self, directory, count, backend, viewer):
        ports = iter(reserve_ports(1 + 2 * count))
        self.port = next(ports)
        self.token = secrets.token_urlsafe(24)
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

    def arm(self):
        status = self.ready()
        assert status["op"] == "stopped" and not status["stop_pending"], status
        before = time.monotonic()
        code, _ = self.request("unstop", epoch=status["epoch"])
        assert code == 202, (self.i, code)
        armed = wait(lambda: (s := self.status()).get("op") == "armed_wait_input" and s,
                     f"arm result pair {self.i}")
        assert armed["epoch"] != status["epoch"], armed
        return armed["epoch"], (time.monotonic() - before) * 1000

    def setting(self, epoch, throttle, source="manual"):
        code, result = self.request("set", throttle=throttle, steering=0, epoch=epoch, source=source)
        assert code == 200, (self.i, code, result)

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

    def diagnostic_pose(self, mode, min_speed=0):
        def probe():
            if chunk := self.agent.stderr.read(65536):
                self.agent_trace.extend(chunk)
                if len(self.agent_trace) > 262144:
                    del self.agent_trace[:-131072]
            for line in reversed(self.agent_trace.decode(errors="replace").splitlines()):
                if line.startswith("Spatial pose: ") and " v=" in line:
                    pose = dict(field.split("=") for field in line[14:].split())
                    if int(pose["mode"]) == mode and float(pose["v"]) >= min_speed:
                        return pose
            return None
        return wait(probe, f"Agent diagnostic pose pair {self.i} mode={mode}")

    def stationary(self):
        a = wait(lambda: (p := self.pose())["status"] == 0 and p["v"] == 0 and p, "pose after SAFE")
        time.sleep(0.16)
        b = self.pose()
        assert b["v"] == 0 and b["status"] == 0 and b["seq"] > a["seq"], (a, b)
        assert tuple(a[key] for key in ("x", "y", "th")) == tuple(b[key] for key in ("x", "y", "th")), (a, b)
        return b


def drive_fleet(fleet, duration):
    pairs = fleet.pairs
    origin = [pair.pose() for pair in pairs] if pairs[0].visualizer else None
    arms = [p.arm() for p in pairs]
    ticks = 0
    start = time.monotonic()
    while time.monotonic() - start < duration:
        for pair, (epoch, _) in zip(pairs, arms):
            pair.setting(epoch, 30 + 3 * pair.i + ticks % 2)
        ticks += 1
        time.sleep(0.085)
    elapsed = time.monotonic() - start
    accepted = [p.controlled() for p in pairs]
    assert all(accepted), accepted
    assert all(t["applied_throttle"] in (30 + 3 * i, 31 + 3 * i) for i, t in enumerate(accepted)), accepted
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


def three_fault_paths(fleet):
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
        start = time.monotonic()
        a.controller.send_signal(signal.SIGSTOP)
        try:
            # Keep independent pairs active while the stopped Controller sends no VCTL.
            for _ in range(5):
                b.setting(epochs[1], 40, source="auto")
                c.setting(epochs[2], 55)
                time.sleep(0.067)
            watchdog_pose = a.stationary()
            assert b.controlled() and c.controlled()
        finally:
            a.controller.send_signal(signal.SIGCONT)
        a.safe(5)
        print(f"watchdog via Controller SIGSTOP: SAFE/CONTROL_TIMEOUT, observation_ms={(time.monotonic()-start)*1000:.1f} "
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
    a.start_agent()
    assert a.ready()["op"] == "stopped"
    assert a.stationary()["v"] == 0
    epoch, _ = a.arm()
    a.setting(epoch, 60)
    assert wait(a.controlled, "fresh acceptance after Agent replacement")
    assert a.request("stop")[0] == 200
    a.safe(4)
    print("Agent replacement cleared feedback; fresh deliberate arm and input accepted", flush=True)


def run(scenario):
    count = {"logical": 1, "headless": 1, "three": 3, "sixteen": 16}[scenario]
    backend = "simulated" if scenario == "logical" else "spatial"
    with tempfile.TemporaryDirectory(prefix="vctl-integration-") as directory:
        fleet = Fleet(directory, count, backend, scenario in ("three", "sixteen"))
        try:
            fleet.start()
            fleet.sample_resources()
            duration = 6 if scenario == "sixteen" else 0.65
            arms = drive_fleet(fleet, duration)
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
            if scenario == "three":
                three_fault_paths(fleet)
        finally:
            fleet.close()
    print(f"PASS {scenario}: {count} actual {backend} pairs on loopback", flush=True)


if __name__ == "__main__":
    run(sys.argv[1])
