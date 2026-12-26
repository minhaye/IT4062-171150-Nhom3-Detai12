#!/usr/bin/env python3
"""P10 (terminal part): the REAL vctl-controller --tui in a REAL pseudo-terminal, against a REAL vctl-server and
a REAL vctl-vehicle-agent (--backend simulated: logical setpoints, nothing physical).

Keys are typed into the pty exactly as a Linux/SSH terminal would send them (ESC [ A ...). The screen the operator
sees is parsed from the ANSI frames. Checks: locked until R, arrows drive only while fresh key events renew the
lease, accepted axes come from real telemetry, release returns to neutral and later STOP, +/- only while
stationary, opposite keys conflict to neutral, escape fragments/modified keys never move, SPACE/X and Q stop,
and the terminal is restored on Q, on SIGTERM and on the TTY check/option errors.

Run: python3 tests/test_controller_tui_pty.py build/bin/vctl-server build/bin/vctl-vehicle-agent build/bin/vctl-controller
"""
import fcntl
import os
import pty
import re
import secrets
import select
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import termios
import time

SERVER, AGENT, CONTROLLER = sys.argv[1:4]
BRIDGE = sys.argv[4] if len(sys.argv) > 4 else None   # optional: enables the physical-backend (mock bridge) scenario
ANSI = re.compile(r"\x1b\[[0-9;?]*[ -/]*[@-~]")
UP, DOWN, RIGHT, LEFT = b"\x1b[A", b"\x1b[B", b"\x1b[C", b"\x1b[D"


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def wait_listening(port, timeout=5.0):
    end = time.time() + timeout
    while time.time() < end:
        try:
            socket.create_connection(("127.0.0.1", port), timeout=0.3).close()
            return
        except OSError:
            time.sleep(0.05)
    raise AssertionError(f"nothing listening on {port}")


class Tui:
    def __init__(self, argv, env):
        self.master, self.slave = pty.openpty()
        fcntl.ioctl(self.slave, termios.TIOCSWINSZ, struct.pack("HHHH", 40, 120, 0, 0))
        self.before = termios.tcgetattr(self.slave)
        self.proc = subprocess.Popen(argv, env=env, stdin=self.slave, stdout=self.slave, stderr=self.slave,
                                     start_new_session=True, close_fds=True)
        self.buf = ""

    def pump(self, timeout=0.05):
        end = time.time() + timeout
        while True:
            left = max(0.0, end - time.time())
            ready, _, _ = select.select([self.master], [], [], left)
            if not ready:
                return
            try:
                data = os.read(self.master, 65536)
            except OSError:
                return
            if not data:
                return
            self.buf += data.decode("utf-8", errors="replace")
            if time.time() >= end:
                return

    def screen(self):
        frames = [f for f in self.buf.split("\x1b[H")[1:] if f.endswith("\x1b[J")]
        return ANSI.sub("", frames[-1]).replace("\r", "") if frames else ""

    def send(self, data):
        os.write(self.master, data)

    def wait_for(self, text, timeout=8.0, absent=False):
        end = time.time() + timeout
        while time.time() < end:
            self.pump(0.05)
            if (text in self.screen()) != absent:
                return self.screen()
        raise AssertionError(f"timeout waiting for {'absence of ' if absent else ''}{text!r}; screen:\n{self.screen()}")

    def hold(self, key, seconds, interval=0.04):
        end = time.time() + seconds
        while time.time() < end:
            self.send(key)
            self.pump(interval)

    def settle(self, seconds):
        end = time.time() + seconds
        while time.time() < end:
            self.pump(0.05)

    def finish(self, timeout=5.0):
        end = time.time() + timeout
        while time.time() < end and self.proc.poll() is None:
            self.pump(0.05)
        self.pump(0.2)
        return self.proc.poll()

    def close(self):
        if self.proc.poll() is None:
            self.proc.kill()
            self.proc.wait(timeout=5)
        for fd in (self.master, self.slave):
            try:
                os.close(fd)
            except OSError:
                pass


EXCHANGE = re.compile(r"exchange op=(\d+) id=(\d+) left=(-?\d+) right=(-?\d+) armed=(\d)")


