#!/usr/bin/env python3
"""scripts/dev/vctl-fleet.sh against STUB binaries (no OpenSSL, no real Server/Agent/Controller).

Verifies the launcher's own contract only: argument validation, pairs.tsv format/permissions, unique random
PSKs, PSK/token only via environment (never argv), per-car ports and spawn index, readiness wait, early-exit
detection, port-conflict refusal, stop cleanup. It does NOT prove the real binaries interoperate.

Run: python3 tests/test_fleet_script.py
"""
import json
import os
import random
import re
import socket
import stat
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCRIPT = os.path.join(ROOT, "scripts", "dev", "vctl-fleet.sh")

STUB = r'''#!/usr/bin/env python3
import json, os, signal, socket, sys, time
role = os.path.basename(sys.argv[0])
argv = sys.argv[1:]
def opt(name):
    return argv[argv.index(name) + 1] if name in argv else None
if role == "vctl-server": port = int(opt("--port")); tag = "server"
elif role == "vctl-vehicle-agent": port = int(os.environ["VCTL_VISUALIZER_PORT"]); tag = opt("--id")
else: port = int(opt("--drive-port")); tag = opt("--id")
mode = os.environ.get("STUB_DIE_ROLE")
if mode and mode == tag: sys.exit(3)
rec = {"argv": argv, "psk": os.environ.get("VCTL_PSK_HEX"), "token": os.environ.get("VCTL_DRIVE_TOKEN"),
       "spawn": os.environ.get("VCTL_SPAWN_INDEX"), "open": os.environ.get("VCTL_OPEN_ARENA")}
with open(os.path.join(os.environ["STUB_LOG"], tag + ".json"), "w") as f: json.dump(rec, f)
s = socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(("127.0.0.1", port)); s.listen(8)
signal.signal(signal.SIGTERM, lambda *a: sys.exit(0))
# Controller stub: chỉ trả trạng thái khi có đúng token; STUB_NOAUTH=<tag> giả lập "cổng mở nhưng chưa xác thực".
tok = os.environ.get("VCTL_DRIVE_TOKEN")
while True:
    if role != "vctl-controller":
        time.sleep(0.2); continue
    s.settimeout(0.2)
    try: c, _ = s.accept()
    except Exception: continue
    try:
        c.settimeout(2.0)
        buf = bytearray()
        while b"\r\n\r\n" not in buf and len(buf) < 4096:
            chunk = c.recv(4096 - len(buf))
            if not chunk:
                break
            buf.extend(chunk)
        data = buf.decode("latin1")
        if not data:
            continue
        ok = ("X-VCTL-Token: " + tok) in data and data.startswith("GET /api/status")
        if os.environ.get("STUB_NOAUTH") == tag: body = '{"conn":"connecting","peer":"offline"}'
        else: body = '{"conn":"authenticated","peer":"online"}'
        if ok: c.sendall(("HTTP/1.1 200 OK\r\nContent-Length: %d\r\n\r\n%s" % (len(body), body)).encode())
        else: c.sendall(b"HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\n\r\n")
    except Exception: pass   # client đóng sớm (probe cổng) không được làm stub thoát
    finally: c.close()
'''

failures = 0


def check(cond, what):
    global failures
    if not cond:
        failures += 1
        print("FAIL:", what)


def free_ports(count):
    socks = [socket.socket() for _ in range(count)]
    for s in socks:
        s.bind(("127.0.0.1", 0))
    ports = sorted(s.getsockname()[1] for s in socks)
    for s in socks:
        s.close()
    return ports


def _bindable(port):
    with socket.socket() as s:
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            s.bind(("127.0.0.1", port))
            return True
        except OSError:
            return False


def free_base():
    """Base port for one fleet run: server=base, vis=base+100.., drive=base+300.. (up to 16 each).

    Chosen BELOW the Linux ephemeral range (32768+) so outgoing connections of other tests running in the
    same `make test` cannot occupy a stub's port between this check and the stub's bind (observed flake:
    EADDRINUSE in controller_16). Every port the run needs is verified bindable now.
    """
    rng = random.Random()
    for _ in range(200):
        base = rng.randrange(20000, 32000 - 320)
        needed = [base] + list(range(base + 100, base + 116)) + list(range(base + 300, base + 316))
        if all(_bindable(p) for p in needed):
            return base
    raise AssertionError("no free port block below the ephemeral range")


