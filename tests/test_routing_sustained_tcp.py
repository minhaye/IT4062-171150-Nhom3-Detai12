#!/usr/bin/env python3
"""Opt-in Linux loopback qualification of vctl-server with VCTL mock peers.

Observational limitations (mock peers only; not a CI gate or hardware test):
1. Recorded monotonic_ns latencies include serial Python driver loop overhead
   across healthy pairs rather than isolated per-socket server latency.
2. Final round receipt_submission timestamp records client submission, not proof
   that the Server processed the final receipt.
3. Slow-reader recv(64) drains raw TCP bytes only (not VCTL frame validation).
4. Phase round-count check (count >= duration * 10) is an observational workload
   sanity threshold, not a lecturer or protocol requirement.
"""

import argparse
from concurrent.futures import ThreadPoolExecutor
import contextlib
import csv
import os
from pathlib import Path
import select
import secrets
import shutil
import signal
import socket
import statistics
import struct
import subprocess
import tempfile
import threading
import time

from test_auth_listener import auth_response, frame, read_frame
from test_routing_tcp import control, receipt


LOOPBACK = "127.0.0.1"
ONLINE = (4, b"\x01\x01")
FAILED = (4, b"\x00\x03")
HEALTHY = range(1, 9)
SLOW = range(9, 16)


def telemetry(sequence, control_seq, axes):
    return struct.pack("!IIhh", sequence, control_seq, *axes)


def connect(port, identity, key, stack, slow=False):
    sock = stack.enter_context(socket.socket())
    sock.settimeout(3)
    sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    if slow:
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1024)
    sock.connect((LOOPBACK, port))
    kind, nonce = read_frame(sock)
    assert kind == 1 and len(nonce) == 32, identity
    sock.sendall(auth_response(identity, key, nonce))
    assert read_frame(sock) == (3, b"\x00"), identity
    assert read_frame(sock) == (4, b"\x00\x00"), identity
    print(f"login unix_ns={time.time_ns()} {identity} port={sock.getsockname()[1]} "
          f"rcvbuf={sock.getsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF)}", flush=True)
    return sock


def verify_online(controller, vehicle):
    assert read_frame(controller) == ONLINE
    assert read_frame(vehicle) == ONLINE


def exchange(pairs, ids, seq, writer=None, phase=""):
    # Submit to all Controllers before reading any response. One outstanding
    # command per healthy pair; give each pair distinct axes to detect crosswire.
    submitted, received, receipted, feedback = {}, {}, {}, {}
    for i in ids:
        submitted[i] = time.monotonic_ns()
        pairs[i][0].sendall(control(seq, i, -i))
    for i in ids:
        controller, vehicle = pairs[i]
        assert read_frame(vehicle) == (5, struct.pack("!Ihh", seq, i, -i)), (i, seq)
        received[i] = time.monotonic_ns()
        vehicle.sendall(receipt(seq))
        receipted[i] = time.monotonic_ns()
        feedback[i] = telemetry(seq, seq, (i, -i))
        vehicle.sendall(frame(8, feedback[i]))
    for i in ids:
        assert read_frame(pairs[i][0]) == (8, feedback[i]), (i, seq)
        done = time.monotonic_ns()
        if writer:
            writer.writerow((phase, i, seq, submitted[i], received[i], receipted[i], done))


def pressure(pairs, duration, interval, results, stop):
    """Pace replaceable telemetry; verify counterpart OFFLINE if a reader retires."""
    active = set(SLOW)
    attempts = dict.fromkeys(SLOW, 0)
    read_bytes = dict.fromkeys(SLOW, 0)
    started = time.monotonic()
    next_read = started
    sequence = 2  # prime sequence 1 was already exchanged on every pair
    while not stop.is_set() and time.monotonic() - started < duration and active:
        sources = {pairs[i][1]: i for i in active}
        ready, _, _ = select.select(list(sources), [], [], interval)
        for vehicle in ready:
            i = sources[vehicle]
            assert read_frame(vehicle) == FAILED, i
            active.remove(i)
            print(f"slow-retired unix_ns={time.time_ns()} pair={i} "
                  f"elapsed={time.monotonic()-started:.3f} attempts={attempts[i]}",
                  flush=True)
        if time.monotonic() >= next_read:
            # Three peers consume at most 64 bytes every 500 ms; four do not read.
            for i in sorted(active & {13, 14, 15}):
                controller = pairs[i][0]
                if select.select([controller], [], [], 0)[0]:
                    read_bytes[i] += len(controller.recv(64))
            next_read += .5
        for i in sorted(active):
            pairs[i][1].sendall(frame(8, telemetry(sequence, 0, (0, 0))))
            attempts[i] += 1
        sequence += 1
    results.update(active=sorted(active), attempts=attempts, slow_read_bytes=read_bytes)


