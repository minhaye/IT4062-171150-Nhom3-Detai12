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
                <h2>Thông tin sân chạy</h2>
                <div style="font-size: 0.8rem; color: var(--text-muted); line-height: 1.6;">
                    <div>• Kích thước: 20.0m &times; 15.0m</div>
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

        const ARENA_WIDTH = 20.0;
        const ARENA_HEIGHT = 15.0;
        const VEHICLE_LEN = 0.50;
        const VEHICLE_WID = 0.25;

        let curState = { x: 10.0, y: 7.5, th: 0.0, v: 0.0, steer: 0.0, th_pct: 0, st_pct: 0, status: 0, fault: 0 };
        let renderState = { x: 10.0, y: 7.5, th: 0.0 };
        let trail = [];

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

            if (d.fault) {
                faultBanner.style.display = 'block';
                safetyBanner.className = 'banner safe';
                safetyBanner.innerText = 'SAFE_LOCKED (BACKEND FAULT)';
            } else {
                faultBanner.style.display = 'none';
                if (d.status === 2 || d.status === 1) { // CONTROLLED / ARMED
                    safetyBanner.className = 'banner active';
                    safetyBanner.innerText = 'CONTROLLED (ACTIVE)';
                } else {
                    safetyBanner.className = 'banner safe';
                    safetyBanner.innerText = 'SAFE_LOCKED';
                }
            }
        }

        function render() {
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
            for (let x = 2; x < ARENA_WIDTH; x += 2) {
                const p1 = toScreen(x, 0), p2 = toScreen(x, ARENA_HEIGHT);
                ctx.beginPath(); ctx.moveTo(p1.x, p1.y); ctx.lineTo(p2.x, p2.y); ctx.stroke();
            }
            for (let y = 2; y < ARENA_HEIGHT; y += 2) {
                const p1 = toScreen(0, y), p2 = toScreen(ARENA_WIDTH, y);
                ctx.beginPath(); ctx.moveTo(p1.x, p1.y); ctx.lineTo(p2.x, p2.y); ctx.stroke();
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

        connectSSE();
        requestAnimationFrame(render);
    </script>
</body>
</html>)rawhtml";

} // namespace vctl::backends
