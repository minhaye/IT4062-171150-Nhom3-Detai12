#!/usr/bin/env node
// Headless kiểm thử LOGIC trình duyệt của dashboard Web Drive (DEV2-FINAL-01 F02/F03/F04).
//
// Chạy đúng đoạn <script> nhúng trong src/controller/web_dashboard_assets.hpp trong Node với DOM/fetch/timer
// GIẢ (đồng hồ ảo, controller giả). Đây KHÔNG phải kiểm thử bằng trình duyệt thật và KHÔNG chứng minh
// hành vi focus/keyboard của một trình duyệt cụ thể; nó chỉ chứng minh logic JS: không có UNSTOP tự động,
// phím giữ không tạo chuyển động, STOP ưu tiên, hàng đợi có giới hạn, chuyển xe/thu hồi quyền.
// Quyền quyết định cuối cùng (epoch/lease) nằm ở Controller và được kiểm ở test_controller_web_drive.py.
//
// Run: node tests/test_dashboard_logic.js

'use strict';
const fs = require('fs');
const path = require('path');
const assert = require('assert');

const header = fs.readFileSync(process.env.DASHBOARD_SRC || path.join(__dirname, '..', 'src', 'controller', 'web_dashboard_assets.hpp'), 'utf8');
const SCRIPT = header.slice(header.indexOf('<script>') + 8, header.indexOf('</script>'));
const realImmediate = setImmediate;
const flush = async () => { for (let i = 0; i < 6; i++) await new Promise((r) => realImmediate(r)); };

function makeEnv({ n = 3, respond, seed, demo = false, demoSession = '0123456789abcdef0123456789abcdef', storage = new Map(), autoPose = true, arena = null, obstacles = null } = {}) {
  let now = 1000;
  let timerId = 0;
  const timers = new Map();
  const listeners = { window: {}, document: {} };
  const elements = new Map();
  const requests = [];                       // mọi fetch tới Controller giả
  const sse = [];
  let rafQueue = [];
  const ctxCalls = [];
  const ctl = [];                            // trạng thái controller giả theo xe
  for (let i = 0; i < n; i++) {
    ctl.push({ conn: 'authenticated', peer: 'online', op: 'stopped', epoch: 10 + i * 100, idle_ms: 2000,
               source: 'none', stop_pending: false,
               vehicle_status: { valid: false }, telemetry: { valid: false } });
  }

  const ctxStub = new Proxy(function () {}, {
    get: (_t, prop) => {
      if (prop === 'width') return 40;
      if (['rotate', 'moveTo', 'lineTo', 'fill', 'stroke', 'save', 'restore', 'translate'].includes(prop)) {
        return (...args) => { ctxCalls.push([prop, ...args]); return ctxStub; };
      }
      return ctxStub;
    },
    set: () => true,
    apply: () => ctxStub,
  });
  function element(id) {
    if (!elements.has(id)) {
      const classes = new Set();
      const el = {
        id, style: {}, textContent: '', innerHTML: '', className: '',
        clientWidth: 800, clientHeight: id === 'view' ? 600 : 100, width: 800, height: 600,
        scrollHeight: 0, scrollTop: 0, children: [],
        classList: {
          add(...cs) { for (const c of cs) classes.add(c); },
          remove(...cs) { for (const c of cs) classes.delete(c); },
          toggle(c, force) {
            if (force === undefined) { if (classes.has(c)) { classes.delete(c); return false; } classes.add(c); return true; }
            if (force) classes.add(c); else classes.delete(c);
            return !!force;
          },
          contains(c) { return classes.has(c); },
        },
        addEventListener(type, fn) { (el.handlers = el.handlers || {})[type] = fn; },
        setAttribute() {}, blur() {}, appendChild(ch) { el.children.push(ch); }, getContext() { return ctxStub; },
        getBoundingClientRect() { return { left: 0, top: 0, width: 800, height: 600 }; },
        querySelector(sel) { return element(id + '>' + sel); },
      };
      elements.set(id, el);
    }
    return elements.get(id);
  }

  const portOf = (url) => Number(new URL(url).port);
  const vehicleOf = (url) => portOf(url) - 8201;

  function fetchStub(url, opts = {}) {
    return new Promise((resolve, reject) => {
      const req = { url, method: opts.method || 'GET', body: opts.body ? JSON.parse(opts.body) : null, keepalive: !!opts.keepalive,
                    vehicle: vehicleOf(url), at: now, done: false, resolve, reject, hang: false };
      requests.push(req);
      if (opts.signal) opts.signal.addEventListener('abort', () => { if (!req.done) { req.done = true; reject(new Error('aborted')); } });
      let out = respond ? respond(req, ctl) : undefined;
      if (out === undefined) out = defaultRespond(req, ctl);
      if (out === 'hang') { req.hang = true; return; }
      settle(req, out);
    });
  }
  function settle(req, out) {
    if (req.done) return;
    req.done = true;
    req.resolve({ ok: out.status >= 200 && out.status < 300, status: out.status, json: async () => out.body });
  }

  function defaultRespond(req, c) {
    if (req.url.endsWith('/arena') && arena) return { status: 200, body: arena };
    if (req.url.endsWith('/obstacles') && obstacles !== null) return { status: 200, body: obstacles };
    const v = c[req.vehicle];
    if (req.url.endsWith('/api/status')) return { status: 200, body: JSON.parse(JSON.stringify(v)) };
    if (req.url.endsWith('/api/drive')) {
      const b = req.body;
      if (b.action === 'stop') { v.op = 'stopped'; v.source = 'none'; v.epoch++; return { status: 200, body: { ok: true, result: 'stopped', epoch: v.epoch } }; }
      if (b.action === 'unstop') {
        if (b.epoch !== v.epoch) return { status: 409, body: { ok: false, error: 'stale_epoch', epoch: v.epoch } };
        v.op = 'waiting_unstop_result'; v.epoch++;
        return { status: 202, body: { ok: true, result: 'unstop_sent', epoch: v.epoch } };
      }
      if (b.action === 'set') {
        if (b.throttle !== 0 || b.steering !== 0) {
          if (b.epoch !== v.epoch) return { status: 409, body: { ok: false, error: 'stale_epoch', epoch: v.epoch } };
          if (v.op === 'armed_wait_input') v.op = 'publishing';
          if (v.op !== 'publishing') return { status: 409, body: { ok: false, error: 'not_armed', epoch: v.epoch } };
          v.source = b.source;
        }
        return { status: 200, body: { ok: true, result: 'updated', epoch: v.epoch } };
      }
    }
    return { status: 404, body: {} };
  }

  const window = {
    devicePixelRatio: 1,
    localStorage: {
      getItem: (k) => (storage.has(k) ? storage.get(k) : null),
      setItem: (k, v) => { storage.set(k, String(v)); },
    },
    addEventListener(type, fn) { (listeners.window[type] = listeners.window[type] || []).push(fn); },
  };
  const document = {
    hidden: false,
    getElementById: element,
    createElement: () => element('created-' + (++timerId)),
    addEventListener(type, fn) { (listeners.document[type] = listeners.document[type] || []).push(fn); },
  };
  const location = { hostname: '127.0.0.1',
                     hash: '#token=test-token-0123456789abcdef&n=' + n + '&vis=8101&drive=8201' +
                           (seed !== undefined ? '&seed=' + seed : '') +
                           (demo ? '&demo=1&demo_session=' + demoSession : ''),
                     href: 'http://127.0.0.1:8201/', replace() {} };
  const performance = { now: () => now };
  class EventSource { constructor(url) { this.url = url; sse.push(this); } }

  function setTimeoutStub(fn, ms) { const id = ++timerId; timers.set(id, { fn, at: now + (ms || 0), every: 0 }); return id; }
  function setIntervalStub(fn, ms) { const id = ++timerId; timers.set(id, { fn, at: now + ms, every: ms }); return id; }
  const clearStub = (id) => { timers.delete(id); };
  const rafStub = (fn) => { rafQueue.push(fn); return rafQueue.length; };

  // Chạy hàm ngay trong "trang".
  new Function('window', 'document', 'location', 'performance', 'fetch', 'EventSource', 'setInterval', 'setTimeout',
               'clearInterval', 'clearTimeout', 'requestAnimationFrame', 'AbortController', 'URLSearchParams', SCRIPT)(
    window, document, location, performance, fetchStub, EventSource, setIntervalStub, setTimeoutStub,
    clearStub, clearStub, rafStub, AbortController, URLSearchParams);

  const defaultPoses = [];
  for (let i = 0; i < n; i++) {
    defaultPoses.push({ x: 48 + 8 * (i % 4), y: 33 + 8 * Math.floor(i / 4), th: 0, v: 0, st_pct: 0, th_pct: 0, fault: 0, valid: 1, age_ms: 0 });
  }
  function emitPose(i, pose = {}) {
    if (!sse[i] || !sse[i].onmessage) return;
    const p = Object.assign({ x: defaultPoses[i].x, y: defaultPoses[i].y, th: 0, v: 0, st_pct: 0, th_pct: 0, fault: 0, valid: 1, age_ms: 0 }, pose);
    sse[i].onmessage({ data: JSON.stringify(p) });
  }
  let autoPoseOn = !!autoPose;
  let lastAutoPoseAt = -Infinity;
  if (autoPoseOn) {
    for (let i = 0; i < n; i++) emitPose(i);
    lastAutoPoseAt = now;
  }

  const env = {
    requests, ctl, element, sse, window, ctxCalls, emitPose,
    setAutoPose(on) { autoPoseOn = !!on; },
    key(type, code, extra = {}) {
      const e = Object.assign({ code, key: extra.key || '', repeat: false, ctrlKey: false, metaKey: false, altKey: false, shiftKey: false,
                                preventDefault() {} }, extra);
      for (const fn of listeners.window[type] || []) fn(e);
    },
    fire(target, type) { for (const fn of listeners[target][type] || []) fn({}); },
    setHidden(h) { document.hidden = h; },
    stepFrame(count = 1) {
      for (let i = 0; i < count; i++) {
        const q = rafQueue;
        rafQueue = [];
        for (const fn of q) fn();
      }
    },
    clickCanvas(x, y) {
      const fn = element('view').handlers && element('view').handlers.click;
      if (fn) fn({ clientX: x, clientY: y });
    },
    async advance(ms) {
      const end = now + ms;
      while (now < end) {
        now = Math.min(end, now + 5);
        if (autoPoseOn && now - lastAutoPoseAt >= 200) {
          for (let i = 0; i < n; i++) emitPose(i);
          lastAutoPoseAt = now;
        }
        for (const [id, t] of [...timers]) {
          if (t.at <= now && timers.has(id)) {
            if (t.every) t.at += t.every; else timers.delete(id);
            t.fn();
          }
        }
        await flush();
      }
    },
    settle, drive: (i) => requests.filter((r) => r.vehicle === i && r.url.endsWith('/api/drive')),
    posts: (i, action) => requests.filter((r) => r.vehicle === i && r.body && r.body.action === action),
    clear() { requests.length = 0; },
    now: () => now,
  };
  return env;
}

