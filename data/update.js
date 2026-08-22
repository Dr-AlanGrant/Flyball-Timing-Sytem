(() => {
  const $ = (s) => document.querySelector(s);

  function setStatus(msg, isError = false) {
    const el = $("#updateStatus");
    if (!el) return;
    el.textContent = msg;
    el.classList.toggle("fault-text", !!isError);
  }

  function upload(url, files, label) {
    if (!files || !files.length) {
      setStatus(`Choose ${label} first.`, true);
      return;
    }

    const fd = new FormData();
    Array.from(files).forEach(file => fd.append("file", file, file.name));

    const xhr = new XMLHttpRequest();
    const progress = $("#updateProgress");
    const fwBtn = $("#btnFirmwareUpload");
    const uiBtn = $("#btnUiUpload");

    fwBtn && (fwBtn.disabled = true);
    uiBtn && (uiBtn.disabled = true);
    if (progress) {
      progress.hidden = false;
      progress.value = 0;
    }
    setStatus(`Uploading ${label}…`);

    xhr.upload.onprogress = (ev) => {
      if (ev.lengthComputable && progress) {
        progress.value = Math.round((ev.loaded * 100) / ev.total);
      }
    };

    xhr.onload = () => {
      let msg = "Upload failed";
      try {
        const j = JSON.parse(xhr.responseText || "{}");
        msg = j.msg || (j.ok ? "Upload complete. Timer rebooting…" : msg);
      } catch (_) {}

      if (xhr.status >= 200 && xhr.status < 300) {
        if (progress) progress.value = 100;
        setStatus(msg);
        setTimeout(() => location.reload(), 4500);
      } else {
        setStatus(msg, true);
        fwBtn && (fwBtn.disabled = false);
        uiBtn && (uiBtn.disabled = false);
      }
    };

    xhr.onerror = () => {
      // A successful reboot can drop the connection before the browser sees
      // the response, so don't immediately call this a failure at 100%.
      if (progress && progress.value >= 99) {
        setStatus("Upload sent. Timer may be rebooting…");
        setTimeout(() => location.reload(), 4500);
      } else {
        setStatus("Upload connection failed.", true);
        fwBtn && (fwBtn.disabled = false);
        uiBtn && (uiBtn.disabled = false);
      }
    };

    xhr.open("POST", url);
    xhr.send(fd);
  }

  async function loadVersion() {
    try {
      const r = await fetch("/v1/settings", { cache: "no-cache" });
      if (!r.ok) return;
      const j = await r.json();
      const el = $("#updateVersion");
      if (el) el.textContent = j.version || "—";
    } catch (_) {}
  }

  $("#btnFirmwareUpload")?.addEventListener("click", () => {
    upload("/v1/update/firmware", $("#firmwareFile")?.files, "firmware");
  });

  $("#btnUiUpload")?.addEventListener("click", () => {
    upload("/v1/update/ui", $("#uiFiles")?.files, "UI files");
  });

  $(".tab-btn[data-tab='settings']")?.addEventListener("click", loadVersion);
  loadVersion();
})();
