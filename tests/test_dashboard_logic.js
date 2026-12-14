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

function makeEnv({ n = 3, respond } = {}) {
  let now = 1000;
  let timerId = 0;
  const timers = new Map();
  const listeners = { window: {}, document: {} };
  const elements = new Map();
  const requests = [];                       // mọi fetch tới Controller giả
  const ctl = [];                            // trạng thái controller giả theo xe
  for (let i = 0; i < n; i++) {
    ctl.push({ conn: 'authenticated', peer: 'online', op: 'stopped', epoch: 10 + i * 100, idle_ms: 2000, stop_pending: false,
               vehicle_status: { valid: false }, telemetry: { valid: false } });
  }

  const ctxStub = new Proxy(function () {}, { get: () => ctxStub, set: () => true, apply: () => ctxStub });
  function element(id) {
    if (!elements.has(id)) {
      const el = {
        id, style: {}, textContent: '', innerHTML: '', className: '', clientWidth: 800, clientHeight: 600, width: 800, height: 600,
        classList: { add() {}, remove() {}, toggle() {}, contains() { return false; } },
        addEventListener(type, fn) { (el.handlers = el.handlers || {})[type] = fn; },
        setAttribute() {}, blur() {}, focus() { document.activeElement = el; }, appendChild() {}, getContext() { return ctxStub; },
        getBoundingClientRect() { return { left: 0, top: 0, width: 800, height: 600 }; },
        querySelector(selector) { return element(id + '>' + selector); },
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
      if (b.action === 'stop') { v.op = 'stopped'; v.keys_armed = false; v.epoch++; return { status: 200, body: { ok: true, result: 'stopped', epoch: v.epoch } }; }
      if (b.action === 'arm-keys1' || b.action === 'arm-auto1') {
        if (b.epoch !== v.epoch) return { status: 409, body: { ok: false, error: 'stale_epoch', epoch: v.epoch } };
        v.op = 'waiting_unstop_result'; v.epoch++;
        return { status: 202, body: { ok: true, result: 'unstop_sent', epoch: v.epoch } };
      }
      if (b.action === 'keys-ticket1') {
        v.ticket = (v.ticket || 0) + 1;
        return { status: 200, body: { ok: true, epoch: b.epoch, ticket: v.ticket } };
      }
      if (b.action === 'keys1' || b.action === 'auto1') {
        if (b.mask || b.action === 'auto1') {
          if (b.epoch !== v.epoch) return { status: 409, body: { ok: false, error: 'stale_epoch', epoch: v.epoch } };
          if (v.op === 'armed_wait_input') v.op = 'publishing';
          if (v.op !== 'publishing') return { status: 409, body: { ok: false, error: 'not_armed', epoch: v.epoch } };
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
    activeElement: element('stage'),
    hasFocus: () => true,
    getElementById: element,
    createElement: () => element('created-' + (++timerId)),
    addEventListener(type, fn) { (listeners.document[type] = listeners.document[type] || []).push(fn); },
  };
  const location = { hostname: '127.0.0.1', hash: '#token=test-token-0123456789abcdef&n=' + n + '&vis=8101&drive=8201',
                     href: 'http://127.0.0.1:8201/', replace() {} };
  const performance = { now: () => now };
  class EventSource { constructor(url) { this.url = url; } close() {} }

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
                                isTrusted: true, preventDefault() { this.prevented = true; } }, extra);
      for (const fn of listeners.window[type] || []) fn(e);
      return !!e.prevented;
    },
    fire(target, type) { for (const fn of listeners[target][type] || []) fn({}); },
    setHidden(h) { document.hidden = h; },
    focus(id) { element(id).focus(); },
    click(i, selector) {
      const rows = [...elements.values()].filter((el) => el.className === 'row');
      rows[i].querySelector(selector).handlers.click({ isTrusted: true, stopPropagation() {} });
    },
    readyArm(i, manual = true) {
      ctl[i].op = 'armed_wait_input'; ctl[i].epoch += 1; ctl[i].keys_armed = manual;
    },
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
  if (process.argv.includes('--keyboard-mapping')) {
    const env = makeEnv();
    await env.advance(300);
    assert.ok(env.key('keydown', 'Space'), 'Space belongs to a focused driving panel');
    await env.advance(100);
    assert.strictEqual(env.posts(0, 'stop').length, 0, 'Space must not invoke STOP');
    console.log('PASS focused Space never invokes STOP (fake DOM)');
    return;
  }
  // 1. F02 — không có UNSTOP tự động từ timer / retry / reconnect / patrol, dù xe ở trạng thái khóa lâu.
  await scenario('F02: no automatic UNSTOP (timer, patrol, reconnect, offline->online)', async () => {
    const env = makeEnv();
    await env.advance(500);
    env.click(1, '.auto');                                  // enabling AUTO must never send UNSTOP
    await env.advance(3000);
    env.ctl[1].peer = 'offline'; await env.advance(1000);    // xe offline rồi online lại (reconnect)
    env.ctl[1].peer = 'online'; await env.advance(3000);
    env.ctl[2].op = 'stopped'; env.ctl[2].epoch += 5; await env.advance(3000);
    assert.strictEqual(env.requests.filter((r) => r.body && r.body.action.startsWith('arm-')).length, 0,
      'UNSTOP phải chỉ đến từ thao tác U cố ý');
    assert.strictEqual(env.requests.filter((r) => r.body && ['keys1', 'auto1'].includes(r.body.action)).length,
      0, 'xe khóa không được nhận setpoint');
    // Thao tác cố ý: đúng một UNSTOP mang epoch hiện tại.
    env.key('keydown', 'KeyU'); await env.advance(100);
    const un = env.posts(0, 'arm-keys1');
    assert.strictEqual(un.length, 1);
    assert.strictEqual(un[0].body.epoch, 10);
  });

  // 2. F03 — phím giữ qua lúc arm không thể khởi động xe; phải nhả rồi nhấn lại sau ARMED.
  await scenario('F03: key held across arm cannot start motion; fresh press after ARMED can', async () => {
    const env = makeEnv();
    await env.advance(500);
    env.key('keydown', 'KeyU'); await env.advance(300);      // op -> waiting_unstop_result
    env.key('keydown', 'Space'); await env.advance(300);      // nhấn Space TRƯỚC khi ARMED
    env.readyArm(0);
    env.clear();
    for (let i = 0; i < 6; i++) env.key('keydown', 'Space', { repeat: true });
    await env.advance(1500);                                 // W vẫn đang giữ suốt thời gian này
    assert.strictEqual(env.posts(0, 'keys1').filter((r) => r.body.mask !== 0).length, 0,
      'phím giữ qua arm không được sinh setpoint khác 0');
    env.key('keyup', 'Space'); await env.advance(100);
    env.key('keydown', 'Space'); await env.advance(3400);
    const moving = env.posts(0, 'keys1').filter((r) => r.body.mask === 1);
    assert.ok(moving.length >= 1, 'nhấn mới sau ARMED phải lái được');
    assert.strictEqual(moving[0].body.epoch, env.ctl[0].epoch);
    assert.ok(moving.at(-1).at - moving[0].at >= 3000, 'one real keydown sustains focused samples');
    assert.strictEqual(new Set(moving.map((r) => r.body.ticket)).size, moving.length);
    env.key('keydown', 'ArrowLeft'); await env.advance(100);
    assert.strictEqual(env.posts(0, 'keys1').at(-1).body.mask, 3);
    env.key('keydown', 'ArrowRight'); await env.advance(100);
    assert.strictEqual(env.posts(0, 'keys1').at(-1).body.mask, 7);
    env.key('keyup', 'Space'); await env.advance(100);
    assert.strictEqual(env.posts(0, 'keys1').at(-1).body.mask, 6);
    env.key('keyup', 'ArrowRight'); await env.advance(100);
    assert.strictEqual(env.posts(0, 'keys1').at(-1).body.mask, 2);
    env.key('keyup', 'ArrowLeft'); await env.advance(100);
    assert.strictEqual(env.posts(0, 'keys1').at(-1).body.mask, 0);
    assert.strictEqual(env.posts(0, 'stop').length, 0, 'ordinary release does not STOP');
    env.key('keydown', 'Space'); await env.advance(100);
    // Epoch đổi (quyền bị thu hồi) trong lúc JS vẫn thấy "armed": phím đang giữ không được hồi sinh với epoch mới.
    env.ctl[0].epoch += 1; env.clear();
    await env.advance(400);
    env.clear();
    for (let i = 0; i < 6; i++) env.key('keydown', 'Space', { repeat: true });
    await env.advance(800);
    assert.strictEqual(env.posts(0, 'keys1').filter((r) => r.body.mask !== 0).length, 0,
      'phím mang epoch cũ không được hồi sinh sau khi epoch đổi');
    const beforeRelease = env.posts(0, 'stop').length;
    env.key('keyup', 'Space'); await env.advance(100);
    assert.ok(env.posts(0, 'keys1').every((r) => r.body.mask === 0), 'old release cannot restore motion');
    assert.strictEqual(env.posts(0, 'stop').length, beforeRelease, 'a stale release cannot send a new STOP');
  });

  // 3. F04 — STOP ưu tiên, không chờ yêu cầu đang bay; UNSTOP chưa gửi không sống sót; phản hồi muộn bị bỏ.
  await scenario('F04: STOP bypasses in-flight request, kills unsent UNSTOP, late responses ignored', async () => {
    const env = makeEnv({
      respond: (req) => (req.body && req.body.action === 'keys1' && req.body.mask) ? 'hang' : undefined,
    });
    // Dùng responder mặc định cho phần còn lại.
    await env.advance(300);
    env.readyArm(0); await env.advance(300);
    env.key('keydown', 'Space'); await env.advance(50);
    const hung = env.posts(0, 'keys1').filter((r) => r.hang);
    assert.ok(hung.length >= 1);
    env.key('keydown', 'KeyU'); await env.advance(20);       // No new arm behind an outstanding request.
    assert.strictEqual(env.posts(0, 'arm-keys1').length, 0, 'UNSTOP phải chưa được gửi');
    const t0 = env.now();
    env.key('keydown', 'KeyX'); await env.advance(20);
    const stops = env.posts(0, 'stop');
    assert.strictEqual(stops.length, 1, 'STOP phải đi ngay cả khi có yêu cầu đang bay');
    assert.ok(stops[0].at - t0 <= 25, 'STOP không được chờ yêu cầu đang bay');
    // Giải phóng yêu cầu bị treo: không UNSTOP nào được gửi sau STOP.
    for (const r of hung) env.settle(r, { status: 200, body: { ok: true, epoch: 999 } });
    await env.advance(500);
    assert.strictEqual(env.posts(0, 'arm-keys1').length, 0, 'UNSTOP chưa gửi không được sống sót sau STOP');
  });

  // 4. F04 — hàng đợi/HTTP có giới hạn dù Controller treo.
  await scenario('F04: bounded in-flight/queued requests when Controller hangs', async () => {
    const env = makeEnv({ respond: (req) => (req.url.endsWith('/api/drive') ? 'hang' : undefined) });
    await env.advance(300);
    env.readyArm(0); await env.advance(100);
    for (let i = 0; i < 300; i++) { env.key('keydown', 'Space'); env.key('keyup', 'Space'); env.key('keydown', 'ArrowLeft'); env.key('keyup', 'ArrowLeft'); }
    env.key('keydown', 'KeyU'); env.key('keydown', 'KeyU');
    for (let i = 0; i < 50; i++) env.key('keydown', 'KeyX');
    await env.advance(100);
    const inflight = env.drive(0).filter((r) => !r.done);
    assert.ok(inflight.length <= 2, 'tối đa 1 yêu cầu thường + 1 STOP đang bay, thấy ' + inflight.length);
    assert.ok(env.posts(0, 'stop').length <= 2, 'STOP phải được gộp, thấy ' + env.posts(0, 'stop').length);
    await env.advance(2500);                                 // quá hạn timeout 1000 ms: yêu cầu treo bị hủy
    assert.ok(env.drive(0).filter((r) => !r.done).length <= 2);
    assert.ok(env.requests.length < 400, 'tổng số yêu cầu phải bị chặn, thấy ' + env.requests.length);
  });

  // 5. F03 — switching waits for both local STOPs without transferring a held key.
  await scenario('F03: held-key transfer revokes old vehicle and starts nothing on the new one', async () => {
    const env = makeEnv();
    await env.advance(300);
    for (const i of [0, 1]) env.readyArm(i);
    await env.advance(300);
    env.key('keydown', 'Space'); await env.advance(200);
    assert.ok(env.posts(0, 'keys1').some((r) => r.body.mask === 1));
    env.clear();
    env.key('keydown', 'Digit2'); await env.advance(300);   // chọn xe 2 trong lúc W đang giữ
    for (let i = 0; i < 8; i++) env.key('keydown', 'Space', { repeat: true });
    await env.advance(1500);
    assert.strictEqual(env.posts(0, 'stop').length, 1, 'old source must STOP first');
    assert.strictEqual(env.posts(1, 'stop').length, 1, 'destination must also STOP');
    assert.ok(env.requests.indexOf(env.posts(0, 'stop')[0]) < env.requests.indexOf(env.posts(1, 'stop')[0]));
    assert.strictEqual(env.posts(1, 'keys1').filter((r) => r.body.mask !== 0).length, 0,
      'phím đang giữ không được lái xe mới');
    assert.strictEqual(env.requests.filter((r) => r.body && r.body.action.startsWith('arm-')).length, 0);
  });

  // 6. F03 — mất focus / ẩn trang thu hồi quyền manual và nhả phím.
  await scenario('F03: blur / hidden page revokes manual authority and discards keys', async () => {
    const env = makeEnv();
    await env.advance(300);
    env.readyArm(0); await env.advance(300);
    env.key('keydown', 'Space'); await env.advance(200);
    env.clear();
    env.fire('window', 'blur'); await env.advance(300);
    assert.strictEqual(env.posts(0, 'stop').length, 1, 'blur must revoke manual arm');
    await env.advance(500);
    const after = env.posts(0, 'keys1').filter((r) => r.at > env.now() - 400 && r.body.mask !== 0);
    assert.strictEqual(after.length, 0, 'sau blur không còn heartbeat chuyển động');
    env.setHidden(true); env.fire('document', 'visibilitychange'); await env.advance(300);
    assert.strictEqual(env.posts(1, 'stop').length, 1, 'hidden page revokes the other sources too');
  });

  // 7. F02/F04 — AUTO chỉ lái xe đã arm + AUTO riêng; thu hồi khi STOP/mất arm; không bao giờ UNSTOP.
  await scenario('F02: AUTO drives only armed pairs, revoked on STOP/loss, never arms', async () => {
    const env = makeEnv();
    await env.advance(300);
    env.click(1, '.arm'); await env.advance(300);
    assert.strictEqual(env.posts(1, 'arm-auto1').length, 0, 'arm requires AUTO enable first');
    env.click(1, '.auto'); await env.advance(300);
    assert.strictEqual(env.posts(1, 'auto1').length, 0, 'AUTO enable cannot grant arm');
    env.click(1, '.arm'); await env.advance(300);
    assert.strictEqual(env.posts(1, 'arm-auto1').length, 1);
    env.readyArm(1, false); await env.advance(500);
    const autos = env.posts(1, 'auto1');
    assert.ok(autos.length >= 3, 'xe đã arm phải được AUTO lái');
    assert.ok(autos.every((r) => r.body.epoch === env.ctl[1].epoch));
    assert.strictEqual(env.posts(2, 'auto1').length, 0, 'xe 3 đang khóa không được AUTO đụng tới');
    // Xe 2 bị mất arm (vd. xe báo SAFE/idle): AUTO phải ngừng và không tự arm lại.
    env.ctl[1].op = 'stopped'; env.ctl[1].epoch += 1; env.clear();
    const lost_at = env.now();
    await env.advance(3000);
    // Chỉ được phép còn lệnh tồn đọng trong ≤ 1 chu kỳ poll trạng thái (200 ms); Controller sẽ từ chối chúng (stale_epoch).
    assert.ok(env.posts(1, 'auto1').every((r) => r.at - lost_at <= 300), 'AUTO phải bị thu hồi ngay sau chu kỳ poll kế tiếp');
    assert.strictEqual(env.posts(1, 'arm-auto1').length, 0, 'AUTO không được tự mở khóa');
  });

  // 8. F04 — STOP ALL thu hồi mọi xe ngay và song song; thoát trang fail-safe.
  await scenario('F04: STOP ALL revokes every pair at once; page exit fails safe', async () => {
    const env = makeEnv({ n: 5 });
    await env.advance(300);
    for (let i = 0; i < 5; i++) env.readyArm(i);
    await env.advance(300);
    env.key('keydown', 'Space'); await env.advance(300);
    env.clear();
    env.key('keydown', 'Escape'); await env.advance(50);
    for (let i = 0; i < 5; i++) assert.strictEqual(env.posts(i, 'stop').length >= 1, true, 'xe ' + i + ' thiếu STOP');
    await env.advance(1500);
    assert.strictEqual(env.requests.filter((r) => r.body && ['auto1', 'keys1'].includes(r.body.action) && r.body.mask !== 0).length, 0,
      'sau STOP ALL không còn setpoint chuyển động');
    env.clear();
    env.fire('window', 'pagehide'); env.fire('window', 'beforeunload'); await env.advance(50);
    for (let i = 0; i < 5; i++) {
      const s = env.posts(i, 'stop');
      assert.ok(s.length === 1 && s[0].keepalive, 'one best-effort STOP at exit for pair ' + i);
    }
  });

  await scenario('focused default handling; mouse-free selection can reach pair 16', async () => {
    const env = makeEnv({ n: 16 });
    await env.advance(300);
    assert.strictEqual(env.key('keydown', 'Tab'), false, 'Tab remains an accessibility key');
    env.focus('b-next');
    assert.strictEqual(env.key('keydown', 'Space'), false, 'outside panel Space retains browser default');
    env.key('keyup', 'Space');
    env.focus('stage');
    assert.strictEqual(env.key('keydown', 'ArrowLeft', { isTrusted: false }), false);
    assert.strictEqual(env.key('keydown', 'KeyW'), false);
    for (let i = 0; i < 15; i++) {
      env.key('keydown', 'KeyN'); await env.advance(250);
    }
    env.key('keydown', 'KeyU'); await env.advance(150);
    assert.strictEqual(env.posts(15, 'arm-keys1').length, 1);
    assert.strictEqual(env.posts(0, 'arm-keys1').length, 0);
  });

  await scenario('pending deliberate arm and stale response cannot survive STOP_ALL', async () => {
    const env = makeEnv({ respond: (req) => req.body?.action === 'arm-keys1' ? 'hang' : undefined });
    await env.advance(300);
    env.key('keydown', 'KeyU'); await env.advance(25);
    const pending = env.posts(0, 'arm-keys1')[0];
    assert.ok(pending.hang);
    env.key('keydown', 'Escape'); await env.advance(50);
    assert.strictEqual(env.posts(0, 'stop').length, 1);
    env.settle(pending, { status: 202, body: { ok: true, epoch: 999 } });
    env.key('keydown', 'Space'); await env.advance(250);
    assert.strictEqual(env.posts(0, 'keys1').length, 0);
    assert.strictEqual(env.posts(0, 'arm-keys1').length, 1);
  });

  await scenario('failed local STOP drain aborts transfer and rapid switch cannot arm destination', async () => {
    const env = makeEnv({
      respond: (req, states) => {
        if (req.vehicle === 0 && req.body?.action === 'stop') {
          const s = states[0];
          s.op = 'stopped'; s.stop_pending = true; s.epoch++;
          return { status: 200, body: { ok: true, epoch: s.epoch } };
        }
      },
    });
    await env.advance(300);
    env.key('keydown', 'Digit2'); await env.advance(100);
    env.key('keydown', 'Digit3'); await env.advance(1000);
    env.key('keydown', 'KeyU'); await env.advance(250);
    assert.ok(env.posts(1, 'stop').length >= 1, 'destination is revoked even when old STOP cannot drain');
    assert.strictEqual(env.posts(1, 'arm-keys1').length + env.posts(2, 'arm-keys1').length, 0);
  });

  console.log('test_dashboard_logic: ALL ' + passed + ' SCENARIOS PASSED (headless JS with fake DOM/fetch; NOT a real browser)');
})().catch((e) => { console.error('FAIL', e && e.stack || e); process.exit(1); });
