"""Lifted-wheel BLE check using the production BLE V1 adapter and its normal safety limits."""
import argparse
import asyncio
import logging
import sys

import ble_car as ble
from vctl_ble_bridge import FENCE_TIMEOUT, START_TIMEOUT, real_client_factory

MAX_MOTION_MS = 1000
MIN_MOTION_MS = 500
REFRESH_PERIOD = 0.05


async def run_bench(client_factory, left, right, duration_s):
    if not MIN_MOTION_MS <= duration_s * 1000 <= MAX_MOTION_MS:
        raise ValueError("bench pulse duration outside bounded range")
    ble.encode(ble.DRIVE, 1, left, right)  # validate both duties before any BLE command
    client = await asyncio.wait_for(client_factory(), START_TIMEOUT)
    car = ble.BleCar(client)
    loop = asyncio.get_running_loop()
    try:
        await asyncio.wait_for(car.start(), START_TIMEOUT)
        print("Startup STOP confirmed, disarmed", flush=True)
        ping = await car.ping()
        print(f"PING RTT {ping.rtt_ms:.1f} ms", flush=True)
        if left or right:
            arm = await car.arm()
            print(f"ARM RTT {arm.rtt_ms:.1f} ms", flush=True)
            start = loop.time()
            deadline = start + duration_s
            # Reserve a full normal ACK budget for any DRIVE we start.
            async def pulse():
                while loop.time() + ble.ACK_TIMEOUT < deadline:
                    sent = loop.time()
                    ack = await car.drive(left, right)
                    print(f"DRIVE left={left} right={right} RTT {ack.rtt_ms:.1f} ms", flush=True)
                    if ack.rtt_ms >= 250:
                        raise RuntimeError("DRIVE RTT reached 250 ms; ending pulse")
                    await asyncio.sleep(max(0, sent + REFRESH_PERIOD - loop.time()))

            await asyncio.wait_for(pulse(), duration_s)
    finally:
        try:
            stop = await car.stop()
            print(f"Final STOP confirmed, disarmed; RTT {stop.rtt_ms:.1f} ms", flush=True)
        except BaseException:
            print("Final STOP unconfirmed. Cut motor power.", file=sys.stderr, flush=True)
            await asyncio.wait_for(car.emergency_stop(), FENCE_TIMEOUT)
            raise
        finally:
            await asyncio.wait_for(client.disconnect(), FENCE_TIMEOUT)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ble-name", default=ble.NAME)
    parser.add_argument("--ble-address")
    parser.add_argument("--side", choices=("left", "right", "both"), help="omit for STOP/PING only")
    parser.add_argument("--duty", type=int, help="signed duty, -255 to 255, excluding 0")
    parser.add_argument("--duration-ms", type=int, default=MAX_MOTION_MS)
    args = parser.parse_args()
    if (args.side is None) != (args.duty is None):
        parser.error("--side and --duty must be supplied together")
    if args.duty is not None and not (0 < abs(args.duty) <= 255):
        parser.error("--duty must be in [-255,255] and nonzero")
    if not MIN_MOTION_MS <= args.duration_ms <= MAX_MOTION_MS:
        parser.error(f"--duration-ms must be {MIN_MOTION_MS}–{MAX_MOTION_MS}")
    left = args.duty if args.side in ("left", "both") else 0
    right = args.duty if args.side in ("right", "both") else 0
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")
    print("Lift all wheels and keep the motor power cutoff within reach.", flush=True)
    try:
        asyncio.run(run_bench(real_client_factory(args.ble_name, args.ble_address, 10.0),
                              left, right, args.duration_ms / 1000))
    except KeyboardInterrupt:
        return 130
    except Exception as exc:
        print(f"BLE bench failed: {exc!r}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