def sample(output, label, pid, port):
    stat = Path(f"/proc/{pid}/stat").read_text().rsplit(")", 1)[1].split()
    status = Path(f"/proc/{pid}/status").read_text().splitlines()
    fds = Path(f"/proc/{pid}/fd")
    fd_count = len(list(fds.iterdir()))
    print(f"\n{label}\tmonotonic_ns={time.monotonic_ns()}\tunix_ns={time.time_ns()}"
          f"\tpid={pid}\tfds={fd_count}\tuticks={stat[11]}"
          f"\tsticks={stat[12]}\tCLK_TCK={os.sysconf('SC_CLK_TCK')}", file=output)
    for line in status:
        if line.startswith(("VmRSS:", "VmHWM:", "Threads:")):
            print(line, file=output)
    targets = {}
    for fd in sorted(fds.iterdir()):
        with contextlib.suppress(FileNotFoundError):
            targets[fd.name] = os.readlink(fd)
    print("fd_targets=" + repr(targets), file=output)
    if shutil.which("ss"):
        command = ["ss", "-tanpomi", f"( sport = :{port} or dport = :{port} )"]
        result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                text=True, timeout=2, check=False)
        print(f"ss exit={result.returncode}: {result.stdout}", file=output)
    else:
        print("ss NOT TESTED: command unavailable", file=output)
    output.flush()
    return fd_count


def start_port(process, log_path):
    end = time.monotonic() + 10
    while time.monotonic() < end and process.poll() is None:
        for line in log_path.read_text().splitlines():
            if line.startswith("LISTENING "):
                return int(line.split()[2])
        time.sleep(.02)
    raise RuntimeError("Server readiness failed; see server.log")


def test_replacement(port, pair, keys, stack):
    controller, vehicle = pair
    vehicle.sendall(b"BAD!\x03\x05\x00\x00")
    assert vehicle.recv(1) == b""
    assert read_frame(controller) == FAILED
    vehicle.close()
    controller.sendall(control(2, 16, -16))
    response = read_frame(controller)
    assert response == (10, b"\x03\x05"), ("expected PEER_OFFLINE/CONTROL_STATE", response)
    with connect(port, "vehicle_16", keys["vehicle_16"], stack) as replacement:
        verify_online(controller, replacement)
        controller.sendall(control(1, 16, -16))
        response = read_frame(controller)
        assert response == (10, b"\x05\x05"), ("expected retained watermark", response)
        controller.sendall(control(3, 16, -16))
        assert read_frame(replacement) == (5, struct.pack("!Ihh", 3, 16, -16))
        replacement.sendall(receipt(3) + frame(8, telemetry(1, 3, (16, -16))))
        assert read_frame(controller) == (8, telemetry(1, 3, (16, -16)))
        assert not select.select([replacement], [], [], .02)[0], "unexpected replay"
    assert read_frame(controller) == (4, b"\x00\x02")
    print("pair16: bad magic => boundary EOF/FAILED; offline control rejected; "
          "old seq=1 rejected; new Vehicle got only fresh seq=3; "
          "orderly Vehicle EOF => DISCONNECTED", flush=True)


