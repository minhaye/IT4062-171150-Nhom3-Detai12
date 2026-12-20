#pragma once

// web_dashboard_assets.hpp — Dashboard Web Drive nhiều xe (HTML/CSS/JS nhúng), phục vụ bởi GET /.
//
// Trang chạy ở origin của MỘT controller (vd http://127.0.0.1:8201) và nói chuyện với:
//   - N visualizer của Agent (SSE /stream, /arena, /obstacles; CORS "*", chỉ-đọc), cổng vis_base + i
//   - N controller (POST /api/drive, GET /api/status; cần token + origin dashboard), cổng drive_base + i
// Cấu hình qua URL fragment (không bao giờ gửi lên server):
//   #token=<VCTL_DRIVE_TOKEN>&n=16&vis=8101&drive=8201[&seed=<u32>][&demo=1&demo_session=<hex>]
// Mọi lệnh lái đi qua controller thật; trang này không có quyền gì ngoài việc gửi các lệnh đó.

namespace vctl::controller::web {

inline constexpr const char* DASHBOARD_HTML = R"rawhtml(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>VCTL Web Drive Dashboard</title>
<style>
  :root {
    --bg:#070d18; --panel:#10192b; --panel-2:#0b1322; --border:#24334f;
    --text:#eef4ff; --muted:#8ea2c4; --accent:#38bdf8;
    --green:#22c55e; --red:#ef4444; --amber:#f59e0b;
  }
  * { box-sizing:border-box; margin:0; padding:0; font-family:-apple-system,BlinkMacSystemFont,"Segoe UI",Roboto,ui-monospace,monospace; }
  html, body { height:100%; overflow:hidden; background:var(--bg); color:var(--text); }
  body { display:flex; flex-direction:column; }

  header {
    height:46px; flex:none; background:var(--panel); border-bottom:1px solid var(--border);
    padding:0 16px; display:flex; justify-content:space-between; align-items:center; gap:12px;
  }
  .brand { display:flex; align-items:center; gap:10px; min-width:0; }
  h1 { font-size:1.05rem; font-weight:700; letter-spacing:0.02em; white-space:nowrap; }
  .pills { display:flex; align-items:center; gap:8px; }
  .pill {
    font-size:0.8rem; font-weight:600; padding:4px 11px; border-radius:9999px;
    background:#1c2942; border:1px solid var(--border); color:var(--text); white-space:nowrap;
  }
  .pill.ok { background:#123d25; border-color:#22c55e; color:#bbf7d0; }
  .pill.bad { background:#5b1616; border-color:#ef4444; color:#fecaca; }
  .pill.warn { background:#592e08; border-color:#f59e0b; color:#fde68a; }
  .pill.demo { background:#0c4a6e; border-color:var(--accent); color:#bae6fd; display:none; }

  main {
    flex:1; min-height:0; display:flex; gap:12px; padding:10px 12px; overflow:hidden;
  }

  /* Left ~65%: Simulation Map & Minimap */
  #stage {
    flex:1 1 65%; min-width:0; position:relative; background:#050a14;
    border:1px solid var(--border); border-radius:10px; overflow:hidden;
  }
  #view { position:absolute; inset:0; width:100%; height:100%; display:block; cursor:crosshair; }
  #mini {
    position:absolute; left:12px; bottom:12px; width:210px; height:158px;
    background:rgba(5,10,20,0.88); border:1px solid var(--border); border-radius:8px; cursor:pointer;
    box-shadow:0 8px 24px rgba(0,0,0,0.45);
  }
  #toast {
    position:absolute; left:50%; top:12px; transform:translateX(-50%);
    padding:9px 18px; border-radius:8px; font-size:0.9rem; font-weight:700;
    display:none; max-width:82%; z-index:5; box-shadow:0 8px 24px rgba(0,0,0,0.5);
  }
  #toast.ok { background:#14532d; border:1px solid var(--green); color:#dcfce7; }
  #toast.bad { background:#7f1d1d; border:1px solid var(--red); color:#fee2e2; }
  #banner {
    position:absolute; left:12px; top:12px; right:12px; padding:10px 14px; border-radius:8px;
    background:#78350f; border:1px solid var(--amber); display:none; font-size:0.9rem; font-weight:600; z-index:6;
  }

