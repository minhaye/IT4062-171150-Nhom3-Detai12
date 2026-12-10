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
  .row .nm { width:44px; font-weight:600; } .row .sp { margin-left:auto; color:var(--muted); width:54px; text-align:right; }
  .badge { font-size:0.66rem; padding:1px 6px; border-radius:9999px; background:#243049; min-width:52px; text-align:center; }
  .badge.safe { background:#7f1d1d; } .badge.armed { background:#78350f; } .badge.ctrl { background:#14532d; }
  .badge.fault { background:#b45309; } .badge.off { background:#374151; color:#9ca3af; }
  .hint { font-size:0.7rem; color:var(--muted); line-height:1.5; }
  #log { font-size:0.7rem; color:var(--muted); max-height:74px; overflow:hidden; line-height:1.45; }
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
        <button id="b-patrol">Auto-Patrol (P)</button>
        <button id="b-cam">Camera (V)</button>
        <button id="b-next">Xe kế (Tab)</button>
      </div>
      <div class="hint" style="margin-top:8px">
        W/S hoặc ↑/↓ tiến/lùi · A/D hoặc ←/→ trái/phải · Shift tăng ga · 1–9 hoặc click xe để chọn.<br>
        Sau khi mở khóa phải nhấn phím lái trong 2 giây, không thì xe tự phanh. Thả hết phím &gt; 2 giây cũng vậy.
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
const HOST = '127.0.0.1';
const IDLE_MS_DEFAULT = 2000;
const THROTTLE_BASE = 50, THROTTLE_BOOST = 100, STEER_KEY = 75;
const PATROL_THROTTLE = 55, PATROL_STEER = 35;

const $ = (id) => document.getElementById(id);
const nowMs = () => performance.now();

// ---------- Dữ liệu xe ----------
const vehicles = [];
for (let i = 0; i < N; i++) {
  vehicles.push({
    i, name: 'Xe ' + (i + 1), color: 'hsl(' + Math.round(i * 360 / 16) + ',80%,62%)',
    vis: 'http://' + HOST + ':' + (VIS_BASE + i), drive: 'http://' + HOST + ':' + (DRIVE_BASE + i),
    st: { x: 0, y: 0, th: 0, v: 0, steer: 0, th_pct: 0, st_pct: 0, status: 0, fault: 0 },
    has: false, lastSeen: 0, render: { x: 0, y: 0, th: 0 }, trail: [],
    ctl: null, ctlOk: false, polling: false,
    busy: false, pendingSet: null, others: [],
    unstopAt: 0, lastUnstop: 0, patrolSet: 0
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

async function post(v, body) {
  try {
    const r = await fetchTimeout(v.drive + '/api/drive', {
      method: 'POST', headers: { 'Content-Type': 'application/json', 'X-VCTL-Token': TOKEN },
      body: JSON.stringify(body), cache: 'no-store' }, 1500);
    let data = null;
    try { data = await r.json(); } catch (e) { /* body không phải JSON */ }
    return { ok: r.ok, status: r.status, data };
  } catch (e) {
    return { ok: false, status: 0, data: null, error: 'network' };
  }
}

// Hàng đợi lệnh theo xe: STOP/UNSTOP không bao giờ bị bỏ và đi trước; lệnh set chỉ giữ cái mới nhất.
function enqueue(v, body) {
  return new Promise((resolve) => {
    if (body.action === 'set') {
      if (v.pendingSet) v.pendingSet.resolve({ ok: false, superseded: true });
      v.pendingSet = { body, resolve };
    } else {
      if (v.pendingSet) { v.pendingSet.resolve({ ok: false, superseded: true }); v.pendingSet = null; }
      v.others.push({ body, resolve });
    }
    pump(v);
  });
}
function pump(v) {
  if (v.busy) return;
  const item = v.others.shift() || v.pendingSet;
  if (!item) return;
  if (item === v.pendingSet) v.pendingSet = null;
  v.busy = true;
  post(v, item.body).then((r) => {
    if (item.body.action === 'unstop' && r.status === 202) v.unstopAt = nowMs();
    item.resolve(r);
    v.busy = false;
    pump(v);
  });
}

// ---------- Nhật ký / thông báo ----------
const logLines = [];
function log(msg) {
  logLines.unshift(new Date().toLocaleTimeString() + ' ' + msg);
  if (logLines.length > 5) logLines.pop();
  $('log').innerHTML = logLines.map((l) => l.replace(/</g, '&lt;')).join('<br>');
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
    if (r.ok) { v.ctl = await r.json(); v.ctlOk = true; } else { v.ctlOk = false; }
  } catch (e) { v.ctlOk = false; }
  v.polling = false;
}
setInterval(() => { for (const v of vehicles) pollStatus(v); }, 500);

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

// ---------- Trạng thái hiển thị của xe ----------
function describe(v) {
  if (!isOnline(v) || !v.ctlOk) return { key: 'off', text: 'OFFLINE' };
  if (v.st.fault) return { key: 'fault', text: 'FAULT' };
  const c = v.ctl;
  if (c.conn !== 'authenticated') return { key: 'off', text: 'CHƯA NỐI' };
  if (c.peer !== 'online') return { key: 'off', text: 'XE OFF' };
  if (c.op === 'publishing') return { key: 'ctrl', text: 'CTRL' };
  if (c.op === 'armed_wait_input') return { key: 'armed', text: 'ARMED' };
  if (c.op === 'waiting_unstop_result') return { key: 'armed', text: 'MỞ…' };
  return { key: 'safe', text: 'SAFE' };
}

// ---------- Điều khiển bàn phím ----------
const keys = new Set();
const KEY_MAP = { KeyW: 'w', ArrowUp: 'w', KeyS: 's', ArrowDown: 's', KeyA: 'a', ArrowLeft: 'a',
                  KeyD: 'd', ArrowRight: 'd', ShiftLeft: 'shift', ShiftRight: 'shift' };
let heartbeat = null;
const anyMove = () => keys.has('w') || keys.has('s') || keys.has('a') || keys.has('d');
function currentCommand() {
  const mag = keys.has('shift') ? THROTTLE_BOOST : THROTTLE_BASE;
  let throttle = 0, steering = 0;
  if (keys.has('w')) throttle += mag;
  if (keys.has('s')) throttle -= mag;
  if (keys.has('a')) steering += STEER_KEY;   // +steering = rẽ trái
  if (keys.has('d')) steering -= STEER_KEY;   // -steering = rẽ phải
  return { action: 'set', throttle, steering };
}
function sendManual() {
  const v = sel();
  enqueue(v, currentCommand()).then((r) => {
    if (r && r.status === 409 && r.data && r.data.error === 'not_armed' && keys.size) {
      hintNotArmed();
    }
  });
}
let lastHint = 0;
function hintNotArmed() {
  if (nowMs() - lastHint < 2500) return;
  lastHint = nowMs();
  toast(sel().name + ' đang khóa: bấm U để mở khóa, rồi nhấn phím lái trong 2 giây.', false, 3000);
}
function stopHeartbeat() { if (heartbeat) { clearInterval(heartbeat); heartbeat = null; } }
function startHeartbeat() {
  if (heartbeat) return;
  heartbeat = setInterval(() => { if (anyMove()) sendManual(); else stopHeartbeat(); }, 100);
}
function paintKeys() {
  for (const k of ['w', 'a', 's', 'd', 'shift']) $('k-' + k).classList.toggle('on', keys.has(k));
}
function releaseKeys(sendZero, v) {
  const had = anyMove();
  keys.clear(); stopHeartbeat(); paintKeys();
  if (had && sendZero) enqueue(v || sel(), { action: 'set', throttle: 0, steering: 0 });
}

function selectVehicle(idx, takeOver) {
  const n = ((idx % N) + N) % N;
  if (n === selected) return;
  releaseKeys(true, sel());                     // nhả phím trên xe cũ
  selected = n;
  sel().trail.length = 0;
  log('Chọn ' + sel().name);
  // Giành quyền lái: nếu xe đang chạy tự động thì đưa ga/lái về 0 (vẫn trong quy tắc idle 2 giây).
  if (takeOver !== false && patrolOn && sel().ctlOk && sel().ctl.op === 'publishing') {
    enqueue(sel(), { action: 'set', throttle: 0, steering: 0 });
  }
}

function unstopSelected() {
  const v = sel();
  $('k-u').classList.add('on'); setTimeout(() => $('k-u').classList.remove('on'), 150);
  enqueue(v, { action: 'unstop' }).then((r) => {
    if (r.status === 202) log(v.name + ': đã gửi mở khóa. Nhấn phím lái trong 2 giây.');
    else if (r.data && r.data.error) { toast(v.name + ': không mở khóa được (' + r.data.error + ')', false, 3500); log(v.name + ' unstop: ' + r.data.error); }
    else if (!r.superseded) { toast(v.name + ': không kết nối được controller', false, 3500); }
  });
}
function stopSelected() {
  const v = sel();
  releaseKeys(false);
  $('k-space').classList.add('on'); setTimeout(() => $('k-space').classList.remove('on'), 150);
  enqueue(v, { action: 'stop' }).then((r) => { log(v.name + ': STOP ' + (r.ok ? 'đã nhận' : 'LỖI')); if (!r.ok) toast(v.name + ': STOP KHÔNG được xác nhận!', false, 8000); });
}

async function stopAll() {
  setPatrol(false, true);
  releaseKeys(false);
  $('k-esc').classList.add('on'); setTimeout(() => $('k-esc').classList.remove('on'), 200);
  const results = await Promise.all(vehicles.map((v) => enqueue(v, { action: 'stop' })));
  let failed = vehicles.filter((v, i) => !results[i].ok);
  if (failed.length) {                          // thử lại một lần cho các xe lỗi
    await new Promise((r) => setTimeout(r, 250));
    const retry = await Promise.all(failed.map((v) => enqueue(v, { action: 'stop' })));
    failed = failed.filter((v, i) => !retry[i].ok);
  }
  if (!failed.length) { toast('STOP ALL: ' + N + '/' + N + ' xe đã nhận lệnh', true, 4000); log('STOP ALL: ' + N + '/' + N + ' OK'); }
  else {
    const names = failed.map((v) => v.name).join(', ');
    toast('STOP ALL: ' + (N - failed.length) + '/' + N + ' — KHÔNG xác nhận: ' + names + ' (xe tự phanh sau ≤ 2 giây không lệnh)', false, 12000);
    log('STOP ALL lỗi: ' + names);
  }
}

// ---------- Auto-Patrol cho các xe còn lại ----------
function setPatrol(on, silent) {
  if (patrolOn === on) return;
  patrolOn = on;
  $('b-patrol').classList.toggle('on', on);
  $('p-patrol').textContent = 'Patrol: ' + (on ? 'bật' : 'tắt');
  $('p-patrol').className = 'pill' + (on ? ' ok' : '');
  if (!silent) log('Auto-Patrol ' + (on ? 'BẬT' : 'TẮT'));
  if (!on && !silent) {                          // tắt: phanh các xe phụ cho gọn (không đụng xe đang lái)
    for (const v of vehicles) if (v !== sel() && v.ctlOk && v.ctl.op !== 'stopped') enqueue(v, { action: 'stop' });
  }
}
setInterval(() => {
  if (!patrolOn) return;
  const t = nowMs();
  for (const v of vehicles) {
    if (v === sel() || !v.ctlOk || v.st.fault) continue;
    const c = v.ctl;
    if (c.conn !== 'authenticated' || c.peer !== 'online') continue;
    if (c.op === 'stopped') {
      if (t - v.lastUnstop > 1500) { v.lastUnstop = t; enqueue(v, { action: 'unstop' }); }
    } else if (c.op === 'armed_wait_input' || c.op === 'publishing') {
      enqueue(v, { action: 'set', throttle: PATROL_THROTTLE, steering: PATROL_STEER });
    }
  }
}, 200);

// ---------- Sự kiện bàn phím ----------
window.addEventListener('keydown', (e) => {
  if (e.ctrlKey || e.metaKey || e.altKey) return;
  const code = e.code;
  if (code === 'Tab') { e.preventDefault(); if (!e.repeat) selectVehicle(selected + (e.shiftKey ? -1 : 1)); return; }
  if (/^Digit[1-9]$/.test(code) || /^Numpad[1-9]$/.test(code)) {
    e.preventDefault(); const k = parseInt(code.slice(-1), 10) - 1; if (!e.repeat && k < N) selectVehicle(k); return;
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
  keys.add(k); paintKeys();
  if (anyMove()) { sendManual(); startHeartbeat(); }
});
window.addEventListener('keyup', (e) => {
  const k = KEY_MAP[e.code];
  if (!k || !keys.has(k)) return;
  keys.delete(k); paintKeys();
  if (anyMove()) sendManual();
  else { stopHeartbeat(); enqueue(sel(), { action: 'set', throttle: 0, steering: 0 }); }
});
// Chống kẹt phím: mất focus hoặc tab bị ẩn thì nhả hết phím và gửi ga/lái = 0.
window.addEventListener('blur', () => releaseKeys(true));
document.addEventListener('visibilitychange', () => { if (document.hidden) releaseKeys(true); });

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
  row.innerHTML = '<span class="dot" style="background:' + v.color + '"></span><span class="nm">' + v.name.replace('Xe ', 'Xe ') +
                  '</span><span class="badge off">OFFLINE</span><span class="sp">—</span>';
  row.addEventListener('click', () => selectVehicle(v.i));
  rowsEl.appendChild(row);
  v.row = row; v.badge = row.querySelector('.badge'); v.speed = row.querySelector('.sp');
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
  const lenPx = Math.max(ARENA.vl * cam.scale, 11), widPx = Math.max(ARENA.vw * cam.scale, 6);
  if (isSel) {
    vctx.strokeStyle = '#ffffff'; vctx.lineWidth = 2;
    vctx.beginPath(); vctx.arc(x, y, Math.max(lenPx, 16) * 0.9, 0, Math.PI * 2); vctx.stroke();
  }
  vctx.save();
  vctx.translate(x, y); vctx.rotate(-v.render.th);
  vctx.fillStyle = !online ? '#4b5563' : (v.st.fault ? '#ef4444' : v.color);
  vctx.fillRect(-lenPx / 2, -widPx / 2, lenPx, widPx);
  vctx.fillStyle = 'rgba(8,14,26,0.85)';
  vctx.fillRect(lenPx * 0.12, -widPx * 0.34, lenPx * 0.26, widPx * 0.68);   // kính chắn gió: chỉ đầu xe
  vctx.restore();
  if (isSel || cam.scale > 8 || vehicles.length <= 6) {
    vctx.fillStyle = '#e6edf7'; vctx.font = (isSel ? 'bold ' : '') + '11px monospace';
    vctx.fillText(String(v.i + 1), x + lenPx * 0.6, y - widPx * 0.9 - 2);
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
  $('sel-name').textContent = sv.name;
  const d = describe(sv);
  const stEl = $('sel-state');
  let text = d.text, cls = d.key, cd = 0;
  if (!isOnline(sv) || !sv.ctlOk) { text = !sv.ctlOk ? 'CONTROLLER OFFLINE' : 'XE KHÔNG GỬI DỮ LIỆU'; cls = 'safe'; }
  else if (d.key === 'fault') { text = 'VA CHẠM — bấm U để đặt lại'; cls = 'fault'; }
  else if (d.key === 'safe') { text = 'SAFE_LOCKED — bấm U để mở khóa'; }
  else if (d.key === 'armed') {
    const idle = (sv.ctl && sv.ctl.idle_ms) || IDLE_MS_DEFAULT;
    const remain = sv.unstopAt ? Math.max(0, sv.unstopAt + idle - t) : 0;
    cd = remain / idle;
    text = sv.ctl.op === 'waiting_unstop_result' ? 'ĐANG MỞ KHÓA…' : 'ARMED — nhấn phím lái trong ' + (remain / 1000).toFixed(1) + 's';
  } else if (d.key === 'ctrl') { text = 'CONTROLLED' + (patrolOn && false ? '' : ''); }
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
    if (dv.key !== 'off') online++;
    v.badge.textContent = dv.text; v.badge.className = 'badge ' + dv.key;
    v.speed.textContent = isOnline(v) ? (v.st.v || 0).toFixed(1) + ' m/s' : '—';
    v.row.classList.toggle('sel', v.i === selected);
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