def run_load(args, port, keys, pid, directory):
    def login(i, role, stack, slow=False):
        identity = f"{role}_{i:02d}"
        return connect(port, identity, keys[identity], stack, slow)

    with (directory / "resources.txt").open("w") as resources, \
         (directory / "latency.tsv").open("w") as latency:
        writer = csv.writer(latency, delimiter="\t")
        writer.writerow(("phase", "pair", "seq", "controller_submit_ns", "vehicle_control_ns",
                         "vehicle_receipt_submitted_ns", "controller_telemetry_ns"))
        startup_fds = sample(resources, "startup-idle", pid, port)
        if args.mode != "memcheck":
            assert startup_fds == 4, f"expected 4 startup descriptors, got {startup_fds}"
        else:
            assert startup_fds >= 4, f"unexpected memcheck startup descriptors: {startup_fds}"
        time.sleep(1)
        sample(resources, "startup-idle+1s", pid, port)
        with contextlib.ExitStack() as stack:
            pairs = {}
            for i in range(1, 17):
                c = login(i, "controller", stack, slow=i in SLOW)
                v = login(i, "vehicle", stack)
                verify_online(c, v)
                pairs[i] = (c, v)
            exchange(pairs, range(1, 17), 1)
            sample(resources, "all-16-active", pid, port)
            seq = 2
            for phase, duration in (("before", args.edge), ("during", args.stall),
                                    ("after", args.edge)):
                start = time.monotonic()
                pending_samples = [duration * .15, duration * .6, duration * .9]
                stop = threading.Event()
                result = {}
                with contextlib.ExitStack() as phase_cleanup:
                    if phase == "during":
                        pool = phase_cleanup.enter_context(ThreadPoolExecutor(max_workers=1))
                        phase_cleanup.callback(stop.set)
                        worker = pool.submit(pressure, pairs, duration, args.interval, result, stop)
                    count = 0
                    while time.monotonic() - start < duration:
                        tick = time.monotonic()
                        exchange(pairs, HEALTHY, seq, writer, phase)
                        count += 1
                        seq += 1
                        elapsed = time.monotonic() - start
                        if phase == "during" and count == 5:
                            test_replacement(port, pairs[16], keys, stack)
                        if pending_samples and elapsed >= pending_samples[0]:
                            sample(resources, f"{phase}-{len(pending_samples)}", pid, port)
                            pending_samples.pop(0)
                        time.sleep(max(0, tick + .05 - time.monotonic()))
                    if phase == "during":
                        stop.set()
                        worker.result(timeout=4)
                        print(f"pressure {result}", flush=True)
                        # Remove all seven slow pairs before the recovery phase.
                        for i in SLOW:
                            for sock in pairs[i]:
                                sock.close()
                    seconds = time.monotonic() - start
                    # Observational workload sanity check only, not a protocol/lecturer requirement.
                    assert count >= duration * 10, (phase, count, seconds)
                    print(f"{phase}: seconds={seconds:.3f} rounds={count} each; "
                          f"controls_sent/validated,receipts_submitted,telemetry_sent/validated="
                          f"{count * len(HEALTHY)} each", flush=True)
        wait_idle(pid, startup_fds)
        sample(resources, "post-load-idle", pid, port)
        for batch in range(1, 4):
            with contextlib.ExitStack() as churn:
                for i in range(1, 17):
                    c = login(i, "controller", churn)
                    v = login(i, "vehicle", churn)
                    verify_online(c, v)
                sample(resources, f"churn-{batch}-32-connected", pid, port)
            wait_idle(pid, startup_fds)
            sample(resources, f"churn-{batch}-idle", pid, port)
        time.sleep(1)
        sample(resources, "pre-shutdown-idle", pid, port)


def wait_idle(pid, expected_fds):
    end = time.monotonic() + 3
    while time.monotonic() < end:
        if len(list(Path(f"/proc/{pid}/fd").iterdir())) == expected_fds:
            return
        time.sleep(.025)
    raise AssertionError(f"Server did not return to its {expected_fds} startup descriptors")