let passed = 0;
async function scenario(name, fn) {
  await fn();
  passed++;
  console.log('PASS ' + name);
}

(async () => {
  // 1. F02 — không có UNSTOP tự động từ timer / retry / reconnect / patrol, dù xe ở trạng thái khóa lâu.
  await scenario('F02: no automatic UNSTOP (timer, patrol, reconnect, offline->online)', async () => {
    const env = makeEnv();
    await env.advance(500);
    env.key('keydown', 'KeyP');                              // bật Auto-Patrol khi mọi xe đang khóa
    await env.advance(3000);
    env.ctl[1].peer = 'offline'; await env.advance(1000);    // xe offline rồi online lại (reconnect)
    env.ctl[1].peer = 'online'; await env.advance(3000);
    env.ctl[2].op = 'stopped'; env.ctl[2].epoch += 5; await env.advance(3000);
    assert.strictEqual(env.requests.filter((r) => r.body && r.body.action === 'unstop').length, 0,
      'UNSTOP phải chỉ đến từ thao tác U cố ý');
    assert.strictEqual(env.requests.filter((r) => r.body && r.body.action === 'set' &&
      (r.body.throttle !== 0 || r.body.steering !== 0)).length, 0, 'xe khóa không được nhận setpoint khác 0');
    // Thao tác cố ý: đúng một UNSTOP mang epoch hiện tại.
    env.key('keydown', 'KeyU'); await env.advance(100);
    const un = env.posts(0, 'unstop');
    assert.strictEqual(un.length, 1);
    assert.strictEqual(un[0].body.epoch, 10);
  });

  // 2. F03 — phím giữ qua lúc arm không thể khởi động xe; phải nhả rồi nhấn lại sau ARMED.
  await scenario('F03: key held across arm cannot start motion; fresh press after ARMED can', async () => {
    const env = makeEnv();
    await env.advance(500);
    env.key('keydown', 'KeyU'); await env.advance(300);      // op -> waiting_unstop_result
    env.key('keydown', 'KeyW'); await env.advance(300);      // nhấn W TRƯỚC khi ARMED
    env.ctl[0].op = 'armed_wait_input'; env.ctl[0].epoch += 1;   // xe báo ARMED, epoch đổi
    env.clear();
    for (let i = 0; i < 6; i++) env.key('keydown', 'KeyW', { repeat: true });
    await env.advance(1500);                                 // W vẫn đang giữ suốt thời gian này
    assert.strictEqual(env.posts(0, 'set').filter((r) => r.body.throttle !== 0).length, 0,
      'phím giữ qua arm không được sinh setpoint khác 0');
    env.key('keyup', 'KeyW'); await env.advance(100);
    env.key('keydown', 'KeyW'); await env.advance(200);
    const moving = env.posts(0, 'set').filter((r) => r.body.throttle === 50);
    assert.ok(moving.length >= 1, 'nhấn mới sau ARMED phải lái được');
    assert.strictEqual(moving[0].body.epoch, env.ctl[0].epoch);
    assert.strictEqual(moving[0].body.source, 'manual');
    // Epoch đổi (quyền bị thu hồi) trong lúc JS vẫn thấy "armed": phím đang giữ không được hồi sinh với epoch mới.
    env.ctl[0].epoch += 1; env.clear();
    await env.advance(400);
    env.clear();
    for (let i = 0; i < 6; i++) env.key('keydown', 'KeyW', { repeat: true });
    await env.advance(800);
    assert.strictEqual(env.posts(0, 'set').filter((r) => r.body.throttle !== 0).length, 0,
      'phím mang epoch cũ không được hồi sinh sau khi epoch đổi');
    env.key('keyup', 'KeyW'); await env.advance(100);
    assert.ok(env.posts(0, 'set').some((r) => r.body.throttle === 0 && r.body.steering === 0), 'nhả phím = trung tính');
    assert.strictEqual(env.posts(0, 'stop').length, 0, 'nhả phím thường không được gửi STOP');
  });

  // 3. F04 — STOP ưu tiên, không chờ yêu cầu đang bay; UNSTOP chưa gửi không sống sót; phản hồi muộn bị bỏ.
  await scenario('F04: STOP bypasses in-flight request, kills unsent UNSTOP, late responses ignored', async () => {
    const env = makeEnv({
      respond: (req, c) => (req.body && req.body.action === 'set') ? 'hang' : undefined,   // set bị treo
    });
    // Dùng responder mặc định cho phần còn lại.
    const base = makeEnv; void base;
    await env.advance(300);
    env.ctl[0].op = 'armed_wait_input'; env.ctl[0].epoch += 1; await env.advance(300);
    env.key('keydown', 'KeyW'); await env.advance(50);       // set đang bay (treo)
    const hung = env.posts(0, 'set').filter((r) => r.hang);
    assert.ok(hung.length >= 1);
    env.key('keydown', 'KeyU'); await env.advance(20);       // UNSTOP bị xếp sau yêu cầu đang bay
    assert.strictEqual(env.posts(0, 'unstop').length, 0, 'UNSTOP phải chưa được gửi');
    const t0 = env.now();
    env.key('keydown', 'Space'); await env.advance(20);
    const stops = env.posts(0, 'stop');
    assert.strictEqual(stops.length, 1, 'STOP phải đi ngay cả khi có yêu cầu đang bay');
    assert.ok(stops[0].at - t0 <= 25, 'STOP không được chờ yêu cầu đang bay');
    // Giải phóng yêu cầu bị treo: không UNSTOP nào được gửi sau STOP.
    for (const r of hung) env.settle(r, { status: 200, body: { ok: true, epoch: 999 } });
    await env.advance(500);
    assert.strictEqual(env.posts(0, 'unstop').length, 0, 'UNSTOP chưa gửi không được sống sót sau STOP');
  });

  // 4. F04 — hàng đợi/HTTP có giới hạn dù Controller treo.
  await scenario('F04: bounded in-flight/queued requests when Controller hangs', async () => {
    const env = makeEnv({ respond: (req) => (req.url.endsWith('/api/drive') ? 'hang' : undefined) });
    await env.advance(300);
    env.ctl[0].op = 'armed_wait_input'; env.ctl[0].epoch += 1; await env.advance(300);
    for (let i = 0; i < 300; i++) { env.key('keydown', 'KeyW'); env.key('keyup', 'KeyW'); env.key('keydown', 'KeyA'); env.key('keyup', 'KeyA'); }
    env.key('keydown', 'KeyU'); env.key('keydown', 'KeyU');
    for (let i = 0; i < 50; i++) env.key('keydown', 'Space');
    await env.advance(100);
    const inflight = env.drive(0).filter((r) => !r.done);
    assert.ok(inflight.length <= 2, 'tối đa 1 yêu cầu thường + 1 STOP đang bay, thấy ' + inflight.length);
    assert.ok(env.posts(0, 'stop').length <= 2, 'STOP phải được gộp, thấy ' + env.posts(0, 'stop').length);
    await env.advance(2500);                                 // quá hạn timeout 1000 ms: yêu cầu treo bị hủy
    assert.ok(env.drive(0).filter((r) => !r.done).length <= 2);
    assert.ok(env.requests.length < 400, 'tổng số yêu cầu phải bị chặn, thấy ' + env.requests.length);
  });

  // 5. F03 — chuyển xe khi đang giữ phím: STOP-fence cả xe cũ lẫn xe mới, xe mới không nhận chuyển động từ phím cũ.
  await scenario('F03: held-key transfer STOP-fences both vehicles and starts nothing on the new one', async () => {
    const env = makeEnv();
    await env.advance(300);
    for (const i of [0, 1]) { env.ctl[i].op = 'armed_wait_input'; env.ctl[i].epoch += 1; }
    await env.advance(300);
    env.key('keydown', 'KeyW'); await env.advance(200);
    assert.ok(env.posts(0, 'set').some((r) => r.body.throttle === 50));
    env.clear();
    env.key('keydown', 'Digit2'); await env.advance(300);   // chọn xe 2 trong lúc W đang giữ
    for (let i = 0; i < 8; i++) env.key('keydown', 'KeyW', { repeat: true });
    await env.advance(1500);
    assert.ok(env.posts(0, 'stop').length >= 1, 'xe cũ phải được STOP-fence khi chuyển xe');
    assert.ok(env.posts(1, 'stop').length >= 1, 'xe mới đang arm phải được STOP-fence khi chuyển xe');
    assert.strictEqual(env.posts(0, 'set').filter((r) => r.body.throttle !== 0).length, 0,
      'xe cũ không được tiếp tục nhận setpoint chuyển động');
    assert.strictEqual(env.posts(1, 'set').filter((r) => r.body.throttle !== 0).length, 0,
      'phím đang giữ không được lái xe mới');
    assert.strictEqual(env.requests.filter((r) => r.body && r.body.action === 'unstop').length, 0);
  });

  // 6. F03 — mất focus / ẩn trang thu hồi quyền manual và nhả phím.
  await scenario('F03: blur / hidden page revokes manual authority and discards keys', async () => {
    const env = makeEnv();
    await env.advance(300);
    env.ctl[0].op = 'armed_wait_input'; env.ctl[0].epoch += 1; await env.advance(300);
    env.key('keydown', 'KeyW'); await env.advance(200);
    env.clear();
    env.fire('window', 'blur'); await env.advance(300);
    assert.ok(env.posts(0, 'set').some((r) => r.body.throttle === 0), 'blur phải gửi neutral');
    await env.advance(500);
    const after = env.posts(0, 'set').filter((r) => r.at > env.now() - 400 && r.body.throttle !== 0);
    assert.strictEqual(after.length, 0, 'sau blur không còn heartbeat chuyển động');
    env.key('keydown', 'KeyS'); env.setHidden(true); env.fire('document', 'visibilitychange'); await env.advance(300);
    assert.ok(env.posts(0, 'set').some((r) => r.body.throttle === 0));
  });

  // 7. F02/F04 — AUTO chỉ lái xe đã arm + AUTO riêng; thu hồi khi STOP/mất arm; không bao giờ UNSTOP.
  await scenario('F02: AUTO drives only armed pairs, revoked on STOP/loss, never arms', async () => {
    const env = makeEnv();
    await env.advance(300);
    env.ctl[1].op = 'armed_wait_input'; env.ctl[1].epoch += 1;       // xe 2 được người dùng arm (mô phỏng)
    await env.advance(300);
    env.key('keydown', 'KeyP'); await env.advance(500);
    const autos = env.posts(1, 'set').filter((r) => r.body.source === 'auto' && r.body.throttle !== 0);
    assert.ok(autos.length >= 3, 'xe đã arm phải được AUTO lái');
    assert.ok(autos.every((r) => r.body.epoch === env.ctl[1].epoch));
    assert.strictEqual(env.posts(2, 'set').length, 0, 'xe 3 đang khóa không được AUTO đụng tới');
    // Xe 2 bị mất arm (vd. xe báo SAFE/idle): AUTO phải ngừng và không tự arm lại.
    env.ctl[1].op = 'stopped'; env.ctl[1].epoch += 1; env.clear();
    const lost_at = env.now();
    await env.advance(3000);
    // Chỉ được phép còn lệnh tồn đọng trong ≤ 1 chu kỳ poll trạng thái (200 ms); Controller sẽ từ chối chúng (stale_epoch).
    assert.ok(env.posts(1, 'set').every((r) => r.at - lost_at <= 300), 'AUTO phải bị thu hồi ngay sau chu kỳ poll kế tiếp');
    assert.strictEqual(env.posts(1, 'unstop').length, 0, 'AUTO không được tự mở khóa');
  });

  // 8. F04 — STOP ALL thu hồi mọi xe ngay và song song; thoát trang fail-safe.
  await scenario('F04: STOP ALL revokes every pair at once; page exit fails safe', async () => {
    const env = makeEnv({ n: 5 });
    await env.advance(300);
    for (let i = 0; i < 5; i++) { env.ctl[i].op = 'armed_wait_input'; env.ctl[i].epoch += 1; }
    await env.advance(300);
    env.key('keydown', 'KeyP'); env.key('keydown', 'KeyW'); await env.advance(300);
    env.clear();
    env.key('keydown', 'Escape'); await env.advance(50);
    for (let i = 0; i < 5; i++) assert.strictEqual(env.posts(i, 'stop').length >= 1, true, 'xe ' + i + ' thiếu STOP');
    await env.advance(1500);
    assert.strictEqual(env.requests.filter((r) => r.body && r.body.action === 'set' && r.body.throttle !== 0).length, 0,
      'sau STOP ALL không còn setpoint chuyển động');
    env.clear();
    env.fire('window', 'pagehide'); await env.advance(50);
    for (let i = 0; i < 5; i++) {
      const s = env.posts(i, 'stop');
      assert.ok(s.length >= 1 && s[0].keepalive, 'thoát trang phải gửi STOP keepalive cho xe ' + i);
    }
  });

  // 9. Keyboard and mouse selection across all 16 pairs (1-9, 0, Shift+1..6, Tab, [, ], row click, Next button).
  await scenario('Selection: keyboard switching and mouse clicks cover all 16 pairs', async () => {
    const env = makeEnv({ n: 16 });
    await env.advance(300);
    for (let d = 1; d <= 9; d++) {
      const id = 'veh_' + String(d).padStart(2, '0');
      env.key('keydown', 'Digit' + d);
      assert.ok(env.element('sel-name').textContent.includes(id), 'immediate HUD for ' + id);
      await env.advance(150);
      assert.ok(env.element('sel-name').textContent.includes(id), 'settled HUD for ' + id);
    }
    env.key('keydown', 'Digit0');
    assert.ok(env.element('sel-name').textContent.includes('veh_10'), env.element('sel-name').textContent);
    await env.advance(150);
    assert.ok(env.element('sel-name').textContent.includes('veh_10'), env.element('sel-name').textContent);
    for (let d = 1; d <= 6; d++) {
      const id = 'veh_' + (10 + d);
      env.key('keydown', 'Digit' + d, { shiftKey: true });
      assert.ok(env.element('sel-name').textContent.includes(id), 'immediate HUD for ' + id);
      await env.advance(150);
      assert.ok(env.element('sel-name').textContent.includes(id), 'settled HUD for ' + id);
    }
    env.key('keydown', 'BracketRight');
    assert.ok(env.element('sel-name').textContent.includes('veh_01'), env.element('sel-name').textContent);
    env.key('keydown', 'BracketLeft');
    assert.ok(env.element('sel-name').textContent.includes('veh_16'), env.element('sel-name').textContent);
    env.key('keydown', 'Tab');
    assert.ok(env.element('sel-name').textContent.includes('veh_01'), env.element('sel-name').textContent);
    env.key('keydown', 'Tab', { shiftKey: true });
    assert.ok(env.element('sel-name').textContent.includes('veh_16'), env.element('sel-name').textContent);
    // Click each of the 16 vehicles directly on the overview map canvas (#view).
    env.key('keydown', 'KeyV'); // switch to overview
    for (let i = 0; i < 16; i++) {
      const x = 48 + 8 * (i % 4), y = 33 + 8 * Math.floor(i / 4);
      env.sse[i].onmessage({ data: JSON.stringify({ x, y, th: 0, v: 0, st_pct: 0, th_pct: 0 }) });
    }
    env.stepFrame(60); // converge render positions and overview camera (scale=6.333, cam=(60,45))
    const scale = Math.max(2, Math.min((800 - 30) / 120, (600 - 30) / 90));
    for (let i = 0; i < 16; i++) {
      const id = 'veh_' + String(i + 1).padStart(2, '0');
      const vx = 48 + 8 * (i % 4), vy = 33 + 8 * Math.floor(i / 4);
      const px = 400 + (vx - 60) * scale;
      const py = 300 - (vy - 45) * scale;
      env.clickCanvas(px, py);
      assert.ok(env.element('sel-name').textContent.includes(id), 'map click HUD for ' + id);
    }
    env.element('b-next').handlers.click({ currentTarget: env.element('b-next') });
    assert.ok(env.element('sel-name').textContent.includes('veh_01'), env.element('sel-name').textContent);
  });

  // 10. Random AUTO: bounded, independent per vehicle, periodic target change, reproducible seed, no injection into MANUAL.
  await scenario('Random AUTO: bounded independent targets, periodic change, reproducible seed', async () => {
    const runSeeded = async () => {
      const env = makeEnv({ n: 4, seed: 12345 });
      await env.advance(300);
      for (let i = 0; i < 4; i++) { env.ctl[i].op = 'armed_wait_input'; env.ctl[i].epoch += 1; }
      await env.advance(300);
      env.key('keydown', 'KeyP');
      await env.advance(3200);
      return env;
    };
    const e1 = await runSeeded();
    const e2 = await runSeeded();
    assert.strictEqual(e1.posts(0, 'set').length, 0, 'selected MANUAL vehicle must not receive AUTO commands');
    for (const idx of [1, 2, 3]) {
      const p1 = e1.posts(idx, 'set').filter((r) => r.body.source === 'auto');
      const p2 = e2.posts(idx, 'set').filter((r) => r.body.source === 'auto');
      assert.ok(p1.length >= 10, 'vehicle ' + idx + ' should receive AUTO commands');
      assert.ok(p1.every((r) => r.body.throttle >= -100 && r.body.throttle <= 100 &&
                                r.body.steering >= -100 && r.body.steering <= 100), 'bounded axes');
      assert.deepStrictEqual(p1.map((r) => [r.body.throttle, r.body.steering]),
                             p2.map((r) => [r.body.throttle, r.body.steering]), 'reproducible seeded sequence');
      const uniq = new Set(p1.map((r) => r.body.throttle + ',' + r.body.steering));
      assert.ok(uniq.size >= 2, 'periodic target changes expected for vehicle ' + idx);
    }
    const seq1 = e1.posts(1, 'set').filter((r) => r.body.source === 'auto').map((r) => [r.body.throttle, r.body.steering]);
    const seq2 = e1.posts(2, 'set').filter((r) => r.body.source === 'auto').map((r) => [r.body.throttle, r.body.steering]);
    assert.notDeepStrictEqual(seq1, seq2, 'different vehicles must have independent random streams');
  });

  // 11. Selecting a vehicle running AUTO sends STOP to revoke AUTO authority.
  await scenario('Selection transfer: selecting an AUTO vehicle sends STOP to revoke AUTO', async () => {
    const env = makeEnv({ n: 3, seed: 99 });
    await env.advance(300);
    env.ctl[1].op = 'armed_wait_input'; env.ctl[1].epoch += 1;
    await env.advance(300);
    env.key('keydown', 'KeyP');
    await env.advance(300);
    assert.ok(env.posts(1, 'set').some((r) => r.body.source === 'auto'));
    env.clear();
    env.key('keydown', 'Digit2');
    await env.advance(150);
    assert.ok(env.posts(1, 'stop').length >= 1, 'switching onto AUTO vehicle must STOP to revoke AUTO');
    assert.strictEqual(env.posts(1, 'unstop').length, 0, 'selection must never auto-arm');
  });

  // 12. Honest SAFE labeling: stopped without reported vehicle_status or with stop_pending is STOPPED, not SAFE.
  await scenario('Honest SAFE: requires actual reported vehicle_status control_mode===0 and !stop_pending', async () => {
    const env = makeEnv({ n: 1 });
    await env.advance(300);
    assert.ok(env.element('sel-state').textContent.includes('STOPPED'),
              'without vehicle_status, stopped must not claim SAFE: ' + env.element('sel-state').textContent);
    env.ctl[0].stop_pending = true;
    env.ctl[0].vehicle_status = { valid: true, control_mode: 0, reason: 4, age_ms: 10 };
    await env.advance(250);
    assert.ok(env.element('sel-state').textContent.includes('STOPPED'),
              'with stop_pending===true, must remain STOPPED: ' + env.element('sel-state').textContent);
    env.ctl[0].stop_pending = false;
    await env.advance(250);
    assert.ok(env.element('sel-state').textContent.includes('SAFE'),
              'with vehicle_status control_mode===0 and !stop_pending, state should show SAFE: ' + env.element('sel-state').textContent);
  });

  // 13. F02: late HTTP responses (/api/drive and /api/status) after STOP cannot overwrite state or roll back epoch.
  await scenario('F02: late drive/status responses after STOP cannot revive state or roll back epoch', async () => {
    let hangStatus = false;
    const env = makeEnv({
      n: 1,
      respond: (req) => {
        if (req.url.endsWith('/api/drive') && req.body && req.body.action === 'set') return 'hang';
        if (req.url.endsWith('/api/status') && hangStatus) return 'hang';
        return undefined;
      },
    });
    await env.advance(300);
    env.ctl[0].op = 'armed_wait_input'; env.ctl[0].epoch = 11;
    await env.advance(250);
    env.key('keydown', 'KeyW'); await env.advance(50);
    hangStatus = true;
    await env.advance(200);
    const hungSet = env.posts(0, 'set').filter((r) => r.hang);
    const hungStat = env.requests.filter((r) => r.url.endsWith('/api/status') && r.hang);
    assert.ok(hungSet.length >= 1 && hungStat.length >= 1);
    env.key('keydown', 'Space'); await env.advance(30);
    assert.ok(env.element('sel-state').textContent.includes('STOPPED'), env.element('sel-state').textContent);
    hangStatus = false;
    for (const r of hungSet) env.settle(r, { status: 200, body: { ok: true, epoch: 999 } });
    for (const r of hungStat) {
      env.settle(r, { status: 200, body: { conn: 'authenticated', peer: 'online', op: 'publishing', epoch: 11,
                                            idle_ms: 2000, source: 'manual', stop_pending: false,
                                            vehicle_status: { valid: true, control_mode: 1, reason: 3, age_ms: 5 },
                                            telemetry: { valid: false } } });
    }
    await env.advance(50);
    assert.ok(env.element('sel-state').textContent.includes('STOPPED'),
              'late pre-STOP responses must not overwrite STOPPED: ' + env.element('sel-state').textContent);
    env.clear();
    env.key('keydown', 'KeyU'); await env.advance(50);
    const un = env.posts(0, 'unstop');
    assert.strictEqual(un.length, 1);
    assert.strictEqual(un[0].body.epoch, 12, 'epoch must remain 12, not rolled back to 11 or 999');
  });

  // 14. F02: selection transfer cancels pending/armed departing vehicle and prevents AUTO hijack.
  await scenario('F02: transfer fences departing armed vehicle and prevents AUTO hijack', async () => {
    const env = makeEnv({ n: 2, seed: 7 });
    await env.advance(300);
    env.ctl[0].op = 'armed_wait_input'; env.ctl[0].epoch += 1;
    await env.advance(250);
    env.clear();
    env.key('keydown', 'Digit2'); await env.advance(150);
    assert.ok(env.posts(0, 'stop').length >= 1, 'departing armed vehicle must be STOP-fenced');
    env.clear();
    env.key('keydown', 'KeyP'); await env.advance(500);
    assert.strictEqual(env.posts(0, 'set').length, 0, 'STOP-fenced departing vehicle must not start AUTO');
  });

  // 15. F02: offline poll failure (503) and reported BACKEND_FAULT (reason=6) inhibit control and update HUD.
  await scenario('F02: poll failure and BACKEND_FAULT inhibit control and report honestly', async () => {
    let failStatus = false;
    const env = makeEnv({
      n: 1,
      respond: (req) => (req.url.endsWith('/api/status') && failStatus) ? { status: 503, body: {} } : undefined,
    });
    await env.advance(300);
    env.ctl[0].op = 'armed_wait_input'; env.ctl[0].epoch += 1;
    await env.advance(250);
    env.key('keydown', 'KeyW'); await env.advance(150);
    assert.ok(env.posts(0, 'set').some((r) => r.body.throttle === 50));
    env.clear();
    failStatus = true;
    await env.advance(300);
    assert.ok(env.element('sel-state').textContent.includes('CONTROLLER OFFLINE'), env.element('sel-state').textContent);
    env.clear();
    await env.advance(400);
    assert.strictEqual(env.posts(0, 'set').filter((r) => r.body.throttle !== 0).length, 0,
      'heartbeat must stop after controller poll failure');

    failStatus = false;
    env.ctl[0].op = 'stopped'; env.ctl[0].vehicle_status = { valid: true, control_mode: 0, reason: 6, age_ms: 5 };
    await env.advance(250);
    assert.ok(env.element('sel-state').textContent.includes('FAULT'), env.element('sel-state').textContent);
    env.clear();
    env.key('keydown', 'KeyW'); await env.advance(200);
    assert.strictEqual(env.posts(0, 'set').filter((r) => r.body.throttle !== 0).length, 0,
      'reported BACKEND_FAULT must inhibit manual motion');
  });

  // 16. F02/FINAL-01-R1: Transfer blocks destination UNSTOP while departing STOP is pending.
  await scenario(
    'Transfer blocks destination UNSTOP while departing STOP is pending',
    async () => {
      const env = makeEnv({
        n: 2,
        respond: req =>
          req.vehicle === 0 &&
          req.body?.action === 'stop'
            ? 'hang'
            : undefined
      });

      await env.advance(300);

      env.ctl[0].op = 'armed_wait_input';
      env.ctl[0].epoch++;

      await env.advance(250);

      env.key('keydown', 'KeyW');
      await env.advance(50);

      env.clear();

      env.key('keydown', 'Digit2');
      await env.advance(20);

      assert.ok(
        env.posts(0, 'stop')
          .some(r => r.hang && !r.done)
      );

      env.key('keydown', 'KeyU');
      await env.advance(50);

      assert.strictEqual(
        env.posts(1, 'unstop').length,
        0,
        'destination UNSTOP must remain blocked while departure STOP is pending'
      );
    }
  );

  // 17. F02/FINAL-01-R1: pending stop_pending drain blocks destination UNSTOP, never replays blocked U, and separates local STOP from remote SAFE.
  await scenario(
    'Transfer waits for stop_pending drain, does not replay blocked UNSTOP, and allows fresh UNSTOP',
    async () => {
      const env = makeEnv({
        n: 2,
        respond: (req, c) => {
          if (req.vehicle === 0 && req.body?.action === 'stop') {
            c[0].op = 'stopped';
            c[0].source = 'none';
            c[0].epoch++;
            c[0].stop_pending = true;
            return { status: 200, body: { ok: true, result: 'stopped', epoch: c[0].epoch } };
          }
          return undefined;
        }
      });

      await env.advance(300);
      env.ctl[0].op = 'armed_wait_input';
      env.ctl[0].epoch++;
      await env.advance(250);

      env.clear();
      env.key('keydown', 'Digit2');
      await env.advance(100);

      // POST /api/drive {action:'stop'} returned 200 OK, but GET /api/status still has stop_pending: true.
      assert.strictEqual(env.posts(0, 'stop').length, 1);
      env.key('keydown', 'KeyU');
      await env.advance(50);
      assert.strictEqual(env.posts(1, 'unstop').length, 0,
        'destination UNSTOP must stay blocked while departing stop_pending is true');

      // Drain local STOP TX (without remote Vehicle SAFE: vehicle_status.valid remains false).
      env.ctl[0].stop_pending = false;
      await env.advance(100);

      assert.strictEqual(env.posts(1, 'unstop').length, 0,
        'previously blocked UNSTOP must never be replayed automatically after transfer completes');
      assert.strictEqual(env.window.__vctlDiag.describe(0).text, 'STOPPED',
        'local STOP drain must show STOPPED, not SAFE, when vehicle_status is absent');

      // Deliberate fresh UNSTOP now succeeds on destination.
      env.key('keydown', 'KeyU');
      await env.advance(50);
      const un = env.posts(1, 'unstop');
      assert.strictEqual(un.length, 1, 'fresh UNSTOP after local STOP confirmation must succeed');
      assert.strictEqual(un[0].body.epoch, env.ctl[1].epoch - 1 + 0); // epoch was incremented in defaultRespond
    }
  );

  // 18. F02/FINAL-01-R1: departing STOP HTTP failure and timeout leave destination disarmed.
  await scenario(
    'Transfer failure (HTTP 500 or timeout) leaves destination disarmed',
    async () => {
      // Subcase A: HTTP 500 on departing STOP.
      const envErr = makeEnv({
        n: 2,
        respond: (req) => (req.vehicle === 0 && req.body?.action === 'stop')
          ? { status: 500, body: { ok: false, error: 'internal' } }
          : undefined
      });
      await envErr.advance(300);
      envErr.ctl[0].op = 'armed_wait_input';
      envErr.ctl[0].epoch++;
      await envErr.advance(250);
      envErr.clear();
      envErr.key('keydown', 'Digit2');
      await envErr.advance(100);
      envErr.key('keydown', 'KeyU');
      envErr.key('keydown', 'KeyW');
      await envErr.advance(100);
      assert.strictEqual(envErr.posts(1, 'unstop').length, 0,
        'destination UNSTOP must remain blocked after departing STOP HTTP 500');
      assert.strictEqual(envErr.posts(1, 'set').filter((r) => r.body.throttle !== 0).length, 0);

      // Subcase B: departing STOP hangs past 1000 ms transfer timeout.
      const envTo = makeEnv({
        n: 2,
        respond: (req) => (req.vehicle === 0 && req.body?.action === 'stop') ? 'hang' : undefined
      });
      await envTo.advance(300);
      envTo.ctl[0].op = 'armed_wait_input';
      envTo.ctl[0].epoch++;
      await envTo.advance(250);
      envTo.clear();
      envTo.key('keydown', 'Digit2');
      await envTo.advance(1200);
      envTo.key('keydown', 'KeyU');
      await envTo.advance(50);
      assert.strictEqual(envTo.posts(1, 'unstop').length, 0,
        'destination UNSTOP must remain blocked after transfer timeout');
      // Even if the hung STOP resolves late after timeout, failed transfer must not silently unlock.
      for (const r of envTo.posts(0, 'stop').filter((x) => x.hang && !x.done)) {
        envTo.ctl[0].op = 'stopped';
        envTo.ctl[0].epoch++;
        envTo.settle(r, { status: 200, body: { ok: true, result: 'stopped', epoch: envTo.ctl[0].epoch } });
      }
      await envTo.advance(50);
      envTo.key('keydown', 'KeyU');
      await envTo.advance(50);
      assert.strictEqual(envTo.posts(1, 'unstop').length, 0,
        'late STOP response after timeout must not unlock failed transfer');
    }
  );

  // 19. F02/FINAL-01-R1: rapid repeated selection ignores outdated async completion and coalesced STOP waits for real result.
  await scenario(
    'Rapid repeated selection and coalesced STOP cannot prematurely unlock destination',
    async () => {
      // Subcase A: rapid 0 -> 1 -> 2 with hung STOPs on veh_01 and veh_03.
      const env = makeEnv({
        n: 3,
        respond: (req) => ((req.vehicle === 0 || req.vehicle === 2) && req.body?.action === 'stop')
          ? 'hang'
          : undefined
      });
      await env.advance(300);
      env.ctl[0].op = 'armed_wait_input'; env.ctl[0].epoch++;
      env.ctl[2].op = 'armed_wait_input'; env.ctl[2].epoch++;
      await env.advance(250);
      env.clear();

      env.key('keydown', 'Digit2'); // Transfer #1: fences veh_01
      await env.advance(20);
      env.key('keydown', 'Digit3'); // Transfer #2: fences veh_03 and carries over veh_01
      await env.advance(20);

      // Settle veh_01's STOP while veh_03's STOP is still hanging.
      for (const r of env.posts(0, 'stop').filter((x) => x.hang && !x.done)) {
        env.ctl[0].op = 'stopped'; env.ctl[0].epoch++;
        env.settle(r, { status: 200, body: { ok: true, result: 'stopped', epoch: env.ctl[0].epoch } });
      }
      await env.advance(40);
      env.key('keydown', 'KeyU');
      await env.advance(40);
      assert.strictEqual(env.posts(2, 'unstop').length, 0,
        'outdated transfer completion must not unlock current destination while veh_03 STOP is pending');

      // Now settle veh_03's STOP; blocked U must not replay, fresh U succeeds.
      for (const r of env.posts(2, 'stop').filter((x) => x.hang && !x.done)) {
        env.ctl[2].op = 'stopped'; env.ctl[2].epoch++;
        env.settle(r, { status: 200, body: { ok: true, result: 'stopped', epoch: env.ctl[2].epoch } });
      }
      await env.advance(80);
      assert.strictEqual(env.posts(2, 'unstop').length, 0, 'blocked UNSTOP must not replay');
      env.key('keydown', 'KeyU');
      await env.advance(50);
      assert.strictEqual(env.posts(2, 'unstop').length, 1, 'fresh UNSTOP after both STOPs confirm must succeed');

      // Subcase B: coalesced STOP (Space hangs -> Digit2 coalesces a second STOP).
      const envCoal = makeEnv({
        n: 2,
        respond: (req) => (req.vehicle === 0 && req.body?.action === 'stop') ? 'hang' : undefined
      });
      await envCoal.advance(300);
      envCoal.ctl[0].op = 'armed_wait_input'; envCoal.ctl[0].epoch++;
      await envCoal.advance(250);
      envCoal.clear();

      envCoal.key('keydown', 'Space');
      await envCoal.advance(20);
      envCoal.key('keydown', 'Digit2');
      await envCoal.advance(20);

      // Settle only the first STOP; the coalesced second STOP is now in flight and still hanging.
      const firstStop = envCoal.posts(0, 'stop').find((x) => x.hang && !x.done);
      assert.ok(firstStop);
      envCoal.ctl[0].op = 'stopped'; envCoal.ctl[0].epoch++;
      envCoal.settle(firstStop, { status: 200, body: { ok: true, result: 'stopped', epoch: envCoal.ctl[0].epoch } });
      await envCoal.advance(30);

      envCoal.key('keydown', 'KeyU');
      await envCoal.advance(30);
      assert.strictEqual(envCoal.posts(1, 'unstop').length, 0,
        'coalesced STOP must not be treated as confirmed success while coalesced request is pending');

      const secondStop = envCoal.posts(0, 'stop').find((x) => x.hang && !x.done);
      assert.ok(secondStop);
      envCoal.ctl[0].epoch++;
      envCoal.settle(secondStop, { status: 200, body: { ok: true, result: 'stopped', epoch: envCoal.ctl[0].epoch } });
      await envCoal.advance(80);
      assert.strictEqual(envCoal.posts(1, 'unstop').length, 0, 'blocked UNSTOP must not replay');
      envCoal.key('keydown', 'KeyU');
      await envCoal.advance(50);
      assert.strictEqual(envCoal.posts(1, 'unstop').length, 1, 'fresh UNSTOP after coalesced STOP completes must succeed');
    }
  );

  // 20. F02/FINAL-01-R1: unrelated healthy AUTO vehicle continues uninterrupted during pending and failed transfer.
  await scenario(
    'Unrelated healthy AUTO pair continues uninterrupted during pending and failed transfer',
    async () => {
      const env = makeEnv({
        n: 3,
        seed: 42,
        respond: (req) => (req.vehicle === 0 && req.body?.action === 'stop') ? 'hang' : undefined
      });
      await env.advance(300);
      env.ctl[0].op = 'armed_wait_input'; env.ctl[0].epoch++;
      env.ctl[2].op = 'armed_wait_input'; env.ctl[2].epoch++;
      await env.advance(250);
      env.key('keydown', 'KeyP');
      await env.advance(250);
      assert.ok(env.posts(2, 'set').some((r) => r.body.source === 'auto'));

      env.clear();
      env.key('keydown', 'Digit2'); // Pending transfer on 0 -> 1
      await env.advance(300);
      env.key('keydown', 'KeyU');
      await env.advance(50);
      assert.strictEqual(env.posts(1, 'unstop').length, 0, 'destination UNSTOP blocked while pending');
      assert.strictEqual(env.posts(2, 'stop').length, 0, 'unrelated AUTO pair must not receive STOP');
      assert.ok(env.posts(2, 'set').filter((r) => r.body.source === 'auto').length >= 2,
        'unrelated AUTO pair must keep receiving commands during pending transfer');

      env.clear();
      await env.advance(1000); // Transfer times out and fails
      env.key('keydown', 'KeyU');
      await env.advance(50);
      assert.strictEqual(env.posts(1, 'unstop').length, 0, 'destination UNSTOP blocked after failed transfer');
      assert.strictEqual(env.posts(2, 'stop').length, 0, 'unrelated AUTO pair must not receive STOP on failed transfer');
      assert.ok(env.posts(2, 'set').filter((r) => r.body.source === 'auto').length >= 5,
        'unrelated AUTO pair must keep receiving commands after failed transfer');
    }
  );

  // 21. FINAL-DEMO-UI: Throttle levels (25/50/75/100%), keyboard & buttons, Shift boost, live update.
  await scenario('FINAL-DEMO-UI: throttle levels 25/50/75/100%, +/- buttons & keys, Shift 100% boost', async () => {
    const env = makeEnv({ n: 1 });
    await env.advance(300);
    assert.strictEqual(env.window.__vctlDiag.throttleLevel(), 50);
    assert.strictEqual(env.element('thr-set-val').textContent, '50%');

    env.ctl[0].op = 'armed_wait_input'; env.ctl[0].epoch++;
    await env.advance(250);

    // Decrease to 25% and clamp at 25%
    env.key('keydown', 'Minus');
    assert.strictEqual(env.window.__vctlDiag.throttleLevel(), 25);
    env.key('keydown', 'NumpadSubtract');
    assert.strictEqual(env.window.__vctlDiag.throttleLevel(), 25);

    // Drive forward at 25%
    env.key('keydown', 'KeyW'); await env.advance(100);
    assert.ok(env.posts(0, 'set').some((r) => r.body.throttle === 25 && r.body.steering === 0));

    // Increase via Equal, NumpadAdd, and button to 50 -> 75 -> 100 (clamp at 100)
    env.clear();
    env.key('keydown', 'Equal'); await env.advance(100);
    assert.strictEqual(env.window.__vctlDiag.throttleLevel(), 50);
    assert.ok(env.posts(0, 'set').some((r) => r.body.throttle === 50));

    env.clear();
    env.key('keydown', 'NumpadAdd'); await env.advance(100);
    assert.strictEqual(env.window.__vctlDiag.throttleLevel(), 75);
    assert.ok(env.posts(0, 'set').some((r) => r.body.throttle === 75));

    env.clear();
    env.element('b-thr-inc').handlers.click({ currentTarget: env.element('b-thr-inc') });
    await env.advance(100);
    assert.strictEqual(env.window.__vctlDiag.throttleLevel(), 100);
    assert.ok(env.posts(0, 'set').some((r) => r.body.throttle === 100));

    // Button decrease back to 75 -> 50
    env.element('b-thr-dec').handlers.click({ currentTarget: env.element('b-thr-dec') });
    assert.strictEqual(env.window.__vctlDiag.throttleLevel(), 75);
    env.element('b-thr-dec').handlers.click({ currentTarget: env.element('b-thr-dec') });
    assert.strictEqual(env.window.__vctlDiag.throttleLevel(), 50);

    // Shift temporary boost to 100% while driving, then restore to 50% on release
    env.clear();
    env.key('keydown', 'ShiftLeft'); await env.advance(100);
    assert.strictEqual(env.element('thr-set-val').textContent, '100% BOOST');
    assert.ok(env.posts(0, 'set').some((r) => r.body.throttle === 100));
    env.clear();
    env.key('keyup', 'ShiftLeft'); await env.advance(100);
    assert.strictEqual(env.window.__vctlDiag.throttleLevel(), 50);
    assert.strictEqual(env.element('thr-set-val').textContent, '50%');
    assert.ok(env.posts(0, 'set').some((r) => r.body.throttle === 50));

    // Reverse and steering
    env.key('keyup', 'KeyW');
    env.clear();
    env.key('keydown', 'KeyS'); env.key('keydown', 'KeyA'); await env.advance(100);
    assert.ok(env.posts(0, 'set').some((r) => r.body.throttle === -50 && r.body.steering === 75));
  });

  // 22. FINAL-DEMO-UI: Changing throttle alone never starts motion or issues UNSTOP; requested vs actual distinct.
  await scenario('FINAL-DEMO-UI: throttle adjustment alone never moves or UNSTOPs; requested vs actual distinct', async () => {
    const env = makeEnv({ n: 1 });
    await env.advance(300);
    env.key('keydown', 'Equal');
    env.key('keydown', 'NumpadAdd');
    env.element('b-thr-dec').handlers.click({ currentTarget: env.element('b-thr-dec') });
    env.key('keydown', 'ShiftLeft');
    await env.advance(300);
    assert.strictEqual(env.posts(0, 'unstop').length, 0, 'throttle adjust while stopped must not UNSTOP');
    assert.strictEqual(env.posts(0, 'set').length, 0, 'throttle adjust while stopped must not send set');
    env.key('keyup', 'ShiftLeft');

    // Also when ARMED (no W/S held): adjusting throttle must not send set.
    env.ctl[0].op = 'armed_wait_input'; env.ctl[0].epoch++;
    await env.advance(250);
    env.clear();
    env.key('keydown', 'Equal');
    env.key('keydown', 'ShiftLeft');
    await env.advance(300);
    assert.strictEqual(env.posts(0, 'set').length, 0, 'throttle adjust while armed without W/S must not start motion');
    assert.strictEqual(env.element('thr-set-val').textContent, '100% BOOST');
    assert.strictEqual(env.element('n-v').textContent, '0.00');
    assert.strictEqual(env.element('n-th').textContent, '0%');
  });

  // 23. FINAL-DEMO-UI: Opt-in demo=1 one-time 16-vehicle startup & no rearm on browser reload.
  await scenario('FINAL-DEMO-UI: demo=1 one-time 16-pair startup (veh_01 MANUAL, 15 AUTO) & no rearm on reload', async () => {
    const storage = new Map();
    const env = makeEnv({
      n: 16, demo: true, seed: 2026, storage,
      respond: (req, c) => {
        if (req.url.endsWith('/api/drive') && req.body?.action === 'unstop') {
          const v = c[req.vehicle];
          if (req.body.epoch !== v.epoch) return { status: 409, body: { ok: false, error: 'stale_epoch', epoch: v.epoch } };
          v.op = 'armed_wait_input';
          v.epoch++;
          return { status: 202, body: { ok: true, result: 'unstop_sent', epoch: v.epoch } };
        }
        return undefined;
      },
    });
    await env.advance(450);

    // veh_01 is selected MANUAL (armed, ZERO forward motion injected)
    assert.strictEqual(env.window.__vctlDiag.selected(), 0);
    assert.strictEqual(env.posts(0, 'unstop').length, 1);
    assert.strictEqual(env.posts(0, 'set').length, 0, 'selected MANUAL veh_01 must have zero motion injected');

    // veh_02..veh_16 armed and running bounded AUTO
    for (let i = 1; i < 16; i++) {
      assert.strictEqual(env.posts(i, 'unstop').length, 1, 'veh_' + (i + 1) + ' should receive 1 startup unstop');
      const autos = env.posts(i, 'set').filter((r) => r.body.source === 'auto');
      assert.ok(autos.length >= 1, 'veh_' + (i + 1) + ' should enter AUTO');
      assert.ok(autos.every((r) => r.body.throttle >= -100 && r.body.throttle <= 100 &&
                                   r.body.steering >= -100 && r.body.steering <= 100));
    }

    // Simulated browser refresh/reload with same demo_session and storage: must NOT rearm stopped fleet.
    const envReload = makeEnv({ n: 16, demo: true, seed: 2026, storage });
    await envReload.advance(800);
    assert.strictEqual(envReload.requests.filter((r) => r.body && r.body.action === 'unstop').length, 0,
      'browser reload with same demo_session must not rearm stopped fleet');
  });

  // 24. FINAL-DEMO-UI: Demo automatic transfer (Tab wrap 16->1, Shift+Tab 1->16, map click) with STOP fence & AUTO handoff.
  await scenario('FINAL-DEMO-UI: demo automatic transfer enforces local STOP fence, swaps MANUAL/AUTO, keeps others', async () => {
    const env = makeEnv({
      n: 4, demo: true, seed: 77,
      respond: (req, c) => {
        if (req.url.endsWith('/api/drive') && req.body?.action === 'unstop') {
          const v = c[req.vehicle];
          v.op = 'armed_wait_input'; v.epoch++;
          return { status: 202, body: { ok: true, result: 'unstop_sent', epoch: v.epoch } };
        }
        return undefined;
      },
    });
    await env.advance(500);
    assert.strictEqual(env.window.__vctlDiag.selected(), 0);
    assert.strictEqual(env.ctl[0].op, 'armed_wait_input');
    assert.strictEqual(env.ctl[1].source, 'auto');
    assert.strictEqual(env.ctl[2].source, 'auto');
    assert.strictEqual(env.ctl[3].source, 'auto');

    // Hold W on veh_01, then press Tab -> transfer 0 -> 1
    env.key('keydown', 'KeyW');
    await env.advance(100);
    env.clear();
    env.key('keydown', 'Tab');
    await env.advance(450);

    // Local STOP was sent to both affected vehicles (0 and 1) before post-transfer unstop, and NOT to 2 or 3
    assert.ok(env.posts(0, 'stop').length >= 1, 'departing vehicle 0 must be locally stopped');
    assert.ok(env.posts(1, 'stop').length >= 1, 'destination vehicle 1 must be locally stopped');
    assert.strictEqual(env.posts(2, 'stop').length, 0, 'unrelated AUTO vehicle 2 must not be stopped');
    assert.strictEqual(env.posts(3, 'stop').length, 0, 'unrelated AUTO vehicle 3 must not be stopped');

    // After transfer: vehicle 0 became AUTO, vehicle 1 became MANUAL (ready, held W still rejected!)
    assert.strictEqual(env.window.__vctlDiag.selected(), 1);
    assert.ok(env.posts(0, 'set').some((r) => r.body.source === 'auto'), 'previous MANUAL vehicle 0 must become AUTO');
    assert.strictEqual(env.posts(1, 'set').filter((r) => r.body.source === 'manual' && r.body.throttle !== 0).length, 0,
      'held W across transfer must not move newly selected vehicle 1');

    // Release W, press W fresh -> drives vehicle 1
    env.key('keyup', 'KeyW');
    env.key('keydown', 'KeyW');
    await env.advance(120);
    assert.ok(env.posts(1, 'set').some((r) => r.body.source === 'manual' && r.body.throttle === 50),
      'fresh key press after automatic demo transfer must drive vehicle 1');
    env.key('keyup', 'KeyW');

    // Wrap around: Shift+Tab from 1 -> 0, Shift+Tab from 0 -> 3 (wrapping 1 -> N), Tab from 3 -> 0 (wrapping N -> 1)
    env.key('keydown', 'Tab', { shiftKey: true }); await env.advance(450);
    assert.strictEqual(env.window.__vctlDiag.selected(), 0);
    env.key('keydown', 'Tab', { shiftKey: true }); await env.advance(450);
    assert.strictEqual(env.window.__vctlDiag.selected(), 3);
    env.key('keydown', 'Tab'); await env.advance(450);
    assert.strictEqual(env.window.__vctlDiag.selected(), 0);
  });

  // 25. FINAL-DEMO-UI: Demo failed/timed-out transfer leaves affected vehicles disarmed.
  await scenario('FINAL-DEMO-UI: demo failed transfer leaves affected vehicles disarmed', async () => {
    let failStop0 = false;
    const env = makeEnv({
      n: 3, demo: true, seed: 55,
      respond: (req, c) => {
        if (req.url.endsWith('/api/drive') && req.body?.action === 'stop' && req.vehicle === 0 && failStop0) {
          return { status: 500, body: { ok: false, error: 'internal' } };
        }
        if (req.url.endsWith('/api/drive') && req.body?.action === 'unstop') {
          const v = c[req.vehicle];
          v.op = 'armed_wait_input'; v.epoch++;
          return { status: 202, body: { ok: true, result: 'unstop_sent', epoch: v.epoch } };
        }
        return undefined;
      },
    });
    await env.advance(500);
    failStop0 = true;
    env.clear();
    env.key('keydown', 'Tab');
    await env.advance(500);
    assert.strictEqual(env.window.__vctlDiag.transferState().status, 'failed');
    assert.strictEqual(env.posts(0, 'unstop').length, 0, 'failed transfer must not rearm vehicle 0');
    assert.strictEqual(env.posts(1, 'unstop').length, 0, 'failed transfer must not rearm vehicle 1');
    assert.ok(env.posts(2, 'set').some((r) => r.body.source === 'auto'), 'unrelated vehicle 2 AUTO continues');
  });

  // 26. FINAL-DEMO-UI: Demo STOP and STOP ALL override automation and prevent silent rearm.
  await scenario('FINAL-DEMO-UI: demo STOP and STOP ALL override automation and block silent rearm', async () => {
    const env = makeEnv({
      n: 3, demo: true, seed: 88,
      respond: (req, c) => {
        if (req.url.endsWith('/api/drive') && req.body?.action === 'unstop') {
          const v = c[req.vehicle];
          v.op = 'armed_wait_input'; v.epoch++;
          return { status: 202, body: { ok: true, result: 'unstop_sent', epoch: v.epoch } };
        }
        return undefined;
      },
    });
    await env.advance(500);

    // Space stops only selected veh_01; switching away and back must NOT silently rearm it
    env.clear();
    env.key('keydown', 'Space');
    await env.advance(100);
    assert.strictEqual(env.ctl[0].op, 'stopped');
    assert.ok(env.posts(1, 'set').some((r) => r.body.source === 'auto'), 'AUTO on veh_02 continues');

    env.clear();
    env.key('keydown', 'Tab'); // 0 -> 1
    await env.advance(450);
    assert.strictEqual(env.posts(0, 'unstop').length, 0, 'user-stopped veh_01 must not silently become AUTO');

    env.clear();
    env.key('keydown', 'Tab', { shiftKey: true }); // 1 -> 0
    await env.advance(450);
    assert.strictEqual(env.posts(0, 'unstop').length, 0, 'user-stopped veh_01 must not silently rearm on switch back');

    // Deliberate U recovers veh_01
    env.key('keydown', 'KeyU'); await env.advance(100);
    assert.strictEqual(env.posts(0, 'unstop').length, 1, 'deliberate U recovers veh_01');

    // Escape (STOP ALL) halts demo automation across all pairs
    env.clear();
    env.key('keydown', 'Escape');
    await env.advance(1200);
    for (let i = 0; i < 3; i++) assert.strictEqual(env.ctl[i].op, 'stopped');
    assert.strictEqual(env.requests.filter((r) => r.body && r.body.action === 'unstop').length, 0);
    env.key('keydown', 'Tab');
    await env.advance(450);
    assert.strictEqual(env.requests.filter((r) => r.body && r.body.action === 'unstop').length, 0,
      'after STOP ALL, Tab must not rearm any vehicle');
  });

  // 27. FINAL-DEMO-UI: Faulted, offline-reconnected, and idle-expired vehicles never silently rearm in demo mode.
  await scenario('FINAL-DEMO-UI: faulted, offline/online, and idle-expired vehicles never silently rearm', async () => {
    const env = makeEnv({
      n: 3, demo: true, seed: 91,
      respond: (req, c) => {
        if (req.url.endsWith('/api/drive') && req.body?.action === 'unstop') {
          const v = c[req.vehicle];
          v.op = 'armed_wait_input'; v.epoch++;
          return { status: 202, body: { ok: true, result: 'unstop_sent', epoch: v.epoch } };
        }
        return undefined;
      },
    });
    await env.advance(500);
    env.clear();

    // veh_02 faults (reason=6) then clears to stopped; veh_03 goes offline then online; veh_01 idle-expires to stopped
    env.ctl[1].op = 'stopped'; env.ctl[1].vehicle_status = { valid: true, control_mode: 0, reason: 6, age_ms: 5 };
    env.ctl[2].peer = 'offline'; env.ctl[2].op = 'stopped';
    env.ctl[0].op = 'stopped';
    await env.advance(400);
    env.ctl[1].vehicle_status = { valid: true, control_mode: 0, reason: 4, age_ms: 5 };
    env.ctl[2].peer = 'online';
    await env.advance(1000);
    assert.strictEqual(env.requests.filter((r) => r.body && r.body.action === 'unstop').length, 0,
      'fault/offline/idle recovery must not silently rearm');
  });

  // 28. FINAL-DEMO-UI: Presentation DOM structure & internal diagnostic logging.
  await scenario('FINAL-DEMO-UI: presentation layout removes clutter and preserves internal diagnostics', async () => {
    for (const removedId of ['id="rows"', 'id="list"', 'id="log"', 'class="hint"', 'id="b-patrol"']) {
      assert.ok(!header.includes(removedId), 'clutter element must be removed: ' + removedId);
    }
    for (const requiredId of ['id="view"', 'id="mini"', 'id="sel-name"', 'id="sel-role"', 'id="sel-state"',
                               'id="speed-gauge"', 'id="n-v"', 'id="wheel"', 'id="thr-set-val"',
                               'id="b-thr-dec"', 'id="b-thr-inc"', 'id="b-next"', 'id="b-cam"',
                               'id="b-unstop"', 'id="b-stop"', 'id="b-stopall"']) {
      assert.ok(header.includes(requiredId), 'required presentation element missing: ' + requiredId);
    }
    const env = makeEnv({ n: 2 });
    await env.advance(200);
    const logs = env.window.__vctlDiag.logs();
    assert.ok(Array.isArray(logs) && logs.length >= 1, 'internal diagnostic log buffer must remain active');
  });

  // --- Lightweight Physics2DModel JS mirror for closed-loop avoidance verification ---
  function wrapRad(r) { while (r > Math.PI) r -= 2 * Math.PI; while (r < -Math.PI) r += 2 * Math.PI; return r; }
  function overlap1D(a0, a1, b0, b1) { return !(a1 < b0 || b1 < a0); }
  function projPts(pts, ax, ay) {
    let mn = pts[0][0] * ax + pts[0][1] * ay, mx = mn;
    for (let i = 1; i < pts.length; i++) {
      const p = pts[i][0] * ax + pts[i][1] * ay;
      if (p < mn) mn = p; if (p > mx) mx = p;
    }
    return [mn, mx];
  }
  function checkCollision2D(cx, cy, th, cfg, obsList) {
    const hl = cfg.vl * 0.5, hw = cfg.vw * 0.5;
    const ch = Math.cos(th), sh = Math.sin(th);
    const car = [
      [cx + hl * ch - hw * sh, cy + hl * sh + hw * ch],
      [cx + hl * ch + hw * sh, cy + hl * sh - hw * ch],
      [cx - hl * ch + hw * sh, cy - hl * sh - hw * ch],
      [cx - hl * ch - hw * sh, cy - hl * sh + hw * ch],
    ];
    for (const [px, py] of car) {
      if (px < 0 || px > cfg.w || py < 0 || py > cfg.h) return true;
    }
    for (const o of obsList) {
      const oc = [[o.x0, o.y0], [o.x1, o.y0], [o.x1, o.y1], [o.x0, o.y1]];
      const [cx0, cx1] = projPts(car, 1, 0); if (!overlap1D(cx0, cx1, o.x0, o.x1)) continue;
      const [cy0, cy1] = projPts(car, 0, 1); if (!overlap1D(cy0, cy1, o.y0, o.y1)) continue;
      const [ca1, cb1] = projPts(car, ch, sh), [oa1, ob1] = projPts(oc, ch, sh);
      if (!overlap1D(ca1, cb1, oa1, ob1)) continue;
      const [ca2, cb2] = projPts(car, -sh, ch), [oa2, ob2] = projPts(oc, -sh, ch);
      if (!overlap1D(ca2, cb2, oa2, ob2)) continue;
      return true;
    }
    return false;
  }
  function stepPhysics2D(st, throttle, steering, dt, cfg, obsList) {
    if (st.fault) return st;
    const delta = (steering / 100) * (Math.PI / 6);
    const targetV = (throttle / 100) * (cfg.max_speed || 3.0);
    let v = st.v;
    if (Math.abs(targetV) < 1e-4) {
      v = v > 0 ? Math.max(0, v - 0.8 * dt) : Math.min(0, v + 0.8 * dt);
    } else {
      const d = targetV - v, step = 2.0 * dt;
      v = Math.abs(d) <= step ? targetV : v + (d > 0 ? step : -step);
    }
    const nth = wrapRad(st.th + (v / cfg.wb) * Math.tan(delta) * dt);
    const nx = st.x + v * Math.cos(st.th) * dt;
    const ny = st.y + v * Math.sin(st.th) * dt;
    if (checkCollision2D(nx, ny, nth, cfg, obsList)) {
      return Object.assign({}, st, { v: 0, fault: 1, th_pct: 0, st_pct: 0 });
    }
    return Object.assign({}, st, { x: nx, y: ny, th: nth, v, th_pct: throttle, st_pct: steering, fault: 0 });
  }

  // 29. FINAL-DEMO-POLISH (Task A): Directional heading indicator for MANUAL/AUTO, zoom levels, and reverse.
  await scenario('FINAL-DEMO-POLISH: heading arrow renders along actual heading at all zooms and while reversing', async () => {
    const env = makeEnv({ n: 2, autoPose: false });
    await env.advance(300);
    env.ctl[1].op = 'armed_wait_input'; env.ctl[1].epoch++;
    await env.advance(250);
    env.emitPose(0, { x: 60, y: 45, th: 0.75, v: -1.5, st_pct: 0, th_pct: -50 }); // MANUAL reversing
    env.emitPose(1, { x: 65, y: 45, th: -1.1, v: 1.2, st_pct: 20, th_pct: 40 });  // AUTO forward
    env.key('keydown', 'KeyP');
    await env.advance(150);

    // Follow zoom (scale -> 16)
    env.ctxCalls.length = 0;
    env.stepFrame(30);
    const followRotates = env.ctxCalls.filter((c) => c[0] === 'rotate').map((c) => c[1]);
    assert.ok(followRotates.some((r) => Math.abs(r - (-0.75)) < 0.05), 'MANUAL arrow must rotate by actual heading -0.75 even when v < 0');
    assert.ok(followRotates.some((r) => Math.abs(r - 1.1) < 0.05), 'AUTO arrow must rotate by actual heading 1.1');
    const arrowMoves = env.ctxCalls.filter((c) => c[0] === 'moveTo' && c[2] === 0 && c[1] > 0);
    assert.ok(arrowMoves.length >= 2, 'front directional arrow must be drawn in +X vehicle frame');

    // Overview zoom (scale ~ 6.33)
    env.key('keydown', 'KeyV');
    env.ctxCalls.length = 0;
    env.stepFrame(30);
    const ovRotates = env.ctxCalls.filter((c) => c[0] === 'rotate').map((c) => c[1]);
    assert.ok(ovRotates.some((r) => Math.abs(r - (-0.75)) < 0.05), 'heading arrow must remain rendered in Overview zoom');
    assert.ok(ovRotates.some((r) => Math.abs(r - 1.1) < 0.05), 'AUTO heading arrow must remain rendered in Overview zoom');
  });

  // 30. FINAL-DEMO-POLISH (Task B): Approaching each of the 4 arena boundaries avoids collision.
  await scenario('FINAL-DEMO-POLISH: AUTO avoids all 4 arena boundaries (E/W/N/S) without collision', async () => {
    const cfg = { w: 120, h: 90, vl: 1.2, vw: 0.6, wb: 0.85, max_speed: 3.0 };
    const cases = [
      { name: 'East', x: 113.0, y: 45.0, th: 0.0 },
      { name: 'West', x: 7.0, y: 45.0, th: Math.PI },
      { name: 'North', x: 60.0, y: 83.0, th: Math.PI * 0.5 },
      { name: 'South', x: 60.0, y: 7.0, th: -Math.PI * 0.5 },
    ];
    for (const c of cases) {
      const env = makeEnv({ n: 2, seed: 101, autoPose: false });
      await env.advance(300);
      env.ctl[1].op = 'armed_wait_input'; env.ctl[1].epoch++;
      await env.advance(250);
      let phys = { x: c.x, y: c.y, th: c.th, v: 1.8, fault: 0 };
      env.emitPose(1, phys);
      env.key('keydown', 'KeyP');
      let sawAvoid = false;
      for (let tick = 0; tick < 80; tick++) {
        await env.advance(100);
        const autoSets = env.posts(1, 'set').filter((r) => r.body.source === 'auto');
        const last = autoSets[autoSets.length - 1];
        assert.ok(last, c.name + ': expected AUTO set');
        if (env.window.__vctlDiag.vehicle(1).autoMode === 'avoid') sawAvoid = true;
        for (let s = 0; s < 2; s++) phys = stepPhysics2D(phys, last.body.throttle, last.body.steering, 0.05, cfg, []);
        assert.strictEqual(phys.fault, 0, c.name + ': must not collide with boundary');
        env.emitPose(1, phys);
      }
      assert.ok(sawAvoid, c.name + ': must enter avoid mode');
    }
  });

  // 31. FINAL-DEMO-POLISH (Task B): Corner avoidance, bounded reverse recovery, and boxed-in safety stop.
  await scenario('FINAL-DEMO-POLISH: corner avoidance, bounded reverse recovery, and boxed-in stop', async () => {
    const cfg = { w: 120, h: 90, vl: 1.2, vw: 0.6, wb: 0.85, max_speed: 3.0 };
    // Subcase A: approaching NE corner
    {
      const env = makeEnv({ n: 2, seed: 202, autoPose: false });
      await env.advance(300);
      env.ctl[1].op = 'armed_wait_input'; env.ctl[1].epoch++;
      await env.advance(250);
      let phys = { x: 113.5, y: 83.5, th: Math.PI * 0.25, v: 1.5, fault: 0 };
      env.emitPose(1, phys);
      env.key('keydown', 'KeyP');
      for (let tick = 0; tick < 90; tick++) {
        await env.advance(100);
        const autoSets = env.posts(1, 'set').filter((r) => r.body.source === 'auto');
        const last = autoSets[autoSets.length - 1];
        for (let s = 0; s < 2; s++) phys = stepPhysics2D(phys, last.body.throttle, last.body.steering, 0.05, cfg, []);
        assert.strictEqual(phys.fault, 0, 'NE corner approach must not collide');
        env.emitPose(1, phys);
      }
    }
    // Subcase B: deep in NE corner -> bounded reverse then forward escape
    {
      const env = makeEnv({ n: 2, seed: 203, autoPose: false });
      await env.advance(300);
      env.ctl[1].op = 'armed_wait_input'; env.ctl[1].epoch++;
      await env.advance(250);
      let phys = { x: 118.4, y: 88.4, th: Math.PI * 0.25, v: 0.2, fault: 0 };
      env.emitPose(1, phys);
      env.key('keydown', 'KeyP');
      let sawReverse = false;
      for (let tick = 0; tick < 90; tick++) {
        await env.advance(100);
        const autoSets = env.posts(1, 'set').filter((r) => r.body.source === 'auto');
        const last = autoSets[autoSets.length - 1];
        if (env.window.__vctlDiag.vehicle(1).autoMode === 'reverse' && last.body.throttle < 0) sawReverse = true;
        for (let s = 0; s < 2; s++) phys = stepPhysics2D(phys, last.body.throttle, last.body.steering, 0.05, cfg, []);
        assert.strictEqual(phys.fault, 0, 'deep corner recovery must not collide');
        env.emitPose(1, phys);
      }
      assert.ok(sawReverse, 'deep corner should trigger bounded reverse recovery');
      assert.ok(phys.x < 117.5 || phys.y < 87.5, 'vehicle should escape away from corner');
    }
    // Subcase C: boxed in front and rear -> safe stop (no reverse into rear obstacle)
    {
      const obs = [{ x0: 11.5, y0: 6.0, x1: 12.5, y1: 9.0 }, { x0: 7.5, y0: 6.0, x1: 8.5, y1: 9.0 }];
      const env = makeEnv({
        n: 2, seed: 204, autoPose: false,
        arena: { width: 20, height: 15, vehicle_length: 0.5, vehicle_width: 0.25, wheelbase: 0.35, max_speed: 3.0 },
        obstacles: obs,
      });
      await env.advance(300);
      env.ctl[1].op = 'armed_wait_input'; env.ctl[1].epoch++;
      await env.advance(250);
      env.emitPose(1, { x: 10.1, y: 7.5, th: 0.0, v: 0.1, fault: 0 });
      env.key('keydown', 'KeyP');
      await env.advance(300);
      const autoSets = env.posts(1, 'set').filter((r) => r.body.source === 'auto');
      const last = autoSets[autoSets.length - 1];
      assert.ok(last.body.throttle >= 0, 'must not reverse into close rear obstacle');
    }
  });

  // 32. FINAL-DEMO-POLISH (Task B): Approaching static obstacle avoids collision.
  await scenario('FINAL-DEMO-POLISH: AUTO avoids static obstacle loaded from /obstacles', async () => {
    const obs = [{ x0: 12.0, y0: 6.0, x1: 13.0, y1: 9.0 }, { x0: 5.0, y0: 2.0, x1: 7.0, y1: 3.0 }];
    const cfg = { w: 20, h: 15, vl: 0.5, vw: 0.25, wb: 0.35, max_speed: 3.0 };
    const env = makeEnv({
      n: 2, seed: 303, autoPose: false,
      arena: { width: 20, height: 15, vehicle_length: 0.5, vehicle_width: 0.25, wheelbase: 0.35, max_speed: 3.0 },
      obstacles: obs,
    });
    await env.advance(300);
    env.ctl[1].op = 'armed_wait_input'; env.ctl[1].epoch++;
    await env.advance(250);
    let phys = { x: 8.5, y: 7.5, th: 0.0, v: 1.5, fault: 0 };
    env.emitPose(1, phys);
    env.key('keydown', 'KeyP');
    let sawAvoid = false;
    for (let tick = 0; tick < 80; tick++) {
      await env.advance(100);
      const autoSets = env.posts(1, 'set').filter((r) => r.body.source === 'auto');
      const last = autoSets[autoSets.length - 1];
      if (env.window.__vctlDiag.vehicle(1).autoMode === 'avoid') sawAvoid = true;
      for (let s = 0; s < 2; s++) phys = stepPhysics2D(phys, last.body.throttle, last.body.steering, 0.05, cfg, obs);
      assert.strictEqual(phys.fault, 0, 'must avoid static obstacle without collision');
      env.emitPose(1, phys);
    }
    assert.ok(sawAvoid, 'must enter avoid mode when approaching static obstacle');
  });

  // 33. FINAL-DEMO-POLISH (Task B): Stale or unavailable spatial pose inhibits AUTO motion safely.
  await scenario('FINAL-DEMO-POLISH: stale or unavailable spatial pose inhibits AUTO motion', async () => {
    // Subcase A: no SSE ever received
    const envNoPose = makeEnv({ n: 2, seed: 401, autoPose: false });
    await envNoPose.advance(300);
    envNoPose.ctl[1].op = 'armed_wait_input'; envNoPose.ctl[1].epoch++;
    await envNoPose.advance(250);
    envNoPose.key('keydown', 'KeyP');
    await envNoPose.advance(600);
    assert.strictEqual(envNoPose.posts(1, 'set').filter((r) => r.body.throttle !== 0 || r.body.steering !== 0).length, 0,
      'unavailable pose must inhibit AUTO motion');
    assert.strictEqual(envNoPose.window.__vctlDiag.vehicle(1).autoMode, 'inhibited');

    // Subcase B: fresh pose -> moving -> SSE stops -> inhibited + neutral; fresh pose returns -> resumes
    const envStale = makeEnv({ n: 2, seed: 402, autoPose: false });
    await envStale.advance(300);
    envStale.ctl[1].op = 'armed_wait_input'; envStale.ctl[1].epoch++;
    await envStale.advance(250);
    envStale.emitPose(1, { x: 60, y: 45, th: 0, v: 0.8 });
    envStale.key('keydown', 'KeyP');
    await envStale.advance(300);
    assert.ok(envStale.posts(1, 'set').some((r) => r.body.source === 'auto' && r.body.throttle !== 0));
    envStale.clear();
    await envStale.advance(1600); // > AUTO_POSE_STALE_MS (1200ms) without SSE
    assert.strictEqual(envStale.window.__vctlDiag.vehicle(1).autoMode, 'inhibited');
    const staleMoves = envStale.posts(1, 'set').filter((r) => r.at > envStale.now() - 300 && (r.body.throttle !== 0 || r.body.steering !== 0));
    assert.strictEqual(staleMoves.length, 0, 'stale pose must stop sending non-zero AUTO commands');
    assert.ok(envStale.posts(1, 'set').some((r) => r.body.throttle === 0 && r.body.steering === 0),
      'transition to inhibited must send neutral 0/0');

    // Subcase C: age_ms > 1200 or valid === 0 inhibits immediately
    envStale.clear();
    envStale.emitPose(1, { x: 60, y: 45, th: 0, v: 0.5, valid: 0, age_ms: 2500 });
    await envStale.advance(200);
    assert.strictEqual(envStale.window.__vctlDiag.vehicle(1).autoMode, 'inhibited');
    assert.strictEqual(envStale.posts(1, 'set').filter((r) => r.body.throttle !== 0 || r.body.steering !== 0).length, 0);
  });

  // 34. FINAL-DEMO-POLISH (Task B): Resuming normal AUTO cruise after boundary avoidance.
  await scenario('FINAL-DEMO-POLISH: AUTO resumes normal cruise after boundary avoidance', async () => {
    const cfg = { w: 120, h: 90, vl: 1.2, vw: 0.6, wb: 0.85, max_speed: 3.0 };
    const env = makeEnv({ n: 2, seed: 505, autoPose: false });
    await env.advance(300);
    env.ctl[1].op = 'armed_wait_input'; env.ctl[1].epoch++;
    await env.advance(250);
    let phys = { x: 114.0, y: 45.0, th: 0.0, v: 1.5, fault: 0 };
    env.emitPose(1, phys);
    env.key('keydown', 'KeyP');
    let sawAvoid = false, resumedCruise = false;
    for (let tick = 0; tick < 120; tick++) {
      await env.advance(100);
      const autoSets = env.posts(1, 'set').filter((r) => r.body.source === 'auto');
      const last = autoSets[autoSets.length - 1];
      const mode = env.window.__vctlDiag.vehicle(1).autoMode;
      if (mode === 'avoid') sawAvoid = true;
      if (sawAvoid && mode === 'cruise') resumedCruise = true;
      for (let s = 0; s < 2; s++) phys = stepPhysics2D(phys, last.body.throttle, last.body.steering, 0.05, cfg, []);
      assert.strictEqual(phys.fault, 0);
      env.emitPose(1, phys);
    }
    assert.ok(sawAvoid && resumedCruise, 'must enter avoid near boundary and resume cruise once back in open area');
  });

  // 35. FINAL-DEMO-POLISH (Task B): STOP ALL and manual transfer during active avoidance/reverse.
  await scenario('FINAL-DEMO-POLISH: STOP ALL and manual transfer override active avoidance/reverse', async () => {
    const env = makeEnv({
      n: 3, demo: true, seed: 606, autoPose: false,
      respond: (req, c) => {
        if (req.url.endsWith('/api/drive') && req.body?.action === 'unstop') {
          const v = c[req.vehicle];
          v.op = 'armed_wait_input'; v.epoch++;
          return { status: 202, body: { ok: true, result: 'unstop_sent', epoch: v.epoch } };
        }
        return undefined;
      },
    });
    env.emitPose(0, { x: 60, y: 45, th: 0, v: 0 });
    env.emitPose(1, { x: 118.4, y: 88.4, th: 0.78, v: 0.2 }); // deep corner -> reverse
    env.emitPose(2, { x: 115.0, y: 45.0, th: 0.0, v: 1.5 });  // wall -> avoid
    await env.advance(500);
    assert.strictEqual(env.window.__vctlDiag.vehicle(1).autoMode, 'reverse');
    assert.strictEqual(env.window.__vctlDiag.vehicle(2).autoMode, 'avoid');

    // Manual transfer via Tab onto vehicle 1 while it is in reverse avoidance
    env.clear();
    env.key('keydown', 'KeyW');
    env.key('keydown', 'Tab');
    await env.advance(450);
    assert.ok(env.posts(1, 'stop').length >= 1, 'transfer onto avoiding vehicle must send STOP');
    assert.strictEqual(env.window.__vctlDiag.selected(), 1);
    assert.strictEqual(env.posts(1, 'set').filter((r) => r.body.source === 'manual' && r.body.throttle !== 0).length, 0,
      'held W across transfer still rejected');
    env.key('keyup', 'KeyW');
    env.key('keydown', 'KeyW');
    await env.advance(120);
    assert.ok(env.posts(1, 'set').some((r) => r.body.source === 'manual' && r.body.throttle === 50),
      'MANUAL driving on veh_02 works unaffected by corner proximity');
    env.key('keyup', 'KeyW');

    // STOP ALL while veh_03 is actively avoiding
    env.clear();
    env.key('keydown', 'Escape');
    await env.advance(600);
    for (let i = 0; i < 3; i++) assert.strictEqual(env.ctl[i].op, 'stopped');
    assert.strictEqual(env.requests.filter((r) => r.body && r.body.action === 'set' && r.body.throttle !== 0).length, 0);
    assert.strictEqual(env.requests.filter((r) => r.body && r.body.action === 'unstop').length, 0);
  });

  // 36. FINAL-DEMO-POLISH (Task B): Faulted vehicle never auto-clears or rearms.
  await scenario('FINAL-DEMO-POLISH: faulted vehicle never auto-clears or rearms', async () => {
    const env = makeEnv({ n: 2, demo: true, seed: 707, autoPose: false });
    env.emitPose(0, { x: 60, y: 45, th: 0, v: 0 });
    env.emitPose(1, { x: 115, y: 45, th: 0, v: 1.0, fault: 1 });
    env.ctl[1].op = 'stopped';
    env.ctl[1].vehicle_status = { valid: true, control_mode: 0, reason: 6, age_ms: 5 };
    await env.advance(600);
    assert.strictEqual(env.posts(1, 'unstop').length, 0, 'faulted vehicle must never receive UNSTOP');
    assert.strictEqual(env.posts(1, 'set').length, 0, 'faulted vehicle must never receive motion setpoints');
  });

  // 37. FINAL-DEMO-POLISH (Task B): 15-AUTO closed-loop 60s endurance in 120x90 arena.
  await scenario('FINAL-DEMO-POLISH: 15-AUTO 60s closed-loop endurance has 0 boundary collisions', async () => {
    const cfg = { w: 120, h: 90, vl: 1.2, vw: 0.6, wb: 0.85, max_speed: 3.0 };
    const env = makeEnv({ n: 16, seed: 2026, autoPose: false });
    await env.advance(300);
    const phys = [];
    for (let i = 0; i < 16; i++) {
      const col = i % 4, row = Math.floor(i / 4);
      phys.push({ x: 48 + 8 * col, y: 33 + 8 * row, th: (i * 0.4) - Math.PI, v: 0, fault: 0 });
      env.emitPose(i, phys[i]);
      if (i > 0) { env.ctl[i].op = 'armed_wait_input'; env.ctl[i].epoch++; }
    }
    await env.advance(250);
    env.key('keydown', 'KeyP');
    for (let tick = 0; tick < 600; tick++) { // 60 simulated seconds at 100ms
      await env.advance(100);
      for (let i = 1; i < 16; i++) {
        const autoSets = env.posts(i, 'set').filter((r) => r.body.source === 'auto');
        const last = autoSets[autoSets.length - 1];
        assert.ok(last, 'veh_' + (i + 1) + ' missing AUTO command at tick ' + tick);
        for (let s = 0; s < 2; s++) phys[i] = stepPhysics2D(phys[i], last.body.throttle, last.body.steering, 0.05, cfg, []);
        assert.strictEqual(phys[i].fault, 0, 'veh_' + (i + 1) + ' collided at tick ' + tick + ' pos=(' + phys[i].x.toFixed(2) + ',' + phys[i].y.toFixed(2) + ')');
        env.emitPose(i, phys[i]);
      }
    }
  });

  console.log('test_dashboard_logic: ALL ' + passed + ' SCENARIOS PASSED (headless JS with fake DOM/fetch; NOT a real browser)');
})().catch((e) => { console.error('FAIL', e && e.stack || e); process.exit(1); });