def setup(tmp):
    bindir = os.path.join(tmp, "bin")
    os.makedirs(bindir)
    for name in ("vctl-server", "vctl-vehicle-agent", "vctl-controller"):
        path = os.path.join(bindir, name)
        with open(path, "w") as f:
            f.write(STUB)
        os.chmod(path, 0o755)
    logdir = os.path.join(tmp, "stublog")
    os.makedirs(logdir)
    return bindir, logdir


def run(tmp, bindir, logdir, args, extra_env=None, ports=None):
    base = ports or free_base()
    env = dict(os.environ, VCTL_BIN_DIR=bindir, VCTL_FLEET_DIR=os.path.join(tmp, "run"), STUB_LOG=logdir,
               VCTL_SERVER_PORT=str(base), VCTL_VIS_BASE=str(base + 100), VCTL_DRIVE_BASE=str(base + 300))
    env.update(extra_env or {})
    proc = subprocess.run(["bash", SCRIPT] + args, env=env, capture_output=True, text=True, timeout=60)
    if os.environ.get("FLEET_TEST_DEBUG") and proc.returncode != 0:
        rundir = env["VCTL_FLEET_DIR"]
        for name in sorted(os.listdir(rundir)) if os.path.isdir(rundir) else []:
            if name.endswith(".log") and os.path.getsize(os.path.join(rundir, name)):
                print(f"--- {name}:", open(os.path.join(rundir, name)).read()[-400:], file=sys.stderr)
    return proc, env, base


def stop(tmp, bindir, logdir, env):
    return subprocess.run(["bash", SCRIPT, "stop"], env=env, capture_output=True, text=True, timeout=30)


def scenario_start_stop(n):
    with tempfile.TemporaryDirectory() as tmp:
        bindir, logdir = setup(tmp)
        proc, env, base = run(tmp, bindir, logdir, ["start", str(n)])
        try:
            check(proc.returncode == 0, f"start {n} exit 0 (got {proc.returncode}): {proc.stderr[-300:]}")
            rundir = env["VCTL_FLEET_DIR"]
            urlfile = os.path.join(rundir, "dashboard_url.txt")
            if proc.returncode != 0:
                return
            with open(urlfile) as f:
                url = f.read().strip()
            m = re.fullmatch(r"http://127\.0\.0\.1:(\d+)/#token=([0-9a-f]{48})&n=(\d+)&vis=(\d+)&drive=(\d+)", url)
            check(m is not None, "private dashboard URL contains token/n/vis/drive")
            if not m:
                return
            drive, token = int(m.group(1)), m.group(2)
            check(int(m.group(3)) == n and int(m.group(4)) == base + 100 and drive == base + 300, "URL fields")
            check(stat.S_IMODE(os.stat(rundir).st_mode) == 0o700, "run dir is 0700")
            check(stat.S_IMODE(os.stat(os.path.join(rundir, "pairs.tsv")).st_mode) == 0o600, "pairs.tsv is 0600")
            check(stat.S_IMODE(os.stat(os.path.join(rundir, "dashboard_url.txt")).st_mode) == 0o600, "url file 0600")

            rows = [l.split("\t") for l in open(os.path.join(rundir, "pairs.tsv")).read().splitlines()]
            check(len(rows) == n and all(len(r) == 5 for r in rows), "pairs.tsv has N rows x 5 columns")
            secrets = [r[2] for r in rows] + [r[4] for r in rows]
            check(all(re.fullmatch(r"[0-9a-f]{64}", s) for s in secrets), "every PSK is 64 hex digits")
            check(len(set(secrets)) == 2 * n, "all PSKs distinct")
            check(len({r[0] for r in rows}) == n and len({r[1] for r in rows} | {r[3] for r in rows}) == 2 * n,
                  "pair/controller/vehicle ids unique")

            srv = json.load(open(os.path.join(logdir, "server.json")))
            check(srv["argv"][srv["argv"].index("--listen") + 1] == "127.0.0.1", "server listens on loopback only")
            check(srv["argv"][srv["argv"].index("--pairs-file") + 1] == os.path.join(rundir, "pairs.tsv"), "pairs-file path")
            for i, r in enumerate(rows):
                tag = f"{i + 1:02d}"
                ctl = json.load(open(os.path.join(logdir, f"ctl_{tag}.json")))
                veh = json.load(open(os.path.join(logdir, f"veh_{tag}.json")))
                check(ctl["psk"] == r[2] and veh["psk"] == r[4], f"car {tag}: PSKs match pairs.tsv via env")
                check(ctl["token"] == token, f"car {tag}: controller got the dashboard token via env")
                check(veh["spawn"] == str(i) and veh["open"] == "1" and veh["argv"][veh["argv"].index("--backend") + 1] == "spatial", f"car {tag}: spawn index/open arena")
                check(ctl["argv"][ctl["argv"].index("--drive-port") + 1] == str(base + 300 + i), f"car {tag}: drive port")
                check(ctl["argv"][ctl["argv"].index("--drive-allow-origin") + 1] == f"http://127.0.0.1:{base + 300}",
                      f"car {tag}: allow-origin is the dashboard origin")
                check(ctl["argv"][ctl["argv"].index("--id") + 1] == r[1] and veh["argv"][veh["argv"].index("--id") + 1] == r[3],
                      f"car {tag}: ids match pairs.tsv")
                flat = " ".join(ctl["argv"] + veh["argv"])
                check(r[2] not in flat and r[4] not in flat and token not in flat, f"car {tag}: no secret in argv")
            check(token not in proc.stdout + proc.stderr and not any(s in proc.stdout + proc.stderr for s in secrets),
                  "PSKs and token never printed")

            st = subprocess.run(["bash", SCRIPT, "status"], env=env, capture_output=True, text=True, timeout=30)
            check(st.returncode == 0 and f"{2 * n + 1}/{2 * n + 1}" in st.stdout, "status reports all processes alive")

            again = subprocess.run(["bash", SCRIPT, "start", str(n)], env=env, capture_output=True, text=True, timeout=30)
            check(again.returncode != 0 and "đã có phiên" in again.stderr, "second start refused while running")
        finally:
            st = stop(tmp, bindir, logdir, env)
        check(st.returncode == 0, "stop exit 0")
        rundir = env["VCTL_FLEET_DIR"]
        check(not os.path.exists(os.path.join(rundir, "pairs.tsv")) and not os.path.exists(os.path.join(rundir, "token")),
              "stop removes pairs.tsv/token/url")
        time.sleep(0.3)
        for off in (0, 100, 300):
            with socket.socket() as s:
                check(s.connect_ex(("127.0.0.1", base + off)) != 0, f"port {base + off} closed after stop")


