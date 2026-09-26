// Settings-page controller plus browser-side Cloudflare result forwarding.
// The ESP32 only queues final race JSON in LittleFS. This page performs HTTPS
// uploads and ACKs a queued race only after Cloudflare returns success.
(() => {
  const $ = (s) => document.querySelector(s);
  const $$ = (s) => Array.from(document.querySelectorAll(s));

  const API_KEY_STORAGE = "flyballCloudflareApiKey";
  let loadedWifiKey = null;
  let apiConfig = null;
  let apiDrainBusy = false;

  function toast(msg) {
    const el = $("#toast");
    if (!el) return;
    el.textContent = msg;
    el.classList.remove("hidden");
    setTimeout(() => el.classList.add("hidden"), 1500);
  }

  function setApiResult(text) {
    const el = $("#apiLastResult");
    if (el) el.textContent = text || "—";
  }

  function localDateString(d = new Date()) {
    const y = d.getFullYear();
    const m = String(d.getMonth() + 1).padStart(2, "0");
    const day = String(d.getDate()).padStart(2, "0");
    return `${y}-${m}-${day}`;
  }

  function cacheApiConfig(j) {
    apiConfig = {
      enabled: !!j.apiUploadEnabled,
      unit: Number(j.apiUnitNumber) || 1,
      eventId: (j.apiEventId || "").trim(),
      url: (j.apiUrl || "").trim(),
      key: localStorage.getItem(API_KEY_STORAGE) || ""
    };
  }

  async function fetchDeviceSettings() {
    const r = await fetch("/v1/settings", { cache: "no-cache" });
    if (!r.ok) throw new Error("settings HTTP " + r.status);
    const j = await r.json();
    cacheApiConfig(j);
    return j;
  }

  async function loadDeviceSettings() {
    try {
      const j = await fetchDeviceSettings();

      const setNum = (id, value) => {
        const el = $(id);
        if (el && value != null) el.value = value;
      };
      const setText = (id, value) => {
        const el = $(id);
        if (el && value != null) el.value = value;
      };

      setNum("#powerMa", j.powerMa);
      setNum("#brightness", j.brightness);
      setNum("#debounceStart", j.debounceStart);
      setNum("#debounceEarly", j.debounceEarly);
      setNum("#debounceBtn", j.debounceBtn);
      setNum("#apiUnitNumber", j.apiUnitNumber);

      setText("#apiEventId", j.apiEventId || "");
      setText("#apiUrl", j.apiUrl || "");
      setText("#apiKey", localStorage.getItem(API_KEY_STORAGE) || "");

      const apiEnabled = $("#apiUploadEnabled");
      if (apiEnabled) apiEnabled.checked = !!j.apiUploadEnabled;

      const sl = $("#singleLaneTest");
      if (sl) sl.checked = !!j.singleLaneTest;

      await loadApiStatus();
    } catch (_) {}
  }

  async function loadApiStatus() {
    try {
      const r = await fetch("/v1/api/status", { cache: "no-cache" });
      if (!r.ok) return;
      const j = await r.json();

      const pending = $("#apiPending");
      const result = $("#apiLastResult");
      const header = $("#apiDeviceHeader");

      if (pending) pending.textContent = j.pending ?? "—";
      if (result) result.textContent = j.lastResult || "—";
      if (header) header.textContent = j.deviceHeader || "—";
    } catch (_) {}
  }

  async function estimateFinishDate(item) {
    if (item.finishedAt) {
      const d = new Date(item.finishedAt);
      if (!Number.isNaN(d.getTime())) return d;
    }

    const queuedAtMs = Number(item._queuedAtMs);
    if (Number.isFinite(queuedAtMs) && queuedAtMs >= 0) {
      try {
        const r = await fetch("/v1/data", { cache: "no-cache" });
        if (r.ok) {
          const live = await r.json();
          const nowMs = Number(live.nowMs);
          // Same boot: use the queued uptime to reconstruct the finish time
          // from the browser's real clock.
          if (Number.isFinite(nowMs) && nowMs >= queuedAtMs) {
            return new Date(Date.now() - (nowMs - queuedAtMs));
          }
        }
      } catch (_) {}
    }

    // Rebooted or unavailable: best available timestamp is upload time.
    return new Date();
  }

  async function drainApiQueue() {
    if (apiDrainBusy) return;
    apiDrainBusy = true;

    try {
      if (!apiConfig) {
        try { await fetchDeviceSettings(); }
        catch (_) { return; }
      }

      if (!apiConfig?.enabled) return;
      if (!apiConfig.url || !apiConfig.key) {
        setApiResult("Queued locally — API URL/key not configured");
        return;
      }

      const qr = await fetch("/v1/api/pending", { cache: "no-cache" });
      if (!qr.ok) return;
      const q = await qr.json();

      const pendingEl = $("#apiPending");
      if (pendingEl) pendingEl.textContent = q.pending ?? "—";

      if (!q.ok || !q.item) return;

      const payload = JSON.parse(JSON.stringify(q.item));
      const finishDate = await estimateFinishDate(payload);

      payload.finishedAt = finishDate.toISOString();
      payload.eventId = String(payload.eventId || apiConfig.eventId || localDateString(finishDate)).trim();
      payload.unit = Number(payload.unit) || apiConfig.unit;
      delete payload._queuedAtMs;

      const deviceHeader = "Light Tree Pero";

      const cloud = await fetch(apiConfig.url, {
        method: "POST",
        headers: {
          "Content-Type": "application/json",
          "X-API-Key": apiConfig.key,
          "X-Device-Id": deviceHeader
        },
        body: JSON.stringify(payload)
      });

      if (!cloud.ok) {
        let detail = "";
        try { detail = (await cloud.text()).trim(); } catch (_) {}
        setApiResult("Cloudflare HTTP " + cloud.status + (detail ? " — " + detail.slice(0, 90) : ""));
        return;
      }

      const ack = await fetch("/v1/api/ack", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ run: payload.run })
      });

      if (!ack.ok) {
        setApiResult("Cloudflare accepted run " + payload.run + ", local ACK failed");
        return;
      }

      setApiResult("Uploaded run " + payload.run);
      await loadApiStatus();

      // Drain another item promptly without flooding either endpoint.
      setTimeout(drainApiQueue, 250);
    } catch (e) {
      // Typical causes are no internet or Worker CORS not enabled yet.
      setApiResult("Upload pending — " + (e?.message || "browser/network error"));
    } finally {
      apiDrainBusy = false;
    }
  }

  async function loadWifiBaseline() {
    try {
      const r = await fetch("/v1/wifi", { cache: "no-cache" });
      if (!r.ok) return;
      const j = await r.json();
      const saved = Array.isArray(j?.wifi) ? j.wifi : [];
      loadedWifiKey = JSON.stringify(saved.map(w => ({
        ssid: w?.ssid || "",
        pass: w?.pass || ""
      })));
    } catch (_) {}
  }

  function readDeviceSettings() {
    const num = (id) => {
      const v = Number($(id)?.value);
      return Number.isFinite(v) ? Math.round(v) : undefined;
    };

    return {
      powerMa: num("#powerMa"),
      brightness: num("#brightness"),
      debounceStart: num("#debounceStart"),
      debounceEarly: num("#debounceEarly"),
      debounceBtn: num("#debounceBtn"),
      singleLaneTest: !!$("#singleLaneTest")?.checked,
      apiUnitNumber: num("#apiUnitNumber"),
      apiEventId: ($("#apiEventId")?.value || "").trim(),
      apiUrl: ($("#apiUrl")?.value || "").trim(),
      apiUploadEnabled: !!$("#apiUploadEnabled")?.checked
    };
  }

  function readWifi() {
    const wifi = [];
    $$("#wifiList .wifi-row").forEach(row => {
      const inputs = row.querySelectorAll("input");
      const ssid = (inputs[0]?.value || "").trim();
      const pass = inputs[1]?.value || "";
      if (ssid) wifi.push({ ssid, pass });
    });
    return wifi;
  }

  async function saveSettings() {
    const settings = readDeviceSettings();
    const wifi = readWifi();
    const browserApiKey = $("#apiKey")?.value || "";

    try {
      const rs = await fetch("/v1/settings", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify(settings)
      });

      if (!rs.ok) {
        toast("Settings save failed");
        return;
      }

      if (browserApiKey) localStorage.setItem(API_KEY_STORAGE, browserApiKey);
      else localStorage.removeItem(API_KEY_STORAGE);
      cacheApiConfig(settings);

      if (loadedWifiKey == null) await loadWifiBaseline();
      const wifiKey = JSON.stringify(wifi);

      if (wifiKey !== loadedWifiKey) {
        const rw = await fetch("/v1/wifi", {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify({ wifi })
        });

        if (!rw.ok) {
          toast("Wi-Fi save failed");
          return;
        }
        loadedWifiKey = wifiKey;
      }

      toast("Saved");
      await loadApiStatus();
      drainApiQueue();
    } catch (_) {
      toast("Save failed");
    }
  }

  $(".tab-btn[data-tab='settings']")?.addEventListener("click", () => {
    loadDeviceSettings();
    loadWifiBaseline();
  });

  $("#btnSettingsSave")?.addEventListener("click", (e) => {
    e.preventDefault();
    saveSettings();
  });

  // Load API configuration even if the user never opens Settings. As long as
  // this timer page stays open, queued results will be forwarded automatically.
  fetchDeviceSettings().then(() => {
    loadApiStatus();
    drainApiQueue();
  }).catch(() => {});

  // Normal path: upload immediately when app.js sees the race transition to ENDED.
  // Keep the 5-second interval below only as an offline/reconnect safety net.
  window.addEventListener("flyball-race-ended", () => {
    drainApiQueue();
    setTimeout(drainApiQueue, 250);
  });

  setInterval(() => {
    drainApiQueue();
    loadApiStatus();
  }, 5000);
})();