class Stack:
    def __init__(self, directory, physical=False):
        self.procs = []
        keys = [secrets.token_hex(32), secrets.token_hex(32)]
        pairs = os.path.join(directory, "pairs.tsv")
        fd = os.open(pairs, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        with os.fdopen(fd, "w") as f:
            f.write(f"pair_01\tctl_01\t{keys[0]}\tveh_01\t{keys[1]}\n")
        self.port = free_port()
        self.keys = keys
        self.dir = directory
        self.spawn("server", [SERVER, "--listen", "127.0.0.1", "--port", str(self.port), "--pairs-file", pairs], {})
        wait_listening(self.port)
        agent = [AGENT, "--host", "127.0.0.1", "--port", str(self.port), "--id", "veh_01", "--reconnect-ms", "200"]
        if not physical:
            self.spawn("agent", [*agent, "--backend", "simulated"], {"VCTL_PSK_HEX": keys[1]})
            return
        # Demo-2 path with a MOCK bridge (no Bluetooth, nothing can move): bridge, Agent, wait for the backend's
        # first confirmed SAFE fence, and only then let the caller start the Controller.
        bridge_port = free_port()
        self.cal_port = free_port()
        self.bridge_log = os.path.join(directory, "bridge.log")
        self.cal_file = os.path.join(directory, "motor_calibration.h")
        with open(self.cal_file, "w", encoding="utf-8") as cf:
            cf.write(
                "#pragma once\n"
                "#define IT4062_MOTOR_CALIBRATION_SCHEMA_VERSION 1\n"
                "#define IT4062_MOTOR_CALIBRATION_REVISION 1u\n"
                "#define IT4062_M1_GAIN_PERCENT 100\n"
                "#define IT4062_M2_GAIN_PERCENT 100\n"
                "#define IT4062_M3_GAIN_PERCENT 100\n"
                "#define IT4062_M4_GAIN_PERCENT 100\n"
                "#define IT4062_DIR_M1 +1\n"
                "#define IT4062_DIR_M2 +1\n"
                "#define IT4062_DIR_M3 +1\n"
                "#define IT4062_DIR_M4 +1\n"
            )
        self.spawn("bridge", [sys.executable, "-u", BRIDGE, "--mock", "--mock-ack-ms", "90",
                              "--listen-port", str(bridge_port),
                              "--cal-listen-port", str(self.cal_port),
                              "--calibration-file", self.cal_file,
                              "--no-cal-sync", "--log-level", "DEBUG"], {})
        self.wait_log(lambda text: "listening on" in text, "bridge listening")
        self.spawn("agent", [*agent, "--backend", "physical", "--bridge-host", "127.0.0.1",
                             "--bridge-port", str(bridge_port)], {"VCTL_PSK_HEX": keys[1]})
        try:
            self.wait_log(lambda text: any(m[0] == "3" and int(m[1]) > 0 and m[4] == "0"
                                          for m in EXCHANGE.findall(text)), "backend SAFE fence")
        except BaseException:
            self.close()
            raise
        time.sleep(0.1)

    def wait_log(self, pred, what, timeout=8.0):
        end = time.time() + timeout
        while time.time() < end:
            if pred(open(self.bridge_log, errors="replace").read()):
                return
            time.sleep(0.05)
        raise AssertionError(f"timeout waiting for {what}")

    def exchanges(self):
        with open(self.bridge_log, errors="replace") as f:
            return [tuple(int(x) for x in m) for m in EXCHANGE.findall(f.read())]

    def spawn(self, name, argv, env):
        log = open(os.path.join(self.dir, name + ".log"), "wb")
        self.procs.append(subprocess.Popen(argv, env={**os.environ, **env}, stdin=subprocess.DEVNULL,
                                           stdout=log, stderr=log))

    def tui(self, *extra):
        env = {**os.environ, "VCTL_PSK_HEX": self.keys[0], "TERM": "xterm-256color"}
        env.pop("NO_COLOR", None)  # test color-enabled terminal explicitly
        return Tui([CONTROLLER, "--host", "127.0.0.1", "--port", str(self.port), "--id", "ctl_01", "--tui", *extra], env)

    def close(self):
        for p in self.procs:
            if p.poll() is None:
                p.terminate()
        for p in self.procs:
            try:
                p.wait(timeout=5)
            except subprocess.TimeoutExpired:
                p.kill()
                p.wait(timeout=2)


def line_of(screen, prefix):
    for line in screen.split("\n"):
        if line.startswith(prefix):
            return line
    raise AssertionError(f"no line {prefix!r} in:\n{screen}")


def test_drive_stop_power_and_restore(d):
    st = Stack(d)
    t = st.tui()
    try:
        s = t.wait_for("VEHICLE AGENT   : ONLINE")
        assert "SERVER          : CONNECTED" in s and "[ctl_01]" in s, s
        assert "STOPPED (locked; press R to UNSTOP)" in s and "Accepted axes   : UNKNOWN (no telemetry; NOT zero)" in s, s
        # A standard Windows-sized terminal must not scroll the dashboard.
        fcntl.ioctl(t.slave, termios.TIOCSWINSZ, struct.pack("HHHH", 18, 80, 0, 0))
        t.settle(0.4)
        s = t.screen()
        assert len(s.splitlines()) <= 18 and all(len(row) < 80 for row in s.splitlines()), s
        assert "SPACE/X: STOP" in s and "M1" in s and "M4" in s, s
        assert "\x1b[1;36m" in t.buf and "\x1b[1;31m" in t.buf
        t.settle(0.3)
        before = t.buf.count("\x1b[H")
        t.settle(0.6)
        assert t.buf.count("\x1b[H") - before <= 2, "idle TUI continuously repaints"
        fcntl.ioctl(t.slave, termios.TIOCSWINSZ, struct.pack("HHHH", 8, 40, 0, 0))
        t.settle(0.35)
        s = t.screen()
        assert len(s.splitlines()) <= 8 and all(len(row) < 40 for row in s.splitlines()), s
        assert "SPACE: STOP" in s, s
        fcntl.ioctl(t.slave, termios.TIOCSWINSZ, struct.pack("HHHH", 40, 120, 0, 0))
        t.wait_for("MOTOR COMMANDS")
        # Locked: arrows and WASD never move anything, nothing is armed by itself.
        t.hold(UP, 0.4)
        t.hold(b"w", 0.4)
        s = t.screen()
        assert "Direction       : NEUTRAL" in s and "STOPPED (locked" in s, s

        # R = deliberate UNSTOP; arming alone sends no motion and requires a NEW direction.
        t.send(b"r")
        s = t.wait_for("ARMED locally (press W/A/S/D or arrow)")
        assert "Throttle=0" in s, s
        t.wait_for("SAFE [WAITING_FOR_CONTROL]")

        # Hold W (lowercase): a stream of fresh key events keeps the lease alive; default power is 30%.
        t.hold(b"w", 0.8)
        s = t.wait_for("Accepted axes   : Throttle=30  Steering=0", timeout=3.0)
        assert "Direction       : FORWARD" in s and "Throttle=30" in s and "CONTROLLED [FRESH_CONTROL]" in s, s
        # Release: no more events -> neutral within the lease, then accepted axes follow the neutral request.
        t.wait_for("Direction       : NEUTRAL", timeout=3.0)
        s = t.wait_for("Accepted axes   : Throttle=0  Steering=0", timeout=3.0)
        assert "ARMED locally, publishing" in s, s

        # +/- only while stationary; the power applies to the next direction (WASD and arrows).
        t.send(b"+")
        t.wait_for("Power           : 35%")
        t.hold(b"D", 0.6)
        t.wait_for("Accepted axes   : Throttle=0  Steering=35", timeout=3.0)
        t.settle(0.5)
        t.hold(LEFT, 0.5)
        s = t.wait_for("Accepted axes   : Throttle=0  Steering=-35", timeout=3.0)
        assert "Direction       : LEFT" in s, s
        t.send(b"+")                      # moving: ignored
        t.pump(0.1)
        assert "Power           : 35%" in t.screen(), t.screen()
        t.wait_for("Direction       : NEUTRAL", timeout=3.0)
        t.wait_for("Accepted axes   : Throttle=0  Steering=0")
        t.send(b"-")
        t.wait_for("Power           : 30%")

        # Opposite keys: conflict -> neutral for as long as events continue; nothing is accepted but neutral.
        t.send(b"w")
        t.hold(b"s", 0.5)
        s = t.screen()
        assert "CONFLICT" in s and "Throttle=0" in s, s
        assert "Throttle=30" not in s and "Throttle=-30" not in s, s
        t.wait_for("Direction       : NEUTRAL", timeout=3.0)

        # Escape fragments, modified arrows and unknown keys never move the car. The Controller must still be
        # ARMED here (a fresh arrow just refreshed operator-idle), otherwise "no motion" would prove nothing.
        t.hold(RIGHT, 0.1)
        t.wait_for("Direction       : NEUTRAL", timeout=3.0)
        t.send(b"\x1b")
        t.settle(0.15)
        t.send(b"[B")                      # the ESC timed out: "[B" is plain text, not an arrow (B is unmapped)
        t.send(b"\x1b[1;5A\x1b[1;2B\x1b[3~\x1bq\x1b[<0;5;5M" + bytes([1, 2, 4, 5, 6, 7, 8]))
        t.settle(0.6)
        s = t.screen()
        assert "ARMED locally, publishing" in s, s
        assert "Direction       : NEUTRAL" in s and "Throttle=0" in s and "Accepted axes   : Throttle=0  Steering=0" in s, s

        # SPACE = STOP, taken while ARMED and moving (well inside the 2 s operator-idle, so idle cannot be the
        # cause): vehicle SAFE/EXPLICIT_STOP, locked again, arrows do nothing.
        t.hold(UP, 0.3)
        t.wait_for("Accepted axes   : Throttle=30  Steering=0", timeout=3.0)
        t.send(b" ")
        s = t.wait_for("STOPPED (locked; press R to UNSTOP)", timeout=1.2)
        assert "[STOP]" in s, s
        t.wait_for("SAFE [EXPLICIT_STOP]", timeout=1.5)
        t.hold(UP, 0.5)
        s = t.screen()
        assert "Direction       : NEUTRAL" in s and "STOPPED (locked" in s, s

        # Resume only by R + a new direction; then operator idle (no key events) ends in STOP by itself.
        t.send(b"R")
        t.wait_for("ARMED locally (press W/A/S/D or arrow)")
        t.hold(UP, 0.5)
        t.wait_for("Accepted axes   : Throttle=30  Steering=0", timeout=3.0)
        t.wait_for("STOPPED (locked; press R to UNSTOP)", timeout=6.0)   # --operator-idle-ms default 2000

        # X is STOP as well; Q stops, leaves, and restores the terminal.
        t.send(b"r")
        t.wait_for("ARMED locally (press W/A/S/D or arrow)")
        t.hold(UP, 0.3)
        t.wait_for("Accepted axes   : Throttle=30  Steering=0", timeout=3.0)
        t.send(b"x")
        s = t.wait_for("STOPPED (locked; press R to UNSTOP)", timeout=1.2)   # < 2 s idle: it is the key, not the timer
        assert "[STOP]" in s, s
        t.send(b"q")
        code = t.finish()
        assert code == 0, (code, t.screen())
        assert "\x1b[?1049l" in t.buf and "\x1b[?25h" in t.buf, "alternate screen/cursor not restored"
        after = termios.tcgetattr(t.slave)
        assert after[3] & termios.ICANON and after[3] & termios.ECHO, "terminal left in raw mode"
        assert after[3] == t.before[3] and after[0] == t.before[0], (after, t.before)
        assert "[STOP]" in t.buf.split("\x1b[?1049l")[-1], "events were not left on the normal screen"
    finally:
        t.close()
        st.close()


def test_sigterm_restores_terminal(d):
    st = Stack(d)
    t = st.tui()
    try:
        t.wait_for("VEHICLE AGENT   : ONLINE")
        os.kill(t.proc.pid, signal.SIGTERM)
        assert t.finish() == 0
        assert "\x1b[?1049l" in t.buf and "\x1b[?25h" in t.buf
        after = termios.tcgetattr(t.slave)
        assert after[3] == t.before[3] and after[0] == t.before[0]
    finally:
        t.close()
        st.close()


def test_option_and_tty_errors(d):
    st = Stack(d)
    try:
        env = {**os.environ, "VCTL_PSK_HEX": st.keys[0]}
        base = [CONTROLLER, "--host", "127.0.0.1", "--port", str(st.port), "--id", "ctl_01"]
        r = subprocess.run([*base, "--tui"], env=env, stdin=subprocess.DEVNULL, capture_output=True, timeout=5)
        assert r.returncode == 1 and b"TTY" in r.stderr, (r.returncode, r.stderr)    # not a terminal: refused
        env2 = {**env, "VCTL_DRIVE_TOKEN": secrets.token_hex(16)}
        t = Tui([*base, "--tui", "--drive-port", "8999"], {**env2, "TERM": "xterm"})
        try:
            assert t.finish() == 1, t.buf
            assert "--drive-port" in ANSI.sub("", t.buf) and "\x1b[?1049h" not in t.buf   # refused before raw mode
        finally:
            t.close()
    finally:
        st.close()


def test_tui_drives_physical_backend_through_mock_bridge(d):
    """Demo 2 software path: Controller --tui (pty) -> Server -> Agent(physical) -> bridge --mock. No hardware."""
    st = Stack(d, physical=True)
    t = st.tui("--cal-port", str(st.cal_port))
    try:
        t.wait_for("VEHICLE AGENT   : ONLINE")
        t.wait_for("BLE: CONNECTED")
        time.sleep(0.4)
        assert {e[0] for e in st.exchanges()} <= {3}, st.exchanges()        # nothing but SAFE fences before R
        t.hold(UP, 0.4)                                                     # locked: arrows reach nobody
        assert {e[0] for e in st.exchanges()} <= {3}, st.exchanges()
        t.send(b"r")
        t.wait_for("ARMED locally (press W/A/S/D or arrow)")
        assert {e[0] for e in st.exchanges()} <= {3}, st.exchanges()        # R is network permission, NOT a BLE ARM
        t.hold(b"w", 0.8)
        s = t.wait_for("Accepted axes   : Throttle=30  Steering=0", timeout=3.0)
        assert "CONTROLLED [FRESH_CONTROL]" in s, s
        ex = st.exchanges()
        ops = [e[0] for e in ex]
        assert ops.count(1) == 1 and ops.index(1) < ops.index(2), ops       # one ARM, then DRIVE
        assert (76, 76) in {(e[2], e[3]) for e in ex if e[0] == 2}, ex      # power 30 -> 76/76 exactly
        t.wait_for("Direction       : NEUTRAL", timeout=3.0)                  # key events stopped: lease ends
        t.wait_for("Accepted axes   : Throttle=0  Steering=0", timeout=3.0)
        assert (0, 0) in {(e[2], e[3]) for e in st.exchanges() if e[0] == 2}   # neutral DRIVE, still armed
        t.hold(b"a", 0.5)
        t.wait_for("Accepted axes   : Throttle=0  Steering=-30", timeout=3.0)
        assert (-76, 76) in {(e[2], e[3]) for e in st.exchanges() if e[0] == 2}   # left turn

        # Enter Calibration Mode (C): arrows select/adjust motors without generating movement; WASD still drives.
        t.send(b"c")
        t.wait_for("CALIBRATION")
        t.send(RIGHT)  # select M2
        t.wait_for("> M2")
        t.send(DOWN)   # adjust M2 to 99%
        t.wait_for("99%", timeout=3.0)
        t.wait_for("APPLIED / LOCAL_SAVED", timeout=3.0)
        assert "IT4062_M2_GAIN_PERCENT 99" in open(st.cal_file, encoding="utf-8").read()
        # Arrow keys in Calibration Mode must NOT have generated movement.
        assert "Direction       : NEUTRAL" in t.screen()
        t.send(b"c")   # return to Drive Mode
        t.wait_for("DRIVE")

        t.send(b" ")                                                        # STOP while armed and recently active
        t.wait_for("STOPPED (locked; press R to UNSTOP)", timeout=1.2)
        end = time.time() + 2.0
        while time.time() < end and not (st.exchanges()[-1][0] == 3 and st.exchanges()[-1][4] == 0):
            t.pump(0.05)
        assert st.exchanges()[-1][0] == 3 and st.exchanges()[-1][4] == 0, st.exchanges()[-3:]   # device disarmed
        t.wait_for("SAFE [EXPLICIT_STOP]")
        t.wait_for("Accepted axes   : Throttle=0  Steering=0")
        t.send(b"r")
        t.wait_for("ARMED locally (press W/A/S/D or arrow)")
        t.hold(DOWN, 0.7)
        t.wait_for("Accepted axes   : Throttle=-30  Steering=0")
        t.send(b"q")
        assert t.finish() == 0
        assert "\x1b[?1049l" in t.buf
    finally:
        t.close()
        st.close()


def main():
    tests = [test_drive_stop_power_and_restore, test_sigterm_restores_terminal, test_option_and_tty_errors]
    if BRIDGE:
        tests.append(test_tui_drives_physical_backend_through_mock_bridge)
    for test in tests:
        with tempfile.TemporaryDirectory(prefix="vctl-tui-") as d:
            test(d)
        what = "Agent physical backend + MOCK bridge" if "physical" in test.__name__ else "simulated Agent backend"
        print(f"PASS {test.__name__} (real Controller --tui in a pty; {what}; nothing physical)")


if __name__ == "__main__":
    main()
