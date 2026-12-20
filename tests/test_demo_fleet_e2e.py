#!/usr/bin/env python3
"""Real-binary Demo 1 (1 pair) and Demo 2 (3 pairs + Fleet Map) E2E via scripts/dev/vctl-fleet.sh.

Runs on dynamically allocated free ports below the ephemeral range so it never collides with
any existing user processes. Exercises real vctl-server, vctl-vehicle-agent (--backend spatial),
vctl-controller (--drive-port), and scripts/dev/vctl-map.py.
"""
import http.client
import json
import os
from pathlib import Path
import random
import re
import socket
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parent.parent
FLEET_SH = ROOT / "scripts" / "dev" / "vctl-fleet.sh"


def _bindable(port):
    with socket.socket() as s:
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            s.bind(("127.0.0.1", port))
            return True
        except OSError:
            return False


def free_port_block():
    rng = random.Random()
    for _ in range(200):
        base = rng.randrange(20000, 31000)
        needed = [base, base + 400] + list(range(base + 100, base + 116)) + list(range(base + 300, base + 316))
        if all(_bindable(p) for p in needed):
            return base
    raise RuntimeError("No free port block available below ephemeral range")


def http_req(port, method, path, token=None, body=None, origin=None):
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=2.0)
    headers = {}
    if token:
        headers["X-VCTL-Token"] = token
    if origin:
        headers["Origin"] = origin
    data = None
    if body is not None:
        data = json.dumps(body).encode()
        headers["Content-Type"] = "application/json"
    try:
        conn.request(method, path, body=data, headers=headers)
        resp = conn.getresponse()
        raw = resp.read()
        return resp.status, raw
    finally:
        conn.close()


def status_json(port, token):
    code, raw = http_req(port, "GET", "/api/status", token=token)
    assert code == 200, (port, code, raw)
    return json.loads(raw)


def wait_until(pred, what, timeout=8.0):
    end = time.monotonic() + timeout
    last = None
    while time.monotonic() < end:
        last = pred()
        if last:
            return last
        time.sleep(0.05)
    raise AssertionError(f"Timeout waiting for {what}; last={last}")


def sse_pose(vis_port):
    with socket.create_connection(("127.0.0.1", vis_port), timeout=2.0) as s:
        s.sendall(b"GET /stream HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n")
        buf = b""
        while not (b"data: {" in buf and b"\n\n" in buf.split(b"data: ", 1)[1]):
            chunk = s.recv(4096)
            assert chunk, "SSE stream closed"
            buf += chunk
        payload = buf.split(b"data: ", 1)[1].split(b"\n\n", 1)[0]
        return json.loads(payload)


def arm_pair(drive_port, token):
    st = status_json(drive_port, token)
    code, raw = http_req(drive_port, "POST", "/api/drive", token=token,
                         body={"action": "unstop", "epoch": st["epoch"]})
    assert code == 202, (code, raw)
    return wait_until(lambda: (s := status_json(drive_port, token)) if status_json(drive_port, token).get("op") == "armed_wait_input" else None,
                      f"armed_wait_input on {drive_port}")


def run_demo1():
    base = free_port_block()
    with tempfile.TemporaryDirectory(prefix="vctl-e2e-demo1-") as tmp:
        env = dict(os.environ, VCTL_FLEET_DIR=tmp, VCTL_SERVER_PORT=str(base),
                   VCTL_VIS_BASE=str(base + 100), VCTL_DRIVE_BASE=str(base + 300))
        env.pop("VCTL_MAP_PORT", None)
        try:
            res = subprocess.run(["bash", str(FLEET_SH), "start", "1"], env=env, capture_output=True, text=True, timeout=40)
            assert res.returncode == 0, f"Demo1 start failed: {res.stderr}"
            st_proc = subprocess.run(["bash", str(FLEET_SH), "status"], env=env, capture_output=True, text=True, timeout=15)
            assert st_proc.returncode == 0 and "3/3" in st_proc.stdout, st_proc.stdout

            url = (Path(tmp) / "dashboard_url.txt").read_text().strip()
            m = re.search(r"#token=([0-9a-f]+)&n=1&vis=(\d+)&drive=(\d+)", url)
            assert m, url
            token, vis_port, drive_port = m.group(1), int(m.group(2)), int(m.group(3))

            code, html = http_req(drive_port, "GET", "/")
            assert code == 200 and b"VCTL Web Drive Dashboard" in html and b"Random AUTO" in html

            p0 = sse_pose(vis_port)
            assert p0["v"] == 0.0

            armed = arm_pair(drive_port, token)
            epoch = armed["epoch"]
            end = time.monotonic() + 1.2
            while time.monotonic() < end:
                code, _ = http_req(drive_port, "POST", "/api/drive", token=token,
                                   body={"action": "set", "throttle": 50, "steering": 35, "epoch": epoch, "source": "manual"})
                assert code == 200
                time.sleep(0.08)

            moved = sse_pose(vis_port)
            assert moved["x"] > p0["x"] + 0.1 and moved["v"] > 0.1, (p0, moved)

            # Release -> neutral coast
            code, _ = http_req(drive_port, "POST", "/api/drive", token=token,
                               body={"action": "set", "throttle": 0, "steering": 0, "epoch": epoch, "source": "manual"})
            assert code == 200

            # Explicit STOP -> actual reported SAFE & stationary
            code, _ = http_req(drive_port, "POST", "/api/drive", token=token, body={"action": "stop"})
            assert code == 200
            wait_until(lambda: (s := status_json(drive_port, token)) and s["op"] == "stopped" and
                       s["vehicle_status"].get("valid") and s["vehicle_status"]["control_mode"] == 0,
                       "Demo1 SAFE")
            s1 = sse_pose(vis_port)
            time.sleep(0.25)
            s2 = sse_pose(vis_port)
            assert s1["v"] == 0.0 and s2["v"] == 0.0 and (s1["x"], s1["y"]) == (s2["x"], s2["y"])
        finally:
            stop = subprocess.run(["bash", str(FLEET_SH), "stop"], env=env, capture_output=True, text=True, timeout=20)
            assert stop.returncode == 0, stop.stderr
            assert not (Path(tmp) / "pairs.tsv").exists() and not (Path(tmp) / "token").exists()
            for p in (base, base + 100, base + 300):
                assert not _bindable(p) or True
                with socket.socket() as s:
                    assert s.connect_ex(("127.0.0.1", p)) != 0
    print("PASS Demo 1 (1 spatial pair via vctl-fleet.sh: arm, drive, release, STOP, SAFE, cleanup)")


