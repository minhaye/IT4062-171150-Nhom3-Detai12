#!/usr/bin/env python3
"""Real vctl-vehicle-agent process with the optional read-only Visualizer.

Scope: process-level only. No Server or Controller runs here (the Agent just retries
its TCP connect), so this proves the HTTP/SSE endpoint is served by the production
binary and that Visualizer problems never block or kill the Agent. It does NOT prove
motion driven by real Controller commands, and it does not render in a browser.
The PSK below is a deterministic, test-only value used against a closed local port.
"""
import json
import os
import signal
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.request

AGENT = sys.argv[1]
TEST_PSK = "00" * 31 + "01"  # test-only; never a real credential


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def start_agent(viz_port, extra_env=None):
    env = {**os.environ, "VCTL_PSK_HEX": TEST_PSK}
    env.pop("VCTL_VISUALIZER_PORT", None)
    if viz_port is not None:
        env["VCTL_VISUALIZER_PORT"] = str(viz_port)
    if extra_env:
        env.update(extra_env)
    return subprocess.Popen(
        [AGENT, "--id", "vehicle_01", "--backend", "spatial",
         "--host", "127.0.0.1", "--port", str(free_port()), "--reconnect-ms", "200"],
        env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)


def wait_http(port, timeout=5.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            return urllib.request.urlopen(f"http://127.0.0.1:{port}/", timeout=1).read()
        except OSError:
            time.sleep(0.05)
    raise AssertionError("visualizer never became reachable")


def stop(proc):
    proc.send_signal(signal.SIGTERM)
    try:
        proc.wait(timeout=5)
    except subprocess.TimeoutExpired:
        proc.kill()
        raise AssertionError("agent did not exit within 5 s of SIGTERM")
    return proc.returncode


def test_serves_page_obstacles_and_stream():
    port = free_port()
    proc = start_agent(port)
    try:
        page = wait_http(port)
        assert b"VCTL Vehicle Visualizer" in page
        obstacles = json.loads(urllib.request.urlopen(
            f"http://127.0.0.1:{port}/obstacles", timeout=2).read())
        assert {"x0": 12.0, "y0": 6.0, "x1": 13.0, "y1": 9.0} in obstacles
        with socket.create_connection(("127.0.0.1", port), timeout=3) as s:
            s.sendall(b"GET /stream HTTP/1.1\r\nHost: x\r\n\r\n")
            data = b""
            while b"data: {" not in data or not data.endswith(b"\n\n"):
                chunk = s.recv(4096)
                assert chunk, "stream closed early"
                data += chunk
        event = json.loads(data.split(b"data: ", 1)[1].split(b"\n\n", 1)[0])
        # Agent never authenticated and no command was accepted: SAFE, at start pose, no fault.
        assert event["status"] == 0 and event["fault"] == 0, event
        assert abs(event["x"] - 3.0) < 1e-6 and abs(event["y"] - 7.5) < 1e-6, event
        assert event["v"] == 0.0 and event["th_pct"] == 0, event
        assert proc.poll() is None, "agent died while serving"
    finally:
        code = stop(proc)
    assert code == 0, f"clean SIGTERM shutdown expected exit 0, got {code}"


def test_invalid_port_refused():
    for bad in ("0", "65536", "abc", "-1", "80x"):
        proc = start_agent(None, {"VCTL_VISUALIZER_PORT": bad})
        out, err = proc.communicate(timeout=5)
        assert proc.returncode == 2, (bad, proc.returncode)
        assert "VCTL_VISUALIZER_PORT" in err, (bad, err)


def test_port_in_use_does_not_stop_agent():
    with socket.socket() as blocker:
        blocker.bind(("127.0.0.1", 0))
        blocker.listen(1)
        port = blocker.getsockname()[1]
        proc = start_agent(port)
        try:
            time.sleep(0.8)
            assert proc.poll() is None, "agent must keep running without a visualizer"
        finally:
            code = stop(proc)
        err = proc.stderr.read()
        assert "Visualizer disabled" in err, err
        assert code == 0, code


def test_disabled_by_default():
    proc = start_agent(None)
    try:
        time.sleep(0.5)
        assert proc.poll() is None
    finally:
        code = stop(proc)
    assert "Visualizer" not in proc.stderr.read()
    assert code == 0, code


def first_stream_event(port):
    with socket.create_connection(("127.0.0.1", port), timeout=3) as s:
        s.sendall(b"GET /stream HTTP/1.1\r\nHost: x\r\n\r\n")
        data = b""
        while b"data: {" not in data or not data.endswith(b"\n\n"):
            chunk = s.recv(4096)
            assert chunk, "stream closed early"
            data += chunk
    return json.loads(data.split(b"data: ", 1)[1].split(b"\n\n", 1)[0])


def test_agent_visualizer_is_read_only_with_cors_and_arena():
    port = free_port()
    proc = start_agent(port)
    try:
        wait_http(port)
        resp = urllib.request.urlopen(f"http://127.0.0.1:{port}/arena", timeout=2)
        assert resp.headers["Access-Control-Allow-Origin"] == "*"
        arena = json.loads(resp.read())
        assert arena["width"] == 20.0 and arena["height"] == 15.0, arena
        assert arena["drive"] is False, arena  # Agent visualizer never accepts commands
        obstacles = urllib.request.urlopen(f"http://127.0.0.1:{port}/obstacles", timeout=2)
        assert obstacles.headers["Access-Control-Allow-Origin"] == "*"
        req = urllib.request.Request(
            f"http://127.0.0.1:{port}/api/drive", method="POST",
            data=b'{"action":"unstop"}', headers={"Content-Type": "application/json"})
        try:
            urllib.request.urlopen(req, timeout=2)
            raise AssertionError("POST /api/drive must not exist on the Agent visualizer")
        except urllib.error.HTTPError as err:
            assert err.code == 404, err.code
        assert proc.poll() is None
    finally:
        code = stop(proc)
    assert code == 0, code


def test_open_arena_env_selects_wide_arena_and_spawn_slot():
    port = free_port()
    proc = start_agent(port, {"VCTL_OPEN_ARENA": "1", "VCTL_SPAWN_INDEX": "5"})
    try:
        wait_http(port)
        arena = json.loads(urllib.request.urlopen(f"http://127.0.0.1:{port}/arena", timeout=2).read())
        assert arena["width"] == 120.0 and arena["height"] == 90.0, arena
        assert arena["vehicle_length"] == 1.2 and arena["wheelbase"] == 0.85, arena
        obstacles = json.loads(urllib.request.urlopen(
            f"http://127.0.0.1:{port}/obstacles", timeout=2).read())
        assert obstacles == [], obstacles  # open arena has no obstacles
        event = first_stream_event(port)
        # slot 5 = column 1, row 1 of the 4x4 grid centred on the 120 x 90 arena.
        assert abs(event["x"] - 56.0) < 1e-6 and abs(event["y"] - 41.0) < 1e-6, event
        assert event["status"] == 0 and event["fault"] == 0 and event["v"] == 0.0, event
    finally:
        code = stop(proc)
    assert code == 0, code


def test_invalid_open_arena_env_refused():
    cases = [
        {"VCTL_OPEN_ARENA": "yes"},
        {"VCTL_OPEN_ARENA": "1", "VCTL_SPAWN_INDEX": "16"},
        {"VCTL_OPEN_ARENA": "1", "VCTL_ARENA_WIDTH": "39"},
        {"VCTL_SPAWN_INDEX": "2"},              # spawn without VCTL_OPEN_ARENA=1
        {"VCTL_ARENA_HEIGHT": "90"},            # size without VCTL_OPEN_ARENA=1
    ]
    for env in cases:
        proc = start_agent(None, env)
        out, err = proc.communicate(timeout=5)
        assert proc.returncode == 2, (env, proc.returncode)
        assert "open-arena" in err, (env, err)


def test_viewer_requires_spatial_backend():
    """F01: không có "shadow physics" cho backend logic — viewer/open-arena chỉ hợp lệ với --backend spatial."""
    for extra in ({"VCTL_VISUALIZER_PORT": str(free_port())}, {"VCTL_OPEN_ARENA": "1"}):
        env = {**os.environ, "VCTL_PSK_HEX": TEST_PSK, **extra}
        proc = subprocess.Popen(
            [AGENT, "--id", "vehicle_01", "--backend", "simulated", "--host", "127.0.0.1", "--port",
             str(free_port())], env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        out, err = proc.communicate(timeout=5)
        assert proc.returncode == 2 and "--backend spatial" in err, (extra, proc.returncode, err)


def test_agent_survives_viewer_stall_and_stays_stationary_when_safe():
    """F01/F06: client xem treo (không đọc) không làm Agent dừng; SAFE ban đầu => pose đứng yên."""
    port = free_port()
    proc = start_agent(port)
    stalled = []
    try:
        wait_http(port)
        for _ in range(6):                         # < MAX_CLIENTS (8): vẫn còn chỗ cho client bình thường
            c = socket.create_connection(("127.0.0.1", port), timeout=2)
            c.sendall(b"GET /stream HTTP/1.1\r\nHost: x\r\n\r\n")
            stalled.append(c)                      # không bao giờ đọc
        a = first_stream_event(port)
        time.sleep(0.6)
        b = first_stream_event(port)
        assert (a["x"], a["y"], a["th"]) == (b["x"], b["y"], b["th"]) and b["v"] == 0.0, (a, b)
        assert a["valid"] == 1 and b["age_ms"] >= 0, (a, b)
        assert proc.poll() is None
    finally:
        code = stop(proc)
        for c in stalled:
            c.close()
    assert code == 0, code


if __name__ == "__main__":
    for fn in (test_serves_page_obstacles_and_stream, test_invalid_port_refused,
               test_port_in_use_does_not_stop_agent, test_disabled_by_default,
               test_agent_visualizer_is_read_only_with_cors_and_arena,
               test_open_arena_env_selects_wide_arena_and_spawn_slot,
               test_invalid_open_arena_env_refused, test_viewer_requires_spatial_backend,
               test_agent_survives_viewer_stall_and_stays_stationary_when_safe):
        fn()
        print(f"PASS {fn.__name__}")
    print("test_vehicle_visualizer: ALL 9 TESTS PASSED")
