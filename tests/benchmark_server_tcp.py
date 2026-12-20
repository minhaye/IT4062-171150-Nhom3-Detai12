#!/usr/bin/env python3
"""Reproducible TCP benchmark for the production vctl-server (N = 1, 3, 8, 16 pairs).

Reuses the VCTL frame codec/auth helpers from tests/test_auth_listener.py and
tests/test_routing_tcp.py without modifying the VCTL protocol. Distinguishes:
- Offered workload (20 Hz per pair) vs achieved validated throughput.
- TCP mock forwarding/RTT latency vs end-to-end keyboard-to-vehicle latency.

Run: python3 tests/benchmark_server_tcp.py build/bin/vctl-server docs/benchmark_evidence
"""
import argparse
import contextlib
import csv
import os
from pathlib import Path
import platform
import secrets
import shutil
import signal
import socket
import statistics
import struct
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_auth_listener import auth_response, frame, read_frame
from test_routing_tcp import control, receipt

LOOPBACK = "127.0.0.1"
ONLINE = (4, b"\x01\x01")


def telemetry_payload(seq, control_seq, axes):
    return struct.pack("!IIhh", seq, control_seq, *axes)


def start_server_port(process, log_path):
    end = time.monotonic() + 10.0
    while time.monotonic() < end and process.poll() is None:
        for line in log_path.read_text().splitlines():
            if line.startswith("LISTENING "):
                return int(line.split()[2])
        time.sleep(0.02)
    raise RuntimeError("vctl-server failed to listen")


def proc_stats(pid):
    stat = Path(f"/proc/{pid}/stat").read_text().rsplit(")", 1)[1].split()
    uticks = int(stat[11])
    sticks = int(stat[12])
    rss_kib = hwm_kib = 0
    for line in Path(f"/proc/{pid}/status").read_text().splitlines():
        if line.startswith("VmRSS:"):
            rss_kib = int(line.split()[1])
        elif line.startswith("VmHWM:"):
            hwm_kib = int(line.split()[1])
    fd_count = len(list(Path(f"/proc/{pid}/fd").iterdir()))
    return uticks, sticks, rss_kib, hwm_kib, fd_count


def ss_established_count(port):
    if not shutil.which("ss"):
        return -1
    res = subprocess.run(
        ["ss", "-Htn", "state", "established", "(", "sport", "=", f":{port}", ")"],
        capture_output=True, text=True, timeout=3, check=False
    )
    if res.returncode != 0:
        return -1
    return len([ln for ln in res.stdout.splitlines() if ln.strip()])


def connect_pair(port, idx, keys, stack):
    def _login(identity):
        sock = stack.enter_context(socket.socket())
        sock.settimeout(3.0)
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        sock.connect((LOOPBACK, port))
        kind, nonce = read_frame(sock)
        assert kind == 1 and len(nonce) == 32, identity
        sock.sendall(auth_response(identity, keys[identity], nonce))
        assert read_frame(sock) == (3, b"\x00"), identity
        assert read_frame(sock) == (4, b"\x00\x00"), identity
        return sock

    c = _login(f"controller_{idx:02d}")
    v = _login(f"vehicle_{idx:02d}")
    assert read_frame(c) == ONLINE
    assert read_frame(v) == ONLINE
    return c, v


def pct(sorted_vals, p):
    if not sorted_vals:
        return 0.0
    idx = (p * len(sorted_vals) + 99) // 100 - 1
    idx = max(0, min(len(sorted_vals) - 1, idx))
    return sorted_vals[idx]


def summarize_ms(vals):
    s = sorted(vals)
    return {
        "min": s[0],
        "median": statistics.median(s),
        "mean": statistics.mean(s),
        "p95": pct(s, 95),
        "p99": pct(s, 99),
        "max": s[-1],
    }


