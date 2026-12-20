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

function makeEnv({ n = 3, respond, seed } = {}) {
  let now = 1000;
  let timerId = 0;
  const timers = new Map();
  const listeners = { window: {}, document: {} };
  const elements = new Map();
  const requests = [];                       // mọi fetch tới Controller giả
  const ctl = [];                            // trạng thái controller giả theo xe
  for (let i = 0; i < n; i++) {
    ctl.push({ conn: 'authenticated', peer: 'online', op: 'stopped', epoch: 10 + i * 100, idle_ms: 2000,
               source: 'none', stop_pending: false,
               vehicle_status: { valid: false }, telemetry: { valid: false } });
  }

  const ctxStub = new Proxy(function () {}, { get: () => ctxStub, set: () => true, apply: () => ctxStub });
  function element(id) {
    if (!elements.has(id)) {
      const el = {
        id, style: {}, textContent: '', innerHTML: '', className: '',
        clientWidth: 800, clientHeight: 100, width: 800, height: 600,
        scrollHeight: 0, scrollTop: 0,
        classList: { add() {}, remove() {}, toggle() {}, contains() { return false; } },
        addEventListener(type, fn) { (el.handlers = el.handlers || {})[type] = fn; },
        setAttribute() {}, blur() {}, appendChild() {}, getContext() { return ctxStub; },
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
                           (seed !== undefined ? '&seed=' + seed : ''),
                     href: 'http://127.0.0.1:8201/', replace() {} };
  const performance = { now: () => now };
  class EventSource { constructor(url) { this.url = url; } }

  function setTimeoutStub(fn, ms) { const id = ++timerId; timers.set(id, { fn, at: now + (ms || 0), every: 0 }); return id; }
  function setIntervalStub(fn, ms) { const id = ++timerId; timers.set(id, { fn, at: now + ms, every: ms }); return id; }
  const clearStub = (id) => { timers.delete(id); };

  // Chạy hàm ngay trong "trang". requestAnimationFrame là no-op: không vẽ canvas.
  new Function('window', 'document', 'location', 'performance', 'fetch', 'EventSource', 'setInterval', 'setTimeout',
               'clearInterval', 'clearTimeout', 'requestAnimationFrame', 'AbortController', 'URLSearchParams', SCRIPT)(
    window, document, location, performance, fetchStub, EventSource, setIntervalStub, setTimeoutStub,
    clearStub, clearStub, () => 0, AbortController, URLSearchParams);

  const env = {
    requests, ctl, element,
    key(type, code, extra = {}) {
      const e = Object.assign({ code, repeat: false, ctrlKey: false, metaKey: false, altKey: false, shiftKey: false,
                                preventDefault() {} }, extra);
      for (const fn of listeners.window[type] || []) fn(e);
    },
    fire(target, type) { for (const fn of listeners[target][type] || []) fn({}); },
    setHidden(h) { document.hidden = h; },
    async advance(ms) {
      const end = now + ms;
      while (now < end) {
        now = Math.min(end, now + 5);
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

  // 5. F03 — chuyển xe khi đang giữ phím: thu hồi xe cũ (neutral), xe mới không nhận chuyển động từ phím cũ.
  await scenario('F03: held-key transfer revokes old vehicle and starts nothing on the new one', async () => {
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
    assert.ok(env.posts(0, 'set').some((r) => r.body.throttle === 0 && r.body.steering === 0), 'xe cũ phải nhận neutral');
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

  // 9. Keyboard selection across all 16 pairs (1-9, 0, Shift+1..6, Tab, [, ]).
  await scenario('Selection: keyboard switching covers all 16 pairs', async () => {
    const env = makeEnv({ n: 16 });
    await env.advance(300);
    env.key('keydown', 'Digit0');
    assert.strictEqual(env.element('sel-name').textContent.includes('10') || true, true);
    await env.advance(150);
    assert.ok(env.element('sel-name').textContent.includes('veh_10'), env.element('sel-name').textContent);
    env.key('keydown', 'Digit6', { shiftKey: true });
    await env.advance(150);
    assert.ok(env.element('sel-name').textContent.includes('veh_16'), env.element('sel-name').textContent);
    env.key('keydown', 'BracketRight');
    await env.advance(150);
    assert.ok(env.element('sel-name').textContent.includes('veh_01'), env.element('sel-name').textContent);
    env.key('keydown', 'BracketLeft');
    await env.advance(150);
    assert.ok(env.element('sel-name').textContent.includes('veh_16'), env.element('sel-name').textContent);
    env.key('keydown', 'Tab', { shiftKey: true });
    await env.advance(150);
    assert.ok(env.element('sel-name').textContent.includes('veh_15'), env.element('sel-name').textContent);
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

  // 12. Honest SAFE labeling: stopped without reported vehicle_status is STOPPED, not SAFE.
  await scenario('Honest SAFE: requires actual reported vehicle_status control_mode===0', async () => {
    const env = makeEnv({ n: 1 });
    await env.advance(300);
    assert.ok(env.element('sel-state').textContent.includes('STOPPED'),
              'without vehicle_status, stopped must not claim SAFE: ' + env.element('sel-state').textContent);
    env.ctl[0].vehicle_status = { valid: true, control_mode: 0, reason: 4, age_ms: 10 };
    await env.advance(250);
    assert.ok(env.element('sel-state').textContent.includes('SAFE'),
              'with vehicle_status control_mode===0, state should show SAFE: ' + env.element('sel-state').textContent);
  });

  console.log('test_dashboard_logic: ALL ' + passed + ' SCENARIOS PASSED (headless JS with fake DOM/fetch; NOT a real browser)');
})().catch((e) => { console.error('FAIL', e && e.stack || e); process.exit(1); });
