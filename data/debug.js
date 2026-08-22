(() => {
  const $ = (s) => document.querySelector(s);

  function setText(id, value, suffix = "") {
    const el = $(id);
    if (!el) return;
    el.textContent = (value === undefined || value === null) ? "—" : `${value}${suffix}`;
  }

  async function pollPins() {
    try {
      const r = await fetch("/v1/debug/pins", { cache: "no-cache" });
      if (!r.ok) return;
      const j = await r.json();

      // Raw pins are owned by this polling module. Race/state fields are
      // rendered by app.js from the live feed so the two scripts do not fight
      // over the same DOM elements and create visible flashing.
      setText("#dbgLs", j.Ls);
      setText("#dbgLr", j.Lr);
      setText("#dbgRs", j.Rs);
      setText("#dbgRr", j.Rr);
      setText("#dbgBtnS", j.BtnS);
      setText("#dbgBtnR", j.BtnR);
    } catch (_) {}
  }

  async function pollSystem() {
    try {
      const r = await fetch("/v1/system", { cache: "no-cache" });
      if (!r.ok) return;
      const j = await r.json();
      setText("#sysChip", j.chip);
      setText("#sysCores", j.cores);
      setText("#sysCpuMHz", j.cpuMHz, " MHz");
      setText("#sysTimingCore", j.timingCore);
      setText("#sysWebCore", j.webCore);
      setText("#sysTimingLoad", Number(j.timingTaskLoadPct ?? 0).toFixed(1), "%");
      setText("#sysWebLoad", Number(j.webTaskLoadPct ?? 0).toFixed(1), "%");
      setText("#sysFreeHeap", j.freeHeap, " B");
      setText("#sysMinHeap", j.minFreeHeap, " B");
      setText("#sysTimingStack", j.timingStackFree, " B");
      setText("#sysWebStack", j.webStackFree, " B");
      setText("#sysUptime", Math.floor((j.uptimeMs || 0) / 1000), " s");
    } catch (_) {}
  }

  async function pollDebug() {
    const tab = $("#tab-debug");
    if (!tab?.classList.contains("active")) return;
    await Promise.all([pollPins(), pollSystem()]);
  }

  $(".tab-btn[data-tab='debug']")?.addEventListener("click", pollDebug);
  setInterval(pollDebug, 1000);
})();
