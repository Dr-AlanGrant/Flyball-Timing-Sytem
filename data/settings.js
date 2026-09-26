// Settings-page controller.
 // Final race results are queued and uploaded directly by the ESP32.
 // A legacy browser-stored API key is shown once so it can be migrated to the tree.
(() => {
  const $ = (s) => document.querySelector(s);
  const $$ = (s) => Array.from(document.querySelectorAll(s));

  const API_KEY_STORAGE = "flyballCloudflareApiKey";
  let loadedWifiKey = null;

  function toast(msg) {
    const el = $("#toast");
    if (!el) return;
    el.textContent = msg;
    el.classList.remove("hidden");
    setTimeout(() => el.classList.add("hidden"), 1500);
  }

  async function fetchDeviceSettings() {
    const r = await fetch("/v1/settings", { cache: "no-cache" });
    if (!r.ok) throw new Error("settings HTTP " + r.status);
    return r.json();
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
      const legacyKey = localStorage.getItem(API_KEY_STORAGE) || "";
      setText("#apiKey", legacyKey);
      const apiKeyInput = $("#apiKey");
      if (apiKeyInput && j.apiKeyConfigured && !legacyKey) {
        apiKeyInput.placeholder = "Stored on light tree";
      }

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
    const browserApiKey = ($("#apiKey")?.value || "").trim();
    if (browserApiKey) settings.apiKey = browserApiKey;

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

      if (browserApiKey) localStorage.removeItem(API_KEY_STORAGE);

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

  // Status polling only. Uploading is owned by the light tree itself.
  fetchDeviceSettings().then(loadApiStatus).catch(() => {});
  setInterval(loadApiStatus, 5000);
})();