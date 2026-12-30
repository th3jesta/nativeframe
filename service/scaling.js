// Choose aspect-preserving scaling from the image's displayed orientation.
function nativeframeScaling(item, cfg, sourceInfo) {
  item = item || {};
  cfg = cfg || {};
  var w = Number(item.width) || 0;
  var h = Number(item.height) || 0;
  var o = Number(item.orientation) || 1;
  if ((!w || !h) && sourceInfo && sourceInfo.header) {
    var hd = sourceInfo.header;
    w = Number(hd.width) || 0;
    h = Number(hd.height) || 0;
    o = Number(hd.exif && hd.exif.orientation) || 1;
  }
  if (o >= 5 && o <= 8) {
    var tmp = w; w = h; h = tmp;
  }
  var portrait = w > 0 && h > 0 && (w / h) < 1;
  var mode = portrait ? cfg.portraitScaleMode : cfg.scaleMode;
  if (mode !== "fill" && mode !== "fit") mode = portrait ? "fit" : "fill";
  var factor = 100;
  if (mode === "fill" && w > 0 && h > 0) {
    var aspect = w / h;
    var target = 3840 / 2160;
    factor = Math.max(100, Math.ceil(100 * Math.max(aspect / target, target / aspect) - 0.0000001));
  } else if (!w || !h) {
    mode = "fit";
  }
  return {
    mode: mode,
    orientation: portrait ? "portrait" : "landscape",
    scaleFactor: factor,
    scale: { scaleFactor: factor, fullScreenMode: true, fillMode: "original" },
    // LG interprets translation as the center of the visible region.
    translation: factor > 100 ? { x: 1920, y: 1080 } : { x: 0, y: 0 }
  };
}
if (typeof module !== "undefined" && module.exports) module.exports = nativeframeScaling;
