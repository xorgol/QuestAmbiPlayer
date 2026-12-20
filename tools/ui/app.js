"use strict";

const SOURCE_MODES = {
  EMBEDDED: "embedded",
  SEPARATE: "separate",
  YOUTUBE: "youtube",
};

const POLL_STATUS_MS = 500;
const POLL_JOB_MS = 400;
const TOAST_DURATION_MS = 4500;

const state = {
  serial: "",
  devices: [],
  mode: SOURCE_MODES.EMBEDDED,
  draggingSeek: false,
  durationMs: 0,
  jobLogIndex: 0,
  jobTimer: null,
  toastTimer: null,
};

const el = (id) => document.getElementById(id);

function showToast(message, kind = "info") {
  const banner = el("toastBanner");
  banner.textContent = message;
  banner.className = `toast toast-${kind}`;
  clearTimeout(state.toastTimer);
  state.toastTimer = setTimeout(() => banner.classList.add("hidden"), TOAST_DURATION_MS);
}

function formatBytes(bytes) {
  if (!bytes || bytes <= 0) return "0 B";
  const units = ["B", "KB", "MB", "GB"];
  let idx = 0;
  let value = bytes;
  while (value >= 1024 && idx < units.length - 1) {
    value /= 1024;
    idx += 1;
  }
  return `${value.toFixed(idx === 0 ? 0 : 1)} ${units[idx]}`;
}

function formatTimeMs(ms) {
  const totalSec = Math.max(0, Math.floor((ms || 0) / 1000));
  const hrs = Math.floor(totalSec / 3600);
  const mins = Math.floor((totalSec % 3600) / 60);
  const secs = totalSec % 60;
  const mm = String(mins).padStart(2, "0");
  const ss = String(secs).padStart(2, "0");
  return hrs > 0 ? `${hrs}:${mm}:${ss}` : `${mm}:${ss}`;
}

async function apiRequest(url, options = {}) {
  const resp = await fetch(url, {
    headers: { "Content-Type": "application/json" },
    ...options,
  });
  const data = await resp.json().catch(() => ({}));
  if (!resp.ok || data.ok === false) {
    throw new Error(data.error || `Request failed (${resp.status})`);
  }
  return data;
}

// =============================================================================
// Device Management
// =============================================================================

async function refreshDevices(preferSerial = "") {
  try {
    const data = await apiRequest("/api/devices");
    state.devices = data.devices || [];

    const select = el("deviceSelect");
    select.innerHTML = "";

    if (state.devices.length === 0) {
      const opt = document.createElement("option");
      opt.value = "";
      opt.textContent = "No Quest detected";
      select.appendChild(opt);
      state.serial = "";
      updateDeviceBadges(null);
      renderMediaEmpty("Connect a Quest headset to view installed videos.");
      return;
    }

    for (const dev of state.devices) {
      const opt = document.createElement("option");
      opt.value = dev.serial;
      const stateTag = dev.state === "device" ? "" : ` [${dev.state}]`;
      opt.textContent = `${dev.model} (${dev.serial})${stateTag}`;
      select.appendChild(opt);
    }

    const chosen =
      state.devices.find((d) => d.serial === preferSerial) ||
      state.devices.find((d) => d.serial === state.serial) ||
      state.devices.find((d) => d.state === "device") ||
      state.devices[0];

    state.serial = chosen.serial;
    select.value = state.serial;
    updateDeviceBadges(chosen);

    if (chosen.state === "device") {
      await refreshMedia();
    } else {
      renderMediaEmpty(`Device is "${chosen.state}". Accept USB debugging on the headset.`);
    }
  } catch (err) {
    showToast(err.message, "error");
  }
}

function updateDeviceBadges(dev) {
  const battery = el("batteryBadge");
  const transport = el("transportBadge");
  const wirelessBtn = el("wirelessBtn");

  if (!dev || dev.state !== "device") {
    battery.classList.add("hidden");
    transport.classList.add("hidden");
    wirelessBtn.disabled = true;
    return;
  }

  transport.textContent = dev.transport === "wifi" ? "Wi-Fi" : "USB";
  transport.classList.remove("hidden");

  if (typeof dev.battery === "number") {
    battery.textContent = `${dev.battery}%`;
    battery.classList.remove("hidden");
  } else {
    battery.classList.add("hidden");
  }

  wirelessBtn.disabled = dev.transport === "wifi";
}

