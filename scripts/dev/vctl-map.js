'use strict';

function mapPose(sample, elapsedMs) {
  if (sample.state !== 'fresh') return { state: sample.state === 'stale' ? 'stale' : 'unknown' };
  const age = sample.age_ms + elapsedMs;
  if (!Number.isFinite(age) || age < 0 || age >= 300) return { state: 'stale' };
  return { state: 'fresh', pose: sample.pose, age };
}

const canvas = document.getElementById('world');
const ctx = canvas.getContext('2d');
const roster = document.getElementById('vehicles');
const connection = document.getElementById('connection');
const rows = new Map();
let last = null, requestedAt = 0, connected = false, inFlight = null;

function render() {
  if (!last) return;
  const { arena, obstacles, vehicles } = last;
  const scale = Math.min(canvas.width / arena.width, canvas.height / arena.height);
  const top = (canvas.height - arena.height * scale) / 2;
  const left = (canvas.width - arena.width * scale) / 2;
  const x = (m) => left + m * scale;
  const y = (m) => top + (arena.height - m) * scale;
  ctx.clearRect(0, 0, canvas.width, canvas.height);
  ctx.fillStyle = '#18243a';
  ctx.fillRect(left, top, arena.width * scale, arena.height * scale);
  ctx.fillStyle = '#64748b';
  for (const box of obstacles) ctx.fillRect(x(box.x0), y(box.y1), (box.x1 - box.x0) * scale, (box.y1 - box.y0) * scale);
  let index = 0;
  for (const [id, sample] of Object.entries(vehicles)) {
    const entry = mapPose(sample, performance.now() - requestedAt);
    if (!rows.has(id)) {
      const row = document.createElement('li');
      roster.appendChild(row);
      rows.set(id, row);
    }
    rows.get(id).textContent = entry.state === 'fresh'
      ? `${id}: ${entry.pose.v.toFixed(2)} m/s · ${Math.ceil(entry.age)} ms`
      : `${id}: ${entry.state}`;
    const color = `hsl(${index++ * 137.5}, 85%, 70%)`;
    if (entry.state !== 'fresh') continue;
    const pose = entry.pose;
    ctx.fillStyle = color;
    ctx.save();
    ctx.translate(x(pose.x), y(pose.y));
    ctx.rotate(-pose.th);
    const length = arena.vehicle_length * scale, width = arena.vehicle_width * scale;
    ctx.fillRect(-length / 2, -width / 2, length, width);
    ctx.beginPath(); ctx.moveTo(length / 2, -width / 2); ctx.lineTo(length / 2 + 5, 0);
    ctx.lineTo(length / 2, width / 2); ctx.fill();
    ctx.restore();
    ctx.font = '14px system-ui';
    ctx.fillText(id, x(pose.x) + 8, y(pose.y) - 6);
  }
  connection.textContent = connected ? 'Local observations · no extrapolation' : 'Map disconnected · last samples expire';
}

async function poll() {
  if (inFlight || document.hidden) return;
  const request = new AbortController();
  inFlight = request;
  const before = performance.now();
  const timeout = setTimeout(() => request.abort(), 500);
  try {
    const reply = await fetch('/poses', { cache: 'no-store', signal: request.signal });
    if (!reply.ok) throw new Error('Map unavailable');
    last = await reply.json();
    requestedAt = before; // Include the full browser request time in the freshness upper bound.
    connected = true;
  } catch (_) {
    connected = false;
  } finally {
    clearTimeout(timeout);
    inFlight = null;
  }
}

window.addEventListener('pagehide', () => { if (inFlight) inFlight.abort(); });
setInterval(poll, 100);
setInterval(render, 50);
poll();
