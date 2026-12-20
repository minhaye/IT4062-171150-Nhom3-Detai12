#pragma once

// web_dashboard_assets.hpp — Dashboard Web Drive nhiều xe (HTML/CSS/JS nhúng), phục vụ bởi GET /.
//
// Trang chạy ở origin của MỘT controller (vd http://127.0.0.1:8201) và nói chuyện với:
//   - N visualizer của Agent (SSE /stream, /arena, /obstacles; CORS "*", chỉ-đọc), cổng vis_base + i
//   - N controller (POST /api/drive, GET /api/status; cần token + origin dashboard), cổng drive_base + i
// Cấu hình qua URL fragment (không bao giờ gửi lên server):
//   #token=<VCTL_DRIVE_TOKEN>&n=16&vis=8101&drive=8201
// Mọi lệnh lái đi qua controller thật; trang này không có quyền gì ngoài việc gửi các lệnh đó.

namespace vctl::controller::web {

inline constexpr const char* DASHBOARD_HTML = R"rawhtml(<!DOCTYPE html>
<html lang="vi">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>VCTL Web Drive Dashboard</title>
<style>
  :root { --bg:#0b1220; --panel:#131c2e; --border:#26334d; --text:#e6edf7; --muted:#8a9bb8; --accent:#38bdf8;
          --green:#22c55e; --red:#ef4444; --amber:#f59e0b; }
  * { box-sizing:border-box; margin:0; padding:0; font-family:-apple-system,BlinkMacSystemFont,"Segoe UI",Roboto,monospace; }
  body { background:var(--bg); color:var(--text); height:100vh; display:flex; flex-direction:column; overflow:hidden; }
  header { background:var(--panel); border-bottom:1px solid var(--border); padding:8px 16px; display:flex; justify-content:space-between; align-items:center; gap:12px; }
  h1 { font-size:1rem; font-weight:600; }
  .pill { font-size:0.78rem; padding:3px 10px; border-radius:9999px; background:#243049; color:var(--text); white-space:nowrap; }
  .pill.ok { background:#14532d; } .pill.bad { background:#7f1d1d; } .pill.warn { background:#78350f; }
  main { flex:1; display:flex; gap:10px; padding:10px; min-height:0; }
  #stage { flex:1; position:relative; background:#050a14; border:1px solid var(--border); border-radius:8px; overflow:hidden; min-width:0; }
  #view { position:absolute; inset:0; width:100%; height:100%; display:block; }
  #mini { position:absolute; left:10px; bottom:10px; width:200px; height:150px; background:rgba(5,10,20,0.85); border:1px solid var(--border); border-radius:6px; cursor:pointer; }
  #toast { position:absolute; left:50%; top:10px; transform:translateX(-50%); padding:8px 16px; border-radius:8px; font-size:0.85rem; font-weight:600; display:none; max-width:80%; z-index:5; }
  #toast.ok { background:#14532d; border:1px solid var(--green); } #toast.bad { background:#7f1d1d; border:1px solid var(--red); }
  #banner { position:absolute; left:10px; top:10px; right:10px; padding:8px 12px; border-radius:8px; background:#78350f; border:1px solid var(--amber); display:none; font-size:0.85rem; z-index:6; }
  aside { width:340px; display:flex; flex-direction:column; gap:10px; min-height:0; overflow-y:auto; }
  aside .card { flex:none; } aside #list { flex:1 0 120px; }
  .card { background:var(--panel); border:1px solid var(--border); border-radius:8px; padding:10px 12px; }
  .card h2 { font-size:0.72rem; text-transform:uppercase; letter-spacing:0.06em; color:var(--muted); margin-bottom:8px; }
  .state { padding:7px; border-radius:6px; text-align:center; font-size:0.82rem; font-weight:700; border:1px solid var(--border); background:#1b2740; }
  .state.safe { background:rgba(239,68,68,0.18); border-color:var(--red); color:#fca5a5; }
  .state.armed { background:rgba(245,158,11,0.2); border-color:var(--amber); color:#fde68a; }
  .state.ctrl { background:rgba(34,197,94,0.2); border-color:var(--green); color:#86efac; }
  .state.fault { background:rgba(245,158,11,0.3); border-color:var(--amber); color:#fde68a; }
  .countdown { height:6px; border-radius:3px; background:#1b2740; margin-top:6px; overflow:hidden; }
  .countdown > div { height:100%; width:0%; background:var(--amber); }
  .wheel-row { display:flex; align-items:center; gap:12px; }
  #wheel { width:104px; height:104px; flex:none; }
  .nums { flex:1; font-size:0.78rem; color:var(--muted); line-height:1.7; }
  .nums b { color:var(--text); }
  .bar { position:relative; height:9px; background:rgba(0,0,0,0.4); border-radius:5px; margin:8px 0 4px; overflow:hidden; border:1px solid rgba(255,255,255,0.08); }
  .bar .mid { position:absolute; left:50%; top:0; bottom:0; width:1px; background:#64748b; }
  .bar .fill { position:absolute; top:0; bottom:0; background:var(--accent); }
  .keys { display:grid; grid-template-columns:repeat(4,1fr); gap:5px; margin-top:8px; }
  .key { text-align:center; font-size:0.72rem; padding:5px 0; border-radius:5px; background:rgba(0,0,0,0.3); border:1px solid var(--border); color:var(--muted); }
  .key.on { background:var(--accent); color:#0b1220; border-color:var(--accent); font-weight:700; }
  .btns { display:grid; grid-template-columns:1fr 1fr; gap:6px; }
  button { background:#1d2a45; color:var(--text); border:1px solid var(--border); border-radius:6px; padding:7px 6px; font-size:0.78rem; cursor:pointer; }
  button:hover { background:#27395c; }
  button.danger { background:#5b1a1a; border-color:var(--red); } button.danger:hover { background:#7f1d1d; }
  button.on { background:#14532d; border-color:var(--green); }
  #list { flex:1; min-height:0; display:flex; flex-direction:column; }
  #rows { overflow-y:auto; flex:1; display:flex; flex-direction:column; gap:3px; }
  .row { display:flex; align-items:center; gap:8px; padding:4px 6px; border-radius:5px; font-size:0.76rem; cursor:pointer; border:1px solid transparent; }
  .row:hover { background:#1b2740; } .row.sel { background:#1b2740; border-color:var(--accent); }
  .dot { width:10px; height:10px; border-radius:50%; flex:none; }
  .row .nm { width:92px; font-weight:600; white-space:nowrap; overflow:hidden; text-overflow:ellipsis; } .row .sp { margin-left:auto; color:var(--muted); width:54px; text-align:right; }
  .row .role { font-size:0.60rem; padding:1px 5px; border-radius:4px; background:#1e293b; color:#cbd5e1; font-weight:700; min-width:46px; text-align:center; }
  .row .role.manual { background:#0c4a6e; color:#7dd3fc; } .row .role.auto { background:#14532d; color:#86efac; }
  .row .role.idle { background:#1e293b; color:#94a3b8; } .row .role.off { background:#374151; color:#9ca3af; }
  .row .role.fault { background:#78350f; color:#fde68a; }
  .row .arm, .row .auto { font-size:0.62rem; padding:1px 5px; border-radius:4px; background:#243049; color:#cbd5e1; border:1px solid var(--border); cursor:pointer; }
  .row .arm:hover, .row .auto:hover { background:#334155; }
  .row .auto.on { background:#14532d; border-color:var(--green); color:#d1fae5; }
  .badge { font-size:0.66rem; padding:1px 6px; border-radius:9999px; background:#243049; min-width:56px; text-align:center; }
  .badge.safe { background:#7f1d1d; } .badge.stop { background:#334155; color:#e2e8f0; } .badge.armed { background:#78350f; } .badge.ctrl { background:#14532d; }
  .badge.fault { background:#b45309; } .badge.off { background:#374151; color:#9ca3af; }
  .hud-meta { display:grid; grid-template-columns:1fr 1fr; gap:4px 8px; font-size:0.72rem; color:var(--muted); margin-top:6px; padding:5px 7px; border-radius:6px; background:#0f172a; border:1px solid var(--border); }
  .hud-meta b { color:var(--text); }
  .hint { font-size:0.7rem; color:var(--muted); line-height:1.5; }
  #log { font-size:0.7rem; color:var(--muted); max-height:110px; overflow-y:auto; line-height:1.45; }
  footer { font-size:0.7rem; color:var(--muted); text-align:center; padding:5px; background:var(--panel); border-top:1px solid var(--border); }
</style>
</head>
<body>
<header>
  <h1>VCTL Web Drive Dashboard <span class="pill" id="p-mode">Follow</span></h1>
  <div style="display:flex;gap:8px">
    <span class="pill" id="p-fleet">0/0 xe</span>
    <span class="pill" id="p-patrol">Patrol: tắt</span>
  </div>
</header>
<main>
  <div id="stage">
    <canvas id="view"></canvas>
    <canvas id="mini" width="200" height="150"></canvas>
    <div id="toast"></div>
    <div id="banner"></div>
  </div>
  <aside>
    <div class="card">
      <h2>Xe đang lái: <span id="sel-name" style="color:var(--text)">—</span></h2>
      <div id="sel-state" class="state safe">—</div>
      <div class="hud-meta">
        <div>Kết nối: <b id="sel-conn">—</b></div>
        <div>Quyền: <b id="sel-role">IDLE</b></div>
        <div style="grid-column:span 2">Trạng thái xe: <b id="sel-vstat">chưa có báo cáo</b></div>
      </div>
      <div class="countdown"><div id="cd-fill"></div></div>
      <div class="wheel-row" style="margin-top:8px">
        <svg id="wheel" viewBox="-60 -60 120 120" aria-label="Vô lăng">
          <g id="wheel-rot">
            <circle r="48" fill="none" stroke="#475569" stroke-width="9"/>
            <circle r="48" fill="none" stroke="#94a3b8" stroke-width="2"/>
            <circle r="9" fill="#334155" stroke="#94a3b8" stroke-width="2"/>
            <line x1="-44" y1="0" x2="-9" y2="0" stroke="#64748b" stroke-width="7" stroke-linecap="round"/>
            <line x1="9" y1="0" x2="44" y2="0" stroke="#64748b" stroke-width="7" stroke-linecap="round"/>
            <line x1="0" y1="9" x2="0" y2="44" stroke="#64748b" stroke-width="7" stroke-linecap="round"/>
            <rect x="-3" y="-54" width="6" height="14" rx="2" fill="#f59e0b"/>
          </g>
        </svg>
        <div class="nums">
          Lái: <b id="n-st">0</b>% &nbsp; Ga: <b id="n-th">0</b>%<br>
          v = <b id="n-v">0.00</b> m/s<br>
          (<b id="n-x">0.0</b>, <b id="n-y">0.0</b>) m &nbsp; θ = <b id="n-t">0</b>°
        </div>
      </div>
      <div class="bar"><div class="mid"></div><div class="fill" id="thr-fill"></div></div>
      <div class="keys">
        <div class="key" id="k-w">W</div><div class="key" id="k-a">A</div>
        <div class="key" id="k-s">S</div><div class="key" id="k-d">D</div>
        <div class="key" id="k-shift">Shift</div><div class="key" id="k-space">Space</div>
        <div class="key" id="k-u">U</div><div class="key" id="k-esc">Esc</div>
      </div>
    </div>
    <div class="card">
      <h2>Điều khiển</h2>
      <div class="btns">
        <button id="b-unstop">Mở khóa xe (U)</button>
        <button id="b-stop" class="danger">Phanh xe (Space)</button>
        <button id="b-stopall" class="danger">STOP ALL (Esc)</button>
        <button id="b-patrol">Random AUTO (P)</button>
        <button id="b-cam">Camera (V)</button>
        <button id="b-next">Xe kế (Tab / ])</button>
      </div>
      <div class="hint" style="margin-top:8px">
        W/S hoặc ↑/↓ tiến/lùi · A/D hoặc ←/→ trái/phải · Shift tăng ga · Space phanh xe · Esc STOP ALL · V đổi camera.<br>
        Chọn xe (1–16): <b>1–9</b> (xe 1–9), <b>0</b> (xe 10), <b>Shift+1..6</b> (xe 11–16), <b>[ / ]</b> hoặc <b>Tab</b>, hoặc click xe/hàng.<br>
        Mở khóa (U) là thao tác cố ý cho TỪNG xe (nút U ở từng hàng hoặc phím U): không tự mở khóa. Chờ ARMED, nhả hết phím rồi nhấn phím lái mới trong 2 giây.
        Random AUTO (P hoặc nút A) chỉ lái các xe đã mở khóa và không được chọn; xe bị phanh/lỗi/offline bị thu hồi AUTO.
        Mất focus cửa sổ sẽ nhả hết phím. Mỗi xe là một mô phỏng riêng: các xe không va chạm nhau.
      </div>
    </div>
    <div class="card" id="list">
      <h2>Đội xe</h2>
      <div id="rows"></div>
    </div>
    <div class="card"><h2>Nhật ký</h2><div id="log"></div></div>
  </aside>
</main>
<footer>Hệ thống điều khiển phương tiện mô phỏng — Lập trình mạng IT4062 (Topic 12) — lệnh đi qua vctl-controller thật, backend mô phỏng</footer>

<script>
(function () {
'use strict';

// ---------- Cấu hình từ URL fragment ----------
if (location.hostname === 'localhost') { location.replace(location.href.replace('localhost', '127.0.0.1')); return; }
const params = new URLSearchParams(location.hash.slice(1));
const TOKEN = params.get('token') || '';
const clampInt = (s, lo, hi, d) => { const n = parseInt(s, 10); return Number.isFinite(n) ? Math.max(lo, Math.min(hi, n)) : d; };
const N = clampInt(params.get('n'), 1, 16, 16);
const VIS_BASE = clampInt(params.get('vis'), 1, 65535, 8101);
const DRIVE_BASE = clampInt(params.get('drive'), 1, 65535, 8201);
const rawSeed = params.get('seed');
const parsedSeed = rawSeed === null ? NaN : parseInt(rawSeed, 10);
const AUTO_SEED = (Number.isInteger(parsedSeed) && parsedSeed >= 0) ? (parsedSeed >>> 0) : ((Date.now() & 0x7fffffff) >>> 0);
const HOST = '127.0.0.1';
const IDLE_MS_DEFAULT = 2000;
const THROTTLE_BASE = 50, THROTTLE_BOOST = 100, STEER_KEY = 75;
const AUTO_TARGET_MIN_MS = 1200, AUTO_TARGET_SPAN_MS = 1400, AUTO_SLEW_STEP = 15;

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

// ---------- Dữ liệu xe ----------
const vehicles = [];
for (let i = 0; i < N; i++) {
  const num = String(i + 1).padStart(2, '0');
  vehicles.push({
    i, id: 'veh_' + num, name: 'Xe ' + (i + 1), color: 'hsl(' + Math.round(i * 360 / 16) + ',80%,62%)',
    vis: 'http://' + HOST + ':' + (VIS_BASE + i), drive: 'http://' + HOST + ':' + (DRIVE_BASE + i),
    st: { x: 0, y: 0, th: 0, v: 0, steer: 0, th_pct: 0, st_pct: 0, status: 0, fault: 0 },
    has: false, lastSeen: 0, render: { x: 0, y: 0, th: 0 }, trail: [],
    ctl: null, ctlOk: false, polling: false,
    // Hàng đợi CÓ GIỚI HẠN cho mỗi xe: tối đa 1 yêu cầu set/unstop đang bay + 1 set chờ + 1 unstop chờ.
    // STOP đi kênh riêng (không chờ yêu cầu đang bay) và tối đa 1 STOP bay + 1 STOP gộp.
    busy: false, pendingSet: null, pendingUnstop: null, stopBusy: false, stopQueued: false,
    gen: 0,        // thế hệ phía trình duyệt: tăng ở mỗi STOP; phản hồi muộn của thế hệ cũ bị bỏ qua
    epoch: 0,      // epoch quyền lái do CONTROLLER báo gần nhất (nguồn chân lý nằm ở Controller)
    unstopAt: 0,
    autoOk: false, // AUTO được phép cho RIÊNG xe này (không bao giờ bao hàm quyền arm lại)
    autoState: { rng: makeRng((AUTO_SEED + Math.imul(i + 1, 2654435761)) >>> 0), targetTh: 0, targetSt: 0, curTh: 0, curSt: 0, nextAt: 0 }
  });
}
let selected = 0;
let patrolOn = false;
let camMode = 'follow';
const ARENA = { w: 120, h: 90, vl: 1.2, vw: 0.6 };
let obstacles = [];
let arenaLoaded = false;

if (!TOKEN) {
  const b = $('banner'); b.style.display = 'block';
  b.textContent = 'Thiếu token: hãy mở đúng URL do script khởi chạy in ra (có phần #token=...).';
}

// ---------- Tiện ích mạng ----------
function fetchTimeout(url, opts, ms) {
  const ctl = new AbortController();
  const timer = setTimeout(() => ctl.abort(), ms);
  return fetch(url, Object.assign({}, opts || {}, { signal: ctl.signal })).finally(() => clearTimeout(timer));
}

const armedOp = (v) => !!(v.ctlOk && v.ctl && (v.ctl.op === 'armed_wait_input' || v.ctl.op === 'publishing'));

// Epoch mới nhất Controller báo. Đổi epoch = quyền cũ bị thu hồi => mọi phím đang giữ trở thành "cũ".
function noteEpoch(v, e) {
  if (!Number.isInteger(e) || e <= 0 || e === v.epoch) return;
  v.epoch = e;
  if (v.i === selected) staleKeys();
}

async function post(v, body, ms) {
  try {
    const r = await fetchTimeout(v.drive + '/api/drive', {
      method: 'POST', headers: { 'Content-Type': 'application/json', 'X-VCTL-Token': TOKEN },
      body: JSON.stringify(body), cache: 'no-store' }, ms || 1000);
    let data = null;
    try { data = await r.json(); } catch (e) { /* body không phải JSON */ }
    if (data) noteEpoch(v, data.epoch);
    return { ok: r.ok, status: r.status, data };
  } catch (e) {
    return { ok: false, status: 0, data: null, error: 'network' };
  }
}

function clearPending(v) { v.pendingSet = null; v.pendingUnstop = null; }

// Gửi tuần tự set/unstop: UNSTOP (do người dùng bấm) đi trước set; set chỉ giữ bản mới nhất.
function pump(v) {
  if (v.busy) return;
  const item = v.pendingUnstop || v.pendingSet;
  if (!item) return;
  if (item === v.pendingUnstop) v.pendingUnstop = null; else v.pendingSet = null;
  const gen = v.gen;
  v.busy = true;
  post(v, item.body, 1000).then((r) => {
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
  if (v.epoch <= 0) return false;
  v.pendingUnstop = { body: { action: 'unstop', epoch: v.epoch }, done };
  pump(v);
  return true;
}
function resetAutoState(v) {
  if (!v || !v.autoState) return;
  v.autoState.targetTh = 0; v.autoState.targetSt = 0;
  v.autoState.curTh = 0; v.autoState.curSt = 0; v.autoState.nextAt = 0;
}

// STOP ưu tiên tuyệt đối: thu hồi NGAY khi bắt lệnh (xóa mọi UNSTOP/set chưa gửi, vô hiệu phản hồi muộn,
// thu hồi AUTO), không chờ yêu cầu đang bay. Controller chặn thêm: epoch đổi nên UNSTOP tới muộn bị từ chối.
async function sendStop(v) {
  v.gen++; clearPending(v); v.autoOk = false; v.unstopAt = 0; resetAutoState(v);
  if (v.stopBusy) { v.stopQueued = true; return { ok: false, coalesced: true }; }
  v.stopBusy = true;
  let r = null;
  try { do { v.stopQueued = false; r = await post(v, { action: 'stop' }, 1000); } while (v.stopQueued); }
  finally { v.stopBusy = false; }
  return r;
}

// ---------- Nhật ký / thông báo ----------
const logLines = [];
function log(msg) {
  const el = $('log');
  const nearBottom = !el.scrollHeight || (el.scrollHeight - (el.scrollTop || 0) - (el.clientHeight || 0)) < 24;
  logLines.push(new Date().toLocaleTimeString() + ' ' + msg);
  if (logLines.length > 100) logLines.shift();
  el.innerHTML = logLines.map((l) => l.replace(/</g, '&lt;')).join('<br>');
  if (nearBottom) el.scrollTop = el.scrollHeight;
}
let toastTimer = null;
function toast(msg, good, ms) {
  const t = $('toast'); t.textContent = msg; t.className = good ? 'ok' : 'bad'; t.style.display = 'block';
  clearTimeout(toastTimer); toastTimer = setTimeout(() => { t.style.display = 'none'; }, ms || 5000);
}

// ---------- Luồng dữ liệu (SSE) và trạng thái controller ----------
for (const v of vehicles) {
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
  try {
    const r = await fetchTimeout(v.drive + '/api/status', { headers: { 'X-VCTL-Token': TOKEN }, cache: 'no-store' }, 800);
    if (r.ok) {
      const prev = v.ctl ? v.ctl.op : null;
      const c = await r.json();
      v.ctl = c; v.ctlOk = true;
      noteEpoch(v, c.epoch);
      if (c.op === 'armed_wait_input' && prev !== 'armed_wait_input') v.unstopAt = nowMs();   // đồng hồ idle bắt đầu từ lúc xe báo ARMED
      // Mất arm (STOP / idle / fault / xe offline / mất kết nối): thu hồi ý định AUTO và phím đang giữ.
      if (!armedOp(v)) { v.autoOk = false; v.pendingSet = null; resetAutoState(v); if (v.i === selected) { keys.clear(); keyEpoch.clear(); stopHeartbeat(); paintKeys(); } }
    } else { v.ctlOk = false; v.autoOk = false; resetAutoState(v); }
  } catch (e) { v.ctlOk = false; v.autoOk = false; resetAutoState(v); }
  v.polling = false;
}
setInterval(() => { for (const v of vehicles) pollStatus(v); }, 200);

async function loadArena() {
  for (const v of vehicles) {
    try {
      const a = await (await fetchTimeout(v.vis + '/arena', {}, 1000)).json();
      if (a && a.width > 0 && a.height > 0) {
        ARENA.w = a.width; ARENA.h = a.height;
        if (a.vehicle_length > 0) ARENA.vl = a.vehicle_length;
        if (a.vehicle_width > 0) ARENA.vw = a.vehicle_width;
        try { obstacles = await (await fetchTimeout(v.vis + '/obstacles', {}, 1000)).json(); } catch (e) { obstacles = []; }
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
  return !!(v.st.fault || (s && s.valid && s.control_mode === 0 && s.reason === 6));
}
function roleOf(v) {
  if (!isOnline(v) || !v.ctlOk) return { key: 'off', text: 'OFFLINE' };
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
  if (!isOnline(v) || !v.ctlOk) return { key: 'off', text: 'OFFLINE' };
  if (isReportedFault(v)) return { key: 'fault', text: 'FAULT' };
  const c = v.ctl;
  if (c.conn !== 'authenticated') return { key: 'off', text: 'CHƯA NỐI' };
  if (c.peer !== 'online') return { key: 'off', text: 'XE OFF' };
  const s = c.vehicle_status;
  if (c.op === 'publishing') {
    return (s && s.valid && s.control_mode === 1) ? { key: 'ctrl', text: 'CTRL' } : { key: 'armed', text: 'GỬI' };
  }
  if (c.op === 'armed_wait_input') return { key: 'armed', text: 'ARMED' };
  if (c.op === 'waiting_unstop_result') return { key: 'armed', text: 'MỞ…' };
  if (!c.stop_pending && s && s.valid && s.control_mode === 0) return { key: 'safe', text: 'SAFE' };
  return { key: 'stop', text: 'STOPPED' };
}

// ---------- Điều khiển bàn phím ----------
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
function currentCommand(v) {
  const mag = keys.has('shift') ? THROTTLE_BOOST : THROTTLE_BASE;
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
function paintKeys() {
  for (const k of ['w', 'a', 's', 'd', 'shift']) $('k-' + k).classList.toggle('on', keys.has(k));
}
// Nhả hết phím và thu hồi nguồn manual của xe `v` (trung tính — không phải STOP; luôn được Controller nhận).
function releaseKeys(v, sendNeutral) {
  const had = keys.size > 0;
  keys.clear(); keyEpoch.clear(); stopHeartbeat(); paintKeys();
  if (had && sendNeutral !== false && v && armedOp(v)) enqueueSet(v, 0, 0, 'manual');
}

function selectVehicle(idx) {
  const n = ((idx % N) + N) % N;
  if (n === selected) return;
  // Thứ tự chuyển quyền (cục bộ): 1) thu hồi manual + phím của xe cũ (gửi neutral nếu đang publishing manual);
  // 2) nếu xe mới đang giữ AUTO thì STOP để thu hồi nguồn AUTO (tránh đè quyền); 3) không tự arm, không replay phím.
  const oldV = sel();
  releaseKeys(oldV);
  if (oldV && oldV.ctlOk && oldV.ctl && oldV.ctl.op === 'publishing' && oldV.ctl.source === 'manual') {
    enqueueSet(oldV, 0, 0, 'manual');
  }
  selected = n;
  const v = sel();
  const hadAuto = v.autoOk || (v.ctlOk && v.ctl && v.ctl.source === 'auto');
  v.autoOk = false;
  clearPending(v);
  resetAutoState(v);
  if (hadAuto) {
    sendStop(v);
    log('Chọn ' + v.name + ' (' + v.id + '): đã thu hồi AUTO (STOP), bấm U để mở khóa lái tay');
  } else {
    log('Chọn ' + v.name + ' (' + v.id + ')');
  }
  v.trail.length = 0;
}

// UNSTOP chỉ bắt nguồn từ thao tác cố ý của người dùng (phím U / nút). Không có timer, retry hay
// reconnect nào gọi hàm này.
function unstopVehicle(v) {
  if (!v) return;
  if (v.i === selected) {
    $('k-u').classList.add('on'); setTimeout(() => $('k-u').classList.remove('on'), 150);
  }
  const queued = enqueueUnstop(v, (r) => {
    if (r.status === 202) { v.unstopAt = nowMs(); log(v.name + ' (' + v.id + '): đã gửi mở khóa. Chờ xe báo ARMED.'); }
    else if (r.data && r.data.error) { toast(v.name + ': không mở khóa được (' + r.data.error + ')', false, 3500); log(v.name + ' unstop: ' + r.data.error); }
    else { toast(v.name + ': không kết nối được controller', false, 3500); }
  });
  if (!queued) toast(v.name + ': chưa đọc được trạng thái controller', false, 3000);
}
function unstopSelected() { unstopVehicle(sel()); }
function stopSelected() {
  const v = sel();
  releaseKeys(v, false);
  $('k-space').classList.add('on'); setTimeout(() => $('k-space').classList.remove('on'), 150);
  sendStop(v).then((r) => {
    if (r && r.coalesced) return;
    log(v.name + ': STOP ' + (r && r.ok ? 'đã nhận' : 'LỖI'));
    if (!r || !r.ok) toast(v.name + ': STOP KHÔNG được xác nhận!', false, 8000);
  });
}

async function stopAll() {
  patrolOn = false; $('b-patrol').classList.remove('on'); $('p-patrol').textContent = 'Patrol: tắt'; $('p-patrol').className = 'pill';
  releaseKeys(null, false);
  $('k-esc').classList.add('on'); setTimeout(() => $('k-esc').classList.remove('on'), 200);
  const results = await Promise.all(vehicles.map((v) => sendStop(v)));         // thu hồi mọi xe ngay, song song
  let failed = vehicles.filter((v, i) => !(results[i].ok || results[i].coalesced));
  if (failed.length) {                          // thử lại một lần cho các xe lỗi (STOP idempotent)
    await new Promise((r) => setTimeout(r, 250));
    const retry = await Promise.all(failed.map((v) => sendStop(v)));
    failed = failed.filter((v, i) => !(retry[i].ok || retry[i].coalesced));
  }
  if (!failed.length) { toast('STOP ALL: ' + N + '/' + N + ' xe đã nhận lệnh', true, 4000); log('STOP ALL: ' + N + '/' + N + ' OK'); }
  else {
    const names = failed.map((v) => v.name).join(', ');
    toast('STOP ALL: ' + (N - failed.length) + '/' + N + ' — KHÔNG xác nhận: ' + names + ' (xe tự phanh sau ≤ 2 giây không lệnh)', false, 12000);
    log('STOP ALL lỗi: ' + names);
  }
}

// Thoát/ẩn trang: thu hồi quyền ngay (fail-safe). Controller còn có lease nên không phụ thuộc việc lệnh này tới nơi.
function failSafeStopAll() {
  for (const v of vehicles) {
    v.gen++; clearPending(v); v.autoOk = false;
    try {
      fetch(v.drive + '/api/drive', { method: 'POST', keepalive: true, cache: 'no-store',
        headers: { 'Content-Type': 'application/json', 'X-VCTL-Token': TOKEN },
        body: JSON.stringify({ action: 'stop' }) }).catch(() => {});
    } catch (e) { /* trang đang đóng */ }
  }
}

// ---------- Random AUTO: chỉ cho các xe ĐÃ được người dùng arm VÀ được bật AUTO riêng ----------
function autoEligible(v) {
  return v !== sel() && armedOp(v) && !isReportedFault(v) && !(v.ctl && v.ctl.source === 'manual');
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
  if (a.nextAt === 0 || now >= a.nextAt) pickAutoTarget(v, now, a.nextAt === 0);
  const slew = (cur, target) => {
    if (cur === 0 && target > 0) return Math.min(target, 25);
    const d = target - cur;
    if (Math.abs(d) <= AUTO_SLEW_STEP) return target;
    return cur + (d > 0 ? AUTO_SLEW_STEP : -AUTO_SLEW_STEP);
  };
  a.curTh = Math.max(-100, Math.min(100, slew(a.curTh, a.targetTh)));
  a.curSt = Math.max(-100, Math.min(100, slew(a.curSt, a.targetSt)));
  return { throttle: a.curTh, steering: a.curSt };
}
function toggleAuto(v) {
  if (v.autoOk) {
    v.autoOk = false; resetAutoState(v);
    if (armedOp(v)) enqueueSet(v, 0, 0, 'auto');
    log(v.name + ' (' + v.id + '): AUTO tắt');
    return;
  }
  if (!autoEligible(v)) { toast(v.name + ': chỉ bật AUTO cho xe đã mở khóa (không phải xe đang lái)', false, 3000); return; }
  resetAutoState(v);
  v.autoOk = true; patrolOn = true; syncPatrolUi();
  log(v.name + ' (' + v.id + '): Random AUTO bật');
}
function syncPatrolUi() {
  $('b-patrol').classList.toggle('on', patrolOn);
  $('p-patrol').textContent = 'Patrol: ' + (patrolOn ? 'bật' : 'tắt');
  $('p-patrol').className = 'pill' + (patrolOn ? ' ok' : '');
}
function setPatrol(on, silent) {
  if (patrolOn === on) return;
  patrolOn = on;
  syncPatrolUi();
  if (!silent) log('Random AUTO ' + (on ? 'BẬT' : 'TẮT'));
  if (on) {
    // Chỉ gán AUTO cho các xe ĐANG ARMED. Xe đang khóa không bao giờ bị tự mở khóa.
    for (const v of vehicles) {
      resetAutoState(v);
      v.autoOk = autoEligible(v);
    }
  } else {
    for (const v of vehicles) {
      const had = v.autoOk; v.autoOk = false; resetAutoState(v);
      if (had && !silent && v !== sel() && armedOp(v)) sendStop(v);   // tắt: phanh các xe phụ cho gọn
    }
  }
}
setInterval(() => {
  if (!patrolOn) return;
  const t = nowMs();
  for (const v of vehicles) {
    if (!v.autoOk) continue;
    if (v === sel() || !v.ctlOk || isReportedFault(v) || v.ctl.conn !== 'authenticated' || v.ctl.peer !== 'online' ||
        !(v.ctl.op === 'armed_wait_input' || v.ctl.op === 'publishing') || v.ctl.source === 'manual') {
      v.autoOk = false; clearPending(v); resetAutoState(v); continue;
    }
    const cmd = stepAutoCommand(v, t);
    enqueueSet(v, cmd.throttle, cmd.steering, 'auto');           // setpoint ngẫu nhiên có giới hạn, có epoch; không bao giờ unstop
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
  if (code === 'Space') { e.preventDefault(); if (!e.repeat) stopSelected(); return; }
  if (code === 'Escape') { e.preventDefault(); if (!e.repeat) stopAll(); return; }
  if (code === 'KeyU') { if (!e.repeat) unstopSelected(); return; }
  if (code === 'KeyV') { if (!e.repeat) toggleCamera(); return; }
  if (code === 'KeyP') { if (!e.repeat) setPatrol(!patrolOn); return; }
  const k = KEY_MAP[code];
  if (!k) return;
  e.preventDefault();
  if (e.repeat || keys.has(k)) return;
  const v = sel();
  const live = armedOp(v) && v.epoch > 0 && !v.st.fault;
  keys.add(k); keyEpoch.set(k, live ? v.epoch : -1); paintKeys();
  if (k !== 'shift' && !live) {
    hint(v.ctlOk && v.ctl.op === 'waiting_unstop_result' ? v.name + ': đang mở khóa, chờ ARMED rồi nhấn lại.'
                                                         : v.name + ' đang khóa: bấm U để mở khóa, chờ ARMED rồi nhấn phím lái.');
  }
  if (anyValidMove(v)) { sendManual(); startHeartbeat(); }
});
window.addEventListener('keyup', (e) => {
  const k = KEY_MAP[e.code];
  if (!k || !keys.has(k)) return;
  keys.delete(k); keyEpoch.delete(k); paintKeys();
  const v = sel();
  if (anyValidMove(v)) sendManual();
  else { stopHeartbeat(); if (armedOp(v)) enqueueSet(v, 0, 0, 'manual'); }   // nhả phím = trung tính, không phải STOP
});
// Chống kẹt phím: mất focus hoặc tab bị ẩn thì thu hồi quyền manual + nhả hết phím (neutral).
window.addEventListener('blur', () => releaseKeys(sel()));
document.addEventListener('visibilitychange', () => { if (document.hidden) releaseKeys(sel()); });
window.addEventListener('pagehide', failSafeStopAll);
window.addEventListener('beforeunload', failSafeStopAll);

for (const [id, fn] of [['b-unstop', unstopSelected], ['b-stop', stopSelected], ['b-stopall', stopAll],
                        ['b-patrol', () => setPatrol(!patrolOn)], ['b-cam', () => toggleCamera()],
                        ['b-next', () => selectVehicle(selected + 1)]]) {
  $(id).addEventListener('click', (ev) => { fn(); ev.currentTarget.blur(); });
}

// ---------- Danh sách xe ----------
const rowsEl = $('rows');
for (const v of vehicles) {
  const row = document.createElement('div');
  row.className = 'row';
  row.innerHTML = '<span class="dot" style="background:' + v.color + '"></span>' +
                  '<span class="nm">' + (v.i + 1) + '·' + v.id + '</span>' +
                  '<span class="role off">OFFLINE</span>' +
                  '<span class="badge off">OFFLINE</span>' +
                  '<button type="button" class="arm" title="Mở khóa (UNSTOP) riêng xe này">U</button>' +
                  '<button type="button" class="auto" title="Bật/tắt Random AUTO cho riêng xe này (chỉ xe đã mở khóa)">A</button>' +
                  '<span class="sp">—</span>';
  row.addEventListener('click', () => selectVehicle(v.i));
  row.querySelector('.arm').addEventListener('click', (ev) => { ev.stopPropagation(); unstopVehicle(v); ev.currentTarget.blur(); });
  row.querySelector('.auto').addEventListener('click', (ev) => { ev.stopPropagation(); toggleAuto(v); ev.currentTarget.blur(); });
  rowsEl.appendChild(row);
  v.row = row; v.roleEl = row.querySelector('.role'); v.badge = row.querySelector('.badge'); v.speed = row.querySelector('.sp'); v.autoEl = row.querySelector('.auto');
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
  $('p-mode').textContent = camMode === 'follow' ? 'Follow' : 'Overview';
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
  const x = sx(v.render.x), y = sy(v.render.y);
  if (x < -40 || y < -40 || x > W + 40 || y > H + 40) return;
  const lenPx = Math.max(ARENA.vl * cam.scale, 12), widPx = Math.max(ARENA.vw * cam.scale, 6);
  if (isSel) {
    const rad = Math.max(lenPx, 18) * 1.05;
    vctx.fillStyle = 'rgba(56,189,248,0.22)';
    vctx.beginPath(); vctx.arc(x, y, rad, 0, Math.PI * 2); vctx.fill();
    vctx.strokeStyle = '#38bdf8'; vctx.lineWidth = 3;
    vctx.beginPath(); vctx.arc(x, y, rad, 0, Math.PI * 2); vctx.stroke();
    vctx.strokeStyle = '#ffffff'; vctx.lineWidth = 1.5;
    vctx.beginPath(); vctx.arc(x, y, rad + 4, 0, Math.PI * 2); vctx.stroke();
  } else if (v.autoOk || (v.ctl && v.ctl.source === 'auto')) {
    vctx.save();
    vctx.setLineDash([4, 3]);
    vctx.strokeStyle = '#22c55e'; vctx.lineWidth = 1.8;
    vctx.beginPath(); vctx.arc(x, y, Math.max(lenPx, 16) * 0.85, 0, Math.PI * 2); vctx.stroke();
    vctx.restore();
  }
  vctx.save();
  vctx.translate(x, y); vctx.rotate(-v.render.th);
  vctx.fillStyle = !online ? '#4b5563' : (isReportedFault(v) ? '#ef4444' : v.color);
  vctx.fillRect(-lenPx / 2, -widPx / 2, lenPx, widPx);
  if (isSel) { vctx.strokeStyle = '#ffffff'; vctx.lineWidth = 2; vctx.strokeRect(-lenPx / 2, -widPx / 2, lenPx, widPx); }
  vctx.fillStyle = 'rgba(8,14,26,0.85)';
  vctx.fillRect(lenPx * 0.12, -widPx * 0.34, lenPx * 0.26, widPx * 0.68);   // kính chắn gió: chỉ đầu xe
  vctx.restore();
  if (isSel || cam.scale > 5 || vehicles.length <= 16) {
    const label = isSel ? ('#' + (v.i + 1) + ' ' + v.id) : String(v.i + 1);
    vctx.font = (isSel ? 'bold ' : '') + '11px monospace';
    const tx = x + lenPx * 0.6, ty = y - widPx * 0.9 - 3;
    if (isSel) {
      const w = vctx.measureText(label).width + 8;
      vctx.fillStyle = 'rgba(11,18,32,0.9)'; vctx.fillRect(tx - 4, ty - 11, w, 14);
      vctx.strokeStyle = '#38bdf8'; vctx.lineWidth = 1; vctx.strokeRect(tx - 4, ty - 11, w, 14);
    }
    vctx.fillStyle = isSel ? '#f8fafc' : '#cbd5e1';
    vctx.fillText(label, tx, ty);
  }
}

function drawTrail(v) {
  if (v.trail.length < 2) return;
  vctx.strokeStyle = 'rgba(56,189,248,0.35)'; vctx.lineWidth = 2; vctx.beginPath();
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
    mctx.fillStyle = isOnline(v) ? v.color : '#4b5563';
    mctx.beginPath(); mctx.arc(mx(v.render.x), my(v.render.y), v.i === selected ? 4 : 2.6, 0, Math.PI * 2); mctx.fill();
    if (v.i === selected) { mctx.strokeStyle = '#fff'; mctx.lineWidth = 1.5; mctx.stroke(); }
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
  if (hit.idx >= 0 && hit.dist < 26) selectVehicle(hit.idx);
});
mini.addEventListener('click', (ev) => {
  const r = mini.getBoundingClientRect(), m = drawMinimap.map;
  if (!m) return;
  const px = (ev.clientX - r.left) * (mini.width / r.width), py = (ev.clientY - r.top) * (mini.height / r.height);
  const hit = nearestVehicleAt(px, py, (v) => ({ x: m.ox + v.render.x * m.s, y: m.oy + (ARENA.h - v.render.y) * m.s }));
  if (hit.idx >= 0 && hit.dist < 16) selectVehicle(hit.idx);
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

function updateHud(t) {
  const sv = sel();
  $('sel-name').textContent = sv.name + ' (' + sv.id + ')';
  const d = describe(sv);
  const role = roleOf(sv);
  $('sel-role').textContent = role.text;
  $('sel-conn').textContent = !sv.ctlOk ? 'mất kết nối' : (sv.ctl.conn + ' / ' + sv.ctl.peer);
  const vs = sv.ctlOk && sv.ctl ? sv.ctl.vehicle_status : null;
  $('sel-vstat').textContent = (vs && vs.valid)
    ? ((vs.control_mode === 1 ? 'CONTROLLED' : 'SAFE') + ' (reason=' + vs.reason + ', ' + vs.age_ms + 'ms)')
    : 'chưa có báo cáo từ xe';
  const stEl = $('sel-state');
  let text = d.text, cls = d.key, cd = 0;
  if (!isOnline(sv) || !sv.ctlOk) { text = !sv.ctlOk ? 'CONTROLLER OFFLINE' : 'XE KHÔNG GỬI DỮ LIỆU'; cls = 'safe'; }
  else if (d.key === 'fault') { text = 'FAULT / VA CHẠM — bấm U để đặt lại'; cls = 'fault'; }
  else if (d.key === 'safe') { text = 'SAFE (xác nhận từ xe) — bấm U để mở khóa'; }
  else if (d.key === 'stop') { text = 'STOPPED (chưa xác nhận SAFE) — bấm U để mở khóa'; cls = 'safe'; }
  else if (d.key === 'armed') {
    const idle = (sv.ctl && sv.ctl.idle_ms) || IDLE_MS_DEFAULT;
    const remain = sv.unstopAt ? Math.max(0, sv.unstopAt + idle - t) : 0;
    cd = remain / idle;
    text = sv.ctl.op === 'waiting_unstop_result' ? 'ĐANG MỞ KHÓA…' : 'ARMED — nhấn phím lái trong ' + (remain / 1000).toFixed(1) + 's';
  } else if (d.key === 'ctrl') { text = 'CONTROLLED (' + role.text + ')'; }
  stEl.textContent = text; stEl.className = 'state ' + (cls === 'off' ? 'safe' : cls);
  $('cd-fill').style.width = (cd * 100).toFixed(0) + '%';

  $('n-st').textContent = sv.st.st_pct || 0;
  $('n-th').textContent = sv.st.th_pct || 0;
  $('n-v').textContent = (sv.st.v || 0).toFixed(2);
  $('n-x').textContent = (sv.st.x || 0).toFixed(1);
  $('n-y').textContent = (sv.st.y || 0).toFixed(1);
  $('n-t').textContent = Math.round((sv.st.th || 0) * 180 / Math.PI);
  const pct = Math.max(-100, Math.min(100, sv.st.th_pct || 0)), fill = $('thr-fill');
  fill.style.left = (pct >= 0 ? 50 : 50 + pct / 2) + '%'; fill.style.width = (Math.abs(pct) / 2) + '%';
  fill.style.background = pct < 0 ? '#f59e0b' : '#38bdf8';

  let online = 0;
  for (const v of vehicles) {
    const dv = describe(v);
    const rv = roleOf(v);
    if (dv.key !== 'off') online++;
    v.roleEl.textContent = rv.text; v.roleEl.className = 'role ' + rv.key;
    v.badge.textContent = dv.text; v.badge.className = 'badge ' + dv.key;
    v.speed.textContent = isOnline(v) ? (v.st.v || 0).toFixed(1) + ' m/s' : '—';
    v.row.classList.toggle('sel', v.i === selected);
    v.autoEl.classList.toggle('on', !!v.autoOk);
  }
  const fleet = $('p-fleet');
  fleet.textContent = online + '/' + N + ' xe sẵn sàng';
  fleet.className = 'pill ' + (online === N ? 'ok' : (online === 0 ? 'bad' : 'warn'));
}

log('Dashboard sẵn sàng: ' + N + ' xe. Chọn xe rồi bấm U để mở khóa.');
requestAnimationFrame(frame);
})();
</script>
</body>
</html>)rawhtml";

} // namespace vctl::controller::web
