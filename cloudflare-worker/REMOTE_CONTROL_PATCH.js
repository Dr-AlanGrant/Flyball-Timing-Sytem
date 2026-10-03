/*
Flyball Timing System - simple remote control patch

INSTALL:
1. Run REMOTE_CONTROL_SCHEMA.sql against the Worker's existing D1 database.
2. Paste this entire file immediately AFTER:
       var app = new Hono2();
   in the Cloudflare Worker Edit Code screen.
3. Deploy.
4. Open /control on the Worker URL.

Assumptions matching the current timing Worker:
- D1 binding name: timingdata
- secret name: API_KEY
- Hono app variable: app
*/

function remoteAuthorized(c) {
  const supplied = c.req.header("X-API-Key") || "";
  const expected = c.env.API_KEY || "";
  return expected.length > 0 && supplied === expected;
}

function remoteJson(data, status = 200, extraHeaders = {}) {
  return new Response(JSON.stringify(data), {
    status,
    headers: {
      "content-type": "application/json; charset=utf-8",
      "cache-control": "no-store",
      ...extraHeaders
    }
  });
}

function remoteInt(v, fallback = 0) {
  const n = Number(v);
  return Number.isFinite(n) ? Math.trunc(n) : fallback;
}

// ESP32 heartbeat + command poll.
// The ESP sends its current state in the request body.
// At most one unacknowledged command is returned in RESPONSE HEADERS.
app.post("/api/device/poll", async (c) => {
  if (!remoteAuthorized(c)) return remoteJson({ ok: false, error: "unauthorized" }, 401);

  let body;
  try {
    body = await c.req.json();
  } catch {
    return remoteJson({ ok: false, error: "bad json" }, 400);
  }

  const deviceId = String(body.deviceId || c.req.header("X-Device-Id") || "").trim();
  if (!deviceId) return remoteJson({ ok: false, error: "deviceId required" }, 400);

  // Acknowledge the last command first. The ESP repeats this acknowledgement
  // on later polls, making lost responses harmless.
  const ackId = remoteInt(body.ackCommandId, 0);
  if (ackId > 0) {
    await c.env.timingdata.prepare(
      `UPDATE device_commands
       SET ack_at = COALESCE(ack_at, CURRENT_TIMESTAMP),
           result = ?
       WHERE id = ? AND device_id = ?`
    ).bind(String(body.ackResult || "processed"), ackId, deviceId).run();
  }

  const lanes = body.lanes || {};
  const left = lanes.left || {};
  const right = lanes.right || {};

  await c.env.timingdata.prepare(
    `INSERT INTO device_live
      (device_id, unit, device_name, event_id, fw, state,
       left_ready, right_ready, winner, rssi, pending, payload, last_seen)
     VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, CURRENT_TIMESTAMP)
     ON CONFLICT(device_id) DO UPDATE SET
       unit = excluded.unit,
       device_name = excluded.device_name,
       event_id = excluded.event_id,
       fw = excluded.fw,
       state = excluded.state,
       left_ready = excluded.left_ready,
       right_ready = excluded.right_ready,
       winner = excluded.winner,
       rssi = excluded.rssi,
       pending = excluded.pending,
       payload = excluded.payload,
       last_seen = CURRENT_TIMESTAMP`
  ).bind(
    deviceId,
    remoteInt(body.unit, 1),
    String(body.deviceName || ""),
    String(body.eventId || ""),
    String(body.fw || ""),
    remoteInt(body.state, 0),
    left.ready ? 1 : 0,
    right.ready ? 1 : 0,
    remoteInt(body.winner, -1),
    body.rssi == null ? null : remoteInt(body.rssi, 0),
    remoteInt(body.pending, 0),
    JSON.stringify(body)
  ).run();

  // Keep returning the oldest unacknowledged command until the ESP acks it.
  // Duplicate execution is also prevented on-device with a persisted command ID.
  const row = await c.env.timingdata.prepare(
    `SELECT id, command
     FROM device_commands
     WHERE device_id = ? AND ack_at IS NULL
     ORDER BY id ASC
     LIMIT 1`
  ).bind(deviceId).first();

  const headers = {};
  if (row) {
    headers["X-Command-Id"] = String(row.id);
    headers["X-Command"] = String(row.command);

    await c.env.timingdata.prepare(
      `UPDATE device_commands
       SET delivered_at = COALESCE(delivered_at, CURRENT_TIMESTAMP)
       WHERE id = ?`
    ).bind(row.id).run();
  }

  return remoteJson({ ok: true }, 200, headers);
});

