(function () {
  "use strict";

  var SERVICE_URI = "luna://org.skymeadow.nativeframe.service";
  var APP_ID = "org.skymeadow.nativeframe";
  var STORAGE_KEY = "nativeframe_settings_v1";

  var state = {
    manifestUrl: "",
    intervalSec: 20,
    shuffle: true,
    transitionType: "fadeInOut",
    transitionMs: 800,
    fillMode: "original",
    pipelineID: null,
    photos: [],
    order: [],
    cursor: -1,
    paused: false,
    busy: false,
    preloadedUrl: null,
    consecutiveErrors: 0,
    timerId: null,
    preloadTimerId: null,
    keepAwakeId: null,
    overlayTimerId: null,
    debugLogUrl: "",
  };

  var overlayEl = document.getElementById("overlay");
  var metaEl = document.getElementById("meta-text");
  var configEl = document.getElementById("config-text");
  var toastEl = document.getElementById("status-toast");

  function log(tag, data) {
    try { console.log("[nativeframe]", tag, JSON.stringify(data || {})); } catch (e) {}
    if (state.debugLogUrl) {
      try {
        var x = new XMLHttpRequest();
        x.open("POST", state.debugLogUrl, true);
        x.setRequestHeader("Content-Type", "application/json");
        x.send(JSON.stringify({ ts: Date.now(), tag: tag, data: data || {} }));
      } catch (e) {}
    }
  }

  function showToast(msg, ms) {
    toastEl.textContent = msg;
    toastEl.classList.add("visible");
    clearTimeout(showToast._t);
    showToast._t = setTimeout(function () {
      toastEl.classList.remove("visible");
    }, ms || 2500);
  }

  function showOverlay(ms) {
    updateConfigText();
    overlayEl.classList.add("visible");
    clearTimeout(state.overlayTimerId);
    state.overlayTimerId = setTimeout(function () {
      overlayEl.classList.remove("visible");
    }, ms || 4000);
  }

  function updateConfigText() {
    configEl.textContent =
      (state.paused ? "PAUSED · " : "") +
      "Interval: " + state.intervalSec + "s · " +
      "Shuffle: " + (state.shuffle ? "ON" : "OFF") + " · " +
      state.transitionType;
  }

  function loadSettings() {
    try {
      var saved = JSON.parse(localStorage.getItem(STORAGE_KEY) || "{}");
      if (saved.manifestUrl) state.manifestUrl = saved.manifestUrl;
      if (saved.intervalSec) state.intervalSec = Number(saved.intervalSec) || 20;
      if (typeof saved.shuffle === "boolean") state.shuffle = saved.shuffle;
      if (saved.transitionType) state.transitionType = saved.transitionType;
      if (saved.transitionMs) state.transitionMs = Number(saved.transitionMs) || 800;
    } catch (e) {}
    try {
      if (window.PalmSystem && window.PalmSystem.launchParams) {
        var p = JSON.parse(window.PalmSystem.launchParams);
        if (p.manifestUrl) state.manifestUrl = p.manifestUrl;
        if (p.intervalSec) state.intervalSec = Number(p.intervalSec) || state.intervalSec;
        if (typeof p.shuffle === "boolean") state.shuffle = p.shuffle;
        if (p.transitionType) state.transitionType = p.transitionType;
        if (p.transitionMs) state.transitionMs = Number(p.transitionMs) || state.transitionMs;
        if (p.debugLogUrl) state.debugLogUrl = p.debugLogUrl;
      }
    } catch (e) {}
  }

  function saveSettings() {
    try {
      localStorage.setItem(STORAGE_KEY, JSON.stringify({
        manifestUrl: state.manifestUrl,
        intervalSec: state.intervalSec,
        shuffle: state.shuffle,
        transitionType: state.transitionType,
        transitionMs: state.transitionMs,
      }));
    } catch (e) {}
  }

  function callService(method, params, cb) {
    try {
      var bridge = new PalmServiceBridge();
      bridge.onservicecallback = function (raw) {
        var res = raw;
        try { res = JSON.parse(raw); } catch (e) {}
        cb(res);
      };
      bridge.call(SERVICE_URI + "/" + method, JSON.stringify(params || {}));
    } catch (e) {
      cb({ returnValue: false, errorText: String(e) });
    }
  }

  function buildOrder() {
    var arr = [];
    for (var i = 0; i < state.photos.length; i++) arr.push(i);
    if (state.shuffle) {
      for (var j = arr.length - 1; j > 0; j--) {
        var k = Math.floor(Math.random() * (j + 1));
        var tmp = arr[j];
        arr[j] = arr[k];
        arr[k] = tmp;
      }
    }
    state.order = arr;
    state.cursor = -1;
  }

  function nextPhotoItem(step) {
    if (!state.order.length) return null;
    state.cursor = (state.cursor + step + state.order.length) % state.order.length;
    if (step > 0 && state.cursor === 0 && state.shuffle) {
      buildOrder();
      state.cursor = 0;
    }
    return state.photos[state.order[state.cursor]];
  }

  function peekNextPhotoItem() {
    if (!state.order.length) return null;
    var nextIdx = (state.cursor + 1) % state.order.length;
    return state.photos[state.order[nextIdx]];
  }

  function clearTimers() {
    clearTimeout(state.timerId);
    clearTimeout(state.preloadTimerId);
    state.timerId = null;
    state.preloadTimerId = null;
  }

  function scheduleNext() {
    clearTimers();
    if (state.paused || !state.photos.length) return;
    var intervalMs = Math.max(3000, state.intervalSec * 1000);
    // Preload next photo with setFilePath 2.5s before transition while current photo stays on screen
    var preloadLead = Math.min(2500, Math.floor(intervalMs / 3));
    state.preloadTimerId = setTimeout(function () {
      var upcoming = peekNextPhotoItem();
      if (!upcoming || !state.pipelineID || state.busy) return;
      log("preload_start", { url: upcoming.url });
      callService("preloadPhoto", {
        pipelineID: state.pipelineID,
        uri: upcoming.url,
        transitionType: state.transitionType,
        transitionDuration: state.transitionMs,
        fillMode: state.fillMode,
      }, function (res) {
        if (res && res.returnValue) {
          state.preloadedUrl = upcoming.url;
          log("preload_ok", { url: upcoming.url, header: res.sourceInfo && res.sourceInfo.header });
        } else {
          state.preloadedUrl = null;
          log("preload_err", { url: upcoming.url, res: res });
        }
      });
    }, intervalMs - preloadLead);

    state.timerId = setTimeout(function () {
      advance(1);
    }, intervalMs);
  }

  function advance(step) {
    if (state.busy || !state.pipelineID || !state.photos.length) return;
    var item = nextPhotoItem(step);
    if (!item) return;

    state.busy = true;
    clearTimers();

    var usePreloaded = (step === 1 && state.preloadedUrl === item.url);
    state.preloadedUrl = null;

    var method = usePreloaded ? "drawPhoto" : "showPhoto";
    var params = usePreloaded
      ? { pipelineID: state.pipelineID }
      : {
          pipelineID: state.pipelineID,
          uri: item.url,
          transitionType: state.transitionType,
          transitionDuration: state.transitionMs,
          fillMode: state.fillMode,
        };

    log("display_req", { method: method, id: item.id, url: item.url, preloaded: usePreloaded });
    callService(method, params, function (res) {
      state.busy = false;
      if (res && res.returnValue) {
        state.consecutiveErrors = 0;
        var out = res.sinkInfo && res.sinkInfo.drawRect && res.sinkInfo.drawRect.sink && res.sinkInfo.drawRect.sink.output;
        var outStr = out ? (out.w + "x" + out.h) : "4K";
        metaEl.textContent = (item.album ? item.album + " · " : "") + (item.id || item.url) + " (" + outStr + ")";
        log("display_ok", { id: item.id, url: item.url, out: out, elapsedMs: res.elapsedMs });
        scheduleNext();
      } else {
        state.consecutiveErrors++;
        log("display_err", { id: item.id, url: item.url, res: res, consecutive: state.consecutiveErrors });
        if (state.consecutiveErrors < Math.min(5, state.photos.length)) {
          // Skip broken/unreadable image without stalling
          setTimeout(function () { advance(1); }, 300);
        } else {
          showToast("Too many load errors; retrying in 10s", 4000);
          state.consecutiveErrors = 0;
          state.timerId = setTimeout(function () { advance(1); }, 10000);
        }
      }
    });
  }

  function loadManifestAndStart() {
    if (!state.manifestUrl) {
      metaEl.textContent = "No manifestUrl configured";
      showOverlay(10000);
      log("no_manifest", {});
      return;
    }
    log("fetch_manifest", { url: state.manifestUrl });
    callService("fetchManifest", { url: state.manifestUrl }, function (res) {
      if (!res || !res.returnValue || !res.manifest) {
        log("manifest_err", res);
        showToast("Manifest fetch failed; retrying…", 3000);
        setTimeout(loadManifestAndStart, 5000);
        return;
      }
      var list = Array.isArray(res.manifest) ? res.manifest : (res.manifest.photos || []);
      state.photos = list.map(function (entry, i) {
        if (typeof entry === "string") return { id: "photo_" + (i + 1), url: entry };
        return entry;
      }).filter(function (x) { return x && x.url; });
      log("manifest_ok", { count: state.photos.length });
      if (!state.photos.length) {
        showToast("Manifest has 0 photos", 5000);
        return;
      }
      buildOrder();
      advance(1);
    });
  }

  function waitForPipeline(attempt) {
    callService("findPipeline", { appId: APP_ID }, function (res) {
      if (res && res.returnValue && res.pipelineID) {
        state.pipelineID = res.pipelineID;
        log("pipeline_ready", res);
        loadManifestAndStart();
      } else if (attempt < 15) {
        setTimeout(function () { waitForPipeline(attempt + 1); }, 400);
      } else {
        log("pipeline_timeout", res);
        showToast("Could not acquire photo pipeline", 6000);
      }
    });
  }

  // Remote key controls
  document.addEventListener("keydown", function (e) {
    var k = e.keyCode;
    if (k === 39) { // Right
      state.preloadedUrl = null;
      advance(1);
      showOverlay(2500);
    } else if (k === 37) { // Left
      state.preloadedUrl = null;
      advance(-1);
      showOverlay(2500);
    } else if (k === 13 || k === 415 || k === 19) { // OK / Play / Pause
      state.paused = !state.paused;
      if (state.paused) clearTimers(); else scheduleNext();
      showOverlay(3000);
      showToast(state.paused ? "Paused" : "Resumed", 1500);
    } else if (k === 38) { // Up: longer interval
      state.intervalSec = Math.min(300, state.intervalSec + 5);
      saveSettings();
      if (!state.paused) scheduleNext();
      showOverlay(3000);
    } else if (k === 40) { // Down: shorter interval
      state.intervalSec = Math.max(5, state.intervalSec - 5);
      saveSettings();
      if (!state.paused) scheduleNext();
      showOverlay(3000);
    } else if (k === 404) { // Green: toggle shuffle
      state.shuffle = !state.shuffle;
      saveSettings();
      buildOrder();
      showOverlay(3000);
      showToast("Shuffle " + (state.shuffle ? "ON" : "OFF"), 1500);
    } else if (k === 461 || k === 27) { // Back / Escape
      window.close();
    } else {
      showOverlay(3000);
    }
  });

  document.addEventListener("webOSRelaunch", function (ev) {
    var p = ev.detail || {};
    if (p.manifestUrl) state.manifestUrl = p.manifestUrl;
    if (p.intervalSec) state.intervalSec = Number(p.intervalSec) || state.intervalSec;
    if (typeof p.shuffle === "boolean") state.shuffle = p.shuffle;
    if (p.debugLogUrl) state.debugLogUrl = p.debugLogUrl;
    if (p.scaleMode) state.scaleMode = p.scaleMode;
    if (p.portraitScaleMode) state.portraitScaleMode = p.portraitScaleMode;
    saveSettings();
    loadManifestAndStart();
  });

  if (window.PalmSystem && window.PalmSystem.stageReady) {
    window.PalmSystem.stageReady();
  }
  loadSettings();
  callService("getConfig", {}, function (res) {
    if (!res || !res.returnValue || !res.config) return;
    var c = res.config;
    var saved = {}, launch = {};
    try { saved = JSON.parse(localStorage.getItem(STORAGE_KEY) || "{}"); } catch (_) {}
    try { launch = JSON.parse(window.PalmSystem && window.PalmSystem.launchParams || "{}"); } catch (_) {}
    ["scaleMode", "portraitScaleMode"].forEach(function (k) {
      var v = launch[k] || saved[k] || c[k];
      if (v === "fill" || v === "fit") state[k] = v;
    });
  });
  log("boot", { manifestUrl: state.manifestUrl, intervalSec: state.intervalSec, shuffle: state.shuffle });

  // Prevent TV idle screensaver while standalone slideshow app is active
  state.keepAwakeId = setInterval(function () {
    callService("keepAwake", {}, function () {});
  }, 60000);

  setTimeout(function () { waitForPipeline(0); }, 500);
})();