def run_single(server_bin, pairs_count, rep, warmup_s, measure_s, raw_writer):
    with tempfile.TemporaryDirectory(prefix="vctl-bench-") as tmp:
        tmp_path = Path(tmp)
        config = tmp_path / "pairs.tsv"
        keys = {}
        with os.fdopen(os.open(config, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600), "w") as f:
            for i in range(1, pairs_count + 1):
                c, v = f"controller_{i:02d}", f"vehicle_{i:02d}"
                keys[c], keys[v] = secrets.token_bytes(32), secrets.token_bytes(32)
                f.write(f"pair_{i:02d}\t{c}\t{keys[c].hex()}\t{v}\t{keys[v].hex()}\n")

        log_path = tmp_path / "server.log"
        with log_path.open("w") as log_file:
            proc = subprocess.Popen(
                [str(server_bin), "--listen", LOOPBACK, "--port", "0", "--pairs-file", str(config)],
                stdout=log_file, stderr=subprocess.STDOUT, start_new_session=True,
            )
            try:
                port = start_server_port(proc, log_path)
                _, _, _, _, fds_init = proc_stats(proc.pid)
                ctrl_lat_ms = []
                tel_fwd_ms = []
                rtt_lat_ms = []
                invalid_exchanges = 0
                ctrl_ok = 0
                tel_ok = 0

                with contextlib.ExitStack() as stack:
                    pairs = {i: connect_pair(port, i, keys, stack) for i in range(1, pairs_count + 1)}
                    ss_conn = ss_established_count(port)
                    _, _, rss_conn, hwm_conn, fds_conn = proc_stats(proc.pid)

                    seq = 1
                    # Warm-up phase (20 Hz)
                    warm_end = time.monotonic() + warmup_s
                    while time.monotonic() < warm_end:
                        tick = time.monotonic()
                        for i, (c, v) in pairs.items():
                            c.sendall(control(seq, i, -i))
                            assert read_frame(v) == (5, struct.pack("!Ihh", seq, i, -i))
                            v.sendall(receipt(seq) + frame(8, telemetry_payload(seq, seq, (i, -i))))
                            assert read_frame(c) == (8, telemetry_payload(seq, seq, (i, -i)))
                        seq += 1
                        time.sleep(max(0.0, tick + 0.05 - time.monotonic()))

                    # Measurement phase (20 Hz)
                    clk_tck = os.sysconf("SC_CLK_TCK")
                    u0, s0, _, _, _ = proc_stats(proc.pid)
                    t_start = time.monotonic()
                    meas_end = t_start + measure_s
                    rounds = 0
                    while time.monotonic() < meas_end:
                        tick = time.monotonic()
                        for i, (c, v) in pairs.items():
                            t_sub = time.monotonic_ns()
                            c.sendall(control(seq, i, -i))
                            kf, pf = read_frame(v)
                            t_v_ctrl = time.monotonic_ns()
                            if (kf, pf) != (5, struct.pack("!Ihh", seq, i, -i)):
                                invalid_exchanges += 1
                                continue
                            ctrl_ok += 1
                            v.sendall(receipt(seq))
                            tel_pl = telemetry_payload(seq, seq, (i, -i))
                            t_v_tel = time.monotonic_ns()
                            v.sendall(frame(8, tel_pl))
                            kt, pt = read_frame(c)
                            t_c_tel = time.monotonic_ns()
                            if (kt, pt) != (8, tel_pl):
                                invalid_exchanges += 1
                                continue
                            tel_ok += 1
                            c_ms = (t_v_ctrl - t_sub) / 1e6
                            tf_ms = (t_c_tel - t_v_tel) / 1e6
                            r_ms = (t_c_tel - t_sub) / 1e6
                            ctrl_lat_ms.append(c_ms)
                            tel_fwd_ms.append(tf_ms)
                            rtt_lat_ms.append(r_ms)
                            if raw_writer and rep == 1 and rounds < 20:
                                raw_writer.writerow((pairs_count, rep, i, seq, f"{c_ms:.4f}", f"{tf_ms:.4f}", f"{r_ms:.4f}"))
                        seq += 1
                        rounds += 1
                        time.sleep(max(0.0, tick + 0.05 - time.monotonic()))
                    elapsed_s = time.monotonic() - t_start
                    u1, s1, rss_end, hwm_end, fds_peak = proc_stats(proc.pid)
                    cpu_pct = ((u1 - u0) + (s1 - s0)) / clk_tck / elapsed_s * 100.0

                # Wait for cleanup after disconnect
                deadline = time.monotonic() + 3.0
                fds_post = fds_peak
                while time.monotonic() < deadline:
                    fds_post = proc_stats(proc.pid)[4]
                    if fds_post == fds_init:
                        break
                    time.sleep(0.025)
                ss_post = ss_established_count(port)
            finally:
                if proc.poll() is None:
                    proc.terminate()
                    try:
                        proc.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait(timeout=2)

        offered_hz = rounds * pairs_count / elapsed_s
        achieved_ctrl_hz = ctrl_ok / elapsed_s
        achieved_tel_hz = tel_ok / elapsed_s
        cs = summarize_ms(ctrl_lat_ms)
        rs = summarize_ms(rtt_lat_ms)
        ts = summarize_ms(tel_fwd_ms)
        return {
            "pairs": pairs_count, "clients": 2 * pairs_count, "rep": rep,
            "elapsed_s": elapsed_s, "rounds": rounds,
            "offered_msg_s": offered_hz,
            "achieved_ctrl_msg_s": achieved_ctrl_hz,
            "achieved_tel_msg_s": achieved_tel_hz,
            "ctrl_min_ms": cs["min"], "ctrl_median_ms": cs["median"], "ctrl_mean_ms": cs["mean"],
            "ctrl_p95_ms": cs["p95"], "ctrl_p99_ms": cs["p99"], "ctrl_max_ms": cs["max"],
            "rtt_min_ms": rs["min"], "rtt_median_ms": rs["median"], "rtt_mean_ms": rs["mean"],
            "rtt_p95_ms": rs["p95"], "rtt_p99_ms": rs["p99"], "rtt_max_ms": rs["max"],
            "tel_median_ms": ts["median"], "tel_p95_ms": ts["p95"], "tel_max_ms": ts["max"],
            "cpu_pct": cpu_pct, "rss_kib": max(rss_conn, rss_end), "hwm_kib": max(hwm_conn, hwm_end),
            "fds_init": fds_init, "fds_conn": fds_conn, "fds_post": fds_post,
            "ss_conn": ss_conn, "ss_post": ss_post, "invalid": invalid_exchanges,
        }


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("server", type=Path)
    parser.add_argument("out_dir", type=Path)
    parser.add_argument("--reps", type=int, default=3)
    parser.add_argument("--warmup", type=float, default=2.0)
    parser.add_argument("--duration", type=float, default=10.0)
    args = parser.parse_args()

    server_bin = args.server.resolve()
    args.out_dir.mkdir(parents=True, exist_ok=True)

    runs_path = args.out_dir / "benchmark_runs.tsv"
    summary_path = args.out_dir / "benchmark_summary.csv"
    raw_path = args.out_dir / "benchmark_raw_sample.tsv"
    env_path = args.out_dir / "environment.txt"

    git_sha = subprocess.check_output(["git", "rev-parse", "--short", "HEAD"], text=True).strip()
    cxx_ver = subprocess.check_output(["g++", "--version"], text=True).splitlines()[0]
    env_path.write_text(
        f"git_sha={git_sha}\n"
        f"uname={platform.platform()}\n"
        f"cpu_count={os.cpu_count()}\n"
        f"compiler={cxx_ver}\n"
        f"build_flags=-std=c++17 -Wall -Wextra -Wpedantic -O2 -g\n"
        f"workload=warmup {args.warmup}s + measure {args.duration}s @ 20 Hz/pair, reps={args.reps}\n"
        f"command={' '.join(sys.argv)}\n"
    )

    all_rows = []
    with raw_path.open("w", newline="") as raw_f:
        raw_writer = csv.writer(raw_f, delimiter="\t")
        raw_writer.writerow(("pairs", "rep", "pair_id", "seq", "ctrl_fwd_ms", "tel_fwd_ms", "rtt_ms"))
        for n in (1, 3, 8, 16):
            for rep in range(1, args.reps + 1):
                row = run_single(server_bin, n, rep, args.warmup, args.duration, raw_writer)
                all_rows.append(row)
                print(
                    f"N={n:2d} rep={rep}: offered={row['offered_msg_s']:.1f}/s "
                    f"ctrl={row['achieved_ctrl_msg_s']:.1f}/s tel={row['achieved_tel_msg_s']:.1f}/s "
                    f"ctrl_med={row['ctrl_median_ms']:.3f}ms rtt_med={row['rtt_median_ms']:.3f}ms "
                    f"rtt_p95={row['rtt_p95_ms']:.3f}ms cpu={row['cpu_pct']:.2f}% "
                    f"rss={row['rss_kib']}KiB fds={row['fds_init']}->{row['fds_conn']}->{row['fds_post']} "
                    f"invalid={row['invalid']}",
                    flush=True,
                )
                assert row["invalid"] == 0, row
                assert row["fds_post"] == row["fds_init"], row

    fields = list(all_rows[0].keys())
    with runs_path.open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=fields, delimiter="\t")
        w.writeheader()
        for r in all_rows:
            w.writerow({k: (f"{v:.4f}" if isinstance(v, float) else v) for k, v in r.items()})

    sum_fields = [
        "pairs", "clients", "reps", "offered_msg_s", "achieved_ctrl_msg_s", "achieved_tel_msg_s",
        "ctrl_min_ms", "ctrl_median_ms", "ctrl_mean_ms", "ctrl_p95_ms", "ctrl_p99_ms", "ctrl_max_ms",
        "rtt_min_ms", "rtt_median_ms", "rtt_mean_ms", "rtt_p95_ms", "rtt_p99_ms", "rtt_max_ms",
        "cpu_mean_pct", "rss_max_kib", "fds_init", "fds_conn", "fds_post", "ss_conn", "ss_post", "invalid_sum",
    ]
    with summary_path.open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=sum_fields)
        w.writeheader()
        for n in (1, 3, 8, 16):
            sub = [r for r in all_rows if r["pairs"] == n]
            w.writerow({
                "pairs": n,
                "clients": 2 * n,
                "reps": len(sub),
                "offered_msg_s": f"{statistics.mean(r['offered_msg_s'] for r in sub):.2f}",
                "achieved_ctrl_msg_s": f"{statistics.mean(r['achieved_ctrl_msg_s'] for r in sub):.2f}",
                "achieved_tel_msg_s": f"{statistics.mean(r['achieved_tel_msg_s'] for r in sub):.2f}",
                "ctrl_min_ms": f"{min(r['ctrl_min_ms'] for r in sub):.4f}",
                "ctrl_median_ms": f"{statistics.median(r['ctrl_median_ms'] for r in sub):.4f}",
                "ctrl_mean_ms": f"{statistics.mean(r['ctrl_mean_ms'] for r in sub):.4f}",
                "ctrl_p95_ms": f"{statistics.mean(r['ctrl_p95_ms'] for r in sub):.4f}",
                "ctrl_p99_ms": f"{statistics.mean(r['ctrl_p99_ms'] for r in sub):.4f}",
                "ctrl_max_ms": f"{max(r['ctrl_max_ms'] for r in sub):.4f}",
                "rtt_min_ms": f"{min(r['rtt_min_ms'] for r in sub):.4f}",
                "rtt_median_ms": f"{statistics.median(r['rtt_median_ms'] for r in sub):.4f}",
                "rtt_mean_ms": f"{statistics.mean(r['rtt_mean_ms'] for r in sub):.4f}",
                "rtt_p95_ms": f"{statistics.mean(r['rtt_p95_ms'] for r in sub):.4f}",
                "rtt_p99_ms": f"{statistics.mean(r['rtt_p99_ms'] for r in sub):.4f}",
                "rtt_max_ms": f"{max(r['rtt_max_ms'] for r in sub):.4f}",
                "cpu_mean_pct": f"{statistics.mean(r['cpu_pct'] for r in sub):.2f}",
                "rss_max_kib": max(r["rss_kib"] for r in sub),
                "fds_init": sub[0]["fds_init"],
                "fds_conn": sub[0]["fds_conn"],
                "fds_post": sub[0]["fds_post"],
                "ss_conn": sub[0]["ss_conn"],
                "ss_post": sub[0]["ss_post"],
                "invalid_sum": sum(r["invalid"] for r in sub),
            })
    print(f"Benchmark complete. Evidence written to {args.out_dir}")


if __name__ == "__main__":
    main()