// Browser/FlyballScore command endpoint.
// Only one outstanding command per device is allowed.
app.post("/api/device/command", async (c) => {
  if (!remoteAuthorized(c)) return remoteJson({ ok: false, error: "unauthorized" }, 401);

  let body;
  try {
    body = await c.req.json();
  } catch {
    return remoteJson({ ok: false, error: "bad json" }, 400);
  }

  const deviceId = String(body.deviceId || "").trim();
  const command = String(body.command || "").trim().toLowerCase();

  if (!deviceId) return remoteJson({ ok: false, error: "deviceId required" }, 400);
  if (!["start", "end", "reset"].includes(command)) {
    return remoteJson({ ok: false, error: "command must be start, end, or reset" }, 400);
  }

  const pending = await c.env.timingdata.prepare(
    `SELECT id, command
     FROM device_commands
     WHERE device_id = ? AND ack_at IS NULL
     ORDER BY id ASC
     LIMIT 1`
  ).bind(deviceId).first();

  if (pending) {
    return remoteJson({
      ok: false,
      error: "command already pending",
      pending: { id: pending.id, command: pending.command }
    }, 409);
  }

  const result = await c.env.timingdata.prepare(
    `INSERT INTO device_commands (device_id, command)
     VALUES (?, ?)`
  ).bind(deviceId, command).run();

  return remoteJson({
    ok: true,
    commandId: result.meta?.last_row_id ?? null,
    command
  });
});

// Current live state. Read-only and intentionally does not expose the API key.
app.get("/api/device/live", async (c) => {
  const requested = String(c.req.query("deviceId") || "").trim();

  if (requested) {
    const row = await c.env.timingdata.prepare(
      `SELECT device_id, unit, device_name, event_id, fw, state,
              left_ready, right_ready, winner, rssi, pending,
              payload, last_seen
       FROM device_live
       WHERE device_id = ?`
    ).bind(requested).first();

    if (!row) return remoteJson({ ok: false, error: "not found" }, 404);

    let payload = {};
    try { payload = JSON.parse(row.payload || "{}"); } catch {}

    return remoteJson({
      deviceId: row.device_id,
      unit: row.unit,
      deviceName: row.device_name,
      eventId: row.event_id,
      fw: row.fw,
      state: row.state,
      leftReady: !!row.left_ready,
      rightReady: !!row.right_ready,
      winner: row.winner,
      rssi: row.rssi,
      pending: row.pending,
      lastSeen: row.last_seen,
      payload
    });
  }

  const rows = await c.env.timingdata.prepare(
    `SELECT device_id, unit, device_name, fw, state,
            left_ready, right_ready, winner, rssi, pending, last_seen
     FROM device_live
     ORDER BY unit ASC, device_name ASC, device_id ASC`
  ).all();

  return remoteJson((rows.results || []).map((row) => ({
    deviceId: row.device_id,
    unit: row.unit,
    deviceName: row.device_name,
    fw: row.fw,
    state: row.state,
    leftReady: !!row.left_ready,
    rightReady: !!row.right_ready,
    winner: row.winner,
    rssi: row.rssi,
    pending: row.pending,
    lastSeen: row.last_seen
  })));
});

