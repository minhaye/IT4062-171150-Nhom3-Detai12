#!/usr/bin/env python3
"""DEV2-FINAL-01 F01/F02/F03: REAL vctl-server + REAL vctl-vehicle-agent (--backend spatial) + REAL vctl-controller.

Một cặp, qua TCP thật trên loopback; không có Python mock ở bất kỳ đầu nào (Python chỉ là người vận hành HTTP và
người xem SSE). Mô phỏng KHÔNG PHẢI xe/hardware thật. Kiểm: arm có chủ đích mới chạy được, setpoint đã chấp nhận là
chuyển động duy nhất của viewer, STOP => pose đứng yên và giữ đứng yên, va chạm => đường lỗi (BACKEND_FAULT) và
Controller không tự mở khóa lại.

Run: python3 tests/test_spatial_real.py build/bin/vctl-server build/bin/vctl-vehicle-agent build/bin/vctl-controller
"""
import json
import os
from pathlib import Path
import secrets
import socket
import subprocess
import sys
import tempfile
import time
import urllib.request

SERVER, AGENT, CONTROLLER = sys.argv[1:4]
TOKEN = secrets.token_hex(16)


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class Stack:
    def __init__(self, directory):
        self.procs = []
        self.dir = directory
        keys = [secrets.token_hex(32), secrets.token_hex(32)]
        pairs = os.path.join(directory, "pairs.tsv")
        fd = os.open(pairs, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        with os.fdopen(fd, "w") as f:
            f.write(f"pair_01\tctl_01\t{keys[0]}\tveh_01\t{keys[1]}\n")
        self.srv_port, self.vis_port, self.drive_port = free_port(), free_port(), free_port()
        self.spawn(f"server", [SERVER, "--listen", "127.0.0.1", "--port", str(self.srv_port), "--pairs-file", pairs], {})
        deadline = time.time() + 5
        while time.time() < deadline:
            try:
                socket.create_connection(("127.0.0.1", self.srv_port), timeout=0.3).close()
                break
            except OSError:
                time.sleep(0.05)
        self.spawn("agent", [AGENT, "--host", "127.0.0.1", "--port", str(self.srv_port), "--id", "veh_01",
                             "--backend", "spatial", "--reconnect-ms", "200"],
                   {"VCTL_PSK_HEX": keys[1], "VCTL_VISUALIZER_PORT": str(self.vis_port)})
        self.spawn("controller", [CONTROLLER, "--host", "127.0.0.1", "--port", str(self.srv_port), "--id", "ctl_01",
                                  "--drive-port", str(self.drive_port)],
                   {"VCTL_PSK_HEX": keys[0], "VCTL_DRIVE_TOKEN": TOKEN})

    def spawn(self, name, argv, env):
        log = open(os.path.join(self.dir, name + ".log"), "wb")
        p = subprocess.Popen(argv, env={**os.environ, **env}, stdin=subprocess.DEVNULL, stdout=log, stderr=log)
        self.procs.append((name, p))

    def close(self):
        for _, p in self.procs:
            p.terminate()
        for _, p in self.procs:
            try:
                p.wait(timeout=5)
            except subprocess.TimeoutExpired:
                p.kill()
                p.wait(timeout=2)

    # ---- operator API ----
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

    def pose(self):
        with socket.create_connection(("127.0.0.1", self.vis_port), timeout=3) as s:
            s.sendall(b"GET /stream HTTP/1.1\r\nHost: x\r\n\r\n")
            data = b""
            while not (b"data: {" in data and data.endswith(b"\n\n")):
                chunk = s.recv(4096)
                assert chunk, "stream closed"
                data += chunk
        return json.loads(data.split(b"data: ", 1)[1].split(b"\n\n", 1)[0])

    def wait(self, pred, what, timeout=8.0):
        end = time.time() + timeout
        last = None
        while time.time() < end:
            try:
                last = self.status()
                if pred(last):
                    return last
            except Exception as e:  # noqa: BLE001 - dev test: surface last observation
                last = repr(e)
            time.sleep(0.1)
        raise AssertionError(f"timeout waiting for {what}; last={last}")

    def drive_for(self, seconds, throttle, steering=0, source="manual"):
        """Gửi setpoint đều đặn (giống dashboard) kèm epoch hiện hành của Controller."""
        end = time.time() + seconds
        while time.time() < end:
            epoch = self.status().get("epoch")
            self.api("/api/drive", {"action": "set", "throttle": throttle, "steering": steering,
                                    "epoch": epoch, "source": source})
            time.sleep(0.08)

    def sample_keys(self, epoch, mask):
        code, ticket = self.api("/api/drive", {"action": "keys-ticket1", "epoch": epoch})
        if code == 409:
            return False  # The Controller has already retired on reported SAFE.
        assert code == 200, (code, ticket)
        code, result = self.api("/api/drive", {"action": "keys1", "epoch": epoch, "ticket": ticket["ticket"], "mask": mask})
        assert code in (200, 409), (code, result)
        return code == 200


def arm(st, action="unstop"):
    st.wait(lambda s: s.get("conn") == "authenticated" and s.get("peer") == "online", "authenticated + peer online")
    code, body = st.api("/api/drive", {"action": action, "epoch": st.status()["epoch"]})
    assert code in (200, 202), (code, body)
    st.wait(lambda s: s.get("op") in ("armed_wait_input", "publishing"), "armed")


def test_arm_move_stop_is_stationary(d):
    st = Stack(d)
    try:
        s0 = st.wait(lambda s: s.get("conn") == "authenticated" and s.get("peer") == "online", "ready")
        p0 = st.pose()
        assert p0["valid"] == 1 and p0["v"] == 0.0, p0
        # F02: không có chuyển động / UNSTOP tự động trong lúc chưa arm.
        time.sleep(0.8)
        assert st.pose()["x"] == p0["x"] and st.status()["op"] == "stopped", st.status()
        # setpoint khác 0 khi chưa arm bị từ chối và pose không đổi.
        code, _ = st.api("/api/drive", {"action": "set", "throttle": 60, "steering": 0, "epoch": s0["epoch"], "source": "manual"})
        assert code == 409 and st.pose()["x"] == p0["x"], code

        arm(st)
        st.wait(lambda s: s["vehicle_status"].get("valid"), "first current VehicleStatus")
        st.drive_for(1.5, 60)
        moved = st.pose()
        assert moved["x"] > p0["x"] + 0.3 and moved["th_pct"] != 0, (p0, moved)
        vs = st.wait(lambda s: s.get("vehicle_status", {}).get("valid") and s["vehicle_status"]["control_mode"] == 1, "vehicle CONTROLLED")
        assert vs["telemetry"]["valid"] is True, vs

        # STOP: viewer thấy đứng yên NGAY và giữ đứng yên (không trôi sau SAFE).
        code, body = st.api("/api/drive", {"action": "stop"})
        assert code == 200, (code, body)
        st.wait(lambda s: s.get("vehicle_status", {}).get("valid") and s["vehicle_status"]["control_mode"] == 0 and
                s["vehicle_status"]["reason"] == 4, "vehicle SAFE reason EXPLICIT_STOP")
        deadline = time.monotonic() + 1.0
        a = st.pose()
        while a["status"] != 0 and time.monotonic() < deadline:
            a = st.pose()
        time.sleep(1.0)
        b = st.pose()
        assert a["status"] == b["status"] == 0 and a["v"] == b["v"] == 0.0, (a, b)
        assert a["seq"] < b["seq"] and (a["x"], a["y"], a["th"]) == (b["x"], b["y"], b["th"]), (a, b)
        assert st.status()["op"] == "stopped", st.status()
        # Sau STOP một lệnh set muộn (epoch cũ) không thể làm xe chạy lại.
        st.api("/api/drive", {"action": "set", "throttle": 60, "steering": 0, "epoch": s0["epoch"], "source": "manual"})
        time.sleep(0.6)
        c = st.pose()
        assert (c["x"], c["y"]) == (b["x"], b["y"]) and c["v"] == 0.0, (b, c)
    finally:
        st.close()


def test_collision_goes_through_fault_path_and_does_not_rearm(d):
    st = Stack(d)
    try:
        map_port = free_port()
        roster = Path(d) / "map-roster.tsv"
        roster.write_text(f"map-roster-v1\nveh_01\t{st.vis_port}\t0\n")
        st.spawn("map", [sys.executable, "scripts/dev/vctl-map.py", "--port", str(map_port),
                         "--roster", str(roster), "--world", "default"], {})

        def map_pose():
            with urllib.request.urlopen(f"http://127.0.0.1:{map_port}/poses", timeout=1) as response:
                data = json.load(response)
            assert len(data["obstacles"]) == 2
            slot = data["vehicles"]["veh_01"]
            assert slot["state"] == "fresh", slot
            return slot["pose"]

        arm(st, "arm-keys1")
        epoch = st.status()["epoch"]
        assert st.sample_keys(epoch, 0)
        deadline = time.time() + 25
        max_x = 0.0
        fault_seen = False
        while time.time() < deadline and not fault_seen:
            status = st.status()
            vs = status.get("vehicle_status", {})
            fault_seen = bool(vs.get("valid")) and vs["control_mode"] == 0 and vs["reason"] == 6
            if not fault_seen:
                st.sample_keys(epoch, 1)
            p = st.pose()
            max_x = max(max_x, p["x"])
            time.sleep(0.06)
        # Va chạm => Agent vào đường lỗi (SAFE, BACKEND_FAULT); xe đã chạy đến sát vật cản (x in [12,13]) rồi dừng.
        assert fault_seen, "không thấy SAFE reason BACKEND_FAULT sau khi lái vào vật cản"
        assert 9.0 < max_x < 12.0, max_x
        st.wait(lambda s: s.get("op") == "stopped", "controller retired to STOPPED")
        time.sleep(1.0)
        after = st.pose()
        assert after["v"] == 0.0 and abs(after["x"] - max_x) < 0.15, (after, max_x)
        mapped = map_pose()
        assert abs(mapped["x"] - after["x"]) < 0.001 and mapped["v"] == 0, mapped
        # Không tự mở khóa: setpoint với epoch hiện hành vẫn bị từ chối vì chưa UNSTOP có chủ đích.
        status = st.status()
        code, _ = st.api("/api/drive", {"action": "set", "throttle": 60, "steering": 0, "epoch": status["epoch"], "source": "manual"})
        assert code == 409 and status["op"] == "stopped", (code, status)
        time.sleep(0.6)
        assert st.pose()["v"] == 0.0
        assert map_pose() == mapped
        print(f"aggregate map: static collision, SAFE/BACKEND_FAULT, stationary actual pose {mapped}")
    finally:
        st.close()


if __name__ == "__main__":
    for fn in (test_arm_move_stop_is_stationary, test_collision_goes_through_fault_path_and_does_not_rearm):
        with tempfile.TemporaryDirectory(prefix="vctl-spatial-") as d:
            fn(d)
        print(f"PASS {fn.__name__}")
    print("test_spatial_real: ALL 2 TESTS PASSED (real Server + Agent(spatial) + Controller on loopback; simulation, NOT hardware)")