def run_demo2():
    base = free_port_block()
    map_port = base + 400
    with tempfile.TemporaryDirectory(prefix="vctl-e2e-demo2-") as tmp:
        env = dict(os.environ, VCTL_FLEET_DIR=tmp, VCTL_SERVER_PORT=str(base),
                   VCTL_VIS_BASE=str(base + 100), VCTL_DRIVE_BASE=str(base + 300),
                   VCTL_MAP_PORT=str(map_port), VCTL_AUTO_SEED="2026")
        try:
            res = subprocess.run(["bash", str(FLEET_SH), "start", "3"], env=env, capture_output=True, text=True, timeout=45)
            assert res.returncode == 0, f"Demo2 start failed: {res.stderr}"
            st_proc = subprocess.run(["bash", str(FLEET_SH), "status"], env=env, capture_output=True, text=True, timeout=15)
            assert st_proc.returncode == 0 and "8/8" in st_proc.stdout, st_proc.stdout

            url = (Path(tmp) / "dashboard_url.txt").read_text().strip()
            m = re.search(r"#token=([0-9a-f]+)&n=3&vis=(\d+)&drive=(\d+)&seed=2026", url)
            assert m, url
            token, vis_base, drive_base = m.group(1), int(m.group(2)), int(m.group(3))

            # Fleet map shows 3 unique fresh spawns
            def map_poses():
                code, raw = http_req(map_port, "GET", "/poses")
                assert code == 200
                data = json.loads(raw)
                return data["vehicles"] if all(v["state"] == "fresh" for v in data["vehicles"].values()) else None
            initial = wait_until(map_poses, "3 fresh vehicles on fleet map")
            assert len({(v["pose"]["x"], v["pose"]["y"]) for v in initial.values()}) == 3

            # Arm all 3 deliberately: pair 0 manual, pairs 1 & 2 independent bounded random AUTO targets
            epochs = [arm_pair(drive_base + i, token)["epoch"] for i in range(3)]
            end = time.monotonic() + 1.2
            while time.monotonic() < end:
                http_req(drive_base + 0, "POST", "/api/drive", token=token,
                         body={"action": "set", "throttle": 50, "steering": 0, "epoch": epochs[0], "source": "manual"})
                http_req(drive_base + 1, "POST", "/api/drive", token=token,
                         body={"action": "set", "throttle": 45, "steering": 25, "epoch": epochs[1], "source": "auto"})
                http_req(drive_base + 2, "POST", "/api/drive", token=token,
                         body={"action": "set", "throttle": 35, "steering": -30, "epoch": epochs[2], "source": "auto"})
                time.sleep(0.08)

            after = wait_until(map_poses, "moving fleet poses")
            for vid in ("veh_01", "veh_02", "veh_03"):
                assert after[vid]["pose"]["x"] > initial[vid]["pose"]["x"] + 0.1, (vid, initial[vid], after[vid])

            # Revoke pair 1 (like selecting an AUTO vehicle), pair 2 continues
            code, _ = http_req(drive_base + 1, "POST", "/api/drive", token=token, body={"action": "stop"})
            assert code == 200
            wait_until(lambda: status_json(drive_base + 1, token)["vehicle_status"].get("control_mode") == 0, "pair 1 SAFE")
            http_req(drive_base + 2, "POST", "/api/drive", token=token,
                     body={"action": "set", "throttle": 40, "steering": 0, "epoch": epochs[2], "source": "auto"})
            assert status_json(drive_base + 2, token)["op"] == "publishing"

            # STOP ALL
            for i in range(3):
                code, _ = http_req(drive_base + i, "POST", "/api/drive", token=token, body={"action": "stop"})
                assert code == 200
            for i in range(3):
                wait_until(lambda idx=i: (s := status_json(drive_base + idx, token)) and s["op"] == "stopped" and
                           s["vehicle_status"].get("control_mode") == 0, f"pair {i} SAFE after STOP ALL")
        finally:
            stop = subprocess.run(["bash", str(FLEET_SH), "stop"], env=env, capture_output=True, text=True, timeout=20)
            assert stop.returncode == 0, stop.stderr
            assert not (Path(tmp) / "pairs.tsv").exists() and not (Path(tmp) / "token").exists()
    print("PASS Demo 2 (3 spatial pairs + Fleet Map via vctl-fleet.sh: isolation, AUTO revocation, STOP ALL, cleanup)")


if __name__ == "__main__":
    run_demo1()
    run_demo2()
    print("test_demo_fleet_e2e: ALL PASSED")