const REMOTE_CONTROL_HTML = String.raw`<!doctype html>
<html>
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Flyball Tree Control</title>
<style>
:root{color-scheme:dark}
*{box-sizing:border-box}
body{font-family:system-ui,sans-serif;background:#0c0c0c;color:#eee;margin:0;padding:18px}
.wrap{max-width:760px;margin:auto}
h1{font-size:24px;margin:0 0 14px}
.card{background:#171717;border:1px solid #333;border-radius:12px;padding:16px;margin:12px 0}
.row{display:flex;gap:12px;align-items:center;flex-wrap:wrap}
.space{justify-content:space-between}
select,input,button{font:inherit;background:#242424;color:#fff;border:1px solid #444;border-radius:8px;padding:10px}
select{min-width:220px}
input{flex:1;min-width:220px}
button{cursor:pointer;font-weight:700;min-width:110px}
button:disabled{opacity:.35;cursor:not-allowed}
.ready{font-size:22px;font-weight:800}
.dot{display:inline-block;width:18px;height:18px;border-radius:50%;background:#555;margin-right:8px;vertical-align:-2px}
.dot.on{background:#28d75f;box-shadow:0 0 12px #28d75f}
.bad{color:#ff6565}
.good{color:#53df7d}
.big{font-size:30px;font-weight:900}
.muted{color:#aaa;font-size:13px}
.lanes{display:grid;grid-template-columns:1fr 1fr;gap:12px}
.lane{background:#202020;border-radius:10px;padding:14px}
.controls{display:flex;gap:10px;flex-wrap:wrap}
#start{background:#165d2d}
#end{background:#712323}
#reset{background:#333}
@media(max-width:600px){.lanes{grid-template-columns:1fr}.controls button{flex:1}}
</style>
</head>
<body>
<div class="wrap">
  <h1>Flyball Tree Control</h1>

  <div class="card">
    <div class="row">
      <select id="device"></select>
      <span id="online" class="muted">Waiting...</span>
    </div>
  </div>

  <div class="card">
    <div class="row space">
      <div>
        <div class="muted">DEVICE</div>
        <div id="name" class="big">—</div>
      </div>
      <div style="text-align:right">
        <div class="muted">RACE STATE</div>
        <div id="state" class="big">—</div>
      </div>
    </div>
  </div>

  <div class="lanes">
    <div class="lane">
      <div id="leftReady" class="ready"><span class="dot"></span>LEFT</div>
      <div id="leftDetail" class="muted">—</div>
    </div>
    <div class="lane">
      <div id="rightReady" class="ready"><span class="dot"></span>RIGHT</div>
      <div id="rightDetail" class="muted">—</div>
    </div>
  </div>

  <div class="card">
    <div class="controls">
      <button id="start">START</button>
      <button id="end">END</button>
      <button id="reset">RESET</button>
    </div>
    <div id="commandStatus" class="muted" style="margin-top:10px">No command sent.</div>
  </div>

  <div class="card">
    <div class="row">
      <input id="apiKey" type="password" placeholder="API key for remote commands">
      <button id="saveKey">Save Key</button>
    </div>
    <div class="muted" style="margin-top:8px">The key stays in this browser's local storage and is only sent in the X-API-Key header.</div>
  </div>

  <div class="card muted" id="network">—</div>
</div>

<script>
const stateNames=["IDLE","COUNTDOWN","GREEN","RUNNING","ENDED"];
const deviceSel=document.getElementById("device");
const apiKey=document.getElementById("apiKey");
apiKey.value=localStorage.getItem("flyball-control-key")||"";

document.getElementById("saveKey").onclick=()=>{
  localStorage.setItem("flyball-control-key",apiKey.value.trim());
  document.getElementById("commandStatus").textContent="API key saved in this browser.";
};

function ageSeconds(s){
  if(!s)return 999999;
  const raw=String(s);
  const iso=/[zZ]|[+-]\d\d:\d\d$/.test(raw)?raw:raw.replace(" ","T")+"Z";
  return Math.max(0,(Date.now()-new Date(iso).getTime())/1000);
}
function f3(v){return v===null||v===undefined?"—":Number(v).toFixed(3)+"s"}

async function loadDevices(){
  const r=await fetch("/api/device/live",{cache:"no-store"});
  if(!r.ok)return;
  const rows=await r.json();
  const old=deviceSel.value;
  deviceSel.innerHTML="";
  for(const d of rows){
    const o=document.createElement("option");
    o.value=d.deviceId;
    o.textContent=(d.deviceName||("Unit "+d.unit))+" · "+d.deviceId.slice(-6);
    deviceSel.appendChild(o);
  }
  if(rows.some(d=>d.deviceId===old))deviceSel.value=old;
}

async function loadLive(){
  if(!deviceSel.value){await loadDevices();if(!deviceSel.value)return}
  const r=await fetch("/api/device/live?deviceId="+encodeURIComponent(deviceSel.value),{cache:"no-store"});
  if(!r.ok)return;
  const d=await r.json();
  const p=d.payload||{};
  const L=p.lanes?.left||{};
  const R=p.lanes?.right||{};
  const age=ageSeconds(d.lastSeen);
  const online=age<7;

  document.getElementById("online").innerHTML=online
    ?'<span class="good">ONLINE</span> · '+Math.round(age)+'s ago'
    :'<span class="bad">OFFLINE</span> · '+Math.round(age)+'s ago';
  document.getElementById("name").textContent=d.deviceName||("Unit "+d.unit);
  document.getElementById("state").textContent=stateNames[d.state]||String(d.state);

  const lr=document.getElementById("leftReady");
  const rr=document.getElementById("rightReady");
  lr.querySelector(".dot").classList.toggle("on",!!d.leftReady);
  rr.querySelector(".dot").classList.toggle("on",!!d.rightReady);
  document.getElementById("leftDetail").textContent="Start "+f3(L.start)+" · Total "+f3(L.total)+(L.fault?" · FAULT":"");
  document.getElementById("rightDetail").textContent="Start "+f3(R.start)+" · Total "+f3(R.total)+(R.fault?" · FAULT":"");

  document.getElementById("network").textContent=
    "Wi-Fi: "+(p.ssid||"—")+" · RSSI "+(d.rssi??"—")+" dBm · Pending uploads "+(d.pending??"—")+" · FW "+(d.fw||"—");

  const readyForStart=p.singleLaneTest?!!d.leftReady:(!!d.leftReady&&!!d.rightReady);
  document.getElementById("start").disabled=!online||d.state!==0||!readyForStart;
  document.getElementById("end").disabled=!online||![1,2,3].includes(Number(d.state));
  document.getElementById("reset").disabled=!online||Number(d.state)!==4;
}

async function command(cmd){
  const key=apiKey.value.trim();
  if(!key){document.getElementById("commandStatus").textContent="Enter the API key first.";return}
  const r=await fetch("/api/device/command",{
    method:"POST",
    headers:{"content-type":"application/json","X-API-Key":key},
    body:JSON.stringify({deviceId:deviceSel.value,command:cmd})
  });
  let j={};try{j=await r.json()}catch{}
  document.getElementById("commandStatus").textContent=r.ok
    ?cmd.toUpperCase()+" queued as command "+(j.commandId??"—")
    :"Command failed: "+(j.error||("HTTP "+r.status));
}
document.getElementById("start").onclick=()=>command("start");
document.getElementById("end").onclick=()=>command("end");
document.getElementById("reset").onclick=()=>command("reset");
deviceSel.onchange=loadLive;

(async()=>{
  await loadDevices();
  await loadLive();
  setInterval(loadLive,1000);
  setInterval(loadDevices,10000);
})();
</script>
</body>
</html>`;

app.get("/control", (c) => c.html(REMOTE_CONTROL_HTML));