def scenario_validation():
    with tempfile.TemporaryDirectory() as tmp:
        bindir, logdir = setup(tmp)
        for bad in ("0", "17", "-1", "abc", "1.5", "", "08", "18446744073709551617"):
            proc, env, _ = run(tmp, bindir, logdir, ["start", bad])
            check(proc.returncode != 0 and "N phải từ 1 đến 16" in proc.stderr, f"N={bad!r} rejected")
            check(not os.path.exists(os.path.join(env["VCTL_FLEET_DIR"], "pairs.tsv")), f"N={bad!r} created no secrets")
        proc, env, _ = run(tmp, bindir, logdir, ["start", "2"], extra_env={"VCTL_BIN_DIR": os.path.join(tmp, "nope")})
        check(proc.returncode != 0 and "thiếu" in proc.stderr, "missing binaries refused")
        proc, env, base = run(tmp, bindir, logdir, ["start", "2"], extra_env={"VCTL_VIS_BASE": "70000"})
        check(proc.returncode != 0, "invalid port range refused")
        base = free_base()
        proc, env, _ = run(tmp, bindir, logdir, ["start", "4"], ports=base,
                           extra_env={"VCTL_VIS_BASE": str(base + 1), "VCTL_DRIVE_BASE": str(base + 3)})
        check(proc.returncode != 0 and "chồng nhau" in proc.stderr, "overlapping port ranges refused")
        check(subprocess.run(["bash", SCRIPT, "bogus"], capture_output=True, text=True).returncode == 2, "usage exit 2")


