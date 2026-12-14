#pragma once

namespace vctl::backends {

// Toàn bộ HTML5, CSS và JavaScript Canvas được nhúng trực tiếp thành một chuỗi
// Giao diện vẽ sân chạy 20m x 15m, chướng ngại vật, xe xoay hướng, vệt bánh xe,
// đồng hồ tốc độ HUD và bảng trạng thái kết nối real-time.
inline constexpr const char* INDEX_HTML = R"rawhtml(<!DOCTYPE html>
<html lang="vi">
<head>
    <meta charset="UTF-8">
    <meta name="viewport" content="width=device-width, initial-scale=1.0">
    <title>VCTL Vehicle Visualizer — IT4062 Topic 12</title>
    <style>
        :root {
            --bg-color: #0f172a;
            --panel-bg: #1e293b;
            --accent: #38bdf8;
            --border: #334155;
            --text: #f8fafc;
            --text-muted: #94a3b8;
            --green: #22c55e;
            --red: #ef4444;
            --amber: #f59e0b;
        }
        * { box-sizing: border-box; margin: 0; padding: 0; font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, monospace; }
        body { background: var(--bg-color); color: var(--text); display: flex; flex-direction: column; height: 100vh; overflow: hidden; }
        header { background: var(--panel-bg); border-bottom: 1px solid var(--border); padding: 12px 24px; display: flex; justify-content: space-between; align-items: center; }
        h1 { font-size: 1.15rem; display: flex; align-items: center; gap: 8px; font-weight: 600; }
        .badge { background: #0369a1; font-size: 0.75rem; padding: 2px 8px; border-radius: 9999px; }
        .status-pill { display: flex; align-items: center; gap: 6px; font-size: 0.85rem; font-weight: 500; padding: 4px 12px; border-radius: 9999px; background: #334155; }
        .dot { width: 8px; height: 8px; border-radius: 50%; background: var(--amber); }
        .dot.connected { background: var(--green); box-shadow: 0 0 8px var(--green); }
        .dot.disconnected { background: var(--red); box-shadow: 0 0 8px var(--red); }
        
        main { display: flex; flex: 1; padding: 16px; gap: 16px; min-height: 0; }
        #canvas-container { flex: 1; background: #020617; border: 1px solid var(--border); border-radius: 8px; position: relative; overflow: hidden; display: flex; justify-content: center; align-items: center; }
        canvas { background: #050b14; width: 100%; height: 100%; display: block; }

        aside { width: 320px; display: flex; flex-direction: column; gap: 16px; }
        .card { background: var(--panel-bg); border: 1px solid var(--border); border-radius: 8px; padding: 16px; }
        .card h2 { font-size: 0.85rem; text-transform: uppercase; letter-spacing: 0.05em; color: var(--text-muted); margin-bottom: 12px; }
        
        .stat-grid { display: grid; grid-template-columns: 1fr 1fr; gap: 10px; }
        .stat-box { background: rgba(0,0,0,0.25); padding: 8px 12px; border-radius: 6px; border: 1px solid rgba(255,255,255,0.05); }
        .stat-label { font-size: 0.75rem; color: var(--text-muted); margin-bottom: 4px; }
        .stat-val { font-size: 1.25rem; font-weight: 700; color: var(--accent); }
        .stat-unit { font-size: 0.75rem; font-weight: 400; color: var(--text-muted); margin-left: 2px; }

        .banner { padding: 10px; border-radius: 6px; font-size: 0.85rem; font-weight: 600; text-align: center; margin-top: 10px; }
        .banner.safe { background: rgba(239, 68, 68, 0.2); border: 1px solid var(--red); color: #fca5a5; }
        .banner.active { background: rgba(34, 197, 94, 0.2); border: 1px solid var(--green); color: #86efac; }
        .banner.fault { background: rgba(245, 158, 11, 0.25); border: 1px solid var(--amber); color: #fde68a; animation: pulse 1s infinite alternate; }

        .wheel-wrap { display: flex; align-items: center; gap: 14px; }
        #wheel { width: 110px; height: 110px; flex: none; }
        .wheel-info { flex: 1; font-size: 0.8rem; color: var(--text-muted); }
        .bar { position: relative; height: 10px; background: rgba(0,0,0,0.35); border-radius: 5px; margin: 6px 0 10px; overflow: hidden; border: 1px solid rgba(255,255,255,0.08); }
        .bar .mid { position: absolute; left: 50%; top: 0; bottom: 0; width: 1px; background: #64748b; }
        .bar .fill { position: absolute; top: 0; bottom: 0; background: var(--accent); }
        .keys { display: grid; grid-template-columns: repeat(4, 1fr); gap: 6px; margin-top: 8px; }
        .key { text-align: center; font-size: 0.75rem; padding: 6px 0; border-radius: 6px; background: rgba(0,0,0,0.3); border: 1px solid var(--border); color: var(--text-muted); }
        .key.on { background: var(--accent); color: #0f172a; border-color: var(--accent); font-weight: 700; }
        .hint { font-size: 0.72rem; color: var(--text-muted); line-height: 1.5; margin-top: 8px; }

        @keyframes pulse { from { opacity: 0.7; } to { opacity: 1; } }
        footer { font-size: 0.75rem; color: var(--text-muted); text-align: center; padding: 8px; background: var(--panel-bg); border-top: 1px solid var(--border); }
    </style>
</head>
<body>
    <header>
        <h1>VCTL Vehicle Visualizer <span class="badge">VCTL v0.4</span></h1>
        <div class="status-pill">
            <div id="conn-dot" class="dot disconnected"></div>
            <span id="conn-text">Connecting...</span>
        </div>
    </header>

    <main>
        <div id="canvas-container">
            <canvas id="arena"></canvas>
        </div>

        <aside>
            <div class="card">
                <h2>Trạng thái xe</h2>
                <div id="safety-banner" class="banner safe">SAFE_LOCKED</div>
                <div id="fault-banner" class="banner fault" style="display: none;">⚠️ COLLISION FAULT DETECTED!</div>
            </div>

            <div class="card">
                <h2>Chỉ số thời gian thực (Telemetry)</h2>
                <div class="stat-grid">
                    <div class="stat-box">
                        <div class="stat-label">Vận tốc (v)</div>
                        <div class="stat-val"><span id="val-v">0.00</span><span class="stat-unit">m/s</span></div>
                    </div>
                    <div class="stat-box">
                        <div class="stat-label">Góc lái (&delta;)</div>
                        <div class="stat-val"><span id="val-steer">0</span><span class="stat-unit">&deg;</span></div>
                    </div>
                    <div class="stat-box">
                        <div class="stat-label">Tọa độ X</div>
                        <div class="stat-val"><span id="val-x">0.00</span><span class="stat-unit">m</span></div>
                    </div>
                    <div class="stat-box">
                        <div class="stat-label">Tọa độ Y</div>
                        <div class="stat-val"><span id="val-y">0.00</span><span class="stat-unit">m</span></div>
                    </div>
                    <div class="stat-box">
                        <div class="stat-label">Hướng (&theta;)</div>
                        <div class="stat-val"><span id="val-theta">0</span><span class="stat-unit">&deg;</span></div>
                    </div>
                    <div class="stat-box">
                        <div class="stat-label">Throttle</div>
                        <div class="stat-val"><span id="val-th">0</span><span class="stat-unit">%</span></div>
                    </div>
                </div>
            </div>

            <div class="card">
                <h2>Vô lăng &amp; ga (theo lệnh đã áp dụng)</h2>
                <div class="wheel-wrap">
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
                    <div class="wheel-info">
                        <div>Lái: <b id="wheel-val">0</b>%</div>
                        <div>Ga: <b id="thr-val">0</b>%</div>
                    </div>
                </div>
                <div class="bar"><div class="mid"></div><div class="fill" id="thr-fill"></div></div>
                <div id="drive-box" style="display:none">
                    <div class="keys">
                        <div class="key" id="k-w">W</div><div class="key" id="k-a">A</div>
                        <div class="key" id="k-s">S</div><div class="key" id="k-d">D</div>
                        <div class="key" id="k-shift">Shift</div><div class="key" id="k-space">Space</div>
                        <div class="key" id="k-u">U</div><div class="key" id="drive-state">...</div>
                    </div>
                    <div class="hint">
                        U: mở khóa (UNSTOP) &middot; W/S hoặc ↑/↓: tiến/lùi &middot; A/D hoặc ←/→: trái/phải
                        &middot; Shift: tăng ga &middot; Space: phanh (STOP). Thả hết phím &gt; 2 giây xe tự phanh.
                        Mất focus cửa sổ sẽ nhả hết phím.
                    </div>
                </div>
                <div class="hint" id="drive-off">Chế độ chỉ xem: trang này không điều khiển xe.</div>
            </div>

            <div class="card">
                <h2>Thông tin sân chạy</h2>
                <div style="font-size: 0.8rem; color: var(--text-muted); line-height: 1.6;">
                    <div>• Kích thước: <span id="arena-size">20.0m &times; 15.0m</span></div>
                    <div>• Tần số viễn trắc: 20Hz (mỗi 50ms)</div>
                    <div>• Tần số đồ họa: 60 FPS (Interpolated)</div>
                    <div>• Cơ chế an toàn: Đâm tường tự phanh khẩn cấp & khóa an toàn.</div>
                </div>
            </div>
        </aside>
    </main>

    <footer>
        Hệ thống điều khiển phương tiện mô phỏng — Lập trình mạng IT4062 (Topic 12)
    </footer>

    <script>
        const canvas = document.getElementById('arena');
        const ctx = canvas.getContext('2d');
        const connDot = document.getElementById('conn-dot');
        const connText = document.getElementById('conn-text');
        const safetyBanner = document.getElementById('safety-banner');
        const faultBanner = document.getElementById('fault-banner');

        // Mặc định khớp sân cũ; được ghi đè bằng GET /arena (sân rộng nhiều xe, kích thước xe).
        let ARENA_WIDTH = 20.0;
        let ARENA_HEIGHT = 15.0;
        let VEHICLE_LEN = 0.50;
        let VEHICLE_WID = 0.25;
        let GRID_STEP = 2;
        let driveEnabled = false;

        function applyArena(a) {
            if (!a || !(a.width > 0) || !(a.height > 0)) return;
            ARENA_WIDTH = a.width; ARENA_HEIGHT = a.height;
            if (a.vehicle_length > 0) VEHICLE_LEN = a.vehicle_length;
            if (a.vehicle_width > 0) VEHICLE_WID = a.vehicle_width;
            GRID_STEP = Math.max(ARENA_WIDTH, ARENA_HEIGHT) > 40 ? 5 : 2;
            document.getElementById('arena-size').innerText =
                ARENA_WIDTH.toFixed(1) + 'm × ' + ARENA_HEIGHT.toFixed(1) + 'm';
            driveEnabled = !!a.drive;
            document.getElementById('drive-box').style.display = driveEnabled ? 'block' : 'none';
            document.getElementById('drive-off').style.display = driveEnabled ? 'none' : 'block';
            // Nếu xe chưa có dữ liệu, đặt vị trí vẽ ở giữa sân.
            if (!hasData) { renderState.x = ARENA_WIDTH / 2; renderState.y = ARENA_HEIGHT / 2; }
        }
        let hasData = false;

        let curState = { x: 10.0, y: 7.5, th: 0.0, v: 0.0, steer: 0.0, th_pct: 0, st_pct: 0, status: 0, fault: 0 };
        let renderState = { x: 10.0, y: 7.5, th: 0.0 };
        let trail = [];
        let obstacles = [];

        // Chướng ngại vật do server cấp (khớp với mô hình vật lý), tải một lần khi mở trang.
        fetch('/obstacles').then(r => r.json()).then(o => { obstacles = o; }).catch(() => {});
        fetch('/arena').then(r => r.json()).then(applyArena).catch(() => {});

        function resizeCanvas() {
            canvas.width = canvas.parentElement.clientWidth;
            canvas.height = canvas.parentElement.clientHeight;
        }
        window.addEventListener('resize', resizeCanvas);
        resizeCanvas();

        function connectSSE() {
            const evt = new EventSource('/stream');
            evt.onopen = () => {
                connDot.className = 'dot connected';
                connText.innerText = 'Online (20Hz)';
            };
            evt.onerror = () => {
                connDot.className = 'dot disconnected';
                connText.innerText = 'Disconnected';
            };
            evt.onmessage = (e) => {
                try {
                    const data = JSON.parse(e.data);
                    curState = data;
                    if (!hasData) { hasData = true; renderState.x = data.x; renderState.y = data.y; renderState.th = data.th; }
                    updateHUD(data);
                } catch(err) {}
            };
        }

        function updateHUD(d) {
            document.getElementById('val-v').innerText = (d.v || 0).toFixed(2);
            document.getElementById('val-steer').innerText = Math.round((d.steer || 0) * 180 / Math.PI);
            document.getElementById('val-x').innerText = (d.x || 0).toFixed(2);
            document.getElementById('val-y').innerText = (d.y || 0).toFixed(2);
            document.getElementById('val-theta').innerText = Math.round((d.th || 0) * 180 / Math.PI);
            document.getElementById('val-th').innerText = d.th_pct || 0;
            document.getElementById('wheel-val').innerText = d.st_pct || 0;
            document.getElementById('thr-val').innerText = d.th_pct || 0;
            // Thanh ga: từ giữa sang phải (tiến) hoặc sang trái (lùi).
            const pct = Math.max(-100, Math.min(100, d.th_pct || 0));
            const fill = document.getElementById('thr-fill');
            fill.style.left = (pct >= 0 ? 50 : 50 + pct / 2) + '%';
            fill.style.width = (Math.abs(pct) / 2) + '%';
            fill.style.background = pct < 0 ? '#f59e0b' : '#38bdf8';

            if (d.fault) {
                faultBanner.style.display = 'block';
                safetyBanner.className = 'banner safe';
                safetyBanner.innerText = 'SAFE_LOCKED (BACKEND FAULT)';
            } else {
                faultBanner.style.display = 'none';
                if (d.status === 2) { // CONTROLLED
                    safetyBanner.className = 'banner active';
                    safetyBanner.innerText = 'CONTROLLED (ACTIVE)';
                } else if (d.status === 1) { // SAFE_ARMED: đã unstop, chưa có lệnh lái được chấp nhận
                    safetyBanner.className = 'banner active';
                    safetyBanner.innerText = 'SAFE_ARMED (chờ lệnh lái)';
                } else {
                    safetyBanner.className = 'banner safe';
                    safetyBanner.innerText = 'SAFE_LOCKED';
                }
            }
        }

        // Vô lăng: +steering = rẽ trái = xoay NGƯỢC chiều kim đồng hồ; 100% lái = bánh 30° = vô lăng 120°.
        let wheelDeg = 0;
        const wheelRot = document.getElementById('wheel-rot');

        function render() {
            const wheelTarget = -((curState.st_pct || 0) / 100) * 120;
            wheelDeg += (wheelTarget - wheelDeg) * 0.25;
            wheelRot.setAttribute('transform', 'rotate(' + wheelDeg.toFixed(2) + ')');

            // Nội suy tuyến tính (lerp) 60fps mượt mà
            renderState.x += (curState.x - renderState.x) * 0.25;
            renderState.y += (curState.y - renderState.y) * 0.25;
            
            // Xử lý nội suy góc theta chống xoay 360 độ
            let diffTh = curState.th - renderState.th;
            while (diffTh > Math.PI) diffTh -= 2 * Math.PI;
            while (diffTh < -Math.PI) diffTh += 2 * Math.PI;
            renderState.th += diffTh * 0.25;

            // Lưu vết bánh xe
            if (Math.abs(curState.v) > 0.05) {
                trail.push({ x: renderState.x, y: renderState.y });
                if (trail.length > 250) trail.shift();
            }

            ctx.clearRect(0, 0, canvas.width, canvas.height);

            // Tính scale vẽ vừa khít container
            const margin = 40;
            const scaleX = (canvas.width - margin * 2) / ARENA_WIDTH;
            const scaleY = (canvas.height - margin * 2) / ARENA_HEIGHT;
            const scale = Math.min(scaleX, scaleY);

            const ox = (canvas.width - ARENA_WIDTH * scale) / 2;
            const oy = (canvas.height - ARENA_HEIGHT * scale) / 2;

            function toScreen(x, y) {
                return { x: ox + x * scale, y: oy + (ARENA_HEIGHT - y) * scale };
            }

            // Vẽ sân
            ctx.strokeStyle = '#334155';
            ctx.lineWidth = 3;
            ctx.strokeRect(ox, oy, ARENA_WIDTH * scale, ARENA_HEIGHT * scale);

            // Vẽ lưới sân (mỗi 2m)
            ctx.strokeStyle = 'rgba(51, 65, 85, 0.25)';
            ctx.lineWidth = 1;
            for (let x = GRID_STEP; x < ARENA_WIDTH; x += GRID_STEP) {
                const p1 = toScreen(x, 0), p2 = toScreen(x, ARENA_HEIGHT);
                ctx.beginPath(); ctx.moveTo(p1.x, p1.y); ctx.lineTo(p2.x, p2.y); ctx.stroke();
            }
            for (let y = GRID_STEP; y < ARENA_HEIGHT; y += GRID_STEP) {
                const p1 = toScreen(0, y), p2 = toScreen(ARENA_WIDTH, y);
                ctx.beginPath(); ctx.moveTo(p1.x, p1.y); ctx.lineTo(p2.x, p2.y); ctx.stroke();
            }

            // Vẽ chướng ngại vật
            ctx.fillStyle = 'rgba(245, 158, 11, 0.35)';
            ctx.strokeStyle = '#f59e0b';
            ctx.lineWidth = 2;
            for (const o of obstacles) {
                const tl = toScreen(o.x0, o.y1);
                const w = (o.x1 - o.x0) * scale, h = (o.y1 - o.y0) * scale;
                ctx.fillRect(tl.x, tl.y, w, h);
                ctx.strokeRect(tl.x, tl.y, w, h);
            }

            // Vẽ vết xe (trail)
            if (trail.length > 1) {
                ctx.strokeStyle = 'rgba(56, 189, 248, 0.35)';
                ctx.lineWidth = 2;
                ctx.beginPath();
                for (let i = 0; i < trail.length; ++i) {
                    const pt = toScreen(trail[i].x, trail[i].y);
                    if (i === 0) ctx.moveTo(pt.x, pt.y); else ctx.lineTo(pt.x, pt.y);
                }
                ctx.stroke();
            }

            // Vẽ xe
            const carScr = toScreen(renderState.x, renderState.y);
            ctx.save();
            ctx.translate(carScr.x, carScr.y);
            ctx.rotate(-renderState.th); // Trục canvas Y đảo ngược

            const carLenPx = VEHICLE_LEN * scale;
            const carWidPx = VEHICLE_WID * scale;

            // Thân xe
            ctx.fillStyle = curState.fault ? '#ef4444' : '#38bdf8';
            ctx.shadowColor = curState.fault ? '#ef4444' : '#38bdf8';
            ctx.shadowBlur = 12;
            ctx.fillRect(-carLenPx / 2, -carWidPx / 2, carLenPx, carWidPx);
            ctx.shadowBlur = 0;

            // Kính chắn gió mũi xe (để biết đầu xe)
            ctx.fillStyle = '#0f172a';
            ctx.fillRect(carLenPx * 0.1, -carWidPx * 0.35, carLenPx * 0.25, carWidPx * 0.7);

            // Bánh trước (xoay theo steering)
            const steerAngle = -curState.steer;
            const drawWheel = (wx, wy, rot) => {
                ctx.save();
                ctx.translate(wx, wy);
                ctx.rotate(rot);
                ctx.fillStyle = '#f8fafc';
                ctx.fillRect(-carLenPx * 0.1, -carWidPx * 0.15, carLenPx * 0.2, carWidPx * 0.3);
                ctx.restore();
            };
            drawWheel(carLenPx * 0.35, -carWidPx * 0.55, steerAngle);
            drawWheel(carLenPx * 0.35, carWidPx * 0.55, steerAngle);
            // Bánh sau
            drawWheel(-carLenPx * 0.35, -carWidPx * 0.55, 0);
            drawWheel(-carLenPx * 0.35, carWidPx * 0.55, 0);

            ctx.restore();

            requestAnimationFrame(render);
        }

        // ---- Điều khiển bàn phím (chỉ bật khi server cho phép: GET /arena có "drive": true) ----
        // Mỗi lần đổi phím và mỗi 100 ms khi còn giữ phím gửi lại lệnh (heartbeat). Thả hết phím
        // hoặc mất focus: gửi ga/lái = 0 một lần rồi ngừng; server tự STOP sau ~2 giây không lệnh.
        const keys = new Set();
        const KEY_MAP = { KeyW: 'w', ArrowUp: 'w', KeyS: 's', ArrowDown: 's',
                          KeyA: 'a', ArrowLeft: 'a', KeyD: 'd', ArrowRight: 'd',
                          ShiftLeft: 'shift', ShiftRight: 'shift' };
        let heartbeat = null;
        const driveState = document.getElementById('drive-state');

        function post(body) {
            return fetch('/api/drive', { method: 'POST', headers: { 'Content-Type': 'application/json' },
                                         body: JSON.stringify(body) })
                .then(r => { driveState.innerText = r.ok ? 'OK' : 'Lỗi ' + r.status; })
                .catch(() => { driveState.innerText = 'Mất kết nối'; });
        }
        function anyMove() { return keys.has('w') || keys.has('s') || keys.has('a') || keys.has('d'); }
        function currentCommand() {
            const mag = keys.has('shift') ? 100 : 50;
            let throttle = 0, steering = 0;
            if (keys.has('w')) throttle += mag;
            if (keys.has('s')) throttle -= mag;
            if (keys.has('a')) steering += 75;   // +steering = rẽ trái
            if (keys.has('d')) steering -= 75;   // -steering = rẽ phải
            return { action: 'set', throttle: throttle, steering: steering };
        }
        function sendDrive() { post(currentCommand()); }
        function stopHeartbeat() { if (heartbeat) { clearInterval(heartbeat); heartbeat = null; } }
        function startHeartbeat() {
            if (heartbeat) return;
            heartbeat = setInterval(() => { if (anyMove()) sendDrive(); else stopHeartbeat(); }, 100);
        }
        function updateKeyCaps() {
            for (const k of ['w', 'a', 's', 'd', 'shift']) {
                document.getElementById('k-' + k).classList.toggle('on', keys.has(k));
            }
        }
        function releaseAll(sendZero) {
            const had = anyMove();
            keys.clear(); stopHeartbeat(); updateKeyCaps();
            if (had && sendZero) post({ action: 'set', throttle: 0, steering: 0 });
        }

        window.addEventListener('keydown', (e) => {
            if (!driveEnabled || e.ctrlKey || e.metaKey || e.altKey) return;
            if (e.code === 'Space') {
                e.preventDefault();
                if (!e.repeat) {
                    releaseAll(false);
                    document.getElementById('k-space').classList.add('on');
                    post({ action: 'stop' });
                }
                return;
            }
            if (e.code === 'KeyU') {
                if (!e.repeat) { document.getElementById('k-u').classList.add('on'); post({ action: 'unstop' }); }
                return;
            }
            const k = KEY_MAP[e.code];
            if (!k) return;
            e.preventDefault();
            if (e.repeat || keys.has(k)) return;
            keys.add(k); updateKeyCaps();
            if (anyMove()) { sendDrive(); startHeartbeat(); }
        });
        window.addEventListener('keyup', (e) => {
            if (!driveEnabled) return;
            if (e.code === 'Space') { document.getElementById('k-space').classList.remove('on'); return; }
            if (e.code === 'KeyU') { document.getElementById('k-u').classList.remove('on'); return; }
            const k = KEY_MAP[e.code];
            if (!k || !keys.has(k)) return;
            keys.delete(k); updateKeyCaps();
            if (anyMove()) { sendDrive(); } else { stopHeartbeat(); post({ action: 'set', throttle: 0, steering: 0 }); }
        });
        // Chống kẹt phím: mất focus hoặc tab bị ẩn thì nhả hết phím ngay.
        window.addEventListener('blur', () => releaseAll(true));
        document.addEventListener('visibilitychange', () => { if (document.hidden) releaseAll(true); });

        connectSSE();
        requestAnimationFrame(render);
    </script>
</body>
</html>)rawhtml";

} // namespace vctl::backends
