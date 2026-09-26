// === Flyball Timer UI — dogs persisted on device, lineup saved per race, names in Live/Previous ===
// Endpoints used:
//   GET  /v1/data
//   POST /v1/start, /v1/end, /v1/reset
//   GET  /v1/races?limit=,  /v1/races?index=
//   GET  /v1/wifi/scan
//   GET/POST /v1/wifi
//   POST /v1/wifi/apply
//   GET/POST /v1/dogs
//   GET/POST /v1/lineup

(() => {
  const $  = (s) => document.querySelector(s);
  const $$ = (s) => Array.from(document.querySelectorAll(s));

  // ---------- State/formatting ----------
  const STATE_NAMES = ["IDLE","COUNTDOWN","GREEN","RUNNING","ENDED"];

  const app = {
    ws: null,
    pollTimer: null,
    pollBusy: false,
    deviceEpochBaseMs: null,   // Date.now() - j.nowMs (if firmware provides nowMs)
    lastState: null,           // track transitions to ENDED
    lastLiveSeq: null,         // firmware revision counter for stale/gap detection
    lastLiveAt: 0,
    lastLiveSource: "",
    lastWsAt: 0,
    LS_WINSTYLE: "ft_winner_style", // "backwash"|"crown"|"both"|"off" (optional UI bling)
    LS_THEME: "ft_theme",      // "dark"|"light"
  };

  // ---------- Theme ----------
  function applyTheme(theme){
    const resolved = theme === "light" ? "light" : "dark";
    document.documentElement.dataset.theme = resolved;
    localStorage.setItem(app.LS_THEME, resolved);

    const btn = $("#btnTheme");
    if (btn) {
      btn.textContent = resolved === "light" ? "Dark Mode" : "Light Mode";
      btn.setAttribute("aria-label",
        resolved === "light" ? "Switch to dark mode" : "Switch to light mode");
    }
  }

  function initTheme(){
    const saved = localStorage.getItem(app.LS_THEME) || "dark";
    applyTheme(saved);
    $("#btnTheme")?.addEventListener("click", ()=>{
      const current = document.documentElement.dataset.theme || "dark";
      applyTheme(current === "light" ? "dark" : "light");
    });
  }

  initTheme();

  // ---------- small utils ----------
  function fmtSec(v){
    if (v == null) return "—";
    const n = +v;
    return Number.isFinite(n) ? n.toFixed(3) : "—";
  }
  function p2(n){ return String(n).padStart(2,"0"); }
  function p3(n){ return String(n).padStart(3,"0"); }

  function calibrateEpoch(j){
    if (app.deviceEpochBaseMs == null && typeof j?.nowMs === "number" && j.nowMs > 0){
      app.deviceEpochBaseMs = Date.now() - j.nowMs;
    }
  }
  function fmtLocalFromDeviceMillis(deviceMs){
    if (!deviceMs || deviceMs <= 0) return "";
    if (app.deviceEpochBaseMs == null) return "";
    const d = new Date(app.deviceEpochBaseMs + deviceMs);
    return `${d.getFullYear()}-${p2(d.getMonth()+1)}-${p2(d.getDate())} ${p2(d.getHours())}:${p2(d.getMinutes())}:${p2(d.getSeconds())}.${p3(d.getMilliseconds())}`;
  }

  function toast(msg){
    const t = $("#toast"); if(!t) return;
    t.textContent = msg;
    t.classList.remove("hidden");
    setTimeout(()=>t.classList.add("hidden"), 1500);
  }

  // ---------- Tabs ----------
  function switchTab(name){
    // header buttons have data-tab="live|previous|settings|debug"
    // sections are id="tab-live|tab-previous|tab-settings|tab-debug"
    $$(".tab-btn").forEach(b => b.classList.toggle("active", b.dataset.tab === name));
    $$(".tab").forEach(s => s.classList.toggle("active", s.id === `tab-${name}`));
    if (name === "previous") loadPrevious();
    if (name === "settings") { loadSavedWifi(); hydrateDogEditor(); hydrateWinnerStyle(); }
  }
  $$(".tab-btn").forEach(b => b.addEventListener("click", () => switchTab(b.dataset.tab)));
  $$("[data-tabgo]").forEach(b => b.addEventListener("click", () => switchTab(b.getAttribute("data-tabgo"))));

  // ---------- Buttons ----------
  $("#btnStart")?.addEventListener("click", async ()=>{
    try{
      const r = await fetch("/v1/start",{method:"POST"});
      if (!r.ok) toast((await r.text()) || "Start failed");
    }catch{ toast("Start failed"); }
    fetchLive();
  });

  $("#btnEnd")?.addEventListener("click", async ()=>{
    try{
      const r = await fetch("/v1/end",{method:"POST"});
      if (!r.ok) toast((await r.text()) || "End failed");
    }catch{ toast("End failed"); }
    fetchLive();
  });

  $("#btnReset")?.addEventListener("click", async ()=>{
    try{
      const r = await fetch("/v1/reset",{method:"POST"});
      if (!r.ok) toast((await r.text()) || "Reset failed");
    }catch{ toast("Reset failed"); }
    fetchLive();
    applyWinnerUI(-1);
  });

  // ---------- Winner UI (optional bling) ----------
  function getWinnerStyle(){ return localStorage.getItem(app.LS_WINSTYLE) || "backwash"; }
  function setWinnerStyle(v){ localStorage.setItem(app.LS_WINSTYLE, v || "backwash"); }
  function getLaneEl(which /* 0 left, 1 right */) {
    const sel = which === 0 ? '[data-lane="left"]' : '[data-lane="right"]';
    return document.querySelector(sel) ||
           document.getElementById(which === 0 ? "leftLane" : "rightLane") ||
           null;
  }
  function clearWinnerUI() {
    document.querySelectorAll('.lane').forEach(el => {
      el.classList.remove('winner-backwash', 'winner-crown');
    });
  }
  function applyWinnerUI(winner /* -1 none, 0 left, 1 right */) {
    clearWinnerUI();
    if (winner !== 0 && winner !== 1) return;
    const el = getLaneEl(winner); if (!el) return;

    const style = getWinnerStyle();
    if (style === "backwash" || style === "both") el.classList.add('winner-backwash');
    if (style === "crown"    || style === "both") el.classList.add('winner-crown');
  }
  function hydrateWinnerStyle(){
    const sel = $("#winnerStyle");
    if (!sel) return;
    sel.value = getWinnerStyle();
    sel.onchange = ()=> {
      setWinnerStyle(sel.value);
      // re-apply immediately with current winner text if present
      const txt = $("#winnerVal")?.textContent || "—";
      applyWinnerUI(txt === "Left" ? 0 : txt === "Right" ? 1 : -1);
    };
  }

  // ---------- Dogs (persisted on device) ----------
  async function fetchDogs() {
    try {
      const r = await fetch("/v1/dogs",{cache:"no-cache"});
      if (!r.ok) return [];
      const j = await r.json();
      return Array.isArray(j.dogs) ? j.dogs : [];
    } catch { return []; }
  }
  async function saveDogsToDevice(dogs) {
    try {
      await fetch("/v1/dogs", {
        method:"POST",
        headers:{"Content-Type":"application/json"},
        body: JSON.stringify({dogs})
      });
    } catch {}
  }

  async function hydrateDogEditor(){
    const list = $("#dogList");
    if (!list) { await hydrateDogSelects(); return; }
    const dogs = await fetchDogs();
    list.innerHTML = "";
    dogs.forEach((name, idx) => {
      const div = document.createElement("div");
      div.className = "chip";
      div.innerHTML = `<span>${name}</span><button title="Remove">✕</button>`;
      div.querySelector("button").addEventListener("click", async ()=>{
        const d2 = (await fetchDogs()).filter((_,i)=>i!==idx);
        await saveDogsToDevice(d2);
        hydrateDogEditor(); // refresh editor + selects
      });
      list.appendChild(div);
    });
    await hydrateDogSelects();
  }

  async function hydrateDogSelects(){
	let dogs = await fetchDogs();
	// Sort alphabetically, case-insensitive
	dogs = dogs.slice().sort((a,b) => a.toLowerCase().localeCompare(b.toLowerCase()));

	const ids = ["Ldog1","Ldog2","Ldog3","Ldog4","Rdog1","Rdog2","Rdog3","Rdog4"];
	ids.forEach(id=>{
		const el = document.getElementById(id);
		if (el) {
			const opts = [`<option value="">—</option>`];
			dogs.forEach(d => opts.push(`<option>${d}</option>`));
			el.innerHTML = opts.join("");
    }
  });
}


  $("#btnAddDog")?.addEventListener("click", async ()=>{
    const inp = $("#newDogName");
    const name = (inp?.value || "").trim();
    if (!name) return;
    const dogs = await fetchDogs();
    if (!dogs.includes(name)) dogs.push(name);
    await saveDogsToDevice(dogs);
    inp.value = "";
    hydrateDogEditor();
  });

  $("#btnClearDogs")?.addEventListener("click", async ()=>{
    await saveDogsToDevice([]);
    hydrateDogEditor();
  });

  // Current lane labels from selects (fallback to D1..D4)
  function currentLaneLabels(which /* 'left'|'right' */){
    const ids = which==='left' ? ["Ldog1","Ldog2","Ldog3","Ldog4"] : ["Rdog1","Rdog2","Rdog3","Rdog4"];
    return ids.map((id,i) => ($("#"+id)?.value || "").trim() || `D${i+1}`);
  }

  // ---------- Lineup per race (persist on device) ----------
  async function saveLineupForRace(seqStart){
    if (!seqStart) return;
    const leftDogs  = ["Ldog1","Ldog2","Ldog3","Ldog4"].map(id => $("#"+id)?.value || "").filter(Boolean);
    const rightDogs = ["Rdog1","Rdog2","Rdog3","Rdog4"].map(id => $("#"+id)?.value || "").filter(Boolean);
    const leftTeam  = $("#leftTeamName")?.value || "";
    const rightTeam = $("#rightTeamName")?.value || "";
    try{
      await fetch("/v1/lineup", {
        method:"POST",
        headers:{ "Content-Type":"application/json" },
        body: JSON.stringify({ seqStart, leftTeam, rightTeam, leftDogs, rightDogs })
      });
    }catch{}
  }
  async function fetchLineup(seqStart){
    if (!seqStart) return null;
    try{
      const r = await fetch(`/v1/lineup?seq=${seqStart}`, {cache:"no-cache"});
      if (!r.ok) return null;
      return await r.json();
    }catch{ return null; }
  }

  // ---------- Live rendering ----------
  function renderLane(which, lane, liveFaultEl, state){
    $(`#${which}Name`)  && ($(`#${which}Name`).textContent  = lane?.name || which[0].toUpperCase()+which.slice(1));
    $(`#${which}Start`) && ($(`#${which}Start`).textContent = fmtSec(lane?.start));
    $(`#${which}Total`) && ($(`#${which}Total`).textContent = fmtSec(lane?.total));

    if (liveFaultEl){
      const lf = !!lane?.liveFault;
      const dog = Number(lane?.liveFaultDog) || 0;
      liveFaultEl.textContent = lf ? (dog ? `Live Fault — D${dog}` : "Live Fault") : "Live Fault";
      liveFaultEl.classList.toggle("hidden", !lf);
    }

    const tbody = $(`#${which}Times`);
    if (!tbody) return;

    const times  = Array.isArray(lane?.times)  ? lane.times  : [];
    const faults = Array.isArray(lane?.faults) ? lane.faults : [];
    const labels = currentLaneLabels(which); // use dog names if set

    const key = JSON.stringify({times, faults, labels});
    if (tbody.dataset.key === key) return;

    tbody.innerHTML = "";
    for (let i=0;i<times.length;i++){
      const tr = document.createElement("tr");
      if (faults[i]) tr.classList.add("fault");
      const label = labels[i] || `D${i+1}`;
      tr.innerHTML = `<td>${label}</td><td>${fmtSec(times[i])}</td><td>${faults[i] ? "F" : ""}</td>`;
      tbody.appendChild(tr);
    }
    tbody.dataset.key = key;
  }

  function renderAlignment(j){
    $("#leftAligned")  && ($("#leftAligned").textContent  = j?.leftAligned  ? "Yes":"No");
    $("#rightAligned") && ($("#rightAligned").textContent = j?.rightAligned ? "Yes":"No");
  }

  function renderDebug(j){
    $("#dbgStateVal") && ($("#dbgStateVal").textContent = STATE_NAMES[j.state ?? 0]);
    $("#dbgLnext") && ($("#dbgLnext").textContent = j?.left?.nextIdx ?? "—");
    $("#dbgRnext") && ($("#dbgRnext").textContent = j?.right?.nextIdx ?? "—");
    $("#dbgLfin")  && ($("#dbgLfin").textContent  = j?.left?.finished  ? "Yes":"No");
    $("#dbgRfin")  && ($("#dbgRfin").textContent  = j?.right?.finished ? "Yes":"No");
    if (j?.pins){
      $("#dbgLs") && ($("#dbgLs").textContent = j.pins.ls);
      $("#dbgLr") && ($("#dbgLr").textContent = j.pins.lr);
      $("#dbgRs") && ($("#dbgRs").textContent = j.pins.rs);
      $("#dbgRr") && ($("#dbgRr").textContent = j.pins.rr);
      $("#dbgBtnS") && ($("#dbgBtnS").textContent = j.pins.btnStart);
      $("#dbgBtnR") && ($("#dbgBtnR").textContent = j.pins.btnReset);
    }
  }

  function renderNet(net){
    if (!net) return;
    const apSSID  = document.getElementById("sApSsid");
    const apIP    = document.getElementById("sApIp");
    const staSSID = document.getElementById("sStaSsid");
    const staIP   = document.getElementById("sStaIp");
    const rssi    = document.getElementById("sRssi");

    if (apSSID)  apSSID.textContent  = net.apSSID || "—";
    if (apIP)    apIP.textContent    = net.apIP   || "192.168.4.1";
    if (staSSID) staSSID.textContent = net.staSSID || "—";
    if (staIP)   staIP.textContent   = net.staIP   || "—";
    if (rssi)    rssi.textContent    = (typeof net.rssi === "number" && net.rssi !== 0) ? `${net.rssi} dBm` : "—";
  }

  async function renderLive(j, source = "unknown"){
    if (!j) return;

    const seq = Number(j.liveSeq);
    if (Number.isFinite(seq)) {
      // Ignore an older HTTP response that arrives after a newer WebSocket frame.
      if (app.lastLiveSeq != null && seq < app.lastLiveSeq) return;

      if (app.lastLiveSeq != null && seq > app.lastLiveSeq + 1) {
        console.warn("[live] revision gap", {
          from: app.lastLiveSeq,
          to: seq,
          source,
          gap: seq - app.lastLiveSeq - 1
        });
      }
      app.lastLiveSeq = seq;
    }

    app.lastLiveAt = Date.now();
    app.lastLiveSource = source;
    calibrateEpoch(j);

    $("#stateVal") && ($("#stateVal").textContent = STATE_NAMES[j.state ?? 0]);
    renderAlignment(j);

    if ("canStart" in j && $("#btnStart")) $("#btnStart").disabled = !j.canStart;
    if ("canEnd"   in j && $("#btnEnd"))   $("#btnEnd").disabled   = !j.canEnd;
    if ("canIdle"  in j && $("#btnReset")) $("#btnReset").disabled = !j.canIdle;

    const liveFaultEls = $$(".lane .live-fault");
    renderLane("left",  j.left,  liveFaultEls[0], j.state);
    renderLane("right", j.right, liveFaultEls[1], j.state);

    // Winner text + bling (if your HTML has #winnerVal & .lane wrappers)
    const WIN = { [-1]:"—", 0:"Left", 1:"Right" };
    if ($("#winnerVal") && typeof j.winner === "number") {
      $("#winnerVal").textContent = WIN[j.winner] ?? "—";
      applyWinnerUI(j.winner);
    } else {
      applyWinnerUI(-1);
    }

    // On transition to ENDED, save the current lineup to the light tree.
    // Update lastState before awaiting the POST so overlapping WS/poll frames
    // cannot trigger duplicate lineup saves.
    const stateChanged = app.lastState !== j.state;
    app.lastState = j.state;
    if (stateChanged && j.state === 4 /* ENDED */) {
      const seqStart = j.startedAt || 0;
      await saveLineupForRace(seqStart);
    }

    renderDebug(j);
    renderNet(j.net);
  }

  // ---------- Transport (WS primary + always-on HTTP safety net) ----------
  function connectWS(){
    try{
      const proto = location.protocol === "https:" ? "wss" : "ws";
      const ws = new WebSocket(`${proto}://${location.host}:81/`);
      app.ws = ws;
      ws.onopen = ()=>{ app.lastWsAt = Date.now(); fetchLive(); };
      ws.onmessage = (ev)=>{
        app.lastWsAt = Date.now();
        try{ renderLive(JSON.parse(ev.data), "ws"); }catch{}
      };
      ws.onclose = ()=>{
        if (app.ws === ws) app.ws = null;
        setTimeout(connectWS, 1500);
      };
      ws.onerror = ()=> ws.close();
    }catch{
      setTimeout(connectWS, 1500);
    }
  }

  async function fetchLive(){
    if (app.pollBusy) return;
    app.pollBusy = true;
    try{
      const r = await fetch("/v1/data", { cache:"no-cache" });
      if (r.ok) await renderLive(await r.json(), "poll");
    }catch{}
    finally{ app.pollBusy = false; }
  }

  function pollDelayMs(){
    // COUNTDOWN/GREEN/RUNNING: keep the tablet within ~250 ms even if WS stalls.
    return (app.lastState === 1 || app.lastState === 2 || app.lastState === 3) ? 250 : 1000;
  }

  function schedulePoll(){
    clearTimeout(app.pollTimer);
    app.pollTimer = setTimeout(async ()=>{
      await fetchLive();

      // The ESP sends WS snapshots every ~250 ms while a client is attached.
      // If an open socket goes silent during a race, force a reconnect instead
      // of trusting a half-dead connection indefinitely.
      const active = app.lastState === 1 || app.lastState === 2 || app.lastState === 3;
      if (active && app.ws?.readyState === WebSocket.OPEN &&
          app.lastWsAt && Date.now() - app.lastWsAt > 1500) {
        console.warn("[live] WebSocket stale; reconnecting");
        app.ws.close();
      }

      schedulePoll();
    }, pollDelayMs());
  }

  function startPolling(){
    schedulePoll();
  }

  // ---------- Previous Races ----------
  function lineForLaneWithNames(label, startTime, times, faults, names){
    const parts = [];
    parts.push(`${label}: S ${fmtSec(startTime)}`);
    for (let i = 0; i < (times?.length || 0); i++){
      const nm = (names && names[i]) ? names[i] : `D${i+1}`;
      const t  = fmtSec(times[i]);
      const f  = faults?.[i] ? " (F)" : "";
      parts.push(`${nm} ${t}${f}`);
    }
    return parts.join("  ");
  }

  function renderPrevDetail(rec, lineup){
    const Ls = document.getElementById("pdLeftStart");
    const Rs = document.getElementById("pdRightStart");
    if (Ls) Ls.textContent = (rec.leftStartTime  != null) ? (+rec.leftStartTime).toFixed(3)  : "—";
    if (Rs) Rs.textContent = (rec.rightStartTime != null) ? (+rec.rightStartTime).toFixed(3) : "—";

    const lt = Array.isArray(rec.left) ? rec.left : [];
    const lf = Array.isArray(rec.leftFaults) ? rec.leftFaults : [];
    const lnames = lineup?.leftDogs || [];
    const lbody = document.getElementById("pdLeftTimes");
    if (lbody){
      lbody.innerHTML = lt.map((t,i)=>{
        const f = !!lf[i];
        const nm = lnames[i] || `D${i+1}`;
        return `<tr${f?' class="fault"':''}><td>${nm}</td><td>${Number(t).toFixed(3)}</td><td>${f?'F':''}</td></tr>`;
      }).join("");
    }

    const rt = Array.isArray(rec.right) ? rec.right : [];
    const rf = Array.isArray(rec.rightFaults) ? rec.rightFaults : [];
    const rnames = lineup?.rightDogs || [];
    const rbody = document.getElementById("pdRightTimes");
    if (rbody){
      rbody.innerHTML = rt.map((t,i)=>{
        const f = !!rf[i];
        const nm = rnames[i] || `D${i+1}`;
        return `<tr${f?' class="fault"':''}><td>${nm}</td><td>${Number(t).toFixed(3)}</td><td>${f?'F':''}</td></tr>`;
      }).join("");
    }
  }

  // Make "Details" work even on tablet by using an inline onclick.
  window.showRace = async function(ix){
    const box = document.getElementById("prevDetails");
    if (box){
      box.classList.remove("hidden");
      box.innerHTML = "<div class='muted'>Loading…</div>";
    }
    try{
      const rr = await fetch(`/v1/races?index=${ix}`, { cache:"no-cache" });
      if (!rr.ok){ if (box) box.innerHTML = "<div class='muted'>Not found</div>"; return; }
      const rec = await rr.json();
      const lineup = await fetchLineup(rec.seqStart);

      if (box){
        box.classList.remove("hidden");
        box.innerHTML = `
          <h2>Race Details</h2>
          <div class="grid2">
            <div>
              <h3>Left Lane</h3>
              <div>Start: <span id="pdLeftStart">—</span></div>
              <table class="times">
                <thead><tr><th>Dog</th><th>Time</th><th>Fault</th></tr></thead>
                <tbody id="pdLeftTimes"></tbody>
              </table>
            </div>
            <div>
              <h3>Right Lane</h3>
              <div>Start: <span id="pdRightStart">—</span></div>
              <table class="times">
                <thead><tr><th>Dog</th><th>Time</th><th>Fault</th></tr></thead>
                <tbody id="pdRightTimes"></tbody>
              </table>
            </div>
          </div>`;
      }
      renderPrevDetail(rec, lineup || {});
    }catch(e){
      if (box) box.innerHTML = "<div class='muted'>Error loading details</div>";
    }
  };

  async function loadPrevious(){
    const limit = Math.max(1, Math.min(40, +($("#prevLimit")?.value || 10)));
    const list  = $("#prevList");
    const box   = $("#prevDetails");
    if (box) box.classList.add("hidden");
    list.innerHTML = "<div class='muted'>Loading…</div>";
    try{
      const r = await fetch(`/v1/races?limit=${limit}`, { cache:"no-cache" });
      if (!r.ok){ list.innerHTML = "<div class='muted'>No data</div>"; return; }
      const arr = await r.json();
      if (!Array.isArray(arr) || !arr.length){ list.innerHTML = "<div class='muted'>No saved races yet.</div>"; return; }

      list.innerHTML = "";
      // Build rows first, then hydrate each with details+lineup for compact lines.
      arr.forEach((rec, idx) => {
        const when = fmtLocalFromDeviceMillis(rec.seqStart) || "—";
        const el = document.createElement("div");
        el.className = "lane";
        el.innerHTML = `
          <div style="display:flex;justify-content:space-between;align-items:center;gap:8px;flex-wrap:wrap;">
            <strong>Race #${idx+1}</strong>
            <span class="muted">${when}</span>
          </div>
          <pre id="raceLine-${idx}" style="margin-top:8px; white-space:pre-wrap; font-family:inherit;"></pre>
          <div style="margin-top:10px;">
            <button class="btn btn--ghost" onclick="showRace(${idx})">Details</button>
          </div>`;
        list.appendChild(el);
      });

      // Hydrate compact lines (with dog names from lineup if saved)
      arr.forEach(async (_rec, idx) => {
        try {
          const rr = await fetch(`/v1/races?index=${idx}`, { cache:"no-cache" });
          if (!rr.ok) return;
          const rec = await rr.json();
          const lu  = await fetchLineup(rec.seqStart);
          const leftLine  = lineForLaneWithNames("Left",  rec.leftStartTime,  rec.left || [],  rec.leftFaults || [],  lu?.leftDogs || []);
          const rightLine = lineForLaneWithNames("Right", rec.rightStartTime, rec.right || [], rec.rightFaults || [], lu?.rightDogs || []);
          const el = document.getElementById(`raceLine-${idx}`);
          if (el) el.textContent = `${leftLine}\n${rightLine}`;
        } catch (_) {}
      });

    }catch{
      list.innerHTML = "<div class='muted'>Error</div>";
    }
  }

  $("#btnRefreshPrev")?.addEventListener("click", loadPrevious);
  $("#prevLimit")?.addEventListener("change", loadPrevious);

  // ---------- Wi-Fi scan + saved list ----------
  $("#btnScan")?.addEventListener("click", async ()=>{
    const host = $("#scanResults");
    if (host) host.textContent = "Scanning…";
    try{
      const r = await fetch("/v1/wifi/scan", { cache:"no-cache" });
      const nets = await r.json();
      if (!Array.isArray(nets) || !nets.length){ if (host) host.textContent = "No networks found."; return; }
      if (host){
        host.innerHTML = nets.map(n => `
          <div class="scan-item" data-ssid="${n.ssid}">
            <div>${n.ssid || "(hidden)"}</div>
            <div class="muted">${n.rssi ?? ""} dBm</div>
            <div class="lock">${n.secure ? "🔒" : ""}</div>
            <button class="btn btn--ghost pickNet">Use SSID</button>
          </div>`).join("");
        $$(".pickNet").forEach(b=>{
          b.addEventListener("click", ()=>{
            const ssid = b.closest(".scan-item")?.dataset.ssid || "";
            addWifiRow(ssid, "");
          });
        });
      }
    }catch{ if (host) host.textContent = "Scan failed."; }
  });

  $("#btnAddWifi")?.addEventListener("click", ()=> addWifiRow("", ""));

  function addWifiRow(ssid, pass){
    const list = $("#wifiList");
    const row  = document.createElement("div");
    row.className = "wifi-row";
    row.innerHTML = `
      <input type="text" placeholder="SSID" value="${ssid}">
      <input type="password" placeholder="Password" value="${pass}">
      <span class="showpass"><input type="checkbox"> show</span>
      <button class="btn btn--ghost remove">Remove</button>`;
    list?.appendChild(row);
    row.querySelector(".showpass input").addEventListener("change", (ev)=>{
      const pass = row.querySelectorAll("input")[1];
      pass.type = ev.target.checked ? "text" : "password";
    });
    row.querySelector(".remove").addEventListener("click", ()=> row.remove());
  }

  function readWifiFromForm(){
    const rows = $$("#wifiList .wifi-row");
    const wifi = [];
    rows.forEach(r=>{
      const [ssidEl, passEl] = r.querySelectorAll("input");
      const ssid = (ssidEl?.value || "").trim();
      const pass = (passEl?.value || "");
      if (ssid) wifi.push({ ssid, pass });
    });
    return wifi;
  }

  async function loadSavedWifi(){
    try{
      const r = await fetch("/v1/wifi", { cache: "no-cache" });
      if (!r.ok) return;
      const j = await r.json();
      const list = $("#wifiList");
      if (!list) return;
      list.innerHTML = "";
      (j?.wifi || []).forEach(w => addWifiRow(w?.ssid || "", w?.pass || ""));
    }catch{}
  }

  $("#btnSave")?.addEventListener("click", async ()=>{
    const wifi = readWifiFromForm();
    try{
      const r = await fetch("/v1/wifi", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ wifi })
      });
      if (!r.ok){ toast("Save failed"); return; }
      await fetch("/v1/wifi/apply", { method: "POST" });
      // persist winner UI style if Settings has the dropdown
      const ws = $("#winnerStyle")?.value;
      if (ws) setWinnerStyle(ws);
      toast("Saved");
    }catch{
      toast("Save failed");
    }
  });

  // ---------- Boot ----------
  document.addEventListener("DOMContentLoaded", ()=>{
    $$("form").forEach(f => f.addEventListener("submit", e => e.preventDefault()));
    switchTab("live");
    connectWS();
    fetchLive();
    startPolling();
    // Prep dogs dropdowns if those controls exist in your HTML
    hydrateDogSelects();
  });
})();
