#!/usr/bin/env python3
"""Focused rejection, age and restart tests for the B-side map."""
import asyncio
import runpy
from pathlib import Path
import socket
import tempfile


MAP = runpy.run_path("scripts/dev/vctl-map.py")
Slot, world, read_roster = (MAP[key] for key in ("Slot", "world", "read_roster"))


def snapshots():
    arena, obstacles = world("fleet")
    now = 1_000_000_000
    slot = Slot(8123, 2)
    packet = dict(schema=1, id="veh-2", slot=2, incarnation_ns=100, sample_ns=now - 25_000_000, seq=7,
                  arena=arena, obstacles=obstacles, pose=dict(x=1, y=2, th=0, v=0.9, steer=0))

    def admit(sample, instant=now):
        return slot.record(sample, "veh-2", arena, obstacles, instant)

    assert slot.display(now) == {"state": "unknown"}
    for changes in ({"schema": True}, {"id": "veh-3"}, {"slot": 3}, {"sample_ns": now + 1},
                    {"sample_ns": now - MAP["FRESH_NS"]}, {"pose": {"x": 1}}, {"seq": -1},
                    {"arena": dict(arena, width=20)}, {"obstacles": []},
                    {"pose": dict(packet["pose"], x=-1)}, {"pose": dict(packet["pose"], v=True)},
                    {"pose": dict(packet["pose"], y=float("nan"))}, {"pose": dict(packet["pose"], steer=10)}):
        assert not admit(dict(packet, **changes)), changes
    assert admit(packet)
    assert slot.display(now) == {"state": "fresh", "age_ms": 25, "pose": packet["pose"]}
    assert not admit(packet)
    assert not admit(dict(packet, seq=6, sample_ns=now - 10))
    assert slot.display(now + 275_000_000) == {"state": "stale"}
    restart = dict(packet, seq=1, incarnation_ns=now - 20, sample_ns=now - 10)
    assert admit(restart)
    assert not admit(dict(packet, seq=8, sample_ns=now - 5))
    assert admit(dict(restart, seq=2, sample_ns=now, pose=None))
    assert slot.display(now) == {"state": "unknown"}
    for bad in (b'{"seq":1,"seq":2}', b'{"x":NaN}', b'{"malformed"'):
        try:
            MAP["read_json"](bad)
        except ValueError:
            continue
        raise AssertionError(bad)
    print("map snapshot: identity/world/slot, pose bounds, duplicate/reordered/future/stale, invalid and incarnation")


def rosters():
    with tempfile.TemporaryDirectory() as tmp:
        roster = Path(tmp) / "roster.tsv"
        good = "map-roster-v1\nveh-1\t8101\t0\nveh-2\t8102\t1\n"
        roster.write_text(good)
        assert set(read_roster(roster, 8301, "fleet")) == {"veh-1", "veh-2"}
        for bad in (good.replace("veh-2", "veh-1"), good.replace("8102", "8101"), good.replace("\t1\n", "\t0\n"),
                    good.replace("8101", "8301"), good.replace("8101", "65536"), good.replace("veh-1", "a/b"),
                    good.replace("\t1\n", "\t16\n"), good + " " * 2049, "map-roster-v1\n"):
            roster.write_text(bad)
            try:
                read_roster(roster, 8301, "fleet")
            except ValueError:
                continue
            raise AssertionError(bad)
    print("map roster: rejects duplicate/wrong ID, port, spawn, size and empty roster")


async def stalled():
    async def trickle(reader, writer):
        try:
            await reader.readuntil(b"\r\n\r\n")
            for byte in b"HTTP/1.1 200 OK\r\n":
                writer.write(bytes([byte]))
                await writer.drain()
                await asyncio.sleep(0.025)
        except OSError:
            pass
        finally:
            writer.close()

    async with await asyncio.start_server(trickle, "127.0.0.1", 0) as fake:
        port = fake.sockets[0].getsockname()[1]
        stalled_slot = Slot(port, 0)
        map_server = MAP["Map"](8301, {"stalled": stalled_slot}, "fleet")
        loop = asyncio.get_running_loop()
        start = loop.time()
        await map_server.refresh("stalled", stalled_slot)
        assert loop.time() - start < 0.5 and stalled_slot.display(1_000_000_000) == {"state": "unknown"}
    with socket.socket() as unbound:
        unbound.bind(("127.0.0.1", 0))  # held open without listening, no port reuse race
        missing = Slot(unbound.getsockname()[1], 1)
        await map_server.refresh("missing", missing)
        assert missing.display(1_000_000_000) == {"state": "unknown"}
    print("map transport: stalled trickle and absent observers stay unknown within deadline")


if __name__ == "__main__":
    snapshots()
    rosters()
    asyncio.run(stalled())