function requireAuthorizedSerial() {
  const dev = state.devices.find((d) => d.serial === state.serial);
  if (!dev || dev.state !== "device") {
    showToast("Select an authorized Quest headset first.", "error");
    return null;
  }
  return dev.serial;
}

// =============================================================================
// Media Library
// =============================================================================

function renderMediaEmpty(message) {
  const list = el("mediaList");
  list.innerHTML = `<div class="empty-state">${escapeHtml(message)}</div>`;
}

function escapeHtml(text) {
  const div = document.createElement("div");
  div.textContent = text;
  return div.innerHTML;
}

async function refreshMedia() {
  if (!state.serial) return;
  try {
    const data = await apiRequest(`/api/media?serial=${encodeURIComponent(state.serial)}`);
    const items = data.items || [];
    const list = el("mediaList");
    list.innerHTML = "";

    if (items.length === 0) {
      renderMediaEmpty("No videos in /sdcard/Movies/AmbiPlayer yet. Use the form on the right to upload one.");
      return;
    }

    for (const item of items) {
      const row = document.createElement("div");
      row.className = "media-item";

      const badgeClass = item.hasAmbisonics ? "badge-accent" : "badge-warn";
      const badgeText = item.hasAmbisonics ? "AmbiX" : "No Audio";
      const totalSize = formatBytes(item.videoBytes + (item.sidecarBytes || 0));

      row.innerHTML = `
        <div class="media-item-info">
          <div class="media-item-name">${escapeHtml(item.name)}</div>
          <div class="media-item-meta">
            <span class="badge ${badgeClass}">${badgeText}</span>
            <span>${totalSize}</span>
          </div>
        </div>
        <div class="media-item-actions">
          <button class="btn btn-primary btn-sm" type="button" data-action="play">Play</button>
          <button class="btn btn-secondary btn-sm" type="button" data-action="cue">Cue</button>
          <button class="btn btn-danger-outline btn-sm" type="button" data-action="delete">Delete</button>
        </div>
      `;

      row.querySelector('[data-action="play"]').addEventListener("click", () => launchVideo(item.name, "playing"));
      row.querySelector('[data-action="cue"]').addEventListener("click", () => launchVideo(item.name, "paused"));
      row.querySelector('[data-action="delete"]').addEventListener("click", () => deleteVideo(item.name));
      list.appendChild(row);
    }
  } catch (err) {
    renderMediaEmpty(`Failed to read library: ${err.message}`);
  }
}

async function launchVideo(name, startMode) {
  const serial = requireAuthorizedSerial();
  if (!serial) return;

  try {
    await apiRequest("/api/app/launch-video", {
      method: "POST",
      body: JSON.stringify({ serial, name, startMode }),
    });
    const verb = startMode === "paused" ? "Cued (paused)" : "Launched";
    showToast(`${verb}: ${name}`, "success");
    setTimeout(pollPlaybackStatus, 600);
  } catch (err) {
    showToast(err.message, "error");
  }
}

async function deleteVideo(name) {
  const serial = requireAuthorizedSerial();
  if (!serial) return;
  if (!window.confirm(`Delete "${name}" and its .ambix.wav sidecar from the Quest?`)) return;

  try {
    await apiRequest(`/api/media?serial=${encodeURIComponent(serial)}&name=${encodeURIComponent(name)}`, {
      method: "DELETE",
    });
    showToast(`Deleted ${name}`, "success");
    await refreshMedia();
  } catch (err) {
    showToast(err.message, "error");
  }
}

// =============================================================================
// Live Playback Telemetry & Transport Control
// =============================================================================

function setTransportEnabled(enabled) {
  el("seekSlider").disabled = !enabled;
  el("seekBackBtn").disabled = !enabled;
  el("playPauseBtn").disabled = !enabled;
  el("seekFwdBtn").disabled = !enabled;
  el("recenterBtn").disabled = !enabled;
  el("exitPlayerBtn").disabled = !enabled;
}

