"use strict";

const Service = require("webos-service");
const http = require("http");
const https = require("https");

const service = new Service("org.skymeadow.nativeframe.service");
const nativeframeScaling = require("./scaling");

async function applyScaling(p) {
  if (!p.scaling) return false;
  const s = p.scaling;
  const base = "luna://com.webos.service.photorenderer/";
  let item = s.item || {};
  let scaling = nativeframeScaling(item, s.config || {}, s.sourceInfo);
  if (p.sourceInfo && (!item.width || !item.height)) {
    scaling = nativeframeScaling(item, s.config || {}, p.sourceInfo);
  }
  let a = await callLuna(base + "setScaleProperty", Object.assign({ pipelineID: p.pipelineID }, scaling.scale), 5000);
  let b = a && a.returnValue
    ? await callLuna(base + "setTranslationProperty", Object.assign({ pipelineID: p.pipelineID }, scaling.translation), 5000)
    : null;
  if (!a || !a.returnValue || !b || !b.returnValue) {
    await callLuna(base + "setScaleProperty", { pipelineID: p.pipelineID, scaleFactor: 100, fullScreenMode: true, fillMode: "original" }, 5000);
    await callLuna(base + "setTranslationProperty", { pipelineID: p.pipelineID, x: 0, y: 0 }, 5000);
  }
  return true;
}

function callLuna(uri, params, timeoutMs) {
  return new Promise((resolve) => {
    let settled = false;
    const timer = setTimeout(() => {
      if (!settled) {
        settled = true;
        resolve({ returnValue: false, errorCode: -408, errorText: "Luna call timed out: " + uri });
      }
    }, timeoutMs || 12000);

    service.call(uri, params || {}, (res) => {
      if (settled) return;
      settled = true;
      clearTimeout(timer);
      resolve(res && res.payload ? res.payload : { returnValue: false, errorText: "Empty Luna response" });
    });
  });
}

function fetchJson(urlStr, timeoutMs) {
  return new Promise((resolve, reject) => {
    const lib = urlStr.startsWith("https:") ? https : http;
    const req = lib.get(urlStr, { timeout: timeoutMs || 10000 }, (res) => {
      if (res.statusCode !== 200) {
        res.resume();
        return reject(new Error("HTTP " + res.statusCode));
      }
      let data = "";
      res.setEncoding("utf8");
      res.on("data", (chunk) => { data += chunk; });
      res.on("end", () => {
        try { resolve(JSON.parse(data)); }
        catch (e) { reject(e); }
      });
    });
    req.on("timeout", () => { req.destroy(new Error("Request timed out")); });
    req.on("error", reject);
  });
}

service.register("findPipeline", async (message) => {
  const appId = (message.payload && message.payload.appId) || "org.skymeadow.nativeframe";
  const res = await callLuna("luna://com.webos.media/getActivePipelines", {}, 5000);
  const list = Array.isArray(res) ? res : (Array.isArray(res.pipelines) ? res.pipelines : []);
  const photo = list.find((p) => p && p.type === "photo" && p.currentAppId === appId);
  if (!photo || !photo.id) {
    message.respond({ returnValue: false, errorText: "No active photo pipeline for " + appId });
    return;
  }
  const pipelineID = photo.id;
  await callLuna("luna://com.webos.service.photorenderer/play", { pipelineID }, 5000);
  await callLuna("luna://com.webos.service.photorenderer/setScaleProperty", {
    pipelineID,
    scaleFactor: 100,
    fullScreenMode: true,
    fillMode: "original",
  }, 5000);
  message.respond({ returnValue: true, pipelineID });
});

service.register("preloadPhoto", async (message) => {
  const p = message.payload || {};
  if (!p.pipelineID || !p.uri) {
    message.respond({ returnValue: false, errorText: "pipelineID and uri are required" });
    return;
  }
  const t0 = Date.now();
  const sf = await callLuna("luna://com.webos.service.photorenderer/setFilePath", {
    pipelineID: p.pipelineID,
    uri: p.uri,
  }, 12000);
  if (!sf || !sf.returnValue) {
    message.respond({ returnValue: false, stage: "setFilePath", detail: sf, elapsedMs: Date.now() - t0 });
    return;
  }
  const tType = p.transitionType || "fadeInOut";
  const tDur = Number(p.transitionDuration) || 800;
  if (tType !== "none" && tDur > 0) {
    await callLuna("luna://com.webos.service.photorenderer/setTransitionProperty", {
      pipelineID: p.pipelineID,
      transition: { type: tType, duration: tDur, direction: "left" },
    }, 5000);
  }
  if (!p.scaling) {
  await callLuna("luna://com.webos.service.photorenderer/setScaleProperty", {
    pipelineID: p.pipelineID,
    scaleFactor: 100,
    fullScreenMode: true,
    fillMode: p.fillMode || "original",
  }, 5000);
  }
  message.respond({
    returnValue: true,
    pipelineID: p.pipelineID,
    sourceInfo: sf.sourceInfo,
    elapsedMs: Date.now() - t0,
  });
});

