/*
Flyball Timing System - push remote control patch

INSTALL:
1. Run REMOTE_CONTROL_SCHEMA.sql against the Worker's existing D1 database.
2. Paste this entire file immediately AFTER:
       var app = new Hono2();
   in the Cloudflare Worker Edit Code screen.
3. Deploy.
4. Add a Durable Object binding named TREE_HUB for exported class TreeCommandHub.
5. Deploy.
6. Open /control on the Worker URL.

Assumptions matching the current timing Worker:
- D1 binding name: TimingData
- Durable Object binding name: TREE_HUB
- secret name: API_KEY
- Hono app variable: app

The persistent WebSocket is the primary command path. The original HTTPS poll
route remains intact as an automatic fallback.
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

async function remoteAckCommand(db, deviceId, ackId, ackResult) {
  if (!ackId) return;
  await db.prepare(
    `UPDATE device_commands
     SET ack_at = COALESCE(ack_at, CURRENT_TIMESTAMP),
         result = ?
     WHERE id = ? AND device_id = ?`
  ).bind(String(ackResult || "processed"), ackId, deviceId).run();
}

async function remoteStoreLive(db, body, deviceId) {
  const lanes = body.lanes || {};
  const left = lanes.left || {};
  const right = lanes.right || {};

  await db.prepare(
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
}

// One Durable Object instance is used per physical tree. It keeps the tree's
// outbound WebSocket and any browser viewer sockets together at Cloudflare's
// edge. The Hibernation API lets those sockets stay connected without keeping
// the object continuously awake.
export class TreeCommandHub {
  constructor(state, env) {
    this.state = state;
    this.env = env;
  }

  async fetch(request) {
    const url = new URL(request.url);

    if ((request.headers.get("Upgrade") || "").toLowerCase() === "websocket") {
      const deviceId = String(url.searchParams.get("deviceId") || "").trim();
      if (!deviceId) return remoteJson({ ok: false, error: "deviceId required" }, 400);

      const role = url.pathname.endsWith("/watch") ? "viewer" : "device";
      const pair = new WebSocketPair();
      const [client, server] = Object.values(pair);

      this.state.acceptWebSocket(server, [role]);
      server.serializeAttachment({ role, deviceId, connectedAt: Date.now() });

      if (role === "device") {
        this.broadcastViewers(JSON.stringify({
          type: "device_connection",
          online: true,
          serverAt: new Date().toISOString()
        }));
      }

      return new Response(null, { status: 101, webSocket: client });
    }

    if (url.pathname === "/command" && request.method === "POST") {
      let body = {};
      try { body = await request.json(); } catch {}

      const id = remoteInt(body.id, 0);
      const command = String(body.command || "").trim().toLowerCase();
      if (!id || !["start", "end", "reset"].includes(command)) {
        return remoteJson({ ok: false, error: "bad command" }, 400);
      }

      let pushed = 0;
      const msg = JSON.stringify({ type: "command", id, command });
      for (const ws of this.state.getWebSockets("device")) {
        try {
          if (ws.readyState === 1) {
            ws.send(msg);
            pushed++;
          }
        } catch {}
      }
      return remoteJson({ ok: true, pushed });
    }

    return remoteJson({ ok: false, error: "not found" }, 404);
  }

  broadcastViewers(message) {
    for (const ws of this.state.getWebSockets("viewer")) {
      try {
        if (ws.readyState === 1) ws.send(message);
      } catch {}
    }
  }

  async webSocketMessage(ws, message) {
    const attachment = ws.deserializeAttachment() || {};
    if (attachment.role !== "device") return;

    let body = {};
    try {
      body = JSON.parse(typeof message === "string" ? message : new TextDecoder().decode(message));
    } catch {
      return;
    }

    const deviceId = String(attachment.deviceId || body.deviceId || "").trim();
    if (!deviceId) return;

    if (body.type === "state") {
      const serverAt = new Date().toISOString();

      // Browser viewers get the live state immediately; D1 persistence follows.
      this.broadcastViewers(JSON.stringify({
        type: "state",
        data: body,
        serverAt
      }));

      await remoteStoreLive(this.env.TimingData, body, deviceId);

      const ackId = remoteInt(body.ackCommandId, 0);
      if (ackId > 0) {
        await remoteAckCommand(
          this.env.TimingData,
          deviceId,
          ackId,
          String(body.ackResult || "processed")
        );
      }
      return;
    }

    if (body.type === "ack") {
      const id = remoteInt(body.id, 0);
      const result = String(body.result || "processed");
      if (!id) return;

      this.broadcastViewers(JSON.stringify({
        type: "ack",
        id,
        result,
        serverAt: new Date().toISOString()
      }));

      await remoteAckCommand(this.env.TimingData, deviceId, id, result);
    }
  }

  async webSocketClose(ws) {
    const attachment = ws.deserializeAttachment() || {};
    if (attachment.role === "device") {
      this.broadcastViewers(JSON.stringify({
        type: "device_connection",
        online: false,
        serverAt: new Date().toISOString()
      }));
    }
  }

  async webSocketError(ws) {
    const attachment = ws.deserializeAttachment() || {};
    if (attachment.role === "device") {
      this.broadcastViewers(JSON.stringify({
        type: "device_connection",
        online: false,
        serverAt: new Date().toISOString()
      }));
    }
  }
}

// ESP32 persistent command/state socket. Device authentication happens before
// the request is forwarded into the per-device Durable Object.
app.get("/api/device/socket", async (c) => {
  if (!remoteAuthorized(c)) return remoteJson({ ok: false, error: "unauthorized" }, 401);

  const deviceId = String(c.req.query("deviceId") || c.req.header("X-Device-Id") || "").trim();
  if (!deviceId) return remoteJson({ ok: false, error: "deviceId required" }, 400);

  if (!c.env.TREE_HUB) return remoteJson({ ok: false, error: "TREE_HUB binding missing" }, 503);
  const id = c.env.TREE_HUB.idFromName(deviceId);
  return c.env.TREE_HUB.get(id).fetch(c.req.raw);
});

// Read-only browser socket for live state and command acknowledgements.
app.get("/api/device/watch", async (c) => {
  const deviceId = String(c.req.query("deviceId") || "").trim();
  if (!deviceId) return remoteJson({ ok: false, error: "deviceId required" }, 400);

  if (!c.env.TREE_HUB) return remoteJson({ ok: false, error: "TREE_HUB binding missing" }, 503);
  const id = c.env.TREE_HUB.idFromName(deviceId);
  return c.env.TREE_HUB.get(id).fetch(c.req.raw);
});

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
    await remoteAckCommand(
      c.env.TimingData,
      deviceId,
      ackId,
      String(body.ackResult || "processed")
    );
  }

  await remoteStoreLive(c.env.TimingData, body, deviceId);

  // Keep returning the oldest unacknowledged command until the ESP acks it.
  // Duplicate execution is also prevented on-device with a persisted command ID.
  const row = await c.env.TimingData.prepare(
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

    await c.env.TimingData.prepare(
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

  const pending = await c.env.TimingData.prepare(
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

  const result = await c.env.TimingData.prepare(
    `INSERT INTO device_commands (device_id, command)
     VALUES (?, ?)`
  ).bind(deviceId, command).run();

  const commandId = result.meta?.last_row_id ?? null;
  let pushed = false;

  if (commandId && c.env.TREE_HUB) {
    try {
      const hubId = c.env.TREE_HUB.idFromName(deviceId);
      const hub = c.env.TREE_HUB.get(hubId);
      const pushResponse = await hub.fetch(new Request("https://tree-hub/command", {
        method: "POST",
        headers: { "content-type": "application/json" },
        body: JSON.stringify({ id: commandId, command })
      }));

      const pushResult = await pushResponse.json().catch(() => ({}));
      pushed = !!(pushResponse.ok && Number(pushResult.pushed || 0) > 0);

      if (pushed) {
        await c.env.TimingData.prepare(
          `UPDATE device_commands
           SET delivered_at = COALESCE(delivered_at, CURRENT_TIMESTAMP)
           WHERE id = ?`
        ).bind(commandId).run();
      }
    } catch {
      // Keep the D1 row pending. The existing /api/device/poll path will
      // deliver it automatically if the persistent socket is unavailable.
    }
  }

  return remoteJson({
    ok: true,
    commandId,
    command,
    pushed,
    transport: pushed ? "websocket" : "poll-fallback"
  });
});

// Command acknowledgement/result lookup used by the control page when its
// viewer socket is unavailable or a browser missed the push acknowledgement.
app.get("/api/device/command/status", async (c) => {
  if (!remoteAuthorized(c)) return remoteJson({ ok: false, error: "unauthorized" }, 401);

  const id = remoteInt(c.req.query("id"), 0);
  const deviceId = String(c.req.query("deviceId") || "").trim();
  if (!id || !deviceId) return remoteJson({ ok: false, error: "id and deviceId required" }, 400);

  const row = await c.env.TimingData.prepare(
    `SELECT id, command, created_at, delivered_at, ack_at, result
     FROM device_commands
     WHERE id = ? AND device_id = ?`
  ).bind(id, deviceId).first();

  if (!row) return remoteJson({ ok: false, error: "not found" }, 404);

  return remoteJson({
    ok: true,
    id: row.id,
    command: row.command,
    createdAt: row.created_at,
    deliveredAt: row.delivered_at,
    ackAt: row.ack_at,
    result: row.result
  });
});

// Current live state. Read-only and intentionally does not expose the API key.
app.get("/api/device/live", async (c) => {
  const requested = String(c.req.query("deviceId") || "").trim();

  if (requested) {
    const row = await c.env.TimingData.prepare(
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

  const rows = await c.env.TimingData.prepare(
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
.wrap{max-width:860px;margin:auto}
h1{font-size:24px;margin:0}
.top{display:flex;align-items:center;justify-content:space-between;gap:12px;flex-wrap:wrap;margin-bottom:14px}
.card{background:#171717;border:1px solid #333;border-radius:12px;padding:16px;margin:12px 0}
.row{display:flex;gap:12px;align-items:center;flex-wrap:wrap}
.space{justify-content:space-between}
select,input,button,.linkbtn{font:inherit;background:#242424;color:#fff;border:1px solid #444;border-radius:8px;padding:10px}
select{min-width:220px}
input{flex:1;min-width:220px}
button{cursor:pointer;font-weight:700;min-width:110px}
button:disabled{opacity:.35;cursor:not-allowed}
.linkbtn{text-decoration:none;font-weight:700;display:inline-block}
.ready{font-size:22px;font-weight:800}
.dot{display:inline-block;width:18px;height:18px;border-radius:50%;background:#555;margin-right:8px;vertical-align:-2px}
.dot.on{background:#28d75f;box-shadow:0 0 12px #28d75f}
.bad{color:#ff6565}
.good{color:#53df7d}
.warn{color:#ffc857}
.big{font-size:30px;font-weight:900}
.muted{color:#aaa;font-size:13px}
.lanes{display:grid;grid-template-columns:1fr 1fr;gap:12px}
.lane{background:#202020;border:1px solid #333;border-radius:10px;padding:14px}
.lane-summary{margin-top:9px;font-size:14px}
.dog-times{margin-top:10px;display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:6px;font-family:ui-monospace,SFMono-Regular,monospace}
.dog{background:#171717;border-radius:7px;padding:7px 8px;border:1px solid #303030}
.fault{color:#ff6565;font-weight:800}
.fault-list{margin-top:8px;color:#ff7d7d;font-size:12px;font-weight:700}
.controls{display:flex;gap:10px;flex-wrap:wrap}
#start{background:#165d2d}
#end{background:#712323}
#reset{background:#333}
.statusline{margin-top:10px;min-height:20px}
@media(max-width:600px){.lanes{grid-template-columns:1fr}.controls button{flex:1}.dog-times{grid-template-columns:1fr 1fr}}
</style>
</head>
<body>
<div class="wrap">
  <div class="top">
    <h1>Flyball Tree Control</h1>
    <a class="linkbtn" href="/dashboard">PREVIOUS RACES</a>
  </div>

  <div class="card">
    <div class="row">
      <select id="device"></select>
      <span id="online" class="muted">Waiting...</span>
      <span id="pushState" class="muted">Live socket connecting...</span>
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
      <div id="leftSummary" class="lane-summary">—</div>
      <div id="leftTimes" class="dog-times"></div>
      <div id="leftFaults" class="fault-list"></div>
    </div>
    <div class="lane">
      <div id="rightReady" class="ready"><span class="dot"></span>RIGHT</div>
      <div id="rightSummary" class="lane-summary">—</div>
      <div id="rightTimes" class="dog-times"></div>
      <div id="rightFaults" class="fault-list"></div>
    </div>
  </div>

  <div class="card">
    <div class="controls">
      <button id="start">START</button>
      <button id="end">END</button>
      <button id="reset">RESET</button>
    </div>
    <div id="commandStatus" class="muted statusline">No command sent.</div>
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
let watchSocket=null;
let watchReconnectTimer=null;
let lastServerAt=null;
let lastPayload=null;
let commandBusy=false;
let lastAckId=0;
let lastPointerAt=0;

apiKey.value=localStorage.getItem("flyball-control-key")||"";

document.getElementById("saveKey").onclick=()=>{
  localStorage.setItem("flyball-control-key",apiKey.value.trim());
  setCommandStatus("API key saved in this browser.","good");
};

function esc(v){
  return String(v??"")
    .replaceAll("&","&amp;")
    .replaceAll("<","&lt;")
    .replaceAll(">","&gt;")
    .replaceAll('"',"&quot;")
    .replaceAll("'","&#039;");
}

function ageSeconds(s){
  if(!s)return 999999;
  const raw=String(s);
  const iso=/[zZ]|[+-]\d\d:\d\d$/.test(raw)?raw:raw.replace(" ","T")+"Z";
  return Math.max(0,(Date.now()-new Date(iso).getTime())/1000);
}

function f3(v){return v===null||v===undefined?"—":Number(v).toFixed(3)+"s"}

function faultLabel(f){
  if(!f)return "";
  if(f.type==="early_start")return "early start";
  if(f.type==="early_pass")return "early pass";
  return String(f.type||"fault").replaceAll("_"," ");
}

function faultForDog(lane,dog){
  const faults=Array.isArray(lane?.faults)?lane.faults:[];
  return faults.find(f=>Number(f?.dog)===dog)||null;
}

function setCommandStatus(text,cls){
  const el=document.getElementById("commandStatus");
  el.className="muted statusline"+(cls?" "+cls:"");
  el.textContent=text;
}

function renderLane(prefix,lane,ready){
  lane=lane||{};
  const readyEl=document.getElementById(prefix+"Ready");
  readyEl.querySelector(".dot").classList.toggle("on",!!ready);

  const startFault=faultForDog(lane,1);
  document.getElementById(prefix+"Summary").innerHTML=
    "Start <span class='"+(startFault?"fault":"")+"'>"+f3(lane.start)+"</span> · Total "+f3(lane.total);

  const times=Array.isArray(lane.times)?lane.times:[];
  document.getElementById(prefix+"Times").innerHTML=times.length
    ?times.map((t,i)=>{
      const dog=i+1;
      const fault=faultForDog(lane,dog);
      return "<div class='dog "+(fault?"fault":"")+"'>D"+dog+" "+f3(t)+(fault?" · "+esc(faultLabel(fault)):"")+"</div>";
    }).join("")
    :"<div class='muted'>No dog times yet</div>";

  const faults=Array.isArray(lane.faults)?lane.faults:[];
  document.getElementById(prefix+"Faults").innerHTML=faults.length
    ?faults.map(f=>"D"+esc(f.dog)+" "+esc(faultLabel(f))).join(" · ")
    :"";
}

function renderPayload(p,serverAt){
  p=p||{};
  lastPayload=p;
  lastServerAt=serverAt||lastServerAt||new Date().toISOString();

  const L=p.lanes?.left||{};
  const R=p.lanes?.right||{};
  const age=ageSeconds(lastServerAt);
  const online=age<7;

  document.getElementById("online").innerHTML=online
    ?"<span class='good'>ONLINE</span> · "+Math.round(age)+"s ago"
    :"<span class='bad'>OFFLINE</span> · "+Math.round(age)+"s ago";
  document.getElementById("name").textContent=p.deviceName||("Unit "+(p.unit??"—"));
  document.getElementById("state").textContent=stateNames[Number(p.state)]||String(p.state??"—");

  renderLane("left",L,!!L.ready);
  renderLane("right",R,!!R.ready);

  document.getElementById("network").textContent=
    "Wi-Fi: "+(p.ssid||"—")+" · RSSI "+(p.rssi??"—")+" dBm · Pending uploads "+(p.pending??"—")+" · FW "+(p.fw||"—");

  const readyForStart=p.singleLaneTest?!!L.ready:(!!L.ready&&!!R.ready);
  document.getElementById("start").disabled=commandBusy||!online||Number(p.state)!==0||!readyForStart;
  document.getElementById("end").disabled=commandBusy||!online||![1,2,3].includes(Number(p.state));
  document.getElementById("reset").disabled=commandBusy||!online||Number(p.state)!==4;
}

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
  renderPayload(d.payload||{},d.lastSeen);
}

function connectWatch(){
  if(watchReconnectTimer){clearTimeout(watchReconnectTimer);watchReconnectTimer=null}
  if(watchSocket){try{watchSocket.close()}catch{}watchSocket=null}
  if(!deviceSel.value)return;

  const scheme=location.protocol==="https:"?"wss":"ws";
  const url=scheme+"://"+location.host+"/api/device/watch?deviceId="+encodeURIComponent(deviceSel.value);
  const ws=new WebSocket(url);
  watchSocket=ws;

  document.getElementById("pushState").textContent="Live socket connecting...";

  ws.onopen=()=>{
    document.getElementById("pushState").innerHTML="<span class='good'>LIVE PUSH</span>";
  };

  ws.onmessage=(event)=>{
    let m={};
    try{m=JSON.parse(event.data)}catch{return}

    if(m.type==="state"){
      renderPayload(m.data||{},m.serverAt);
      return;
    }

    if(m.type==="ack"){
      lastAckId=Number(m.id||0);
      commandBusy=false;
      showAck(m.id,m.result);
      if(lastPayload)renderPayload(lastPayload,lastServerAt);
      return;
    }

    if(m.type==="device_connection"){
      if(m.online){
        document.getElementById("online").innerHTML="<span class='good'>ONLINE</span> · push connected";
      }else{
        document.getElementById("online").innerHTML="<span class='bad'>OFFLINE</span> · tree socket disconnected";
      }
    }
  };

  ws.onclose=()=>{
    if(watchSocket!==ws)return;
    document.getElementById("pushState").innerHTML="<span class='warn'>POLL VIEW</span>";
    watchReconnectTimer=setTimeout(connectWatch,1500);
  };

  ws.onerror=()=>{};
}

function friendlyResult(result){
  const map={
    "accepted":"accepted",
    "already_processed":"already processed",
    "rejected:not_idle":"rejected — race is not IDLE",
    "rejected:not_ready":"rejected — lanes are not ready",
    "rejected:not_running":"rejected — race is not running",
    "rejected:end_lockout":"rejected — END is locked for 5 seconds after START",
    "rejected:not_ended":"rejected — race is not ENDED",
    "rejected:unknown_command":"rejected — unknown command"
  };
  return map[result]||String(result||"processed");
}

function showAck(id,result){
  const friendly=friendlyResult(result);
  const accepted=result==="accepted"||result==="already_processed";
  setCommandStatus("Command "+id+": "+friendly,accepted?"good":"bad");
}

async function waitForAck(id){
  const key=apiKey.value.trim();
  for(let i=0;i<20;i++){
    if(lastAckId===Number(id))return;
    await new Promise(r=>setTimeout(r,200));
    try{
      const r=await fetch(
        "/api/device/command/status?id="+encodeURIComponent(id)+"&deviceId="+encodeURIComponent(deviceSel.value),
        {headers:{"X-API-Key":key},cache:"no-store"}
      );
      if(!r.ok)continue;
      const j=await r.json();
      if(j.ackAt){
        lastAckId=Number(id);
        commandBusy=false;
        showAck(id,j.result);
        if(lastPayload)renderPayload(lastPayload,lastServerAt);
        return;
      }
    }catch{}
  }
  commandBusy=false;
  setCommandStatus("Command "+id+" sent; acknowledgement still pending.","warn");
  if(lastPayload)renderPayload(lastPayload,lastServerAt);
}

async function command(cmd){
  if(commandBusy)return;
  const key=apiKey.value.trim();
  if(!key){setCommandStatus("Enter the API key first.","bad");return}

  commandBusy=true;
  if(lastPayload)renderPayload(lastPayload,lastServerAt);
  setCommandStatus(cmd.toUpperCase()+" sending...","warn");

  let r,j={};
  try{
    r=await fetch("/api/device/command",{
      method:"POST",
      headers:{"content-type":"application/json","X-API-Key":key},
      body:JSON.stringify({deviceId:deviceSel.value,command:cmd})
    });
    try{j=await r.json()}catch{}
  }catch{
    commandBusy=false;
    setCommandStatus("Command failed: network error","bad");
    if(lastPayload)renderPayload(lastPayload,lastServerAt);
    return;
  }

  if(!r.ok){
    commandBusy=false;
    setCommandStatus("Command failed: "+(j.error||("HTTP "+r.status)),"bad");
    if(lastPayload)renderPayload(lastPayload,lastServerAt);
    return;
  }

  setCommandStatus(
    j.pushed
      ?cmd.toUpperCase()+" pushed directly to tree · waiting for acknowledgement..."
      :cmd.toUpperCase()+" queued · tree push socket unavailable, poll fallback active...",
    j.pushed?"good":"warn"
  );
  waitForAck(j.commandId);
}

function wireCommandButton(id,cmd){
  const b=document.getElementById(id);
  b.addEventListener("pointerdown",(e)=>{
    if(b.disabled)return;
    lastPointerAt=Date.now();
    e.preventDefault();
    command(cmd);
  });
  b.addEventListener("click",()=>{
    if(Date.now()-lastPointerAt<500)return;
    command(cmd);
  });
}

wireCommandButton("start","start");
wireCommandButton("end","end");
wireCommandButton("reset","reset");

deviceSel.onchange=async()=>{
  await loadLive();
  connectWatch();
};

(async()=>{
  await loadDevices();
  await loadLive();
  connectWatch();

  // Device discovery stays slow. Live state normally arrives by WebSocket;
  // this polling is only a fallback if a viewer socket cannot be maintained.
  setInterval(loadDevices,10000);
  setInterval(()=>{
    if(!watchSocket||watchSocket.readyState!==WebSocket.OPEN)loadLive();
    else if(lastServerAt&&lastPayload)renderPayload(lastPayload,lastServerAt);
  },1000);
})();
</script>
</body>
</html>`

app.get("/control", (c) => c.html(REMOTE_CONTROL_HTML));
