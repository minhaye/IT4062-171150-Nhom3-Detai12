# INTEGRATION-02 candidate demo and deployment

This runbook describes the disposable software candidate. Product requirements are in
[DEMO_SPEC.md](DEMO_SPEC.md); [the candidate decisions](INTEGRATION02_DECISIONS.md) need joint review.
VCTL/TCP is unencrypted. Use private per-endpoint credentials on an authorized isolated network.
No physical devices are needed.

## Build and qualification

Extract the same verified source on both hosts. Match its archive SHA-256 and source manifest with
the qualification report. Linux requires GNU Make, GCC with C++17, Python 3.11+, `iproute2` (`ss`
for production fixtures), and OpenSSL headers and `libcrypto`. The localhost launcher uses Bash,
`flock` and Linux/Python pidfds. In a new source directory:

```bash
flags='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g'
make CXXFLAGS="$flags" check-toolchain api-check
make -j2 CXXFLAGS="$flags" all
make -j2 CXXFLAGS="$flags" test
make test-dashboard-js                         # Node 22 in required CI; fake DOM/fetch
make CXXFLAGS="$flags" qualify-spatial-sixteen  # separate localhost workload, ~10 s of motion
```

`make test` includes production logical, spatial without viewer, held-input, three-pair map and
static collision fixtures. `make test-dashboard-js` is a required separate CI step. Observational
Server backpressure remains separate. Test credentials are ephemeral.

## Localhost fleet (1, 3 or 16 pairs)

```bash
umask 077
export VCTL_FLEET_DIR="$(mktemp -d)"
export VCTL_MAP_PORT=8301
export VCTL_AUTO_SEED=2026                    # optional reproducible seed for Random AUTO
N=3                                           # alternatively 1, 8, or 16
bash scripts/dev/vctl-fleet.sh start "$N"
bash scripts/dev/vctl-fleet.sh status
# Open the private URL in "$VCTL_FLEET_DIR/dashboard_url.txt" in a local browser.
# (For Windows host via SSH: ssh -L 8201:127.0.0.1:8201 ... -L 8301:127.0.0.1:8301 user@VM-IP)
# Open http://127.0.0.1:8301/ for the read-only map.
# After STOP ALL (Escape) and verifying current SAFE/standing still:
bash scripts/dev/vctl-fleet.sh stop
```

The launcher starts production Controller, Agent and Server processes and waits for Controller
authentication **and** peer ONLINE. Inspect current SAFE and map freshness after opening the UI.
The map uses separate loopback observation ports (`8101…8116` by default) and ordinary Control
remains live if the map is absent. The WASD dashboard also draws poses from those observer
ports, so the launcher passes `vis=8101` in the dashboard URL even when the map is enabled.
The original per-Agent page remains available at each observer port. Omitting `VCTL_MAP_PORT` is the prior open arena/individual viewer mode. The launcher owns
process identity and removes its generated PSKs, token, URL and map roster on stop or rollback.
Keep or delete only that run's diagnostic files once you no longer need them.

## Standalone production CLI or panel

Use a private one-row Server `pairs.tsv` and one local PSK file per endpoint, with matching
canonical IDs (for example `ctl_01`, `veh_01`). In separate terminals at the source directory run:

```bash
# Terminal 1 — Server
build/bin/vctl-server --listen 127.0.0.1 --port 9000 --pairs-file "$VCTL_PRIVATE/pairs.tsv"
# Terminal 2 — Agent (logical, no map or visualizer)
VCTL_PSK_HEX="$(<"$VCTL_PRIVATE/veh_01")" build/bin/vctl-vehicle-agent \
  --host 127.0.0.1 --port 9000 --id veh_01 --backend simulated
# Terminal 3 — CLI (Enter commits input)
VCTL_PSK_HEX="$(<"$VCTL_PRIVATE/ctl_01")" build/bin/vctl-controller \
  --host 127.0.0.1 --port 9000 --id ctl_01
```

