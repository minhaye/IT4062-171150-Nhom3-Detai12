#!/usr/bin/env python3
"""B-side loopback map. One bounded observation batch, no Agent control channel."""

import argparse
import asyncio
from dataclasses import dataclass
import json
import math
from pathlib import Path
import re
import time


HOST = "127.0.0.1"
FRESH_NS = 300_000_000
HEADER_LIMIT = 4096
BODY_LIMIT = 8192
AGENT_TIMEOUT = 0.18
CLIENT_TIMEOUT = 0.75
CLIENT_LIMIT = 4


def unique_object(pairs):
    obj = dict(pairs)
    if len(obj) != len(pairs):
        raise ValueError("duplicate JSON key")
    return obj


def read_json(data):
    def reject_constant(_):
        raise ValueError("nonfinite JSON")
    return json.loads(data, object_pairs_hook=unique_object, parse_constant=reject_constant)


def integer(value, low, high):
    return type(value) is int and low <= value <= high


def number(value, low, high):
    return type(value) in (int, float) and low <= value <= high


def world(profile):
    fleet = profile == "fleet"
    arena = dict(width=120 if fleet else 20, height=90 if fleet else 15,
                 vehicle_length=1.2 if fleet else 0.5, vehicle_width=0.6 if fleet else 0.25,
                 wheelbase=0.85 if fleet else 0.35, max_steering=0.52360,
                 max_speed=3, max_accel=2, friction=0.8, drive=False)
    boxes = [(94, 32, 97, 36), (35, 55, 42, 60)] if fleet else [(12, 6, 13, 9), (5, 2, 7, 3)]
    return arena, [dict(zip(("x0", "y0", "x1", "y1"), box)) for box in boxes]