def summarize(path):
    with path.open() as file:
        rows = list(csv.DictReader(file, delimiter="\t"))
    for phase in ("before", "during", "after"):
        for name, endpoint in (("control", "vehicle_control_ns"),
                               ("receipt_submission", "vehicle_receipt_submitted_ns"),
                               ("telemetry", "controller_telemetry_ns")):
            values = sorted((int(row[endpoint]) - int(row["controller_submit_ns"])) / 1e6
                            for row in rows if row["phase"] == phase)
            p95 = values[(95 * len(values) + 99) // 100 - 1]
            print(f"{phase} {name} n={len(values)} median={statistics.median(values):.3f} "
                  f"p95={p95:.3f} max={max(values):.3f} ms")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("server", type=Path)
    parser.add_argument("output", type=Path, help="new directory for private evidence")
    parser.add_argument("--mode", choices=("native", "trace", "memcheck"), default="native")
    parser.add_argument("--edge", type=float, default=5)
    parser.add_argument("--stall", type=float, default=24)
    parser.add_argument("--interval", type=float, default=.001,
                        help="seconds to wait for source notifications between paced sends")
    args = parser.parse_args()
    if not (1 <= args.edge <= 10 and 2 <= args.stall <= 40 and .0005 <= args.interval <= .05):
        parser.error("use edge 1–10 s, stall 2–40 s and interval 0.0005–0.05 s")
    args.output.mkdir(mode=0o700)
    directory = args.output.resolve()
    with tempfile.TemporaryDirectory(prefix="vctl-core-final-") as temporary:
        config = Path(temporary) / "pairs.tsv"
        keys = {}
        with os.fdopen(os.open(config, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600), "w") as file:
            for i in range(1, 17):
                c, v = f"controller_{i:02d}", f"vehicle_{i:02d}"
                keys[c], keys[v] = secrets.token_bytes(32), secrets.token_bytes(32)
                file.write(f"pair_{i:02d}\t{c}\t{keys[c].hex()}\t{v}\t{keys[v].hex()}\n")
        command = [str(args.server.resolve()), "--listen", LOOPBACK, "--port", "0",
                   "--pairs-file", str(config)]
        if args.mode == "trace":
            command[:0] = ["strace", "-qq", "-ttt", "-e", "trace=sendto,accept4,close",
                           "-e", "raw=sendto", "-o", str(directory / "syscalls.txt")]
        if args.mode == "memcheck":
            command[:0] = ["valgrind", "--track-fds=yes", "--leak-check=full",
                           "--show-leak-kinds=all", "--errors-for-leak-kinds=all",
                           "--error-exitcode=99", "--log-fd=2"]
        output = directory / "server.log"
        print(f"mode={args.mode} edge={args.edge} stall={args.stall} interval={args.interval} "
              f"command={command}", flush=True)
        with contextlib.ExitStack() as files:
            log = files.enter_context(output.open("w"))
            stderr = (files.enter_context((directory / "valgrind.txt").open("w"))
                      if args.mode == "memcheck" else subprocess.STDOUT)
            process = subprocess.Popen(command, stdout=log, stderr=stderr,
                                       start_new_session=True)
            pid = process.pid
            try:
                port = start_port(process, output)
                if args.mode == "trace":
                    children = Path(f"/proc/{pid}/task/{pid}/children").read_text().split()
                    assert len(children) == 1
                    pid = int(children[0])
                print(f"Server pid={pid}, launcher pid={process.pid}, port={port}", flush=True)
                run_load(args, port, keys, pid, directory)
            finally:
                if process.poll() is None:
                    # If startup failed before the tracee was identified, use only our child group.
                    if args.mode == "trace" and pid == process.pid:
                        os.killpg(process.pid, signal.SIGTERM)
                    else:
                        with contextlib.suppress(ProcessLookupError):
                            os.kill(pid, signal.SIGTERM)
                try:
                    status = process.wait(timeout=6)
                except subprocess.TimeoutExpired:
                    os.killpg(process.pid, signal.SIGKILL)
                    status = process.wait(timeout=4)
                gone = not Path(f"/proc/{pid}").exists()
                print(f"shutdown pid={pid} launcher_exit={status} proc_gone={gone}", flush=True)
        assert status == 0 and gone
    summarize(directory / "latency.tsv")
    print("PASS bounded sustained TCP workload and isolation (mock peers)")


if __name__ == "__main__":
    main()