For the standalone web panel, use the same Controller command with `--drive-port 8201` and
`VCTL_DRIVE_TOKEN` supplied privately in its environment; open
`http://127.0.0.1:8201/#token=<private-token>&n=1&vis=0&drive=8201`. Require authenticated and
ONLINE before deliberate UNSTOP. In the panel press U, then hold W/A/S/D; in the CLI variant
enter `unstop`, then a fresh `set 40 0`. With `vis=0` the panel shows no position; to see it,
start the Agent with `--backend spatial` and `VCTL_VISUALIZER_PORT=8101` and open the panel
with `vis=8101`.
STOP and verify current SAFE; quit the Controller, then stop the Agent and Server in their
own terminals. To observe one standalone spatial Agent, use `--backend spatial` with
`VCTL_VISUALIZER_PORT=8101`; the per-Agent viewer at `http://127.0.0.1:8101/` is read-only.

## A/B runbook (1–16 pairs, no HTTP across the LAN)

On **B**, put `pairs.tsv` in a private (`0700`) directory (`0600` files), no header: the five
tab-separated fields are Pair ID, Controller ID, Controller PSK hex, Vehicle ID, Vehicle PSK hex.
Use `pair_01/ctl_01/veh_01` through the configured count with distinct 64-hex-digit PSKs; also
prepare one `veh_NN` PSK file per Agent. On **A** keep only `ctl_NN` per-Controller PSK files;
the local dashboard token is separate and generated on A. Set `VCTL_PRIVATE`, `B_IP` (B's
authorized numeric IPv4 address) and `N=1`, `N=3` or `N=16` on both hosts. Only VCTL TCP port
9000 on B needs to be reachable by A. Use the loopback IP exactly in browser URLs.

Run the following blocks in two dedicated Bash shells. Keep each shell open; it owns the jobs.
On both, install the cleanup function below before starting jobs:

```bash
set -e
umask 077
run="$(mktemp -d)"
cleanup() {
  local jobs_file="$run/live-jobs"
  jobs -pr >"$jobs_file"
  local pid
  while read -r pid; do kill -TERM "$pid" 2>/dev/null || true; done <"$jobs_file"
  wait
  rm -f -- "$run/token" "$run/dashboard_url.txt" "$run/map-roster.tsv" "$jobs_file"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
```

On B, after setting those variables, start the Server, spatial Agents and map:

```bash
build/bin/vctl-server --listen "$B_IP" --port 9000 --pairs-file "$VCTL_PRIVATE/pairs.tsv" \
  </dev/null >"$run/server.log" 2>&1 &
printf 'map-roster-v1\n' >"$run/map-roster.tsv"
for ((i=0; i<N; i++)); do
  printf -v id '%02d' "$((i+1))"
  printf 'veh_%s\t%d\t%d\n' "$id" "$((8101+i))" "$i" >>"$run/map-roster.tsv"
  VCTL_PSK_HEX="$(<"$VCTL_PRIVATE/veh_$id")" VCTL_OPEN_ARENA=1 VCTL_FLEET_WORLD=1 \
    VCTL_ARENA_WIDTH=120 VCTL_ARENA_HEIGHT=90 VCTL_SPAWN_INDEX="$i" VCTL_VISUALIZER_PORT="$((8101+i))" \
    build/bin/vctl-vehicle-agent --host "$B_IP" --port 9000 --id "veh_$id" --backend spatial \
    </dev/null >"$run/agent_$id.log" 2>&1 &
done
python3 scripts/dev/vctl-map.py --port 8301 --roster "$run/map-roster.tsv" \
  </dev/null >"$run/map.log" 2>&1 &
# On B only, open http://127.0.0.1:8301/ . Verify the Vehicle IDs and fresh poses.
```

On A, start only Controllers (one local port per configured ID, no Agent observer requests):