async function pollPlaybackStatus() {
  if (!state.serial) {
    setTransportEnabled(false);
    return;
  }

  try {
    const data = await apiRequest(`/api/status?serial=${encodeURIComponent(state.serial)}`);
    if (!data.playerActive || !data.status) {
      el("playerStatePill").textContent = "Idle";
      el("playerStatePill").className = "pill pill-idle";
      el("nowPlayingVideo").textContent = "No active playback";
      el("nowPlayingAmbiBadge").classList.add("hidden");
      el("currentTime").textContent = "00:00";
      el("totalTime").textContent = "00:00";
      setTransportEnabled(false);
      return;
    }

    const st = data.status;
    setTransportEnabled(true);
    state.durationMs = st.durationMs || 0;

    const pill = el("playerStatePill");
    if (st.phase === "loading") {
      pill.textContent = "Loading";
      pill.className = "pill pill-loading";
    } else if (st.playing) {
      pill.textContent = "Playing";
      pill.className = "pill pill-playing";
    } else {
      pill.textContent = "Paused";
      pill.className = "pill pill-paused";
    }

    el("playPauseBtn").textContent = st.playing ? "Pause" : "Play";
    el("nowPlayingVideo").textContent = st.video || "Active Video";
    el("nowPlayingAmbiBadge").classList.toggle("hidden", !st.hasAmbisonics);
    el("totalTime").textContent = formatTimeMs(state.durationMs);

    if (!state.draggingSeek) {
      el("currentTime").textContent = formatTimeMs(st.positionMs);
      const ratio = state.durationMs > 0 ? Math.min(1000, Math.round((st.positionMs / state.durationMs) * 1000)) : 0;
      el("seekSlider").value = String(ratio);
    }

    // Rotate compass needle to reflect live headset yaw
    const yaw = Number(st.yawDeg || 0);
    const pitch = Number(st.pitchDeg || 0);
    const roll = Number(st.rollDeg || 0);
    el("compassNeedle").setAttribute("transform", `rotate(${-yaw} 42 42)`);
    el("yawVal").textContent = `${yaw.toFixed(0)}°`;
    el("pitchVal").textContent = `${pitch.toFixed(0)}°`;
    el("rollVal").textContent = `${roll.toFixed(0)}°`;
  } catch {
    setTransportEnabled(false);
  }
}

async function sendControl(action, valueMs = 0) {
  const serial = requireAuthorizedSerial();
  if (!serial) return;

  try {
    await apiRequest("/api/control", {
      method: "POST",
      body: JSON.stringify({ serial, action, valueMs }),
    });
    setTimeout(pollPlaybackStatus, 80);
  } catch (err) {
    showToast(err.message, "error");
  }
}

// =============================================================================
// Media Preparation & Upload Form
// =============================================================================

function setSourceMode(mode) {
  state.mode = mode;

  for (const tab of document.querySelectorAll(".tab")) {
    const isActive = tab.dataset.mode === mode;
    tab.classList.toggle("active", isActive);
    tab.setAttribute("aria-selected", String(isActive));
  }

  const isYouTube = mode === SOURCE_MODES.YOUTUBE;
  const isSeparate = mode === SOURCE_MODES.SEPARATE;

  el("separateAudioGroup").classList.toggle("hidden", !isSeparate);
  el("browseVideoBtn").classList.toggle("hidden", isYouTube);
  el("probeVideoBtn").classList.toggle("hidden", isYouTube);
  el("videoProbeInfo").classList.add("hidden");

  const label = el("videoInputLabel");
  const input = el("videoInput");
  if (isYouTube) {
    label.textContent = "YouTube 360° URL";
    input.placeholder = "https://www.youtube.com/watch?v=...";
    el("projectionSelect").value = "eac";
  } else if (isSeparate) {
    label.textContent = "360° Video File (video only or mute)";
    input.placeholder = "/path/to/video_360.mp4";
    el("projectionSelect").value = "auto";
  } else {
    label.textContent = "360° Video File (with embedded Ambisonics)";
    input.placeholder = "/path/to/concert_360.mp4";
    el("projectionSelect").value = "auto";
  }
}

async function pickFile(kind, inputId, probeId) {
  try {
    const data = await apiRequest("/api/fs/pick", {
      method: "POST",
      body: JSON.stringify({ kind }),
    });
    if (data.cancelled || !data.path) return;
    el(inputId).value = data.path;
    await probeFile(data.path, probeId);
  } catch (err) {
    showToast(err.message, "error");
  }
}