@dataclass
class Slot:
    port: int
    index: int
    incarnation: int = 0
    seq: int = 0
    source: int = 0
    pose: dict = None

    def record(self, packet, vehicle_id, arena, obstacles, now):
        fields = {"schema", "id", "slot", "incarnation_ns", "sample_ns", "seq", "arena", "obstacles", "pose"}
        if not isinstance(packet, dict) or packet.keys() != fields:
            return False
        config, boxes = packet["arena"], packet["obstacles"]
        if (type(packet["schema"]) is not int or packet["schema"] != 1 or packet["id"] != vehicle_id or
                not integer(packet["slot"], self.index, self.index) or
                config != arena or not isinstance(config, dict) or config["drive"] is not False or
                any(not number(config[k], arena[k], arena[k]) for k in config if k != "drive") or
                boxes != obstacles or any(not number(v, v, v) for box in boxes for v in box.values())):
            return False
        inc, source, seq = packet["incarnation_ns"], packet["sample_ns"], packet["seq"]
        if (not integer(inc, 1, now) or not integer(source, max(inc, now - FRESH_NS + 1), now) or
                not integer(seq, 1, 2**64 - 1) or inc < self.incarnation or
                source <= self.source or (inc == self.incarnation and seq <= self.seq)):
            return False
        pose = packet["pose"]
        bounds = {"x": (0, arena["width"]), "y": (0, arena["height"]),
                  "th": (-math.pi - 0.000001, math.pi + 0.000001),
                  "v": (-arena["max_speed"], arena["max_speed"]),
                  "steer": (-arena["max_steering"], arena["max_steering"])}
        if pose is not None and (not isinstance(pose, dict) or pose.keys() != bounds.keys() or
                                 any(not number(pose[k], *span) for k, span in bounds.items())):
            return False
        self.incarnation, self.seq, self.source, self.pose = inc, seq, source, pose
        return True

    def display(self, now):
        age = now - self.source
        if self.pose is None:
            return {"state": "unknown"}
        if age >= FRESH_NS:
            return {"state": "stale"}
        return {"state": "fresh", "pose": self.pose, "age_ms": (age + 999_999) // 1_000_000}


def read_roster(path, map_port, profile):
    with path.open("rb") as file:
        data = file.read(2049)
    if len(data) > 2048:
        raise ValueError("roster exceeds 2048 bytes")
    rows = data.decode("ascii").removesuffix("\n").split("\n")
    if not 2 <= len(rows) <= 17 or rows[0] != "map-roster-v1":
        raise ValueError("expected map-roster-v1 and 1–16 rows")
    slots, ports, indices = {}, {map_port}, set()
    for row in rows[1:]:
        fields = re.fullmatch(r"([A-Za-z0-9_.-]{1,32})\t([1-9][0-9]{0,4})\t(0|[1-9][0-9]?)", row)
        if fields is None:
            raise ValueError("expected Vehicle ID, observer port and spawn slot, tab separated")
        vehicle_id, port, index = fields[1], int(fields[2]), int(fields[3])
        if (port > 65535 or index > (15 if profile == "fleet" else 0) or
                vehicle_id in slots or port in ports or index in indices):
            raise ValueError("invalid or duplicate ID, port or spawn slot")
        slots[vehicle_id] = Slot(port, index)
        ports.add(port)
        indices.add(index)
    return slots


async def headers(reader):
    block = await reader.readuntil(b"\r\n\r\n")
    lines = block[:-4].decode("ascii").split("\r\n")
    fields = {}
    for line in lines[1:]:
        field, colon, value = line.partition(":")
        name = field.lower()
        if not colon or not re.fullmatch(r"[a-z0-9-]+", name) or name in fields:
            raise ValueError("malformed or duplicate header")
        fields[name] = value.strip(" \t")
    return lines[0], fields


async def observation(port):
    reader, writer = await asyncio.open_connection(HOST, port, limit=HEADER_LIMIT)
    try:
        writer.write(f"GET /observation-v1 HTTP/1.1\r\nHost: {HOST}:{port}\r\nConnection: close\r\n\r\n".encode())
        await writer.drain()
        status, fields = await headers(reader)
        length = int(fields.get("content-length", "0"))
        if (status != "HTTP/1.1 200 OK" or fields.get("content-type") != "application/json" or
                "transfer-encoding" in fields or not 1 <= length <= BODY_LIMIT):
            return None
        return read_json(await reader.readexactly(length))
    finally:
        writer.close()


class Map:
    def __init__(self, port, slots, profile):
        self.port, self.slots = port, slots
        self.arena, self.obstacles = world(profile)
        self.clients = set()
        files = Path(__file__).resolve().parent
        self.assets = {"/": ("text/html; charset=utf-8", (files / "vctl-map.html").read_bytes()),
                       "/map.js": ("text/javascript; charset=utf-8", (files / "vctl-map.js").read_bytes())}

    async def refresh(self, vehicle_id, slot):
        try:
            packet = await asyncio.wait_for(observation(slot.port), AGENT_TIMEOUT)
            slot.record(packet, vehicle_id, self.arena, self.obstacles, time.monotonic_ns())
        except (OSError, ValueError, TimeoutError, asyncio.IncompleteReadError, asyncio.LimitOverrunError,
                RecursionError):
            pass  # Last good sample expires naturally, even with the observer disconnected.

    async def collect(self):
        while True:
            await asyncio.gather(*(self.refresh(vehicle_id, slot) for vehicle_id, slot in self.slots.items()))
            await asyncio.sleep(0.1)

    def accept(self, reader, writer):
        if len(self.clients) >= CLIENT_LIMIT:
            writer.transport.abort()
            return
        task = asyncio.create_task(self.serve(reader, writer))
        self.clients.add(task)
        task.add_done_callback(self.clients.discard)

    async def serve(self, reader, writer):
        try:
            await asyncio.wait_for(self.serve_one(reader, writer), CLIENT_TIMEOUT)
        except (OSError, ValueError, TimeoutError, asyncio.IncompleteReadError, asyncio.LimitOverrunError):
            pass
        finally:
            writer.close()

    async def serve_one(self, reader, writer):
        request, fields = await headers(reader)
        action, path, version = request.split(" ")
        host = f"{HOST}:{self.port}"
        status, kind, data = "200 OK", "text/plain", b""
        if fields.get("host") != host or fields.get("origin", f"http://{host}") != f"http://{host}":
            status = "403 Forbidden"
        elif version != "HTTP/1.1" or "transfer-encoding" in fields or fields.get("content-length", "0") != "0":
            status = "400 Bad Request"
        elif action != "GET":
            status = "405 Method Not Allowed"
        elif path == "/poses":
            now = time.monotonic_ns()
            snapshot = {"arena": self.arena, "obstacles": self.obstacles,
                        "vehicles": {vehicle_id: slot.display(now) for vehicle_id, slot in self.slots.items()}}
            kind, data = "application/json", json.dumps(snapshot, allow_nan=False).encode()
        elif path in self.assets:
            kind, data = self.assets[path]
        else:
            status = "404 Not Found"
        writer.write((f"HTTP/1.1 {status}\r\nContent-Type: {kind}\r\nContent-Length: {len(data)}\r\n"
                      "Connection: close\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n"
                      "Content-Security-Policy: default-src 'none'; script-src 'self'; connect-src 'self'; "
                      "style-src 'unsafe-inline'; frame-ancestors 'none'; base-uri 'none'\r\n\r\n").encode() + data)
        await writer.drain()

    async def run(self):
        server = await asyncio.start_server(self.accept, HOST, self.port, backlog=8, limit=HEADER_LIMIT)
        async with server:
            print(f"Read-only fleet map: http://{HOST}:{self.port}/", flush=True)
            try:
                await self.collect()
            finally:
                for task in self.clients:
                    task.cancel()
                await asyncio.gather(*self.clients, return_exceptions=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=8301)
    parser.add_argument("--roster", required=True, type=Path)
    parser.add_argument("--world", choices=("fleet", "default"), default="fleet")
    args = parser.parse_args()
    if not 1 <= args.port <= 65535:
        parser.error("port must be 1–65535")
    try:
        slots = read_roster(args.roster, args.port, args.world)
        asyncio.run(Map(args.port, slots, args.world).run())
    except (OSError, ValueError) as error:
        parser.exit(1, f"Map: {error}\n")
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