  /* Right ~35%: Large Presentation Driving Panel */
  #drive-panel {
    flex:0 0 35%; min-width:360px; max-width:560px;
    background:var(--panel); border:1px solid var(--border); border-radius:10px;
    padding:clamp(10px,1.4vh,16px); display:flex; flex-direction:column;
    justify-content:space-between; gap:clamp(8px,1.1vh,14px); overflow:hidden;
  }

  .band { background:var(--panel-2); border:1px solid var(--border); border-radius:8px; padding:clamp(8px,1.1vh,12px); }

  /* Band 1: Selected Vehicle ID + Operational Status */
  .id-row { display:flex; align-items:center; justify-content:space-between; gap:10px; margin-bottom:8px; }
  #sel-name {
    font-size:clamp(1.7rem,3.2vh,2.5rem); font-weight:800; letter-spacing:0.04em;
    text-transform:uppercase; color:#f8fafc; line-height:1;
  }
  .role-badge {
    font-size:clamp(0.85rem,1.4vh,1.05rem); font-weight:800; letter-spacing:0.06em;
    padding:6px 14px; border-radius:8px; background:#1e293b; color:#cbd5e1;
    border:1px solid var(--border); text-transform:uppercase;
  }
  .role-badge.manual { background:#0c4a6e; border-color:var(--accent); color:#bae6fd; }
  .role-badge.auto { background:#14532d; border-color:var(--green); color:#bbf7d0; }
  .role-badge.idle { background:#1e293b; border-color:#475569; color:#cbd5e1; }
  .role-badge.fault { background:#78350f; border-color:var(--amber); color:#fde68a; }
  .role-badge.off { background:#374151; border-color:#6b7280; color:#e5e7eb; }

  .state {
    padding:clamp(7px,1vh,11px) 10px; border-radius:7px; text-align:center;
    font-size:clamp(0.9rem,1.5vh,1.1rem); font-weight:800; letter-spacing:0.02em;
    border:1px solid var(--border); background:#18233a;
  }
  .state.safe { background:rgba(239,68,68,0.18); border-color:var(--red); color:#fecaca; }
  .state.armed { background:rgba(245,158,11,0.20); border-color:var(--amber); color:#fde68a; }
  .state.ctrl { background:rgba(34,197,94,0.20); border-color:var(--green); color:#bbf7d0; }
  .state.fault { background:rgba(245,158,11,0.28); border-color:var(--amber); color:#fde68a; }
  .countdown { height:5px; border-radius:3px; background:#18233a; margin-top:7px; overflow:hidden; }
  .countdown > div { height:100%; width:0%; background:var(--amber); transition:width 0.08s linear; }

  /* Band 2: Hero Instrument Cluster (Speed Gauge + Steering Wheel) */
  .cluster { display:grid; grid-template-columns:1fr 1fr; gap:10px; align-items:center; }
  .inst {
    display:flex; flex-direction:column; align-items:center; justify-content:center;
    background:rgba(7,13,24,0.55); border:1px solid rgba(36,51,79,0.7); border-radius:8px;
    padding:clamp(6px,0.9vh,10px);
  }
  .inst-lbl { font-size:0.72rem; font-weight:700; letter-spacing:0.08em; color:var(--muted); text-transform:uppercase; margin-bottom:2px; }
  .gauge-wrap { position:relative; width:clamp(132px,19vh,184px); height:clamp(84px,12vh,114px); display:flex; align-items:flex-end; justify-content:center; }
  #speed-gauge { position:absolute; inset:0; width:100%; height:100%; }
  .speed-read { position:relative; text-align:center; line-height:1; margin-bottom:4px; }
  #n-v { font-size:clamp(1.65rem,3vh,2.35rem); font-weight:800; color:#f8fafc; font-variant-numeric:tabular-nums; }
  .speed-unit { font-size:0.8rem; font-weight:700; color:var(--accent); margin-left:3px; }
  #wheel { width:clamp(100px,14.5vh,144px); height:clamp(100px,14.5vh,144px); }
  .steer-read { font-size:0.85rem; font-weight:700; color:var(--text); margin-top:2px; font-variant-numeric:tabular-nums; }

  /* Band 3: Actual Telemetry Bars & Requested Throttle Setting */
  .tele-grid { display:grid; grid-template-columns:1fr 1fr; gap:10px; margin-bottom:10px; }
  .tele-item-head { display:flex; justify-content:space-between; font-size:0.75rem; font-weight:700; color:var(--muted); margin-bottom:4px; }
  .tele-item-head b { color:var(--text); font-variant-numeric:tabular-nums; }
  .bar { position:relative; height:10px; background:#070d18; border-radius:5px; overflow:hidden; border:1px solid rgba(255,255,255,0.1); }
  .bar .mid { position:absolute; left:50%; top:0; bottom:0; width:1px; background:#64748b; z-index:2; }
  .bar .fill { position:absolute; top:0; bottom:0; background:var(--accent); }

  .thr-box { border-top:1px solid var(--border); padding-top:9px; }
  .thr-head { display:flex; justify-content:space-between; align-items:baseline; margin-bottom:7px; }
  .thr-title { font-size:0.76rem; font-weight:700; letter-spacing:0.07em; color:var(--muted); text-transform:uppercase; }
  #thr-set-val { font-size:clamp(1rem,1.8vh,1.25rem); font-weight:800; color:var(--accent); font-variant-numeric:tabular-nums; }
  #thr-set-val.boost { color:var(--amber); }
  .thr-ctrl { display:flex; align-items:center; gap:8px; }
  .btn-step {
    width:clamp(46px,5.2vh,58px); height:clamp(40px,4.8vh,48px); flex:none;
    font-size:1.5rem; font-weight:800; line-height:1; border-radius:8px;
    background:#1b2a47; border:1px solid #354c75; color:#f8fafc; cursor:pointer;
  }
  .btn-step:hover { background:#273b63; }
  .thr-steps { flex:1; display:grid; grid-template-columns:repeat(4,1fr); gap:5px; }
  .thr-step {
    text-align:center; padding:8px 2px; border-radius:6px; font-size:0.84rem; font-weight:700;
    background:#131d31; border:1px solid var(--border); color:var(--muted);
  }
  .thr-step.on { background:#0c4a6e; border-color:var(--accent); color:#f8fafc; }

  /* Band 4 & 5: Primary Action Buttons & Large Red STOP ALL */
  .actions { display:grid; grid-template-columns:1fr 1fr; gap:8px; }
  button {
    background:#1b2a47; color:var(--text); border:1px solid #33486e; border-radius:8px;
    padding:clamp(9px,1.25vh,13px) 10px; font-size:clamp(0.85rem,1.45vh,0.98rem);
    font-weight:700; cursor:pointer; transition:background 0.12s, border-color 0.12s;
  }
  button:hover { background:#25395f; }
  button:active { transform:translateY(1px); }
  button.needs-arm { background:#78350f; border-color:var(--amber); color:#fef3c7; }
  button.needs-arm:hover { background:#92400e; }
  button.danger { background:#691919; border-color:var(--red); color:#fee2e2; }
  button.danger:hover { background:#8b1e1e; }
  #b-stopall {
    width:100%; padding:clamp(12px,1.65vh,17px) 14px;
    font-size:clamp(1.05rem,1.9vh,1.25rem); font-weight:900; letter-spacing:0.06em;
    background:#b91c1c; border:2px solid #f87171; color:#ffffff; border-radius:9px;
    box-shadow:0 4px 16px rgba(185,28,28,0.35);
  }
  #b-stopall:hover { background:#dc2626; }
</style>
</head>
<body>
<header>
  <div class="brand">
    <h1>VCTL Web Drive</h1>
    <span class="pill" id="p-mode">Follow</span>
    <span class="pill demo" id="p-demo">DEMO AUTO</span>
  </div>
  <div class="pills">
    <span class="pill" id="p-fleet">0/0 online</span>
  </div>
</header>
<main>
  <div id="stage">
    <canvas id="view"></canvas>
    <canvas id="mini" width="210" height="158"></canvas>
    <div id="toast"></div>
    <div id="banner"></div>
  </div>
  <aside id="drive-panel">
    <div class="band">
      <div class="id-row">
        <div id="sel-name">veh_01</div>
        <span class="role-badge off" id="sel-role">OFFLINE</span>
      </div>
      <div id="sel-state" class="state safe">—</div>
      <div class="countdown"><div id="cd-fill"></div></div>
    </div>

    <div class="band cluster">
      <div class="inst">
        <div class="inst-lbl">Actual Speed</div>
        <div class="gauge-wrap">
          <svg id="speed-gauge" viewBox="0 0 200 120" aria-label="Actual Speed Gauge">
            <path d="M 20 102 A 80 80 0 0 1 180 102" fill="none" stroke="#1e293b" stroke-width="14" stroke-linecap="round"/>
            <path id="speed-arc" d="M 20 102 A 80 80 0 0 1 180 102" fill="none" stroke="#38bdf8" stroke-width="14" stroke-linecap="round"
                  stroke-dasharray="251.33" stroke-dashoffset="251.33"/>
          </svg>
          <div class="speed-read"><span id="n-v">0.00</span><span class="speed-unit">m/s</span></div>
        </div>
      </div>
      <div class="inst">
        <div class="inst-lbl">Steering Wheel</div>
        <svg id="wheel" viewBox="-60 -60 120 120" aria-label="Steering Wheel">
          <g id="wheel-rot">
            <circle r="48" fill="none" stroke="#475569" stroke-width="10"/>
            <circle r="48" fill="none" stroke="#94a3b8" stroke-width="2"/>
            <circle r="10" fill="#334155" stroke="#94a3b8" stroke-width="2"/>
            <line x1="-44" y1="0" x2="-10" y2="0" stroke="#64748b" stroke-width="7" stroke-linecap="round"/>
            <line x1="10" y1="0" x2="44" y2="0" stroke="#64748b" stroke-width="7" stroke-linecap="round"/>
            <line x1="0" y1="10" x2="0" y2="44" stroke="#64748b" stroke-width="7" stroke-linecap="round"/>
            <rect x="-3.5" y="-54" width="7" height="15" rx="2" fill="#f59e0b"/>
          </g>
        </svg>
        <div class="steer-read"><span id="n-st">0</span>%</div>
      </div>
    </div>

    <div class="band">
      <div class="tele-grid">
        <div>
          <div class="tele-item-head"><span>ACTUAL THROTTLE</span><b id="n-th">0%</b></div>
          <div class="bar"><div class="mid"></div><div class="fill" id="thr-fill"></div></div>
        </div>
        <div>
          <div class="tele-item-head"><span>ACTUAL STEER</span><b id="n-st-val">0%</b></div>
          <div class="bar"><div class="mid"></div><div class="fill" id="str-fill"></div></div>
        </div>
      </div>
      <div class="thr-box">
        <div class="thr-head">
          <span class="thr-title">Throttle Setting (W/S · +/-)</span>
          <span id="thr-set-val">50%</span>
        </div>
        <div class="thr-ctrl">
          <button type="button" class="btn-step" id="b-thr-dec" aria-label="Decrease Throttle">−</button>
          <div class="thr-steps">
            <div class="thr-step" id="thr-step-0">25%</div>
            <div class="thr-step on" id="thr-step-1">50%</div>
            <div class="thr-step" id="thr-step-2">75%</div>
            <div class="thr-step" id="thr-step-3">100%</div>
          </div>
          <button type="button" class="btn-step" id="b-thr-inc" aria-label="Increase Throttle">+</button>
        </div>
      </div>
    </div>

    <div class="actions">
      <button type="button" id="b-next">Next Vehicle (Tab)</button>
      <button type="button" id="b-cam">Camera: Follow (V)</button>
      <button type="button" id="b-unstop">UNSTOP (U)</button>
      <button type="button" id="b-stop" class="danger">STOP (Space)</button>
    </div>

    <button type="button" id="b-stopall">STOP ALL (Esc)</button>
  </aside>
</main>

<script>
(function () {
'use strict';

// ---------- Cấu hình từ URL fragment ----------
if (location.hostname === 'localhost') { location.replace(location.href.replace('localhost', '127.0.0.1')); return; }
const params = new URLSearchParams(location.hash.slice(1));
const TOKEN = params.get('token') || '';
const clampInt = (s, lo, hi, d) => { const n = parseInt(s, 10); return Number.isFinite(n) ? Math.max(lo, Math.min(hi, n)) : d; };
const N = clampInt(params.get('n'), 1, 16, 16);
const VIS_BASE = clampInt(params.get('vis'), 0, 65535, 8101);
const DRIVE_BASE = clampInt(params.get('drive'), 1, 65535, 8201);
const rawSeed = params.get('seed');
const parsedSeed = rawSeed === null ? NaN : parseInt(rawSeed, 10);
const AUTO_SEED = (Number.isInteger(parsedSeed) && parsedSeed >= 0) ? (parsedSeed >>> 0) : ((Date.now() & 0x7fffffff) >>> 0);
const DEMO_AUTO = params.get('demo') === '1' && /^[0-9a-f]{16,64}$/.test(params.get('demo_session') || '');
const DEMO_SESSION = DEMO_AUTO ? params.get('demo_session') : '';
const HOST = '127.0.0.1';
const IDLE_MS_DEFAULT = 2000;
const THROTTLE_LEVELS = [25, 50, 75, 100];
let throttleIdx = 1; // 50% default
const THROTTLE_BOOST = 100, STEER_KEY = 75;
const AUTO_TARGET_MIN_MS = 1200, AUTO_TARGET_SPAN_MS = 1400, AUTO_SLEW_STEP = 15;
const AUTO_POSE_STALE_MS = 1200;
const AUTO_AVOID_SLEW_STEP = 40;
const AUTO_AVOID_MIN_MS = 500;
const AUTO_REVERSE_MIN_MS = 650;
const AUTO_REVERSE_MAX_MS = 1800;
const DEMO_BOOT_WINDOW_MS = 4000;
const DEMO_ARM_TIMEOUT_MS = 1500;
const SPEED_ARC_LEN = 251.33;

const $ = (id) => document.getElementById(id);
const nowMs = () => performance.now();

function makeRng(seed) {
  let s = (seed >>> 0) || 1;
  return function () {
    s = (s + 0x6D2B79F5) >>> 0;
    let t = Math.imul(s ^ (s >>> 15), 1 | s);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

// ---------- Trạng thái phiên trình diễn mô phỏng (opt-in VCTL_DEMO_AUTO=1) ----------
const demoStorageKey = DEMO_AUTO ? ('vctl_demo_init_' + DEMO_SESSION) : '';
let demoInitConsumed = false;
function readDemoConsumed() {
  if (!DEMO_AUTO) return true;
  if (demoInitConsumed) return true;
  try {
    if (window.localStorage && window.localStorage.getItem(demoStorageKey) === '1') {
      demoInitConsumed = true;
      return true;
    }
  } catch (e) { /* storage unavailable */ }
  return false;
}
function markDemoConsumed() {
  demoInitConsumed = true;
  if (!DEMO_AUTO) return;
  try {
    if (window.localStorage) window.localStorage.setItem(demoStorageKey, '1');
  } catch (e) { /* storage unavailable */ }
}
// 'off' | 'pending' | 'running' | 'done' | 'halted'
let demoBootState = !DEMO_AUTO ? 'off' : (readDemoConsumed() ? 'done' : 'pending');
let demoBootTimer = null;
if (DEMO_AUTO && $('p-demo')) $('p-demo').style.display = 'inline-block';

// ---------- Dữ liệu xe ----------
const vehicles = [];
for (let i = 0; i < N; i++) {
  const num = String(i + 1).padStart(2, '0');
  vehicles.push({
    i, id: 'veh_' + num, name: 'Xe ' + (i + 1), color: 'hsl(' + Math.round(i * 360 / 16) + ',80%,62%)',
    vis: VIS_BASE > 0 ? ('http://' + HOST + ':' + (VIS_BASE + i)) : '', drive: 'http://' + HOST + ':' + (DRIVE_BASE + i),
    st: { x: 0, y: 0, th: 0, v: 0, steer: 0, th_pct: 0, st_pct: 0, status: 0, fault: 0 },
    has: false, lastSeen: 0, render: { x: 0, y: 0, th: 0 }, trail: [],
    ctl: null, ctlOk: false, polling: false,
    // Hàng đợi CÓ GIỚI HẠN cho mỗi xe: tối đa 1 yêu cầu set/unstop đang bay + 1 set chờ + 1 unstop chờ.
    // STOP đi kênh riêng (không chờ yêu cầu đang bay) và tối đa 1 STOP bay + 1 STOP gộp.
    busy: false, pendingSet: null, pendingUnstop: null, stopBusy: false, stopQueued: false,
    stopWaiters: null, stopUnconfirmed: false, activeFence: null,
    gen: 0,        // thế hệ phía trình duyệt: tăng ở mỗi STOP; phản hồi muộn của thế hệ cũ bị bỏ qua
    epoch: 0,      // epoch quyền lái do CONTROLLER báo gần nhất (nguồn chân lý nằm ở Controller)
    unstopAt: 0,
    autoOk: false, // AUTO được phép cho RIÊNG xe này (không bao giờ bao hàm quyền arm lại)
    demoBootTried: false, demoArmTarget: null, demoArmGen: 0, demoArmEpoch: 0, demoArmExpiresAt: 0, userStopped: false,
    autoState: {
      rng: makeRng((AUTO_SEED + Math.imul(i + 1, 2654435761)) >>> 0),
      targetTh: 0, targetSt: 0, curTh: 0, curSt: 0, nextAt: 0,
      mode: 'cruise', avoidDir: 0, avoidUntil: 0,
      reverseStartedAt: 0, reverseUntil: 0, reverseMaxAt: 0, inhibitSent: false
    }
  });
}
let selected = 0;
const TRANSFER_TIMEOUT_MS = 1000;
let transferSeq = 0;
const transfer = { id: 0, status: 'idle', target: 0, pendingVehicles: new Set(), timer: null };
let patrolOn = false;
let camMode = 'follow';
const ARENA = { w: 120, h: 90, vl: 1.2, vw: 0.6, wb: 0.85, max_speed: 3.0 };
let obstacles = [];
let arenaLoaded = false;

if (!TOKEN) {
  const b = $('banner'); b.style.display = 'block';
  b.textContent = 'Missing token: open the exact URL from dashboard_url.txt (with #token=...).';
}

// ---------- Tiện ích mạng ----------
function fetchTimeout(url, opts, ms) {
  const ctl = new AbortController();
  const timer = setTimeout(() => ctl.abort(), ms);
  return fetch(url, Object.assign({}, opts || {}, { signal: ctl.signal })).finally(() => clearTimeout(timer));
}

function transferBlocked(v) {
  if (!v) return false;
  if (transfer.status === 'pending' || transfer.status === 'failed') {
    return v.i === transfer.target || transfer.pendingVehicles.has(v.i);
  }
  return false;
}
const armedOp = (v) => !!(v.ctlOk && v.ctl && !v.stopBusy && !v.stopQueued && !transferBlocked(v) &&
                          (v.ctl.op === 'armed_wait_input' || v.ctl.op === 'publishing'));
const hasAuthority = (v) => !!(v && (v.autoOk || v.busy || v.pendingSet || v.pendingUnstop || v.unstopAt > 0 || (v.ctlOk && v.ctl && v.ctl.op !== 'stopped')));
function needsStopFence(v, extraIntent) {
  if (!v) return false;
  return !!(extraIntent || hasAuthority(v) || v.stopBusy || v.stopQueued || v.stopUnconfirmed ||
            (v.ctlOk && v.ctl && v.ctl.stop_pending) || (v.ctl && v.ctl.op !== 'stopped'));
}

function isHealthyPair(v) {
  return !!(v && v.ctlOk && v.ctl && v.ctl.conn === 'authenticated' && v.ctl.peer === 'online' &&
            !isReportedFault(v) && !v.userStopped);
}
function isLiveArmed(v) {
  return !!(isHealthyPair(v) && !v.stopBusy && !v.stopQueued &&
            (v.ctl.op === 'armed_wait_input' || v.ctl.op === 'publishing' ||
             v.ctl.op === 'waiting_unstop_result' || v.autoOk || !!v.demoArmTarget));
}

// Epoch mới nhất Controller báo. Đổi epoch = quyền cũ bị thu hồi => mọi phím đang giữ trở thành "cũ".
function noteEpoch(v, e) {
  if (!Number.isInteger(e) || e <= 0 || e === v.epoch) return;
  v.epoch = e;
  if (v.i === selected) staleKeys();
}

async function post(v, body, ms, expectedGen) {
  try {
    const r = await fetchTimeout(v.drive + '/api/drive', {
      method: 'POST', headers: { 'Content-Type': 'application/json', 'X-VCTL-Token': TOKEN },
      body: JSON.stringify(body), cache: 'no-store' }, ms || 1000);
    let data = null;
    try { data = await r.json(); } catch (e) { /* body không phải JSON */ }
    if (data && (expectedGen === undefined || expectedGen === v.gen)) noteEpoch(v, data.epoch);
    return { ok: r.ok, status: r.status, data };
  } catch (e) {
    return { ok: false, status: 0, data: null, error: 'network' };
  }
}

function clearPending(v) { v.pendingSet = null; v.pendingUnstop = null; }

// Gửi tuần tự set/unstop: UNSTOP đi trước set; set chỉ giữ bản mới nhất.
function pump(v) {
  if (v.busy) return;
  const item = v.pendingUnstop || v.pendingSet;
  if (!item) return;
  if (item === v.pendingUnstop) v.pendingUnstop = null; else v.pendingSet = null;
  const gen = v.gen;
  v.busy = true;
  post(v, item.body, 1000, gen).then((r) => {
    v.busy = false;
    if (gen === v.gen) item.done(r);          // phản hồi của thế hệ trước STOP bị vô hiệu
    pump(v);
  });
}
function enqueueSet(v, throttle, steering, source, done) {
  if (v.epoch <= 0) return;                    // chưa biết epoch: không có quyền để gửi
  v.pendingSet = { body: { action: 'set', throttle, steering, epoch: v.epoch, source }, done: done || (() => {}) };
  pump(v);
}
function enqueueUnstop(v, done) {
  if (v.epoch <= 0 || v.stopBusy || v.stopQueued || transferBlocked(v)) return false;
  v.pendingUnstop = { body: { action: 'unstop', epoch: v.epoch }, done };
  pump(v);
  return true;
}
function resetAutoState(v) {
  if (!v || !v.autoState) return;
  v.autoState.targetTh = 0; v.autoState.targetSt = 0;
  v.autoState.curTh = 0; v.autoState.curSt = 0; v.autoState.nextAt = 0;
  v.autoState.mode = 'cruise'; v.autoState.avoidDir = 0; v.autoState.avoidUntil = 0;
  v.autoState.reverseStartedAt = 0; v.autoState.reverseUntil = 0;
  v.autoState.reverseMaxAt = 0; v.autoState.inhibitSent = false;
}

// STOP ưu tiên tuyệt đối: thu hồi NGAY khi bắt lệnh (xóa mọi UNSTOP/set chưa gửi, vô hiệu phản hồi muộn,
// thu hồi AUTO), không chờ yêu cầu đang bay. Controller chặn thêm: epoch đổi nên UNSTOP tới muộn bị từ chối.
// Khi có STOP gộp, người gọi sau cùng vẫn chờ kết quả HTTP thật của lượt STOP gộp đó (không báo thành công sớm).
function sendStop(v) {
  v.gen++; clearPending(v); v.autoOk = false; v.unstopAt = 0; resetAutoState(v);
  v.demoArmTarget = null; v.demoArmExpiresAt = 0;
  v.stopUnconfirmed = true;
  if (v.stopBusy) {
    v.stopQueued = true;
    if (!v.stopWaiters) v.stopWaiters = [];
    return new Promise((resolve) => v.stopWaiters.push(resolve));
  }
  v.stopBusy = true;
  return new Promise((resolveFirst) => {
    (async () => {
      let waiters = [resolveFirst];
      let isCoalesced = false;
      try {
        for (;;) {
          v.stopQueued = false;
          const r = await post(v, { action: 'stop' }, 1000);
          if (r && r.ok && v.ctl) {
            v.ctl.op = 'stopped'; v.ctl.source = 'none'; v.ctl.stop_pending = true;
          }
          const res = isCoalesced ? Object.assign({}, r, { coalesced: true }) : r;
          const doneWaiters = waiters;
          waiters = null;
          if (v.stopQueued) {
            waiters = v.stopWaiters || [];
            v.stopWaiters = null;
            isCoalesced = true;
            for (const fn of doneWaiters) fn(res);
          } else {
            v.stopBusy = false;
            updateHud(nowMs());
            for (const fn of doneWaiters) fn(res);
            return;
          }
        }
      } finally {
        if (v.stopBusy) {
          v.stopBusy = false;
          v.stopQueued = false;
          const fail = { ok: false, status: 0, data: null, error: 'aborted' };
          if (waiters) for (const fn of waiters) fn(isCoalesced ? Object.assign({}, fail, { coalesced: true }) : fail);
          if (v.stopWaiters) {
            for (const fn of v.stopWaiters) fn(Object.assign({}, fail, { coalesced: true }));
            v.stopWaiters = null;
          }
          updateHud(nowMs());
        }
      }
    })();
  });
}

// ---------- Nhật ký nội bộ (ẩn khỏi UI trình chiếu) / thông báo ----------
const logLines = [];
function log(msg) {
  logLines.push(new Date().toLocaleTimeString() + ' ' + msg);
  if (logLines.length > 200) logLines.shift();
}
let toastTimer = null;
function toast(msg, good, ms) {
  const t = $('toast'); t.textContent = msg; t.className = good ? 'ok' : 'bad'; t.style.display = 'block';
  clearTimeout(toastTimer); toastTimer = setTimeout(() => { t.style.display = 'none'; }, ms || 4000);
}

// ---------- Tự động khởi tạo & chuyển đổi trong chế độ VCTL_DEMO_AUTO=1 ----------
function startDemoArm(v, mode) {
  if (!DEMO_AUTO || demoBootState === 'halted' || !isHealthyPair(v)) return false;
  if (!v.ctl || v.ctl.op !== 'stopped' || v.ctl.stop_pending || transferBlocked(v)) return false;
  if (v.stopBusy || v.stopQueued || v.busy || v.pendingUnstop) return false;
  v.demoArmTarget = mode;
  v.demoArmGen = v.gen;
  v.demoArmEpoch = v.epoch;
  v.demoArmExpiresAt = nowMs() + DEMO_ARM_TIMEOUT_MS;
  const queued = enqueueUnstop(v, (r) => {
    if (v.demoArmGen !== v.gen) return;
    if (r && r.status === 202) {
      v.unstopAt = nowMs();
      if (r.data && Number.isInteger(r.data.epoch) && r.data.epoch > 0) v.demoArmEpoch = r.data.epoch;
      log(v.id + ': demo ' + mode + ' unstop sent');
      setTimeout(() => { if (v.demoArmTarget && v.demoArmGen === v.gen) pollStatus(v); }, 40);
    } else {
      v.demoArmTarget = null;
      v.demoArmExpiresAt = 0;
      log(v.id + ': demo ' + mode + ' unstop rejected (' + (r && r.data ? r.data.error : 'net') + ')');
    }
  });
  if (!queued) {
    v.demoArmTarget = null;
    v.demoArmExpiresAt = 0;
  }
  return queued;
}

function maybeDemoBoot(v) {
  if (!DEMO_AUTO || (demoBootState !== 'pending' && demoBootState !== 'running')) return;
  if (v.demoBootTried || !v.ctlOk || !v.ctl) return;
  if (v.ctl.conn !== 'authenticated' || v.ctl.peer !== 'online') return;
  if (demoBootState === 'pending') {
    demoBootState = 'running';
    markDemoConsumed();
    demoBootTimer = setTimeout(() => {
      if (demoBootState === 'running') demoBootState = 'done';
      demoBootTimer = null;
    }, DEMO_BOOT_WINDOW_MS);
  }
  v.demoBootTried = true;
  if (!v.userStopped && !isReportedFault(v) && v.ctl.op === 'stopped' && !v.ctl.stop_pending &&
      v.epoch > 0 && !transferBlocked(v)) {
    startDemoArm(v, v.i === selected ? 'manual' : 'auto');
  }
  if (vehicles.every((x) => x.demoBootTried)) {
    demoBootState = 'done';
    if (demoBootTimer) { clearTimeout(demoBootTimer); demoBootTimer = null; }
  }
}

function handleDemoArmProgress(v, c) {
  if (!v.demoArmTarget) return;
  if (!DEMO_AUTO || demoBootState === 'halted' || v.demoArmGen !== v.gen || transferBlocked(v) || v.userStopped) {
    v.demoArmTarget = null; v.demoArmExpiresAt = 0;
    return;
  }
  if (c.op === 'armed_wait_input' && !isReportedFault(v) && c.conn === 'authenticated' && c.peer === 'online') {
    const mode = v.demoArmTarget;
    v.demoArmTarget = null; v.demoArmExpiresAt = 0;
    if (mode === 'auto' && v !== sel()) {
      resetAutoState(v);
      v.autoOk = true;
      patrolOn = true;
      const cmd = stepAutoCommand(v, nowMs());
      if (!cmd.inhibited) enqueueSet(v, cmd.throttle, cmd.steering, 'auto');
      log(v.id + ': demo AUTO active');
    } else if (mode === 'manual' && v === sel()) {
      staleKeys();
      log(v.id + ': demo MANUAL ready');
    }
    return;
  }
  const timedOut = nowMs() > v.demoArmExpiresAt;
  const fellBackToStopped = c.op === 'stopped' && !v.busy && !v.pendingUnstop && c.epoch > v.demoArmEpoch;
  if (timedOut || fellBackToStopped || isReportedFault(v) || c.conn !== 'authenticated' || c.peer !== 'online') {
    v.demoArmTarget = null; v.demoArmExpiresAt = 0;
  }
}

// ---------- Luồng dữ liệu (SSE) và trạng thái controller ----------
for (const v of vehicles) {
  if (!v.vis) continue;
  const es = new EventSource(v.vis + '/stream');   // EventSource tự kết nối lại nếu Agent khởi động chậm
  es.onmessage = (e) => {
    try {
      v.st = JSON.parse(e.data); v.lastSeen = nowMs();
      if (!v.has) { v.has = true; v.render.x = v.st.x; v.render.y = v.st.y; v.render.th = v.st.th; }
    } catch (err) { /* bỏ qua gói hỏng */ }
  };
}
async function pollStatus(v) {
  if (v.polling) return;
  v.polling = true;
  const gen = v.gen;
  try {
    const r = await fetchTimeout(v.drive + '/api/status', { headers: { 'X-VCTL-Token': TOKEN }, cache: 'no-store' }, 800);
    if (gen !== v.gen) return;
    if (r.ok) {
      const prev = v.ctl ? v.ctl.op : null;
      const c = await r.json();
      if (gen !== v.gen) return;
      v.ctl = c; v.ctlOk = true;
      noteEpoch(v, c.epoch);
      if (!v.stopBusy && !v.stopQueued && !v.activeFence && c.op === 'stopped' && !c.stop_pending) {
        v.stopUnconfirmed = false;
      }
      if (c.op === 'armed_wait_input' && prev !== 'armed_wait_input') v.unstopAt = nowMs();   // đồng hồ idle bắt đầu từ lúc xe báo ARMED
      handleDemoArmProgress(v, c);
      maybeDemoBoot(v);
      // Mất arm (STOP / idle / fault / xe offline / mất kết nối): thu hồi ý định AUTO và phím đang giữ.
      if (!armedOp(v)) {
        v.autoOk = false; v.pendingSet = null; resetAutoState(v);
        if (v.i === selected) { keys.clear(); keyEpoch.clear(); stopHeartbeat(); }
      }
    } else {
      v.ctlOk = false; v.autoOk = false; v.pendingSet = null; v.demoArmTarget = null; resetAutoState(v);
      if (v.i === selected) { keys.clear(); keyEpoch.clear(); stopHeartbeat(); }
    }
    updateHud(nowMs());
  } catch (e) {
    if (gen === v.gen) {
      v.ctlOk = false; v.autoOk = false; v.pendingSet = null; v.demoArmTarget = null; resetAutoState(v);
      if (v.i === selected) { keys.clear(); keyEpoch.clear(); stopHeartbeat(); }
      updateHud(nowMs());
    }
  } finally {
    v.polling = false;
  }
}
setInterval(() => { for (const v of vehicles) pollStatus(v); }, 200);

async function fetchStatusOnce(v, expectedGen, timeoutMs) {
  try {
    const r = await fetchTimeout(v.drive + '/api/status', { headers: { 'X-VCTL-Token': TOKEN }, cache: 'no-store' }, timeoutMs || 800);
    if (expectedGen !== v.gen) return { ok: false, stale: true, ctl: null };
    if (!r.ok) {
      v.ctlOk = false; v.autoOk = false; v.pendingSet = null; v.demoArmTarget = null; resetAutoState(v);
      if (v.i === selected) { keys.clear(); keyEpoch.clear(); stopHeartbeat(); }
      updateHud(nowMs());
      return { ok: false, stale: false, ctl: null };
    }
    const c = await r.json();
    if (expectedGen !== v.gen) return { ok: false, stale: true, ctl: null };
    v.ctl = c; v.ctlOk = true;
    noteEpoch(v, c.epoch);
    updateHud(nowMs());
    return { ok: true, stale: false, ctl: c };
  } catch (e) {
    if (expectedGen === v.gen) {
      v.ctlOk = false; v.autoOk = false; v.pendingSet = null; v.demoArmTarget = null; resetAutoState(v);
      if (v.i === selected) { keys.clear(); keyEpoch.clear(); stopHeartbeat(); }
      updateHud(nowMs());
    }
    return { ok: false, stale: expectedGen !== v.gen, ctl: null };
  }
}

function startVehicleFence(v, deadlineMs) {
  const fence = (async () => {
    const r = await sendStop(v);
    if (!r || !r.ok || (r.data && r.data.ok === false)) return false;
    const stopEpoch = (r.data && Number.isInteger(r.data.epoch) && r.data.epoch > 0) ? r.data.epoch : v.epoch;
    const gen = v.gen;
    if (v.stopBusy || v.stopQueued) return false;
    while (deadlineMs - nowMs() > 0) {
      if (gen !== v.gen || v.stopBusy || v.stopQueued) return false;
      const remain = Math.max(100, deadlineMs - nowMs());
      const st = await fetchStatusOnce(v, gen, remain);
      if (st.stale || !st.ok || !st.ctl || gen !== v.gen || v.stopBusy || v.stopQueued) return false;
      if (st.ctl.op !== 'stopped') return false;
      if (stopEpoch > 0 && Number.isInteger(st.ctl.epoch) && st.ctl.epoch < stopEpoch) return false;
      if (!st.ctl.stop_pending) {
        v.stopUnconfirmed = false;
        return true;
      }
      const waitMs = Math.min(50, deadlineMs - nowMs());
      if (waitMs <= 0) break;
      await new Promise((res) => setTimeout(res, waitMs));
    }
    return false;
  })().finally(() => {
    if (v.activeFence === fence) v.activeFence = null;
  });
  v.activeFence = fence;
  return fence;
}

async function loadArena() {
  if (!VIS_BASE) { arenaLoaded = true; return; }
  for (const v of vehicles) {
    if (!v.vis) continue;
    try {
      const a = await (await fetchTimeout(v.vis + '/arena', {}, 1000)).json();
      if (a && a.width > 0 && a.height > 0) {
        ARENA.w = a.width; ARENA.h = a.height;
        if (a.vehicle_length > 0) {
          ARENA.vl = a.vehicle_length;
          ARENA.wb = (a.wheelbase > 0) ? a.wheelbase : (a.vehicle_length * 0.71);
        }
        if (a.wheelbase > 0) ARENA.wb = a.wheelbase;
        if (a.vehicle_width > 0) ARENA.vw = a.vehicle_width;
        if (a.max_speed > 0) ARENA.max_speed = a.max_speed;
        try {
          const obs = await (await fetchTimeout(v.vis + '/obstacles', {}, 1000)).json();
          obstacles = Array.isArray(obs) ? obs : [];
        } catch (e) { obstacles = []; }
        arenaLoaded = true; return;
      }
    } catch (e) { /* thử xe kế tiếp */ }
  }
}
loadArena();
setInterval(() => { if (!arenaLoaded) loadArena(); }, 2000);

const isOnline = (v) => v.has && (nowMs() - v.lastSeen) < 2500;
const sel = () => vehicles[selected];

function isReportedFault(v) {
  const s = v.ctlOk && v.ctl ? v.ctl.vehicle_status : null;
  return !!((isOnline(v) && v.st.fault) || (s && s.valid && s.control_mode === 0 && s.reason === 6));
}
function roleOf(v) {
  if (!v.ctlOk || !v.ctl) return { key: 'off', text: 'OFFLINE' };
  const c = v.ctl;
  if (c.conn !== 'authenticated' || c.peer !== 'online') return { key: 'off', text: 'OFFLINE' };
  if (isReportedFault(v)) return { key: 'fault', text: 'FAULT' };
  if (v.autoOk || c.source === 'auto') return { key: 'auto', text: 'AUTO' };
  if (v.i === selected && (armedOp(v) || c.source === 'manual')) return { key: 'manual', text: 'MANUAL' };
  return { key: 'idle', text: 'IDLE' };
}
// ---------- Trạng thái hiển thị của xe ----------
// `CTRL` chỉ khi xe THẬT báo CONTROLLED; `SAFE` chỉ khi xe THẬT báo SAFE (control_mode === 0) và không có STOP chờ.
function describe(v) {
  if (!v.ctlOk || !v.ctl) return { key: 'off', text: 'OFFLINE' };
  const c = v.ctl;
  if (c.conn !== 'authenticated') return { key: 'off', text: 'DISCONNECTED' };
  if (c.peer !== 'online') return { key: 'off', text: 'VEHICLE OFF' };
  if (isReportedFault(v)) return { key: 'fault', text: 'FAULT' };
  const s = c.vehicle_status;
  if (c.op === 'publishing') {
    return (s && s.valid && s.control_mode === 1) ? { key: 'ctrl', text: 'CTRL' } : { key: 'armed', text: 'SENDING' };
  }
  if (c.op === 'armed_wait_input') return { key: 'armed', text: 'ARMED' };
  if (c.op === 'waiting_unstop_result') return { key: 'armed', text: 'ARMING…' };
  if (!c.stop_pending && s && s.valid && s.control_mode === 0) return { key: 'safe', text: 'SAFE' };
  return { key: 'stop', text: 'STOPPED' };
}

// ---------- Điều khiển bàn phím & Ga 4 mức ----------
// Mỗi phím ghi lại epoch lúc NHẤN. Phím chỉ có giá trị nếu epoch đó vẫn là epoch hiện tại của Controller:
// phím đang giữ khi chọn xe / khi arm / sau STOP mang epoch cũ (hoặc -1) nên không thể khởi động xe;
// muốn lái phải nhả hết rồi nhấn lại SAU khi xe báo ARMED. Controller kiểm lại epoch + lease một lần nữa.
const keys = new Set();
const keyEpoch = new Map();
const KEY_MAP = { KeyW: 'w', ArrowUp: 'w', KeyS: 's', ArrowDown: 's', KeyA: 'a', ArrowLeft: 'a',
                  KeyD: 'd', ArrowRight: 'd', ShiftLeft: 'shift', ShiftRight: 'shift' };
const MOVE_KEYS = ['w', 's', 'a', 'd'];
const INPUT_HEARTBEAT_MS = 80;     // < lease 300 ms của Controller; không kéo dài hạn idle/watchdog
let heartbeat = null;
function staleKeys() { for (const k of keys) keyEpoch.set(k, -1); }
const validKey = (v, k) => keys.has(k) && keyEpoch.get(k) === v.epoch && v.epoch > 0;
const anyValidMove = (v) => MOVE_KEYS.some((k) => validKey(v, k));
function effectiveThrottle() { return keys.has('shift') ? THROTTLE_BOOST : THROTTLE_LEVELS[throttleIdx]; }
function currentCommand(v) {
  const mag = effectiveThrottle();
  let throttle = 0, steering = 0;
  if (validKey(v, 'w')) throttle += mag;
  if (validKey(v, 's')) throttle -= mag;
  if (validKey(v, 'a')) steering += STEER_KEY;   // +steering = rẽ trái
  if (validKey(v, 'd')) steering -= STEER_KEY;   // -steering = rẽ phải
  return { throttle, steering };
}
function sendManual() {
  const v = sel();
  const c = currentCommand(v);
  enqueueSet(v, c.throttle, c.steering, 'manual');
}
function adjustThrottle(delta) {
  const next = Math.max(0, Math.min(THROTTLE_LEVELS.length - 1, throttleIdx + delta));
  if (next !== throttleIdx) throttleIdx = next;
  const v = sel();
  // Đổi mức ga KHÔNG BAO GIỜ tự UNSTOP hay tự khởi động xe; chỉ cập nhật nếu đang giữ W/S hợp lệ.
  if (armedOp(v) && !isReportedFault(v) && (validKey(v, 'w') || validKey(v, 's'))) {
    sendManual();
  }
  updateHud(nowMs());
}
let lastHint = 0;
function hint(msg) {
  if (nowMs() - lastHint < 2500) return;
  lastHint = nowMs();
  toast(msg, false, 3000);
}
function stopHeartbeat() { if (heartbeat) { clearInterval(heartbeat); heartbeat = null; } }
function startHeartbeat() {
  if (heartbeat) return;
  heartbeat = setInterval(() => { if (anyValidMove(sel())) sendManual(); else stopHeartbeat(); }, INPUT_HEARTBEAT_MS);
}
// Nhả hết phím và thu hồi nguồn manual của xe `v` (trung tính — không phải STOP; luôn được Controller nhận).
function releaseKeys(v, sendNeutral) {
  const had = keys.size > 0;
  keys.clear(); keyEpoch.clear(); stopHeartbeat();
  if (had && sendNeutral !== false && v && armedOp(v)) enqueueSet(v, 0, 0, 'manual');
}

function selectVehicle(idx) {
  const n = ((idx % N) + N) % N;
  if (n === selected) return;
  // Thứ tự chuyển quyền (cục bộ): 1) thu hồi manual + phím của xe cũ và dừng cục bộ (STOP) nếu cần;
  // 2) dừng cục bộ xe đích nếu đang giữ quyền/AUTO/chưa xác nhận STOP; 3) khóa mở khóa (UNSTOP) trên xe đích
  // (và mọi xe đang chuyển dở) cho tới khi GET /api/status xác nhận op==='stopped' && !stop_pending trong 1 giây;
  // 4) không tự arm, không replay UNSTOP bị chặn hay phím cũ.
  if (transfer.timer) { clearTimeout(transfer.timer); transfer.timer = null; }
  const oldV = sel();
  const nextV = vehicles[n];
  const hadKeys = keys.size > 0;
  const carryOver = (transfer.status === 'pending') ? [...transfer.pendingVehicles] : [];
  const demoEligibleNow = DEMO_AUTO && demoBootState !== 'halted' && transfer.status === 'idle';
  const demoTransferOldAuto = demoEligibleNow && isLiveArmed(oldV);
  const demoTransferDestManual = demoEligibleNow && isLiveArmed(nextV);
  releaseKeys(oldV, false);
  const fenceOld = needsStopFence(oldV, hadKeys);

  selected = n;
  const v = sel();
  const hadAuto = v.autoOk || (v.ctlOk && v.ctl && v.ctl.source === 'auto');
  const fenceDest = needsStopFence(v, hadAuto);
  oldV.autoOk = false; oldV.demoArmTarget = null; clearPending(oldV); resetAutoState(oldV);
  v.autoOk = false; v.demoArmTarget = null; clearPending(v); resetAutoState(v);

  const txId = ++transferSeq;
  const deadline = nowMs() + TRANSFER_TIMEOUT_MS;
  const directFences = [];
  if (fenceOld) directFences.push(oldV);
  if (fenceDest && v !== oldV) directFences.push(v);
  const carryFences = [];
  for (const ci of carryOver) {
    if (ci === oldV.i || ci === v.i) continue;
    const cv = vehicles[ci];
    if (cv && (cv.activeFence || needsStopFence(cv, false))) carryFences.push(cv);
  }
  const allFencedIds = new Set();
  for (const fv of directFences) allFencedIds.add(fv.i);
  for (const cv of carryFences) allFencedIds.add(cv.i);

  if (allFencedIds.size === 0) {
    transfer.id = txId; transfer.status = 'idle'; transfer.target = n;
    transfer.pendingVehicles = new Set(); transfer.timer = null;
    log('Selected ' + v.id);
    v.trail.length = 0;
    updateHud(nowMs());
    return;
  }

  transfer.id = txId; transfer.status = 'pending'; transfer.target = n;
  transfer.pendingVehicles = allFencedIds;
  const promises = [];
  for (const fv of directFences) promises.push(startVehicleFence(fv, deadline));
  for (const cv of carryFences) promises.push(cv.activeFence || startVehicleFence(cv, deadline));

  transfer.timer = setTimeout(() => {
    if (transfer.id !== txId || transfer.status !== 'pending') return;
    transfer.timer = null;
    transfer.status = 'failed';
    toast(v.id.toUpperCase() + ': transfer timeout (local STOP unconfirmed) — disarmed', false, 5000);
    log('Transfer ' + v.id + ' failed (STOP timeout)');
    updateHud(nowMs());
  }, TRANSFER_TIMEOUT_MS);

  Promise.all(promises).then((results) => {
    if (transfer.id !== txId || transfer.status !== 'pending') return;
    if (transfer.timer) { clearTimeout(transfer.timer); transfer.timer = null; }
    if (results.every(Boolean)) {
      transfer.status = 'idle';
      transfer.pendingVehicles.clear();
      staleKeys();
      log('Transfer ' + v.id + ' complete (local STOP confirmed)');
      if (DEMO_AUTO && demoBootState !== 'halted') {
        if (demoTransferOldAuto && oldV !== sel() && isHealthyPair(oldV) &&
            oldV.ctl && oldV.ctl.op === 'stopped' && !oldV.ctl.stop_pending) {
          startDemoArm(oldV, 'auto');
        }
        if (demoTransferDestManual && v === sel() && isHealthyPair(v) &&
            v.ctl && v.ctl.op === 'stopped' && !v.ctl.stop_pending) {
          startDemoArm(v, 'manual');
        }
      }
    } else {
      transfer.status = 'failed';
      toast(v.id.toUpperCase() + ': transfer STOP failed — disarmed', false, 5000);
      log('Transfer ' + v.id + ' failed (STOP unconfirmed)');
    }
    updateHud(nowMs());
  });

  log('Selecting ' + v.id + ': awaiting local STOP fence');
  v.trail.length = 0;
  updateHud(nowMs());
}

// UNSTOP chỉ bắt nguồn từ thao tác cố ý của người dùng (phím U / nút) hoặc phiên demo opt-in đã cấp quyền.
function unstopVehicle(v) {
  if (!v) return;
  if (transferBlocked(v)) {
    const msg = transfer.status === 'pending'
      ? (v.id.toUpperCase() + ': transfer pending — wait for local STOP')
      : (v.id.toUpperCase() + ': transfer failed — re-select vehicle before UNSTOP');
    toast(msg, false, 3500);
    log(v.id + ' unstop blocked: transfer_' + transfer.status);
    return;
  }
  v.userStopped = false;
  v.demoArmTarget = null;
  const queued = enqueueUnstop(v, (r) => {
    if (r.status === 202) { v.unstopAt = nowMs(); log(v.id + ': UNSTOP sent'); }
    else if (r.data && r.data.error) { toast(v.id.toUpperCase() + ': UNSTOP rejected (' + r.data.error + ')', false, 3500); log(v.id + ' unstop: ' + r.data.error); }
    else { toast(v.id.toUpperCase() + ': controller unreachable', false, 3500); }
  });
  if (!queued) toast(v.id.toUpperCase() + ': controller status unavailable', false, 3000);
}
function unstopSelected() { unstopVehicle(sel()); }
function stopSelected() {
  const v = sel();
  v.userStopped = true;
  v.demoArmTarget = null;
  releaseKeys(v, false);
  sendStop(v).then((r) => {
    if (r && r.coalesced && r.ok) return;
    log(v.id + ': STOP ' + (r && r.ok ? 'OK' : 'ERR'));
    if (!r || !r.ok) toast(v.id.toUpperCase() + ': STOP not confirmed!', false, 6000);
  });
}

async function stopAll() {
  patrolOn = false;
  if (DEMO_AUTO) {
    demoBootState = 'halted';
    if (demoBootTimer) { clearTimeout(demoBootTimer); demoBootTimer = null; }
    markDemoConsumed();
  }
  releaseKeys(null, false);
  for (const v of vehicles) { v.userStopped = true; v.demoArmTarget = null; }
  const results = await Promise.all(vehicles.map((v) => sendStop(v)));         // thu hồi mọi xe ngay, song song
  let failed = vehicles.filter((v, i) => !(results[i] && results[i].ok));
  if (failed.length) {                          // thử lại một lần cho các xe lỗi (STOP idempotent)
    await new Promise((r) => setTimeout(r, 250));
    const retry = await Promise.all(failed.map((v) => sendStop(v)));
    failed = failed.filter((v, i) => !(retry[i] && retry[i].ok));
  }
  if (!failed.length) { toast('STOP ALL: ' + N + '/' + N + ' vehicles stopped', true, 4000); log('STOP ALL: ' + N + '/' + N + ' OK'); }
  else {
    const names = failed.map((v) => v.id.toUpperCase()).join(', ');
    toast('STOP ALL: ' + (N - failed.length) + '/' + N + ' — UNCONFIRMED: ' + names, false, 10000);
    log('STOP ALL error: ' + names);
  }
}

// Thoát/ẩn trang: thu hồi quyền ngay (fail-safe). Controller còn có lease nên không phụ thuộc việc lệnh này tới nơi.
function failSafeStopAll() {
  if (DEMO_AUTO) demoBootState = 'halted';
  for (const v of vehicles) {
    v.gen++; clearPending(v); v.autoOk = false; v.demoArmTarget = null;
    try {
      fetch(v.drive + '/api/drive', { method: 'POST', keepalive: true, cache: 'no-store',
        headers: { 'Content-Type': 'application/json', 'X-VCTL-Token': TOKEN },
        body: JSON.stringify({ action: 'stop' }) }).catch(() => {});
    } catch (e) { /* trang đang đóng */ }
  }
}

// ---------- Random AUTO: chỉ cho các xe ĐÃ được arm VÀ được bật AUTO ----------
function autoEligible(v) {
  return v !== sel() && armedOp(v) && !isReportedFault(v) &&
         v.ctl.conn === 'authenticated' && v.ctl.peer === 'online' && v.ctl.source !== 'manual';
}
function wrapAngle(rad) {
  let a = rad;
  while (a > Math.PI) a -= 2 * Math.PI;
  while (a < -Math.PI) a += 2 * Math.PI;
  return a;
}
function hasFreshSpatialPose(v, now) {
  if (!v || !v.has || !v.st) return false;
  if (v.st.valid === 0 || v.st.valid === false) return false;
  if (v.lastSeen <= 0 || (now - v.lastSeen) > AUTO_POSE_STALE_MS) return false;
  if (Number.isFinite(v.st.age_ms) && v.st.age_ms > AUTO_POSE_STALE_MS) return false;
  if (!Number.isFinite(v.st.x) || !Number.isFinite(v.st.y) ||
      !Number.isFinite(v.st.th) || !Number.isFinite(v.st.v)) return false;
  if (!(ARENA.w > 0 && ARENA.h > 0 && ARENA.vl > 0 && ARENA.vw > 0)) return false;
  return true;
}
function autoMargins(speed) {
  const vehRadius = 0.5 * Math.hypot(ARENA.vl, ARENA.vw);
  const wb = (ARENA.wb > 0) ? ARENA.wb : (ARENA.vl * 0.71);
  const turnRadius = wb / Math.tan(Math.PI / 6);
  const minDim = Math.min(ARENA.w, ARENA.h);
  const hard = vehRadius + Math.max(0.55, vehRadius * 0.9);
  const emerg = hard + Math.max(0.65, turnRadius * 0.5);
  const base = Math.min(minDim * 0.28, hard + turnRadius * 1.6 + 0.8);
  const exit = Math.min(minDim * 0.35, base + Math.max(1.0, turnRadius * 0.75));
  const look = Math.min(minDim * 0.34, Math.max(base, Math.abs(speed) * 1.7 + hard + 1.0));
  const rearNeed = hard + Math.max(0.85, turnRadius * 0.6);
  const rearStop = hard + 0.45;
  return { vehRadius, turnRadius, hard, emerg, base, exit, look, rearNeed, rearStop };
}
function pointClearance(px, py) {
  let d = Math.min(px, ARENA.w - px, py, ARENA.h - py);
  for (const o of obstacles) {
    if (!o) continue;
    const dx = Math.max(o.x0 - px, 0, px - o.x1);
    const dy = Math.max(o.y0 - py, 0, py - o.y1);
    let od;
    if (dx > 0 || dy > 0) {
      od = Math.hypot(dx, dy);
    } else {
      od = -Math.min(px - o.x0, o.x1 - px, py - o.y0, o.y1 - py);
    }
    if (od < d) d = od;
  }
  return d;
}
function safeAwayVector(x, y, influence, vehRadius) {
  let ax = 0, ay = 0;
  const addPush = (nx, ny, dist) => {
    if (dist >= influence) return;
    const eff = Math.max(0.2, dist - vehRadius);
    const w = 1 / (eff * eff);
    ax += nx * w; ay += ny * w;
  };
  addPush(1, 0, x);
  addPush(-1, 0, ARENA.w - x);
  addPush(0, 1, y);
  addPush(0, -1, ARENA.h - y);
  for (const o of obstacles) {
    if (!o) continue;
    const cx = Math.max(o.x0, Math.min(o.x1, x));
    const cy = Math.max(o.y0, Math.min(o.y1, y));
    let dx = x - cx, dy = y - cy;
    let dist = Math.hypot(dx, dy);
    if (dist < 1e-4) {
      const ocx = (o.x0 + o.x1) * 0.5, ocy = (o.y0 + o.y1) * 0.5;
      dx = x - ocx; dy = y - ocy;
      dist = Math.hypot(dx, dy) || 1;
      addPush(dx / dist, dy / dist, 0);
    } else {
      addPush(dx / dist, dy / dist, dist);
    }
  }
  const mag = Math.hypot(ax, ay);
  if (mag < 1e-6) {
    const cx = ARENA.w * 0.5 - x, cy = ARENA.h * 0.5 - y;
    const cm = Math.hypot(cx, cy) || 1;
    return { x: cx / cm, y: cy / cm };
  }
  return { x: ax / mag, y: ay / mag };
}
function rayClearance(x, y, angle, maxDist, hard, stepSize) {
  const step = Math.max(0.25, stepSize || 0.35);
  const c = Math.cos(angle), s = Math.sin(angle);
  for (let d = step; d <= maxDist; d += step) {
    if (pointClearance(x + d * c, y + d * s) < hard) return d;
  }
  return maxDist;
}
function forwardArcClearance(x, y, th, steerSign, turnRadius, hard) {
  const ds = Math.max(0.35, turnRadius * 0.35);
  let px = x, py = y, pth = th, minClear = Infinity;
  for (let k = 0; k < 6; k++) {
    pth = wrapAngle(pth + steerSign * (ds / turnRadius));
    px += ds * Math.cos(pth);
    py += ds * Math.sin(pth);
    const clr = pointClearance(px, py);
    if (clr < minClear) minClear = clr;
  }
  const endRay = rayClearance(px, py, pth, hard + 4.5, hard, 0.35);
  return { minClear, endRay, endTh: pth };
}
function chooseAvoidDir(x, y, th, awayAngle, m, prevDir) {
  const leftArc = forwardArcClearance(x, y, th, 1, m.turnRadius, m.hard);
  const rightArc = forwardArcClearance(x, y, th, -1, m.turnRadius, m.hard);
  const toCenterAngle = Math.atan2(ARENA.h * 0.5 - y, ARENA.w * 0.5 - x);
  const headOn = Math.abs(wrapAngle(awayAngle - th)) > 2.65;
  const score = (arc, dir) => {
    let s = (arc.minClear >= m.hard ? 8.0 : -12.0);
    s += Math.min(arc.minClear, 6.0) * 1.5 + arc.endRay * 0.55;
    s += Math.cos(wrapAngle(awayAngle - arc.endTh)) * 2.2;
    if (headOn) s += Math.cos(wrapAngle(toCenterAngle - arc.endTh)) * 0.45;
    if (prevDir === dir && arc.minClear >= m.hard) s += 1.2;
    return s;
  };
  const ls = score(leftArc, 1), rs = score(rightArc, -1);
  const dir = (ls >= rs) ? 1 : -1;
  return { dir, leftArc, rightArc, bestArc: dir === 1 ? leftArc : rightArc };
}
function pickAutoTarget(v, now, initial) {
  const a = v.autoState;
  const r1 = a.rng();
  const r2 = a.rng();
  const r3 = a.rng();
  let th = 0;
  if (initial) {
    th = 30 + Math.floor(r1 * 7) * 5;          // [30..60]
  } else if (r1 < 0.85) {
    th = 25 + Math.floor((r1 / 0.85) * 9) * 5; // [25..65]
  } else if (r1 < 0.95) {
    th = 0;                                    // coast
  } else {
    th = -30 + Math.floor(((r1 - 0.95) / 0.05) * 4) * 5; // [-30..-15]
  }
  const st = initial ? (-50 + Math.floor(r2 * 21) * 5) : (-60 + Math.floor(r2 * 25) * 5);
  a.targetTh = Math.max(-100, Math.min(100, th));
  a.targetSt = Math.max(-100, Math.min(100, st));
  a.nextAt = now + AUTO_TARGET_MIN_MS + Math.floor(r3 * AUTO_TARGET_SPAN_MS);
}
function stepAutoCommand(v, now) {
  const a = v.autoState;
  if (!hasFreshSpatialPose(v, now)) {
    a.mode = 'inhibited'; a.curTh = 0; a.curSt = 0; a.targetTh = 0; a.targetSt = 0; a.avoidDir = 0;
    return { throttle: 0, steering: 0, inhibited: true };
  }
  if (a.mode === 'inhibited') {
    a.mode = 'cruise'; a.inhibitSent = false; a.nextAt = 0;
  }
  const slew = (cur, target, step) => {
    if (cur === 0 && target > 0) return Math.min(target, 25);
    const d = target - cur;
    if (Math.abs(d) <= step) return target;
    return cur + (d > 0 ? step : -step);
  };
  const x = v.st.x, y = v.st.y, th = v.st.th, vel = v.st.v || 0;
  const m = autoMargins(vel);
  const curClear = pointClearance(x, y);
  const stepSz = m.vehRadius * 0.55;
  const sideLook = m.look * 0.85;
  const frontCenter = rayClearance(x, y, th, m.look, m.hard, stepSz);
  const frontLeft = rayClearance(x, y, th + 0.30, sideLook, m.hard, stepSz);
  const frontRight = rayClearance(x, y, th - 0.30, sideLook, m.hard, stepSz);
  const frontClear = Math.min(frontCenter, frontLeft, frontRight);
  const rearClear = rayClearance(x, y, th + Math.PI, m.rearNeed + 1.5, m.hard, stepSz);
  const away = safeAwayVector(x, y, m.exit + 2.0, m.vehRadius);
  const awayAngle = Math.atan2(away.y, away.x);
  const headingTowardHazard = Math.cos(wrapAngle(th - awayAngle)) < 0.35;
  const nearBoundaryOrObs = curClear < m.base;
  const hazardAhead = (frontCenter < m.look - 0.01) || (frontLeft < sideLook - 0.01) || (frontRight < sideLook - 0.01);

  if (a.mode === 'reverse') {
    const choice = chooseAvoidDir(x, y, th, awayAngle, m, a.avoidDir);
    const stopReverse = rearClear < m.rearStop || now >= a.reverseMaxAt ||
      (now >= a.reverseUntil && frontClear >= m.emerg + 0.9 && choice.bestArc.minClear >= m.hard + 0.25);
    if (!stopReverse) {
      if (a.avoidDir === 0) a.avoidDir = choice.dir;
      const rawTh = -25;
      const rawSt = (vel > 0.05 ? a.avoidDir : -a.avoidDir) * 85;
      a.curTh = Math.max(-100, Math.min(100, Math.round(slew(a.curTh, rawTh, AUTO_AVOID_SLEW_STEP))));
      a.curSt = Math.max(-100, Math.min(100, Math.round(slew(a.curSt, rawSt, AUTO_AVOID_SLEW_STEP))));
      return { throttle: a.curTh, steering: a.curSt, inhibited: false };
    }
    a.mode = 'avoid';
    a.avoidUntil = now + AUTO_AVOID_MIN_MS;
  }

  if (a.mode === 'cruise') {
    if (hazardAhead || (nearBoundaryOrObs && headingTowardHazard) || curClear < m.hard + 0.65) {
      a.mode = 'avoid';
      a.avoidUntil = now + AUTO_AVOID_MIN_MS;
    }
  } else if (a.mode === 'avoid') {
    if (now >= a.avoidUntil && ((curClear >= m.exit && !hazardAhead) ||
        (curClear >= m.base && !hazardAhead && !headingTowardHazard))) {
      a.mode = 'cruise';
      a.avoidDir = 0;
      a.targetTh = 30;
      a.targetSt = 0;
      a.nextAt = now + 600;
    }
  }

  if (a.mode === 'avoid') {
    const choice = chooseAvoidDir(x, y, th, awayAngle, m, a.avoidDir);
    a.avoidDir = choice.dir;
    if (frontClear < m.emerg && choice.bestArc.minClear < m.hard + 0.15) {
      if (rearClear >= m.rearNeed && (a.reverseMaxAt === 0 || now - a.reverseMaxAt > 1200)) {
        a.mode = 'reverse';
        a.reverseStartedAt = now;
        a.reverseUntil = now + AUTO_REVERSE_MIN_MS;
        a.reverseMaxAt = now + AUTO_REVERSE_MAX_MS;
        const rawTh = -25;
        const rawSt = (vel > 0.05 ? a.avoidDir : -a.avoidDir) * 85;
        a.curTh = Math.max(-100, Math.min(100, Math.round(slew(a.curTh, rawTh, AUTO_AVOID_SLEW_STEP))));
        a.curSt = Math.max(-100, Math.min(100, Math.round(slew(a.curSt, rawSt, AUTO_AVOID_SLEW_STEP))));
        return { throttle: a.curTh, steering: a.curSt, inhibited: false };
      }
      a.curTh = 0; a.curSt = 0;
      return { throttle: 0, steering: 0, inhibited: false };
    }
    const frontRatio = Math.min(frontCenter / m.look, frontLeft / sideLook, frontRight / sideLook);
    const urgency = Math.max(0, Math.min(1, 1 - Math.min(frontRatio, curClear / m.base)));
    const steerMag = Math.round(65 + 35 * urgency);
    const rawSt = a.avoidDir * steerMag;
    const rawTh = (vel > 1.35 && frontClear < m.emerg + 1.2) ? 10 : Math.round(35 - 15 * urgency);
    a.curTh = Math.max(-100, Math.min(100, Math.round(slew(a.curTh, rawTh, AUTO_AVOID_SLEW_STEP))));
    a.curSt = Math.max(-100, Math.min(100, Math.round(slew(a.curSt, rawSt, AUTO_AVOID_SLEW_STEP))));
    return { throttle: a.curTh, steering: a.curSt, inhibited: false };
  }

  if (a.nextAt === 0 || now >= a.nextAt) pickAutoTarget(v, now, a.nextAt === 0);
  if (a.targetTh < 0 && rearClear < m.base) a.targetTh = 25;
  a.curTh = Math.max(-100, Math.min(100, slew(a.curTh, a.targetTh, AUTO_SLEW_STEP)));
  a.curSt = Math.max(-100, Math.min(100, slew(a.curSt, a.targetSt, AUTO_SLEW_STEP)));
  return { throttle: a.curTh, steering: a.curSt, inhibited: false };
}
function setPatrol(on, silent) {
  if (patrolOn === on) return;
  patrolOn = on;
  if (!silent) log('Random AUTO ' + (on ? 'ON' : 'OFF'));
  if (on) {
    for (const v of vehicles) {
      resetAutoState(v);
      v.autoOk = autoEligible(v);
    }
  } else {
    for (const v of vehicles) {
      const had = v.autoOk; v.autoOk = false; resetAutoState(v);
      if (had && !silent && v !== sel() && armedOp(v)) sendStop(v);
    }
  }
}
setInterval(() => {
  if (!patrolOn) return;
  const t = nowMs();
  for (const v of vehicles) {
    if (!v.autoOk) continue;
    if (v === sel() || !armedOp(v) || isReportedFault(v) || v.ctl.conn !== 'authenticated' || v.ctl.peer !== 'online' ||
        v.ctl.source === 'manual') {
      v.autoOk = false; clearPending(v); resetAutoState(v); continue;
    }
    const cmd = stepAutoCommand(v, t);
    if (cmd.inhibited) {
      if (v.ctl && v.ctl.op === 'publishing' && !v.autoState.inhibitSent) {
        v.autoState.inhibitSent = true;
        enqueueSet(v, 0, 0, 'auto');
      }
    } else {
      v.autoState.inhibitSent = false;
      enqueueSet(v, cmd.throttle, cmd.steering, 'auto');           // setpoint ngẫu nhiên có giới hạn, có epoch; không bao giờ unstop
    }
  }
}, 100);

// ---------- Sự kiện bàn phím ----------
window.addEventListener('keydown', (e) => {
  if (e.ctrlKey || e.metaKey || e.altKey) return;
  const code = e.code;
  if (code === 'Tab') { e.preventDefault(); if (!e.repeat) selectVehicle(selected + (e.shiftKey ? -1 : 1)); return; }
  if (code === 'BracketLeft') { e.preventDefault(); if (!e.repeat) selectVehicle(selected - 1); return; }
  if (code === 'BracketRight') { e.preventDefault(); if (!e.repeat) selectVehicle(selected + 1); return; }
  if (/^(Digit|Numpad)[0-9]$/.test(code)) {
    const d = parseInt(code.slice(-1), 10);
    let idx = -1;
    if (e.shiftKey && d >= 1 && d <= 6) idx = 9 + d;           // Shift+1..6 => xe 11..16
    else if (!e.shiftKey && d >= 1 && d <= 9) idx = d - 1;     // 1..9 => xe 1..9
    else if (!e.shiftKey && d === 0) idx = 9;                  // 0 => xe 10
    if (idx >= 0) { e.preventDefault(); if (!e.repeat && idx < N) selectVehicle(idx); return; }
  }
  if (code === 'Equal' || code === 'NumpadAdd' || e.key === '+' || e.key === '=') {
    e.preventDefault(); if (!e.repeat) adjustThrottle(1); return;
  }
  if (code === 'Minus' || code === 'NumpadSubtract' || e.key === '-') {
    e.preventDefault(); if (!e.repeat) adjustThrottle(-1); return;
  }
  if (code === 'Space') { e.preventDefault(); if (!e.repeat) stopSelected(); return; }
  if (code === 'Escape') { e.preventDefault(); if (!e.repeat) stopAll(); return; }
  if (code === 'KeyU') { if (!e.repeat) unstopSelected(); return; }
  if (code === 'KeyV') { if (!e.repeat) toggleCamera(); return; }
  if (code === 'KeyP') { if (!e.repeat && !DEMO_AUTO) setPatrol(!patrolOn); return; }
  const k = KEY_MAP[code];
  if (!k) return;
  e.preventDefault();
  if (document.hidden || e.repeat || keys.has(k)) return;
  const v = sel();
  const live = armedOp(v) && v.epoch > 0 && !isReportedFault(v);
  keys.add(k); keyEpoch.set(k, live ? v.epoch : -1);
  if (k === 'shift') updateHud(nowMs());
  if (k !== 'shift' && !live) {
    hint(v.ctlOk && v.ctl.op === 'waiting_unstop_result' ? v.id.toUpperCase() + ': arming, wait for ARMED then press again.'
                                                         : v.id.toUpperCase() + ' stopped: press U to UNSTOP, wait for ARMED then drive.');
  }
  if (anyValidMove(v)) { sendManual(); startHeartbeat(); }
});
window.addEventListener('keyup', (e) => {
  const k = KEY_MAP[e.code];
  if (!k || !keys.has(k)) return;
  keys.delete(k); keyEpoch.delete(k);
  if (k === 'shift') updateHud(nowMs());
  const v = sel();
  if (anyValidMove(v)) sendManual();
  else { stopHeartbeat(); if (armedOp(v)) enqueueSet(v, 0, 0, 'manual'); }   // nhả phím = trung tính, không phải STOP
});
// Chống kẹt phím: mất focus hoặc tab bị ẩn thì thu hồi quyền manual + nhả hết phím (neutral).
window.addEventListener('blur', () => releaseKeys(sel()));
document.addEventListener('visibilitychange', () => { if (document.hidden) releaseKeys(sel()); });
window.addEventListener('pagehide', failSafeStopAll);
window.addEventListener('beforeunload', failSafeStopAll);

for (const [id, fn] of [
  ['b-unstop', unstopSelected],
  ['b-stop', stopSelected],
  ['b-stopall', stopAll],
  ['b-cam', () => toggleCamera()],
  ['b-next', () => selectVehicle(selected + 1)],
  ['b-thr-dec', () => adjustThrottle(-1)],
  ['b-thr-inc', () => adjustThrottle(1)],
]) {
  $(id).addEventListener('click', (ev) => { fn(); ev.currentTarget.blur(); });
}

// ---------- Camera và vẽ ----------
const view = $('view'), vctx = view.getContext('2d');
const mini = $('mini'), mctx = mini.getContext('2d');
let W = 800, H = 600;
function resize() {
  const dpr = window.devicePixelRatio || 1;
  W = view.clientWidth; H = view.clientHeight;
  view.width = Math.round(W * dpr); view.height = Math.round(H * dpr);
  vctx.setTransform(dpr, 0, 0, dpr, 0, 0);
}
window.addEventListener('resize', resize);
resize();

const cam = { x: ARENA.w / 2, y: ARENA.h / 2, scale: 10 };
const FOLLOW_SCALE = 16;
function toggleCamera() {
  camMode = camMode === 'follow' ? 'overview' : 'follow';
  const label = camMode === 'follow' ? 'Follow' : 'Overview';
  $('p-mode').textContent = label;
  $('b-cam').textContent = 'Camera: ' + label + ' (V)';
}
const sx = (x) => W / 2 + (x - cam.x) * cam.scale;
const sy = (y) => H / 2 - (y - cam.y) * cam.scale;

function drawGrid() {
  vctx.fillStyle = '#07111f';
  vctx.fillRect(sx(0), sy(ARENA.h), ARENA.w * cam.scale, ARENA.h * cam.scale);
  vctx.strokeStyle = 'rgba(80,100,135,0.28)'; vctx.lineWidth = 1;
  const step = 5;
  vctx.beginPath();
  for (let x = step; x < ARENA.w; x += step) { vctx.moveTo(sx(x), sy(0)); vctx.lineTo(sx(x), sy(ARENA.h)); }
  for (let y = step; y < ARENA.h; y += step) { vctx.moveTo(sx(0), sy(y)); vctx.lineTo(sx(ARENA.w), sy(y)); }
  vctx.stroke();
  if (cam.scale > 9) {                          // nhãn tọa độ mỗi 10 m khi đủ gần
    vctx.fillStyle = 'rgba(138,155,184,0.7)'; vctx.font = '10px monospace';
    for (let x = 10; x < ARENA.w; x += 10) vctx.fillText(String(x), sx(x) + 2, sy(0) - 3);
    for (let y = 10; y < ARENA.h; y += 10) vctx.fillText(String(y), sx(0) + 3, sy(y) - 2);
  }
  vctx.strokeStyle = '#4a5f87'; vctx.lineWidth = 3;
  vctx.strokeRect(sx(0), sy(ARENA.h), ARENA.w * cam.scale, ARENA.h * cam.scale);
  vctx.fillStyle = 'rgba(245,158,11,0.35)'; vctx.strokeStyle = '#f59e0b'; vctx.lineWidth = 2;
  for (const o of obstacles) {
    vctx.fillRect(sx(o.x0), sy(o.y1), (o.x1 - o.x0) * cam.scale, (o.y1 - o.y0) * cam.scale);
    vctx.strokeRect(sx(o.x0), sy(o.y1), (o.x1 - o.x0) * cam.scale, (o.y1 - o.y0) * cam.scale);
  }
}

function drawVehicle(v, isSel) {
  if (!v.has) return;
  const online = isOnline(v);
  const isAuto = !isSel && (v.autoOk || (v.ctl && v.ctl.source === 'auto'));
  const x = sx(v.render.x), y = sy(v.render.y);
  if (x < -60 || y < -60 || x > W + 60 || y > H + 60) return;
  const lenPx = Math.max(ARENA.vl * cam.scale, 13), widPx = Math.max(ARENA.vw * cam.scale, 7);
  if (isSel) {
    const rad = Math.max(lenPx, 19) * 1.1;
    vctx.fillStyle = 'rgba(56,189,248,0.26)';
    vctx.beginPath(); vctx.arc(x, y, rad, 0, Math.PI * 2); vctx.fill();
    vctx.strokeStyle = '#38bdf8'; vctx.lineWidth = 3.5;
    vctx.beginPath(); vctx.arc(x, y, rad, 0, Math.PI * 2); vctx.stroke();
    vctx.strokeStyle = '#ffffff'; vctx.lineWidth = 2;
    vctx.beginPath(); vctx.arc(x, y, rad + 4.5, 0, Math.PI * 2); vctx.stroke();
  } else if (isAuto) {
    const rad = Math.max(lenPx, 16) * 0.9;
    vctx.fillStyle = 'rgba(34,197,94,0.12)';
    vctx.beginPath(); vctx.arc(x, y, rad, 0, Math.PI * 2); vctx.fill();
    vctx.save();
    vctx.setLineDash([4, 3]);
    vctx.strokeStyle = '#22c55e'; vctx.lineWidth = 2.2;
    vctx.beginPath(); vctx.arc(x, y, rad, 0, Math.PI * 2); vctx.stroke();
    vctx.restore();
  }
  vctx.save();
  vctx.translate(x, y); vctx.rotate(-v.render.th);
  vctx.fillStyle = !online ? '#4b5563' : (isReportedFault(v) ? '#ef4444' : v.color);
  vctx.fillRect(-lenPx / 2, -widPx / 2, lenPx, widPx);
  if (isSel) { vctx.strokeStyle = '#ffffff'; vctx.lineWidth = 2; vctx.strokeRect(-lenPx / 2, -widPx / 2, lenPx, widPx); }
  else if (isAuto) { vctx.strokeStyle = '#86efac'; vctx.lineWidth = 1.2; vctx.strokeRect(-lenPx / 2, -widPx / 2, lenPx, widPx); }
  vctx.fillStyle = 'rgba(8,14,26,0.85)';
  vctx.fillRect(lenPx * 0.12, -widPx * 0.34, lenPx * 0.26, widPx * 0.68);   // kính chắn gió: chỉ đầu xe
  const arrowStart = lenPx * 0.5 + 2;
  const shaftLen = Math.max(lenPx * 0.36, isSel ? 9 : 7);
  const headLen = Math.max(lenPx * 0.34, isSel ? 8 : 6.5);
  const headHalfW = Math.max(widPx * 0.48, isSel ? 5 : 4);
  const shaftEnd = arrowStart + shaftLen;
  const tipX = shaftEnd + headLen;
  const arrowColor = !online ? '#9ca3af' : (isReportedFault(v) ? '#fca5a5' : (isSel ? '#ffffff' : (isAuto ? '#bbf7d0' : '#f1f5f9')));
  vctx.lineCap = 'round';
  vctx.strokeStyle = 'rgba(5,10,20,0.92)';
  vctx.lineWidth = isSel ? 4.4 : 3.6;
  vctx.beginPath(); vctx.moveTo(arrowStart, 0); vctx.lineTo(shaftEnd + 1, 0); vctx.stroke();
  vctx.strokeStyle = arrowColor;
  vctx.lineWidth = isSel ? 2.4 : 1.9;
  vctx.beginPath(); vctx.moveTo(arrowStart, 0); vctx.lineTo(shaftEnd + 1, 0); vctx.stroke();
  vctx.fillStyle = arrowColor;
  vctx.strokeStyle = 'rgba(5,10,20,0.92)';
  vctx.lineWidth = 1.2;
  vctx.beginPath();
  vctx.moveTo(tipX, 0);
  vctx.lineTo(shaftEnd - 1, -headHalfW);
  vctx.lineTo(shaftEnd - 1, headHalfW);
  vctx.closePath();
  vctx.fill();
  vctx.stroke();
  vctx.restore();
  if (isSel || cam.scale > 5 || vehicles.length <= 16) {
    const label = isSel ? ('#' + (v.i + 1) + ' ' + v.id.toUpperCase())
                        : (isAuto && cam.scale > 5 ? (String(v.i + 1) + '·A') : String(v.i + 1));
    vctx.font = (isSel ? 'bold ' : '') + '11px monospace';
    const tx = x + lenPx * 0.6, ty = y - widPx * 0.9 - 3;
    if (isSel) {
      const w = vctx.measureText(label).width + 8;
      vctx.fillStyle = 'rgba(11,18,32,0.92)'; vctx.fillRect(tx - 4, ty - 11, w, 14);
      vctx.strokeStyle = '#38bdf8'; vctx.lineWidth = 1.5; vctx.strokeRect(tx - 4, ty - 11, w, 14);
    }
    vctx.fillStyle = isSel ? '#ffffff' : (isAuto ? '#86efac' : '#cbd5e1');
    vctx.fillText(label, tx, ty);
  }
}

function drawTrail(v) {
  if (v.trail.length < 2) return;
  vctx.strokeStyle = 'rgba(56,189,248,0.38)'; vctx.lineWidth = 2; vctx.beginPath();
  v.trail.forEach((p, k) => { if (k === 0) vctx.moveTo(sx(p.x), sy(p.y)); else vctx.lineTo(sx(p.x), sy(p.y)); });
  vctx.stroke();
}

function drawMinimap() {
  const mw = mini.width, mh = mini.height, pad = 8;
  const s = Math.min((mw - pad * 2) / ARENA.w, (mh - pad * 2) / ARENA.h);
  const ox = (mw - ARENA.w * s) / 2, oy = (mh - ARENA.h * s) / 2;
  const mx = (x) => ox + x * s, my = (y) => oy + (ARENA.h - y) * s;
  mctx.clearRect(0, 0, mw, mh);
  mctx.strokeStyle = '#4a5f87'; mctx.lineWidth = 1;
  mctx.strokeRect(ox, oy, ARENA.w * s, ARENA.h * s);
  if (camMode === 'follow') {                   // khung nhìn hiện tại
    const vw = W / cam.scale, vh = H / cam.scale;
    mctx.strokeStyle = 'rgba(255,255,255,0.45)';
    mctx.strokeRect(mx(cam.x - vw / 2), my(cam.y + vh / 2), vw * s, vh * s);
  }
  for (const v of vehicles) {
    if (!v.has) continue;
    const isSel = v.i === selected;
    const isAuto = !isSel && (v.autoOk || (v.ctl && v.ctl.source === 'auto'));
    mctx.fillStyle = isOnline(v) ? v.color : '#4b5563';
    mctx.beginPath(); mctx.arc(mx(v.render.x), my(v.render.y), isSel ? 4.4 : 2.8, 0, Math.PI * 2); mctx.fill();
    if (isSel) { mctx.strokeStyle = '#38bdf8'; mctx.lineWidth = 2; mctx.stroke(); }
    else if (isAuto) { mctx.strokeStyle = '#22c55e'; mctx.lineWidth = 1.2; mctx.stroke(); }
  }
  drawMinimap.map = { ox, oy, s };
}

function nearestVehicleAt(px, py, toWorld) {
  let best = -1, bestD = Infinity;
  for (const v of vehicles) {
    if (!v.has) continue;
    const p = toWorld(v);
    const d = Math.hypot(p.x - px, p.y - py);
    if (d < bestD) { bestD = d; best = v.i; }
  }
  return { idx: best, dist: bestD };
}
view.addEventListener('click', (ev) => {
  const r = view.getBoundingClientRect();
  const hit = nearestVehicleAt(ev.clientX - r.left, ev.clientY - r.top, (v) => ({ x: sx(v.render.x), y: sy(v.render.y) }));
  if (hit.idx >= 0 && hit.dist < 30) selectVehicle(hit.idx);
});
mini.addEventListener('click', (ev) => {
  const r = mini.getBoundingClientRect(), m = drawMinimap.map;
  if (!m) return;
  const px = (ev.clientX - r.left) * (mini.width / r.width), py = (ev.clientY - r.top) * (mini.height / r.height);
  const hit = nearestVehicleAt(px, py, (v) => ({ x: m.ox + v.render.x * m.s, y: m.oy + (ARENA.h - v.render.y) * m.s }));
  if (hit.idx >= 0 && hit.dist < 18) selectVehicle(hit.idx);
});

let wheelDeg = 0;
let lastHud = 0;
function frame() {
  const t = nowMs();
  for (const v of vehicles) {
    if (!v.has) continue;
    v.render.x += (v.st.x - v.render.x) * 0.3;
    v.render.y += (v.st.y - v.render.y) * 0.3;
    let d = v.st.th - v.render.th;
    while (d > Math.PI) d -= 2 * Math.PI;
    while (d < -Math.PI) d += 2 * Math.PI;
    v.render.th += d * 0.3;
  }
  const sv = sel();
  if (sv.has && Math.abs(sv.st.v) > 0.05) {
    const last = sv.trail[sv.trail.length - 1];
    if (!last || Math.hypot(last.x - sv.render.x, last.y - sv.render.y) > 0.15) {
      sv.trail.push({ x: sv.render.x, y: sv.render.y });
      if (sv.trail.length > 300) sv.trail.shift();
    }
  }
  // Camera mượt
  const fit = Math.max(2, Math.min((W - 30) / ARENA.w, (H - 30) / ARENA.h));
  const target = camMode === 'follow' && sv.has
    ? { x: sv.render.x, y: sv.render.y, scale: FOLLOW_SCALE }
    : { x: ARENA.w / 2, y: ARENA.h / 2, scale: fit };
  cam.x += (target.x - cam.x) * 0.15; cam.y += (target.y - cam.y) * 0.15; cam.scale += (target.scale - cam.scale) * 0.15;

  vctx.clearRect(0, 0, W, H);
  vctx.fillStyle = '#050a14'; vctx.fillRect(0, 0, W, H);
  drawGrid();
  drawTrail(sv);
  for (const v of vehicles) if (v !== sv) drawVehicle(v, false);
  drawVehicle(sv, true);
  drawMinimap();

  wheelDeg += (-((sv.st.st_pct || 0) / 100) * 120 - wheelDeg) * 0.25;
  $('wheel-rot').setAttribute('transform', 'rotate(' + wheelDeg.toFixed(2) + ')');

  if (t - lastHud > 100) { lastHud = t; updateHud(t); }
  requestAnimationFrame(frame);
}

function paintBar(el, rawPct, posColor, negColor) {
  const pct = Math.max(-100, Math.min(100, rawPct || 0));
  el.style.left = (pct >= 0 ? 50 : 50 + pct / 2) + '%';
  el.style.width = (Math.abs(pct) / 2) + '%';
  el.style.background = pct < 0 ? negColor : posColor;
}

function updateHud(t) {
  lastHud = t;
  const sv = sel();
  $('sel-name').textContent = sv.id;
  const d = describe(sv);
  const role = roleOf(sv);
  const roleEl = $('sel-role');
  roleEl.textContent = role.text;
  roleEl.className = 'role-badge ' + role.key;

  const stEl = $('sel-state');
  let text = d.text, cls = d.key, cd = 0;
  if (sv.i === transfer.target && transfer.status === 'pending') { text = 'TRANSFERRING (awaiting local STOP)…'; cls = 'safe'; }
  else if (sv.i === transfer.target && transfer.status === 'failed') { text = 'TRANSFER FAILED — vehicle disarmed'; cls = 'safe'; }
  else if (!sv.ctlOk || !sv.ctl) { text = 'CONTROLLER OFFLINE'; cls = 'safe'; }
  else if (sv.ctl.conn !== 'authenticated') { text = 'SERVER DISCONNECTED'; cls = 'safe'; }
  else if (sv.ctl.peer !== 'online') { text = 'VEHICLE OFFLINE'; cls = 'safe'; }
  else if (d.key === 'fault') { text = 'FAULT — press U to recover'; cls = 'fault'; }
  else if (d.key === 'safe') { text = 'SAFE (Confirmed) — press U to UNSTOP'; cls = 'safe'; }
  else if (d.key === 'stop') { text = 'STOPPED — press U to UNSTOP'; cls = 'safe'; }
  else if (d.key === 'armed') {
    const idle = (sv.ctl && sv.ctl.idle_ms) || IDLE_MS_DEFAULT;
    const remain = sv.unstopAt ? Math.max(0, sv.unstopAt + idle - t) : 0;
    cd = remain / idle;
    text = sv.ctl.op === 'waiting_unstop_result' ? 'WAITING UNSTOP…'
      : (sv.ctl.op === 'publishing' ? 'SENDING (awaiting vehicle CTRL)…'
      : 'ARMED — press drive key (' + (remain / 1000).toFixed(1) + 's)');
  } else if (d.key === 'ctrl') { text = 'CONTROLLED (' + role.text + ')'; }
  stEl.textContent = text; stEl.className = 'state ' + (cls === 'off' ? 'safe' : cls);
  $('cd-fill').style.width = (cd * 100).toFixed(0) + '%';

  const needsArm = (d.key === 'stop' || d.key === 'safe' || d.key === 'fault') &&
                   !(sv.i === transfer.target && transfer.status === 'pending');
  $('b-unstop').classList.toggle('needs-arm', needsArm);

  const actualSpeed = Math.abs(sv.st.v || 0);
  $('n-v').textContent = (sv.st.v || 0).toFixed(2);
  const speedRatio = Math.max(0, Math.min(1, actualSpeed / (ARENA.max_speed || 3.0)));
  $('speed-arc').setAttribute('stroke-dashoffset', (SPEED_ARC_LEN * (1 - speedRatio)).toFixed(2));

  const actualSt = sv.st.st_pct || 0;
  const actualTh = sv.st.th_pct || 0;
  $('n-st').textContent = actualSt;
  $('n-st-val').textContent = actualSt + '%';
  $('n-th').textContent = actualTh + '%';
  paintBar($('thr-fill'), actualTh, '#38bdf8', '#f59e0b');
  paintBar($('str-fill'), actualSt, '#22c55e', '#a855f7');

  const boosted = keys.has('shift');
  const setValEl = $('thr-set-val');
  setValEl.textContent = boosted ? '100% BOOST' : (THROTTLE_LEVELS[throttleIdx] + '%');
  setValEl.className = boosted ? 'boost' : '';
  for (let idx = 0; idx < THROTTLE_LEVELS.length; idx++) {
    $('thr-step-' + idx).classList.toggle('on', !boosted && idx === throttleIdx);
  }

  let online = 0, autoCount = 0;
  for (const v of vehicles) {
    const dv = describe(v);
    const rv = roleOf(v);
    if (dv.key !== 'off') online++;
    if (rv.key === 'auto') autoCount++;
  }
  const fleet = $('p-fleet');
  fleet.textContent = online + '/' + N + ' online' + (autoCount > 0 ? (' · ' + autoCount + ' AUTO') : '');
  fleet.className = 'pill ' + (online === N ? 'ok' : (online === 0 ? 'bad' : 'warn'));
}

// Giao diện chẩn đoán chỉ-đọc cho kiểm thử và debug nội bộ (không ảnh hưởng điều khiển).
window.__vctlDiag = {
  logs: () => logLines.slice(),
  selected: () => selected,
  throttleLevel: () => THROTTLE_LEVELS[throttleIdx],
  effectiveThrottle: () => effectiveThrottle(),
  demoAuto: () => DEMO_AUTO,
  demoState: () => demoBootState,
  transferState: () => ({ id: transfer.id, status: transfer.status, target: transfer.target }),
  describe: (idx) => describe(vehicles[idx]),
  role: (idx) => roleOf(vehicles[idx]),
  vehicle: (idx) => {
    const v = vehicles[idx];
    return v ? { id: v.id, autoOk: v.autoOk, userStopped: v.userStopped, epoch: v.epoch, demoArmTarget: v.demoArmTarget, autoMode: v.autoState.mode } : null;
  },
};

log('Dashboard ready: ' + N + ' vehicles' + (DEMO_AUTO ? ' (DEMO_AUTO)' : ''));
updateHud(nowMs());
requestAnimationFrame(frame);
})();
</script>
</body>
</html>)rawhtml";

} // namespace vctl::controller::web