async function probeFile(path, targetId) {
  const box = el(targetId);
  if (!path.trim()) {
    box.classList.add("hidden");
    return;
  }

  try {
    const data = await apiRequest("/api/fs/probe", {
      method: "POST",
      body: JSON.stringify({ path }),
    });
    const p = data.probe;
    const parts = [];
    if (p.video) {
      const proj =
        p.video.projectionHint === "eac_likely"
          ? "16:9 (EAC likely)"
          : p.video.projectionHint === "equirectangular"
            ? "2:1 Equirect"
            : `${p.video.width}x${p.video.height}`;
      parts.push(`Video: ${p.video.width}x${p.video.height} ${p.video.codec} · ${proj}`);
    }
    if (p.audioStreams && p.audioStreams.length > 0) {
      const tracks = p.audioStreams.map((s) => `#${s.index}:${s.channels}ch/${s.sampleRate}Hz`).join(", ");
      parts.push(`Audio: ${tracks} (${p.layoutHint})`);
    } else {
      parts.push("Audio: none");
    }
    if (p.durationSec > 0) {
      parts.push(`Dur: ${formatTimeMs(p.durationSec * 1000)}`);
    }
    box.textContent = parts.join("  |  ");
    box.classList.remove("hidden");
  } catch (err) {
    box.textContent = `Probe failed: ${err.message}`;
    box.classList.remove("hidden");
  }
}

async function submitPrepare(event) {
  event.preventDefault();

  const shouldPush = el("pushCheckbox").checked;
  if (shouldPush && !state.serial) {
    showToast("No Quest connected — uncheck 'Upload to selected Quest' to stage locally.", "error");
    return;
  }

  const payload = {
    mode: state.mode,
    videoInput: el("videoInput").value.trim(),
    audioInput: el("audioInput").value.trim(),
    outputName: el("outputNameInput").value.trim(),
    format: el("audioFormatSelect").value,
    projection: el("projectionSelect").value,
    track: el("trackIndexInput").value.trim(),
    runCheck: el("runCheckCheckbox").checked,
    push: shouldPush,
    serial: state.serial,
  };

  try {
    state.jobLogIndex = 0;
    el("jobLog").textContent = "";
    const data = await apiRequest("/api/prepare", {
      method: "POST",
      body: JSON.stringify(payload),
    });
    applyJobState(data);
    startJobPolling();
  } catch (err) {
    showToast(err.message, "error");
  }
}

function applyJobState(data) {
  const pill = el("jobStatePill");
  const startBtn = el("startPrepareBtn");
  const cancelBtn = el("cancelPrepareBtn");
  const logEl = el("jobLog");

  if (Array.isArray(data.lines) && data.lines.length > 0) {
    const chunk = data.lines.join("\n") + "\n";
    logEl.textContent += chunk;
    logEl.scrollTop = logEl.scrollHeight;
  }
  state.jobLogIndex = data.nextIndex || state.jobLogIndex;

  if (data.state === "running") {
    pill.textContent = "Running";
    pill.className = "pill pill-loading";
    startBtn.disabled = true;
    cancelBtn.disabled = false;
    return;
  }

  startBtn.disabled = false;
  cancelBtn.disabled = true;

  if (data.state === "done") {
    pill.textContent = "Done";
    pill.className = "pill pill-playing";
  } else if (data.state === "failed") {
    pill.textContent = "Failed";
    pill.className = "pill pill-failed";
  } else if (data.state === "cancelled") {
    pill.textContent = "Cancelled";
    pill.className = "pill pill-paused";
  } else {
    pill.textContent = "Ready";
    pill.className = "pill pill-idle";
  }
}

function startJobPolling() {
  clearInterval(state.jobTimer);
  state.jobTimer = setInterval(async () => {
    try {
      const data = await apiRequest(`/api/prepare/status?since=${state.jobLogIndex}`);
      applyJobState(data);
      if (data.state !== "running") {
        clearInterval(state.jobTimer);
        state.jobTimer = null;
        if (data.state === "done") {
          showToast(data.summary || "Media prepared!", "success");
          if (state.serial) await refreshMedia();
        } else if (data.state === "failed") {
          showToast(data.summary || "Preparation failed.", "error");
        }
      }
    } catch {
      clearInterval(state.jobTimer);
      state.jobTimer = null;
    }
  }, POLL_JOB_MS);
}

// =============================================================================
// Event Wiring & Startup
// =============================================================================