def scenario_port_conflict_and_early_exit():
    with tempfile.TemporaryDirectory() as tmp:
        bindir, logdir = setup(tmp)
        base = free_base()
        with socket.socket() as blocker:
            blocker.bind(("127.0.0.1", base + 301)); blocker.listen(1)
            proc, env, _ = run(tmp, bindir, logdir, ["start", "3"], ports=base)
            check(proc.returncode != 0 and str(base + 301) in proc.stderr and "bị chiếm" in proc.stderr and
                  "VCTL_DRIVE_BASE" in proc.stderr, "busy port refused with override hint")
            check(blocker.fileno() >= 0, "blocking socket remains untouched")
            check(not os.path.exists(os.path.join(env["VCTL_FLEET_DIR"], "pairs.tsv")), "busy port created no secrets")
        base = free_base()
        proc, env, _ = run(tmp, bindir, logdir, ["start", "3"], ports=base, extra_env={"STUB_DIE_ROLE": "ctl_02"})
        check(proc.returncode != 0 and "controller_02" in proc.stderr, f"early exit of a controller reported: {proc.stderr[-200:]}")
        time.sleep(0.5)
        for off in (0, 100, 300):
            with socket.socket() as s:
                check(s.connect_ex(("127.0.0.1", base + off)) != 0, f"failed start left nothing on port {base + off}")
        check(not os.path.exists(os.path.join(env["VCTL_FLEET_DIR"], "pairs.tsv")), "failed start removed secrets")
        # Cổng mở nhưng Controller KHÔNG xác thực được: readiness phải thất bại (không coi cổng mở là sẵn sàng) và dọn sạch.
        base = free_base()
        proc, env, _ = run(tmp, bindir, logdir, ["start", "2"], ports=base, extra_env={"STUB_NOAUTH": "ctl_02"})
        check(proc.returncode != 0 and "chưa sẵn sàng" in proc.stderr, f"unauthenticated controller not 'ready': {proc.stderr[-200:]}")
        time.sleep(0.5)
        rundir = env["VCTL_FLEET_DIR"]
        check(not os.path.exists(os.path.join(rundir, "pairs.tsv")) and not os.path.exists(os.path.join(rundir, "psk")) and
              not os.path.exists(os.path.join(rundir, "token")), "readiness failure removed pairs/psk/token")
        for off in (0, 100, 300):
            with socket.socket() as s:
                check(s.connect_ex(("127.0.0.1", base + off)) != 0, f"readiness failure left nothing on port {base + off}")
        base = free_base()
        proc, env, _ = run(tmp, bindir, logdir, ["start", "1"], ports=base, extra_env={"VCTL_AUTO_SEED": "42"})
        try:
            check(proc.returncode == 0, f"start 1 with seed exit 0: {proc.stderr[-200:]}")
            if proc.returncode == 0:
                url = open(os.path.join(env["VCTL_FLEET_DIR"], "dashboard_url.txt")).read().strip()
                check(url.endswith("&seed=42"), f"seed appended to URL: {url}")
        finally:
            stop(tmp, bindir, logdir, env)


def scenario_demo_auto():
    with tempfile.TemporaryDirectory() as tmp:
        bindir, logdir = setup(tmp)
        base = free_base()
        proc, env, _ = run(tmp, bindir, logdir, ["start", "2"], ports=base, extra_env={"VCTL_DEMO_AUTO": "1"})
        try:
            check(proc.returncode == 0, f"start 2 with VCTL_DEMO_AUTO=1 exit 0: {proc.stderr[-200:]}")
            if proc.returncode == 0:
                url = open(os.path.join(env["VCTL_FLEET_DIR"], "dashboard_url.txt")).read().strip()
                m = re.search(r"&demo=1&demo_session=([0-9a-f]{32})$", url)
                check(m is not None, f"demo=1 and 32-hex demo_session appended to URL: {url}")
                if m:
                    check(m.group(1) not in proc.stdout + proc.stderr, "demo_session never printed")
                check("VCTL_DEMO_AUTO=1" in proc.stdout, "demo mode noted in launcher output")
        finally:
            stop(tmp, bindir, logdir, env)

        base = free_base()
        proc_bad, env_bad, _ = run(tmp, bindir, logdir, ["start", "2"], ports=base, extra_env={"VCTL_DEMO_AUTO": "2"})
        check(proc_bad.returncode != 0 and "VCTL_DEMO_AUTO" in proc_bad.stderr, "invalid VCTL_DEMO_AUTO rejected")
        check(not os.path.exists(os.path.join(env_bad["VCTL_FLEET_DIR"], "pairs.tsv")),
              "invalid VCTL_DEMO_AUTO created no secrets")


if __name__ == "__main__":
    scenario_validation()
    scenario_port_conflict_and_early_exit()
    scenario_demo_auto()
    for n in (1, 4, 16):
        scenario_start_stop(n)
    if failures:
        print(f"test_fleet_script: {failures} FAILURE(S)")
        sys.exit(1)
    print("test_fleet_script: PASS (stub binaries only; NOT real Server/Agent/Controller interoperability)")