service.register("drawPhoto", async (message) => {
  const p = message.payload || {};
  if (!p.pipelineID) {
    message.respond({ returnValue: false, errorText: "pipelineID is required" });
    return;
  }
  const t0 = Date.now();
  await applyScaling(p);
  const dr = await callLuna("luna://com.webos.service.photorenderer/drawPhoto", {
    pipelineID: p.pipelineID,
  }, 12000);
  if (!dr || !dr.returnValue) {
    message.respond({ returnValue: false, stage: "drawPhoto", detail: dr, elapsedMs: Date.now() - t0 });
    return;
  }
  message.respond({
    returnValue: true,
    pipelineID: p.pipelineID,
    sinkInfo: dr.sinkInfo,
    elapsedMs: Date.now() - t0,
  });
});

service.register("showPhoto", async (message) => {
  const p = message.payload || {};
  if (!p.pipelineID || !p.uri) {
    message.respond({ returnValue: false, errorText: "pipelineID and uri are required" });
    return;
  }
  const t0 = Date.now();
  const sf = await callLuna("luna://com.webos.service.photorenderer/setFilePath", {
    pipelineID: p.pipelineID,
    uri: p.uri,
  }, 12000);
  if (!sf || !sf.returnValue) {
    message.respond({ returnValue: false, stage: "setFilePath", detail: sf, elapsedMs: Date.now() - t0 });
    return;
  }
  const tType = p.transitionType || "fadeInOut";
  const tDur = Number(p.transitionDuration) || 800;
  if (tType !== "none" && tDur > 0) {
    await callLuna("luna://com.webos.service.photorenderer/setTransitionProperty", {
      pipelineID: p.pipelineID,
      transition: { type: tType, duration: tDur, direction: "left" },
    }, 5000);
  }
  if (!(await applyScaling(Object.assign({}, p, { sourceInfo: sf.sourceInfo })))) {
  await callLuna("luna://com.webos.service.photorenderer/setScaleProperty", {
    pipelineID: p.pipelineID,
    scaleFactor: 100,
    fullScreenMode: true,
    fillMode: p.fillMode || "original",
  }, 5000);
  }
  const dr = await callLuna("luna://com.webos.service.photorenderer/drawPhoto", {
    pipelineID: p.pipelineID,
  }, 12000);
  if (!dr || !dr.returnValue) {
    message.respond({ returnValue: false, stage: "drawPhoto", detail: dr, elapsedMs: Date.now() - t0 });
    return;
  }
  message.respond({
    returnValue: true,
    pipelineID: p.pipelineID,
    sourceInfo: sf.sourceInfo,
    sinkInfo: dr.sinkInfo,
    elapsedMs: Date.now() - t0,
  });
});

service.register("fetchManifest", async (message) => {
  const url = message.payload && message.payload.url;
  if (!url) {
    message.respond({ returnValue: false, errorText: "url is required" });
    return;
  }
  try {
    const manifest = await fetchJson(url, 10000);
    message.respond({ returnValue: true, manifest });
  } catch (e) {
    message.respond({ returnValue: false, errorText: String(e) });
  }
});

service.register("keepAwake", async (message) => {
  const r = await callLuna("luna://com.webos.surfacemanager.screenSaver/restartUserActivityTimer", {}, 3000);
  message.respond({ returnValue: !!(r && r.returnValue) });
});

service.register("getConfig", async (message) => {
  const fs = require("fs");
  const paths = ["/var/lib/webosbrew/nativeframe/config.json", require("path").join("/media/developer/apps/usr/palm/applications/org.skymeadow.nativeframe/screensaver/config.json")];
  for (const p of paths) {
    try {
      message.respond({ returnValue: true, config: JSON.parse(fs.readFileSync(p, "utf8")) });
      return;
    } catch (_) {}
  }
  message.respond({ returnValue: true, config: {} });
});