function wireEvents() {
  el("refreshDevicesBtn").addEventListener("click", () => refreshDevices());
  el("refreshMediaBtn").addEventListener("click", () => refreshMedia());

  el("deviceSelect").addEventListener("change", (e) => {
    state.serial = e.target.value;
    const dev = state.devices.find((d) => d.serial === state.serial) || null;
    updateDeviceBadges(dev);
    if (dev && dev.state === "device") refreshMedia();
  });

  el("launchMenuBtn").addEventListener("click", async () => {
    const serial = requireAuthorizedSerial();
    if (!serial) return;
    try {
      await apiRequest("/api/app/launch-menu", { method: "POST", body: JSON.stringify({ serial }) });
      showToast("Launched AmbiPlayer 360 menu on Quest.", "success");
    } catch (err) {
      showToast(err.message, "error");
    }
  });

  el("wirelessBtn").addEventListener("click", async () => {
    const serial = requireAuthorizedSerial();
    if (!serial) return;
    try {
      const data = await apiRequest("/api/adb/wireless", { method: "POST", body: JSON.stringify({ serial }) });
      showToast(`Connected wirelessly to ${data.wirelessSerial}! You can unplug USB.`, "success");
      await refreshDevices(data.wirelessSerial);
    } catch (err) {
      showToast(err.message, "error");
    }
  });

  el("installApkBtn").addEventListener("click", async () => {
    const serial = requireAuthorizedSerial();
    if (!serial) return;
    try {
      showToast("Installing AmbiPlayer.apk onto Quest…", "info");
      const data = await apiRequest("/api/adb/install", { method: "POST", body: JSON.stringify({ serial }) });
      showToast(`Installed ${data.apk} successfully.`, "success");
    } catch (err) {
      showToast(err.message, "error");
    }
  });

  el("forceStopBtn").addEventListener("click", async () => {
    const serial = requireAuthorizedSerial();
    if (!serial) return;
    try {
      await apiRequest("/api/app/force-stop", { method: "POST", body: JSON.stringify({ serial }) });
      showToast("Force-stopped AmbiPlayer 360.", "info");
      pollPlaybackStatus();
    } catch (err) {
      showToast(err.message, "error");
    }
  });

  // Transport buttons
  el("playPauseBtn").addEventListener("click", () => sendControl("toggle"));
  el("seekBackBtn").addEventListener("click", () => sendControl("seek_rel", -10000));
  el("seekFwdBtn").addEventListener("click", () => sendControl("seek_rel", 10000));
  el("recenterBtn").addEventListener("click", () => sendControl("recenter"));
  el("exitPlayerBtn").addEventListener("click", () => sendControl("exit"));

  // Timeline drag & seek
  const slider = el("seekSlider");
  slider.addEventListener("input", () => {
    state.draggingSeek = true;
    const targetMs = (Number(slider.value) / 1000) * state.durationMs;
    el("currentTime").textContent = formatTimeMs(targetMs);
  });
  slider.addEventListener("change", () => {
    const targetMs = Math.round((Number(slider.value) / 1000) * state.durationMs);
    state.draggingSeek = false;
    sendControl("seek", targetMs);
  });

  // Tabs
  for (const tab of document.querySelectorAll(".tab")) {
    tab.addEventListener("click", () => setSourceMode(tab.dataset.mode));
  }

  // File pickers & probe
  el("browseVideoBtn").addEventListener("click", () => pickFile("video", "videoInput", "videoProbeInfo"));
  el("browseAudioBtn").addEventListener("click", () => pickFile("audio", "audioInput", "audioProbeInfo"));
  el("probeVideoBtn").addEventListener("click", () => probeFile(el("videoInput").value, "videoProbeInfo"));
  el("probeAudioBtn").addEventListener("click", () => probeFile(el("audioInput").value, "audioProbeInfo"));

  // Job form
  el("prepareForm").addEventListener("submit", submitPrepare);
  el("cancelPrepareBtn").addEventListener("click", async () => {
    try {
      await apiRequest("/api/prepare/cancel", { method: "POST", body: "{}" });
    } catch (err) {
      showToast(err.message, "error");
    }
  });
  el("clearLogBtn").addEventListener("click", () => {
    el("jobLog").textContent = "";
  });
}

document.addEventListener("DOMContentLoaded", () => {
  wireEvents();
  refreshDevices();
  setInterval(pollPlaybackStatus, POLL_STATUS_MS);
});
