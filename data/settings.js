// Settings-page controller kept separate from the live race UI.
// Loads/saves hardware settings and only changes STA Wi-Fi when the
// saved network list actually changes.
(() => {
  const $ = (s) => document.querySelector(s);
  const $$ = (s) => Array.from(document.querySelectorAll(s));
  let loadedWifiKey = null;

  function toast(msg) {
    const el = $("#toast");
    if (!el) return;
    el.textContent = msg;
    el.classList.remove("hidden");
    setTimeout(() => el.classList.add("hidden"), 1500);
  }

  async function loadDeviceSettings() {
    try {
      const r = await fetch("/v1/settings", { cache: "no-cache" });
      if (!r.ok) return;
      const j = await r.json();
      const setNum = (id, value) => {
        const el = $(id);
        if (el && value != null) el.value = value;
      };
      setNum("#powerMa", j.powerMa);
      setNum("#brightness", j.brightness);
      setNum("#debounceStart", j.debounceStart);
      setNum("#debounceEarly", j.debounceEarly);
      setNum("#debounceBtn", j.debounceBtn);
      setNum("#apiUnitNumber", j.apiUnitNumber);
      const setText = (id, value) => {
        const el = $(id);
        if (el && value != null) el.value = value;
      };
      setText("#apiEventId", j.apiEventId || "");
      setText("#apiUrl", j.apiUrl || "");
      setText("#apiKey", j.apiKey || "");
      const apiEnabled = $("#apiUploadEnabled");
      if (apiEnabled) apiEnabled.checked = !!j.apiUploadEnabled;
      const sl = $("#singleLaneTest");
      if (sl) sl.checked = !!j.singleLaneTest;
      loadApiStatus();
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
      apiKey: $("#apiKey")?.value || "",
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

      if (loadedWifiKey == null) await loadWifiBaseline();
      const wifiKey = JSON.stringify(wifi);
      if (wifiKey !== loadedWifiKey) {
        // POST /v1/wifi already saves the list and performs the reconnect.
        // Do not call /v1/wifi/apply a second time.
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
      loadApiStatus();
    } catch (_) {
      toast("Save failed");
    }
  }

  // app.js still owns tab switching, dog/team controls, and Wi-Fi row rendering.
  // This module adds the settings values and remembers the Wi-Fi baseline.
  $(".tab-btn[data-tab='settings']")?.addEventListener("click", () => {
    loadDeviceSettings();
    loadWifiBaseline();
  });

  $("#btnSettingsSave")?.addEventListener("click", (e) => {
    e.preventDefault();
    saveSettings();
  });
})();