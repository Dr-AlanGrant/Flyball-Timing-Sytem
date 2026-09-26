// Paste this block immediately after:
//   var app = new Hono2();
// in the Cloudflare Worker Edit Code screen.
// It adds the new dashboard without changing the existing API routes or root asset.

const DASHBOARD_HTML = String.raw`<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8" />
<meta name="viewport" content="width=device-width, initial-scale=1.0" />
<title>Flyball Timing Dashboard</title>
<style>
  :root {
    color-scheme: dark;
    --bg: #000000;
    --panel: #171717;
    --panel-2: #202020;
    --border: #343434;
    --text: #ffffff;
    --muted: #a3a3a3;
    --subtle: #737373;
    --button: #2b2b2b;
    --button-hover: #3a3a3a;
    --fault: #ff4d4f;
    --fault-soft: #ff8a8c;
    --badge: #303030;
    --row-hover: #202020;
  }

  :root[data-theme="light"] {
    color-scheme: light;
    --bg: #f5f5f5;
    --panel: #ffffff;
    --panel-2: #f0f0f0;
    --border: #d4d4d4;
    --text: #111111;
    --muted: #525252;
    --subtle: #737373;
    --button: #e5e5e5;
    --button-hover: #d4d4d4;
    --fault: #c62828;
    --fault-soft: #b91c1c;
    --badge: #e5e5e5;
    --row-hover: #f3f3f3;
  }

  * { margin: 0; padding: 0; box-sizing: border-box; }
  body { font-family: system-ui, -apple-system, sans-serif; background: var(--bg); color: var(--text); min-height: 100vh; padding: 20px; }
  h1 { color: var(--text); margin-bottom: 20px; font-size: 24px; }
  .header { display: flex; justify-content: space-between; align-items: center; margin-bottom: 24px; flex-wrap: wrap; gap: 12px; }
  .header-actions { display:flex; gap:12px; align-items:center; flex-wrap:wrap; }
  .refresh-btn, .theme-btn { background: var(--button); color: var(--text); border: 1px solid var(--border); padding: 10px 16px; border-radius: 8px; cursor: pointer; font-size: 14px; }
  .refresh-btn:hover, .theme-btn:hover { background: var(--button-hover); }
  .device-select { background: var(--panel); color: var(--text); border: 1px solid var(--border); padding: 10px 16px; border-radius: 8px; font-size: 14px; }
  .stats { display: grid; grid-template-columns: repeat(auto-fit, minmax(280px, 1fr)); gap: 16px; margin-bottom: 24px; }
  .stat-card { background: var(--panel); border-radius: 12px; padding: 20px; border: 1px solid var(--border); }
  .stat-label { color: var(--muted); font-size: 12px; text-transform: uppercase; letter-spacing: 1px; margin-bottom: 8px; }
  .stat-value { font-size: 28px; font-weight: bold; color: var(--text); }
  .stat-value.left, .stat-value.right { color: var(--text); }
  .stat-unit { font-size: 14px; color: var(--subtle); margin-left: 4px; }
  .stat-starts { margin-top: 8px; font-family: monospace; font-size: 12px; color: var(--muted); }
  .readings { background: var(--panel); border-radius: 12px; border: 1px solid var(--border); overflow: auto; }
  .readings-header { padding: 16px 20px; border-bottom: 1px solid var(--border); font-weight: bold; color: var(--muted); text-transform: uppercase; font-size: 12px; letter-spacing: 1px; }
  table { width: 100%; border-collapse: collapse; min-width: 1000px; }
  th { text-align: left; padding: 12px 20px; color: var(--subtle); font-size: 12px; text-transform: uppercase; letter-spacing: 0.5px; border-bottom: 1px solid var(--border); }
  td { padding: 14px 20px; border-bottom: 1px solid var(--border); font-size: 14px; vertical-align: top; color: var(--text); }
  tr:hover { background: var(--row-hover); }
  .status-badge { display: inline-block; padding: 4px 10px; border-radius: 20px; font-size: 12px; font-weight: bold; background: var(--badge); color: var(--text); border: 1px solid var(--border); }
  .status-final, .status-partial { background: var(--badge); color: var(--text); }
  .lane-start { margin-top: 3px; font-family: monospace; font-size: 12px; color: var(--muted); }
  .lane-times { margin-top: 3px; font-family: monospace; font-size: 12px; color: var(--text); }
  .fault-time { color: var(--fault); font-weight: 800; }
  .fault-start { color: var(--fault); font-weight: 800; }
  .lane-faults { margin-top: 4px; font-size: 11px; color: var(--fault-soft); font-weight: 700; }
  .empty { text-align: center; padding: 40px; color: var(--subtle); }
  .time-ago { color: var(--muted); font-size: 12px; }
</style>
</head>
<body>
  <div class="header">
    <h1>Flyball Timing Dashboard</h1>
    <div class="header-actions">
      <select class="device-select" id="deviceSelect" onchange="loadData()">
        <option value="">All Devices</option>
      </select>
      <button class="theme-btn" id="themeToggle" type="button">Light mode</button>
      <button class="refresh-btn" onclick="loadData()">Refresh</button>
    </div>
  </div>

  <div class="stats" id="stats"></div>

  <div class="readings">
    <div class="readings-header">Recent Readings</div>
    <table>
      <thead>
        <tr>
          <th>Device</th>
          <th>Run</th>
          <th>Rev</th>
          <th>Status</th>
          <th>Left Lane</th>
          <th>Right Lane</th>
          <th>FW</th>
          <th>Finished At</th>
        </tr>
      </thead>
      <tbody id="readingsBody">
        <tr><td colspan="8" class="empty">Loading...</td></tr>
      </tbody>
    </table>
  </div>

<script>
const API_BASE = window.location.origin;
const THEME_KEY = 'flyball-dashboard-theme';

function applyTheme(theme) {
  const resolved = theme === 'light' ? 'light' : 'dark';
  document.documentElement.dataset.theme = resolved;
  localStorage.setItem(THEME_KEY, resolved);
  const btn = document.getElementById('themeToggle');
  if (btn) btn.textContent = resolved === 'dark' ? 'Light mode' : 'Dark mode';
}

function initTheme() {
  applyTheme(localStorage.getItem(THEME_KEY) || 'dark');
  document.getElementById('themeToggle')?.addEventListener('click', () => {
    const current = document.documentElement.dataset.theme || 'dark';
    applyTheme(current === 'dark' ? 'light' : 'dark');
  });
}

initTheme();

async function fetchJSON(url) {
  const res = await fetch(url, { cache: 'no-store' });
  if (!res.ok) return null;
  return res.json();
}

function esc(v) {
  return String(v ?? '')
    .replaceAll('&', '&amp;')
    .replaceAll('<', '&lt;')
    .replaceAll('>', '&gt;')
    .replaceAll('"', '&quot;')
    .replaceAll("'", '&#039;');
}

function timeAgo(dateStr) {
  if (!dateStr) return '—';
  const raw = String(dateStr);
  const normalized = /[zZ]|[+-]\d\d:\d\d$/.test(raw) ? raw : raw.replace(' ', 'T') + 'Z';
  const diff = Date.now() - new Date(normalized).getTime();
  if (isNaN(diff)) return '—';
  const mins = Math.floor(diff / 60000);
  if (mins < 1) return 'just now';
  if (mins < 60) return mins + ' min ago';
  const hrs = Math.floor(mins / 60);
  if (hrs < 24) return hrs + ' hr ago';
  return Math.floor(hrs / 24) + ' days ago';
}

function fmtNum(n) {
  if (n === null || n === undefined || Number.isNaN(Number(n))) return '—';
  return Number(n).toFixed(3);
}

function faultForDog(lane, dogNumber) {
  const faults = Array.isArray(lane?.faults) ? lane.faults : [];
  return faults.find(f => Number(f?.dog) === dogNumber) || null;
}

function faultLabel(f) {
  if (!f) return '';
  if (f.type === 'early_start') return 'early start';
  if (f.type === 'early_pass') return 'early pass';
  return String(f.type || 'fault').replaceAll('_', ' ');
}

function fmtStart(lane) {
  if (!lane || lane.start === null || lane.start === undefined) return '—';
  const f = faultForDog(lane, 1);
  const cls = f ? 'fault-start' : '';
  return '<span class="' + cls + '">' + fmtNum(lane.start) + 's</span>';
}

function fmtTimes(lane) {
  if (!lane || !Array.isArray(lane.times) || !lane.times.length) return '—';
  return lane.times.map((t, i) => {
    const dog = i + 1;
    const f = faultForDog(lane, dog);
    const cls = f ? 'fault-time' : '';
    const title = f ? ' title="' + esc(faultLabel(f)) + '"' : '';
    return '<span class="' + cls + '"' + title + '>D' + dog + ' ' + fmtNum(t) + '</span>';
  }).join(', ');
}

function fmtFaults(lane) {
  const faults = Array.isArray(lane?.faults) ? lane.faults : [];
  if (!faults.length) return '';
  return '<div class="lane-faults">' + faults.map(f =>
    'D' + esc(f.dog) + ' ' + esc(faultLabel(f))
  ).join(' · ') + '</div>';
}

async function loadData() {
  const deviceFilter = document.getElementById('deviceSelect').value;

  const devices = await fetchJSON(API_BASE + '/api/devices');
  if (devices && devices.length) {
    const sel = document.getElementById('deviceSelect');
    const current = sel.value;
    sel.innerHTML = '<option value="">All Devices</option>';
    devices.forEach(d => {
      const opt = document.createElement('option');
      opt.value = d.deviceId;
      opt.textContent = d.deviceId;
      if (current === d.deviceId) opt.selected = true;
      sel.appendChild(opt);
    });
  }

  const latestUrl = deviceFilter
    ? API_BASE + '/api/latest?deviceId=' + encodeURIComponent(deviceFilter)
    : API_BASE + '/api/latest';
  const latest = await fetchJSON(latestUrl);
  const latestArr = Array.isArray(latest) ? latest : (latest ? [latest] : []);

  const statsDiv = document.getElementById('stats');
  if (latestArr.length === 0) {
    statsDiv.innerHTML = '<div class="stat-card"><div class="stat-label">No Data</div><div class="stat-value">Waiting for readings...</div></div>';
  } else {
    statsDiv.innerHTML = latestArr.map(r => {
      const L = r.lanes?.left || {};
      const R = r.lanes?.right || {};
      return '<div class="stat-card">' +
        '<div class="stat-label">' + esc(r.deviceId || '—') + ' · ' + timeAgo(r.createdAt || r.updatedAt) + '</div>' +
        '<div style="display:flex;gap:24px;margin-top:8px;">' +
          '<div><div class="stat-label">Left Total</div><div class="stat-value left">' + fmtNum(r.leftTotal) + '<span class="stat-unit">s</span></div></div>' +
          '<div><div class="stat-label">Right Total</div><div class="stat-value right">' + fmtNum(r.rightTotal) + '<span class="stat-unit">s</span></div></div>' +
        '</div>' +
        '<div class="stat-starts">Left start: ' + fmtStart(L) + ' &nbsp; Right start: ' + fmtStart(R) + '</div>' +
        '<div style="margin-top:8px;font-size:12px;color:#64748b;">Run ' + esc(r.run ?? '—') + ' · Rev ' + esc(r.rev ?? '—') + ' · ' + esc(r.status || '—') + '</div>' +
      '</div>';
    }).join('');
  }

  const readingsUrl = deviceFilter
    ? API_BASE + '/api/readings?deviceId=' + encodeURIComponent(deviceFilter) + '&limit=20'
    : API_BASE + '/api/readings?limit=20';
  const readings = await fetchJSON(readingsUrl);
  const tbody = document.getElementById('readingsBody');

  if (!readings || readings.length === 0) {
    tbody.innerHTML = '<tr><td colspan="8" class="empty">No readings yet</td></tr>';
    return;
  }

  tbody.innerHTML = readings.map(r => {
    const leftLane = r.lanes?.left || {};
    const rightLane = r.lanes?.right || {};
    const statusClass = r.status === 'final' ? 'status-final' : 'status-partial';

    const laneCell = (lane, total) =>
      '<div style="font-weight:bold;color:var(--text);">' + fmtNum(total) + 's</div>' +
      '<div class="lane-start">Start: ' + fmtStart(lane) + '</div>' +
      '<div class="lane-times">' + fmtTimes(lane) + '</div>' +
      fmtFaults(lane);

    return '<tr>' +
      '<td>' + esc(r.deviceId || '—') + '</td>' +
      '<td>' + esc(r.run ?? '—') + '</td>' +
      '<td>' + esc(r.rev ?? '—') + '</td>' +
      '<td><span class="status-badge ' + statusClass + '">' + esc(r.status || '—') + '</span></td>' +
      '<td>' + laneCell(leftLane, r.leftTotal) + '</td>' +
      '<td>' + laneCell(rightLane, r.rightTotal) + '</td>' +
      '<td>' + esc(r.fw || '—') + '</td>' +
      '<td class="time-ago">' + esc(r.finishedAt || '—') + '</td>' +
    '</tr>';
  }).join('');
}

loadData();
// The old dashboard waited up to 10 seconds. Two seconds keeps it feeling live
// without turning the page into an aggressive polling loop.
setInterval(loadData, 2000);
</script>
</body>
</html>
`;

app.get("/dashboard", (c) => c.html(DASHBOARD_HTML));
