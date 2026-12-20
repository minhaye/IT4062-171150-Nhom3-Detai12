# Software demonstration

**Status:** Approved product requirements for the final demonstration. Numeric input defaults, IPC design and operating environment below are [proposals awaiting approval](DEVELOPMENT_ROADMAP.md#decisions-before-dependent-work). The current CLI has its existing Enter-based operator-idle policy.

```text
A: Demo GUI <-- private pipes --> N Controller children (one per configured pair)
A: N Controller children <-- VCTL/TCP over LAN --> B: production Server
B: production Server <-- VCTL/TCP --> N Vehicle Agents
B: N Vehicle Agents --> one PhysicsBackend per Agent --> read-only local pose --> Map Visualizer
```

## Operator behavior

- The reusable panel works standalone with one production Controller and logical Agent, without the Demo GUI, map, physics or process roster.
- Hold Space for a common fixed forward target; release Space for neutral throttle (coast). Left/right arrows set steering; both/neither gives straight steering. Proposed targets: `+40` throttle, left `+35`, right `−35`, neutral `0`. Valid sustained focused input must drive for more than two seconds. Do not fake human input or change the existing CLI idle behavior.
- Explicit STOP clears intent and takes priority; deliberate UNSTOP only arms. Require fresh input after eligible UNSTOP. Focus loss, stale input, disconnect and fault must revoke or inhibit authority as described in the [proposed input contract](B05_IMPLEMENTATION_CONTRACTS.md#controller-and-panel--r02).
- One ordinary source per child: `MANUAL`, `AUTO` or `IDLE`. All sessions authenticate at connection setup, including unselected pairs. Ordinary selection preserves healthy connections, identities, pairing and sequence. Safe transfer revokes both affected sources until the local STOP order is established; no cached input, arm or random intent transfers. Failed transfer leaves the destination disarmed. Local commit is not remote SAFE confirmation.
- AUTO is explicitly enabled and deliberately armed on an eligible nonselected pair. It generates simple bounded targets via the same production Controller → Server → Agent route as manual input; STOP, reported safety fault/loss and expiry win. `STOP_ALL` revokes every demo source. An unrelated pair keeps working on pair-local failure.
- Show auth separately from peer ONLINE, local STOP/arm separately from reported Vehicle status, and backend-accepted targets/correlation separately from actual motion. Recover or restart with deliberate arm and fresh input; no silent replay.

## Map and deployment

One read-only map on B renders the latest actual backend state keyed by Vehicle ID in one immutable world with distinct spawns and static obstacles. The proposed local observation interface is in the [B05 contracts](B05_IMPLEMENTATION_CONTRACTS.md#local-observation--r05). Unknown and stale must be visible, with no extrapolation. No dependency on map availability for command delivery or SAFE.

Start with three pairs on localhost, then run the three-pair graphical demo on two actual computers. The roster, launch and map support **1–16 configured pairs** without source edits. Retain separate qualification of **16 actual spatial pairs / 32 simultaneously authenticated endpoints** and the existing 16-pair TCP mock regression. Historical real logical pairs are separate evidence from either spatial or two-host operation.

Show real movement, correlated target and identity-keyed pose, sustained and released keys, safe selection, independent AUTO, deliberate STOP/rearm, faults and actual LAN loss/recovery. Capture process/socket cleanup and isolate failures as specified in [B05–B08](DEVELOPMENT_ROADMAP.md#implementation-packages). Verify the actual A desktop and B rendering environment; Python/Tk with local Xorg/X11 and a browser on B are proposals.

- **Current candidate implementation:** Use `scripts/dev/vctl-fleet.sh start N` (`N = 1..16`, optional `VCTL_MAP_PORT=8301`, `VCTL_AUTO_SEED=<int>`) for the unified Web Drive dashboard (`src/controller/web_dashboard_assets.hpp`) supporting 1–16 pairs, keyboard selection (`1–9`, `0`, `Shift+1..6`, `[` / `]`, `Tab`), per-vehicle `U` arming, bounded smooth Random AUTO (`P` / per-row `A`), and read-only Fleet Map (`scripts/dev/vctl-map.py`). See [INTEGRATION02_DEMO.md](INTEGRATION02_DEMO.md) and [SERVER_BENCHMARK_REPORT.md](SERVER_BENCHMARK_REPORT.md).

## Outside the minimum software scope

Physical ESP32 demonstration, HW02–HW06, authoritative intervehicle collision (vehicles may overlap on the map), shared world stepper, route planning, remote map relay and browser control. Wall/static-obstacle collision and latched fault remain in scope. No new VCTL pose fields, STOP ACK, dynamic pairing, instantaneous remote stop claim or new GUI networking client. Separate academic requirements or commitments need explicit confirmation.
