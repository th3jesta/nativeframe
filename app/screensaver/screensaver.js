(function () {
  "use strict";

  var DEFAULTS = {
    manifestUrl: "http://192.168.1.10:8080/manifests/all.json",
    intervalSec: 20,
    shuffle: true,
    transitionType: "fadeInOut",
    transitionMs: 500,
    preloadLeadMs: 4500,
    panelOffAfterMin: 120,
    autoExifRotation: true,
    scaleMode: "fill",
    portraitScaleMode: "fit",
    debugLogUrl: ""
  };

  var PROFILES = {
    modern: {
      "bmp:0": [64, 64, 1920, 1080],
      "png:0": [64, 64, 5760, 5760],
      "jpg:0": [64, 64, 15360, 8640],
      "jpg:1": [64, 64, 9600, 7200],
      "heic:0": [64, 64, 9600, 7200],
      "heif:0": [64, 64, 9600, 7200],
      "avif:0": [64, 64, 9600, 7200]
    },
    legacy: {
      "bmp:0": [64, 64, 1920, 1080],
      "png:0": [64, 64, 5760, 5760],
      "jpg:0": [64, 64, 15360, 8640],
      "jpg:1": [64, 64, 1920, 1440]
    }
  };

  var cfg = Object.assign({}, DEFAULTS);
  var pipelineId = null;
  var photos = [];
  var order = [];
  var cursor = 0;
  var preloadedUrl = null;
  var preloadPromise = null;
  var preloadItem = null;
  var preloadedInfo = null;
  var preloadTimer = null;
  var nextTimer = null;
  var panelOffTimer = null;
  var stopped = false;
  var consecutiveErrors = 0;
  var profileTier = "modern";

  function log(tag, data) {
    if (!cfg.debugLogUrl) return;
    try {
      var xhr = new XMLHttpRequest();
      xhr.open("POST", cfg.debugLogUrl, true);
      xhr.setRequestHeader("Content-Type", "text/plain");
      xhr.send(JSON.stringify({ ts: Date.now(), tag: tag, data: data }));
    } catch (_) {}
  }

  function lunaCall(uri, payload, timeoutMs) {
    return new Promise(function (resolve) {
      if (typeof PalmServiceBridge === "undefined") {
        resolve({ returnValue: false, errorText: "No PalmServiceBridge" });
        return;
      }
      var done = false;
      var bridge = new PalmServiceBridge();
      var timer = setTimeout(function () {
        if (done) return;
        done = true;
        try { bridge.cancel(); } catch (_) {}
        resolve({ returnValue: false, errorText: "timeout" });
      }, timeoutMs || 12000);

      bridge.onservicecallback = function (msg) {
        if (done) return;
        done = true;
        clearTimeout(timer);
        try { resolve(JSON.parse(msg)); }
        catch (_) { resolve({ returnValue: false, raw: msg }); }
      };
      try {
        bridge.call(uri, JSON.stringify(payload || {}));
      } catch (e) {
        if (!done) {
          done = true;
          clearTimeout(timer);
          resolve({ returnValue: false, errorText: String(e) });
        }
      }
    });
  }

  function fetchJson(url) {
    return new Promise(function (resolve, reject) {
      var xhr = new XMLHttpRequest();
      xhr.open("GET", url, true);
      xhr.timeout = 12000;
      xhr.onload = function () {
        if (xhr.status === 0 || (xhr.status >= 200 && xhr.status < 300)) {
          try { resolve(JSON.parse(xhr.responseText)); }
          catch (e) { reject(e); }
        } else {
          reject(new Error("HTTP " + xhr.status));
        }
      };
      xhr.onerror = function () { reject(new Error("network error")); };
      xhr.ontimeout = function () { reject(new Error("timeout")); };
      xhr.send();
    });
  }

  function detectProfile() {
    return lunaCall("luna://com.webos.service.tv.systemproperty/getSystemInfo", {
      keys: ["sdkVersion", "modelName"]
    }, 3000).then(function (res) {
      var sdk = (res && res.sdkVersion) ? String(res.sdkVersion) : "";
      var major = parseInt(sdk.split(".")[0], 10);
      profileTier = (!isNaN(major) && major < 8) ? "legacy" : "modern";
      log("profile", { sdk: sdk, model: res && res.modelName, tier: profileTier });
    }).catch(function () {
      profileTier = "modern";
    });
  }

  function canDecode(item) {
    var fmt = (item.format || "jpg").toLowerCase();
    var prog = item.progressive ? "1" : "0";
    var lim = PROFILES[profileTier][fmt + ":" + prog];
    if (!lim) return false;
    var w = item.width || 0;
    var h = item.height || 0;
    if (w <= 0 || h <= 0) return true;
    return w >= lim[0] && w <= lim[2] && h >= lim[1] && h <= lim[3];
  }

  function buildOrder() {
    order = [];
    for (var i = 0; i < photos.length; i++) order.push(i);
    if (cfg.shuffle) {
      for (var j = order.length - 1; j > 0; j--) {
        var k = Math.floor(Math.random() * (j + 1));
        var tmp = order[j]; order[j] = order[k]; order[k] = tmp;
      }
    }
    cursor = 0;
  }

  function findPipeline(attempt) {
    if (stopped) return Promise.resolve(null);
    return lunaCall("luna://com.webos.media/getActivePipelines", {}, 4000).then(function (res) {
      var list = Array.isArray(res) ? res : [];
      var hit = list.find(function (p) {
        return p.type === "photo" && (
          p.currentAppId === "com.webos.app.screensaver" ||
          p.currentAppId === "com.webos.app.videoads" ||
          p.is_foreground
        );
      });
      if (hit && hit.id) return hit.id;
      if (attempt < 25) {
        return new Promise(function (r) { setTimeout(r, 300); }).then(function () {
          return findPipeline(attempt + 1);
        });
      }
      return null;
    });
  }

  function configureTransition() {
    var dur = Math.max(100, parseInt(cfg.transitionMs, 10) || 500);
    return lunaCall("luna://com.webos.service.photorenderer/setTransitionProperty", {
      pipelineID: pipelineId,
      transition: { type: cfg.transitionType || "fadeInOut", duration: dur, direction: "left" }
    }, 4000).then(function (res) {
      log("transition", res);
      return res;
    });
  }

  function preloadNext() {
    if (stopped || !pipelineId || order.length === 0) return;
    var nextIdx = (cursor + 1) % order.length;
    var item = photos[order[nextIdx]];
    if (!item || !item.url) return;
    var t0 = Date.now();
    log("preload_start", { path: item.path, size: item.size });
    preloadItem = item;
    preloadPromise = lunaCall("luna://com.webos.service.photorenderer/setFilePath", {
      pipelineID: pipelineId,
      uri: item.url
    }, 15000).then(function (res) {
      if (stopped) return res;
      if (res && res.returnValue) {
        preloadedUrl = item.url;
        preloadedInfo = res.sourceInfo || null;
        log("preload_ok", { path: item.path, ms: Date.now() - t0 });
      } else {
        preloadedUrl = null;
        log("preload_err", { path: item.path, ms: Date.now() - t0, res: res });
      }
      return res;
    });
  }

  function scheduleNext() {
    clearTimeout(preloadTimer);
    clearTimeout(nextTimer);
    if (stopped) return;
    var intervalMs = Math.max(3000, (parseInt(cfg.intervalSec, 10) || 20) * 1000);
    var leadMs = Math.min(intervalMs - 1000, Math.max(1000, parseInt(cfg.preloadLeadMs, 10) || 4500));
    preloadTimer = setTimeout(preloadNext, Math.max(500, intervalMs - leadMs));
    nextTimer = setTimeout(function () {
      cursor += 1;
      if (cursor >= order.length) buildOrder();
      showCurrent();
    }, intervalMs);
  }

  function photoCall(method, params, timeout) {
    return lunaCall("luna://com.webos.service.photorenderer/" + method,
      Object.assign({ pipelineID: pipelineId }, params), timeout || 4000);
  }

  function applyScaling(scaling) {
    return photoCall("setScaleProperty", scaling.scale).then(function (s) {
      if (!s || !s.returnValue) return false;
      return photoCall("setTranslationProperty", scaling.translation).then(function (t) {
        return !!(t && t.returnValue);
      });
    });
  }

  function showCurrent() {
    if (stopped || !pipelineId || order.length === 0) return;
    var item = photos[order[cursor]];
    var t0 = Date.now();
    var alreadyPreloaded = (preloadedUrl === item.url);
    var pending = preloadPromise;
    var pendingMatches = preloadItem === item;
    preloadedUrl = null;
    preloadPromise = null;
    preloadItem = null;

    var step;
    if (pending) {
      step = pending.then(function (res) {
        if (pendingMatches && res && res.returnValue) return res;
        return photoCall("setFilePath", { uri: item.url }, 15000);
      });
    } else if (alreadyPreloaded) {
      step = Promise.resolve({ returnValue: true, sourceInfo: preloadedInfo });
    } else {
      step = photoCall("setFilePath", { uri: item.url }, 15000);
    }
    var scaling = nativeframeScaling(item, cfg);

    step.then(function (r1) {
      if (stopped) return;
      if (!r1 || !r1.returnValue) {
        consecutiveErrors += 1;
        log("display_err", { stage: "setFilePath", path: item.path, ms: Date.now() - t0, err: r1, consecutive: consecutiveErrors });
        nextTimer = setTimeout(function () {
          cursor = (cursor + 1) % order.length;
          showCurrent();
        }, consecutiveErrors >= 10 ? 5000 : 300);
        return;
      }
      scaling = nativeframeScaling(item, cfg, r1.sourceInfo);
      var rotPromise = Promise.resolve();
      if (cfg.autoExifRotation === false && item.orientation && item.orientation !== 1) {
        var angleMap = { 3: 180, 6: 90, 8: 270 };
        var ang = angleMap[item.orientation] || 0;
        if (ang) {
          rotPromise = lunaCall("luna://com.webos.service.photorenderer/setRotationProperty", {
            pipelineID: pipelineId,
            angle: ang
          }, 4000);
        }
      }
      rotPromise.then(function () {
        if (stopped) return;
        return applyScaling(scaling).then(function (ok) {
          if (!ok) {
            log("scale_err", { path: item.path, mode: scaling.mode });
            scaling = nativeframeScaling(item, { scaleMode: "fit", portraitScaleMode: "fit" }, r1.sourceInfo);
            return applyScaling(scaling);
          }
        });
      }).then(function () {
        if (stopped) return;
        return lunaCall("luna://com.webos.service.photorenderer/drawPhoto", {
          pipelineID: pipelineId
        }, 12000);
      }).then(function (r2) {
        if (stopped) return;
        if (!r2 || !r2.returnValue) {
          consecutiveErrors += 1;
          log("display_err", { stage: "drawPhoto", path: item.path, ms: Date.now() - t0, err: r2, consecutive: consecutiveErrors });
          nextTimer = setTimeout(function () {
            cursor = (cursor + 1) % order.length;
            showCurrent();
          }, consecutiveErrors >= 10 ? 5000 : 300);
          return;
        }
        consecutiveErrors = 0;
        var drawRect = r2.sinkInfo && r2.sinkInfo.drawRect;
        log("display_ok", {
          path: item.path,
          preloaded: alreadyPreloaded,
          ms: Date.now() - t0,
          src: drawRect && drawRect.source,
          out: drawRect && drawRect.sink && drawRect.sink.output,
          crop: drawRect && drawRect.sink && drawRect.sink.input,
          scaleMode: scaling.mode,
          orientation: scaling.orientation,
          scaleFactor: scaling.scaleFactor
        });
        scheduleNext();
      });
    });
  }

  function armOledPanelOff() {
    var mins = parseInt(cfg.panelOffAfterMin, 10);
    if (!mins || mins <= 0) return;
    panelOffTimer = setTimeout(function () {
      if (stopped) return;
      log("oled_panel_off", { afterMin: mins });
      stopped = true;
      clearTimeout(preloadTimer);
      clearTimeout(nextTimer);
      lunaCall("luna://com.webos.service.tvpower/power/turnOffScreen", {
        standbyMode: "active"
      }, 4000);
    }, mins * 60 * 1000);
  }

  function dismiss() {
    if (stopped) return;
    stopped = true;
    clearTimeout(preloadTimer);
    clearTimeout(nextTimer);
    clearTimeout(panelOffTimer);
    log("dismiss", {});
    try { window.close(); } catch (_) {}
    lunaCall("luna://com.webos.applicationManager/closeByAppId", { id: "com.webos.app.screensaver" }, 2000);
  }

  window.addEventListener("keydown", dismiss, true);
  window.addEventListener("mousedown", dismiss, true);
  document.addEventListener("visibilitychange", function () {
    if (document.hidden) dismiss();
  });

  function loadConfig() {
    return fetchJson("config.json").then(function (c) {
      Object.assign(cfg, c || {});
    }).catch(function () {});
  }

  function start() {
    loadConfig().then(detectProfile).then(function () {
      log("boot", { manifestUrl: cfg.manifestUrl, intervalSec: cfg.intervalSec, shuffle: cfg.shuffle, tier: profileTier });
      return Promise.all([
        findPipeline(0),
        fetchJson(cfg.manifestUrl)
      ]);
    }).then(function (results) {
      pipelineId = results[0];
      var manifest = results[1];
      if (!pipelineId) {
        log("fatal", { reason: "no_photo_pipeline" });
        return;
      }
      var rawList = Array.isArray(manifest) ? manifest : (manifest && manifest.photos) || [];
      var skipped = 0;
      photos = rawList.filter(function (item) {
        if (canDecode(item)) return true;
        skipped += 1;
        return false;
      });
      log("ready", { pipelineId: pipelineId, total: rawList.length, playable: photos.length, skipped: skipped });
      if (photos.length === 0) return;
      buildOrder();
      armOledPanelOff();
      configureTransition().then(showCurrent);
    }).catch(function (e) {
      log("fatal", { error: String(e) });
    });
  }

  start();
})();