```bash
token="$(openssl rand -hex 24)"
printf '%s' "$token" >"$run/token"
printf 'http://127.0.0.1:8201/#token=%s&n=%s&drive=8201&vis=0\n' "$token" "$N" >"$run/dashboard_url.txt"
for ((i=0; i<N; i++)); do
  printf -v id '%02d' "$((i+1))"
  VCTL_PSK_HEX="$(<"$VCTL_PRIVATE/ctl_$id")" VCTL_DRIVE_TOKEN="$token" \
    build/bin/vctl-controller --host "$B_IP" --port 9000 --id "ctl_$id" --drive-port "$((8201+i))" \
    --drive-allow-origin http://127.0.0.1:8201 </dev/null >"$run/controller_$id.log" 2>&1 &
done
unset token
python3 - "$run/token" "$N" <<'PY'
import json, pathlib, sys, time, urllib.request
token, count = pathlib.Path(sys.argv[1]).read_text(), int(sys.argv[2])
pending = set(range(8201, 8201 + count))
end = time.monotonic() + 15
while pending and time.monotonic() < end:
    for port in sorted(pending):
        request = urllib.request.Request(f"http://127.0.0.1:{port}/api/status",
                                         headers={"X-VCTL-Token": token})
        try:
            with urllib.request.urlopen(request, timeout=0.3) as reply:
                state = json.load(reply)
            if (state["conn"], state["peer"], state["op"]) == ("authenticated", "online", "stopped"):
                pending.remove(port)
        except OSError:
            pass
    if pending:
        time.sleep(0.15)
if pending:
    raise SystemExit(f"Not ready (Controller ports): {sorted(pending)}")
print(f"{count} authenticated and ONLINE; all locally stopped")
PY
# Open the private URL from "$run/dashboard_url.txt" on A only.
```

## Desktop and LAN owner procedure

1. Focus the A dashboard (click the arena). Press U (or the unlock button), wait for ARMED,
   then within the shown window hold W (or ↑) for 3–5 s. Verify the current applied target and
   moving B pose; the pair must keep moving while W is held, beyond the 2 s idle time. Try S
   (reverse), A/D (steer), and Shift (boost). Release all keys: confirm neutral, then after the
   2 s idle confirm current SAFE and stationary pose. Test window blur, hidden tab, Space (STOP
   the selected pair) and Escape (STOP ALL) separately. Use 1–9, `Tab`/`Shift+Tab` or a click on
   the vehicle to reach every pair, including 10–16. On A the dashboard shows no positions
   (`vis=0`); watch B's map.
2. Changing selection with a key held releases the keys and sends a neutral setpoint to the old
   pair (not STOP); it keeps its arm until the 2 s idle STOP. Check both actual statuses; the UI
   does not assert remote SAFE. Arm the destination explicitly and press a key again. For
   Auto-Patrol, select a pair and arm it with U, select another pair, then press A on the first
   pair's row. Verify it never arms by itself, is revoked by STOP/SAFE/loss, and that other pairs
   are unaffected when one source is revoked.
3. With authorized operators on both hosts, interrupt the approved LAN link while a pair is
   moving; independently read B's **actual SAFE state and stationary pose**. Neither a final
   packet nor a local STOP response proves this. For pair-local isolation, stop one specific
   Controller process from the A shell and check that a different live pair continues; a
   shared LAN interruption can affect all A Controllers. Restore the link, restart exited
   Controllers using their original environment/commands, and wait for fresh authenticated
   ONLINE and current Vehicle status. No replay: re-arm deliberately and use fresh input.
   Restart or stall the aggregate observer separately to demonstrate no control dependency.
4. STOP ALL while still connected and verify current SAFE/stationary. `exit` A's dedicated
   job shell, then B's, to signal and reap their own jobs. Check `ss -ltn` for those run ports.
   Remove or rotate only run-specific credential files as agreed. Keep diagnostic logs
   private. Save sanitized observations; label real desktop and two-host LAN separately
   from any localhost or headless results.
