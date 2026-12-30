#!/usr/bin/env python3
"""Scan <photos>/originals/<album>/ without modifying files and build NativeFrame JSON manifests."""
import json, os, struct, sys, urllib.parse
from collections import Counter

import argparse

# Example defaults. Replace the base URL with the address of your own photo server.
DEFAULT_PHOTOS = "photos"
DEFAULT_base_url = "http://192.168.1.10:8080/originals"  # example

EXT_MAP = {
    ".jpg": "jpg", ".jpeg": "jpg",
    ".png": "png",
    ".bmp": "bmp",
    ".heic": "heic", ".heif": "heif",
    ".avif": "avif",
    ".webp": "webp",
}

# Exact /usr/share/photorenderer/photorenderer-profile.json limits
PROFILES = {
    "c4": {
        ("bmp", False): (64, 64, 1920, 1080),
        ("png", False): (64, 64, 5760, 5760),
        ("jpg", False): (64, 64, 15360, 8640),
        ("jpg", True):  (64, 64, 9600, 7200),
        ("heic", False): (64, 64, 9600, 7200),
        ("heif", False): (64, 64, 9600, 7200),
        ("avif", False): (64, 64, 9600, 7200),
    },
    "c1": {
        ("bmp", False): (64, 64, 1920, 1080),
        ("png", False): (64, 64, 5760, 5760),
        ("jpg", False): (64, 64, 15360, 8640),
        ("jpg", True):  (64, 64, 1920, 1440),
    },
}

def can_decode(profile_name, fmt, progressive, w, h):
    lim = PROFILES[profile_name].get((fmt, bool(progressive)))
    if not lim:
        return False
    min_w, min_h, max_w, max_h = lim
    if w <= 0 or h <= 0:
        return True
    return (min_w <= w <= max_w) and (min_h <= h <= max_h)

def parse_tiff_exif(tiff):
    orient = 1
    dt = ""
    if len(tiff) < 8:
        return orient, dt
    if tiff[:2] == b"II":
        endian = "<"
    elif tiff[:2] == b"MM":
        endian = ">"
    else:
        return orient, dt
    ifd0 = struct.unpack(endian + "I", tiff[4:8])[0]
    if ifd0 + 2 > len(tiff):
        return orient, dt
    cnt = struct.unpack(endian + "H", tiff[ifd0:ifd0+2])[0]
    exif_ifd = None
    for k in range(cnt):
        off = ifd0 + 2 + k * 12
        if off + 12 > len(tiff):
            break
        tag, typ, c, val = struct.unpack(endian + "HHII", tiff[off:off+12])
        if tag == 0x0112:
            orient = struct.unpack(endian + "H", tiff[off+8:off+10])[0]
        elif tag == 0x8769:
            exif_ifd = val
        elif tag == 0x0132 and not dt and val + 19 <= len(tiff):
            dt = tiff[val:val+19].decode("ascii", "ignore").strip("\x00")
    if exif_ifd and exif_ifd + 2 <= len(tiff):
        ecnt = struct.unpack(endian + "H", tiff[exif_ifd:exif_ifd+2])[0]
        for k in range(ecnt):
            off = exif_ifd + 2 + k * 12
            if off + 12 > len(tiff):
                break
            tag, typ, c, val = struct.unpack(endian + "HHII", tiff[off:off+12])
            if tag == 0x9003 and val + 19 <= len(tiff):
                dt = tiff[val:val+19].decode("ascii", "ignore").strip("\x00")
    return orient, dt

def parse_jpeg(path):
    w = h = 0
    orient = 1
    dt = ""
    progressive = False
    with open(path, "rb") as f:
        data = f.read(262144)
    n = len(data)
    if n < 4 or data[:2] != b"\xff\xd8":
        return 0, 0, 1, False, ""
    i = 2
    while i + 4 < n:
        if data[i] != 0xFF:
            i += 1
            continue
        while i < n and data[i] == 0xFF:
            i += 1
        if i >= n:
            break
        marker = data[i]; i += 1
        if marker in (0xD8, 0xD9, 0x01) or (0xD0 <= marker <= 0xD7):
            continue
        if marker == 0xDA:  # SOS
            break
        if i + 2 > n:
            break
        seg_len = struct.unpack(">H", data[i:i+2])[0]
        if seg_len < 2:
            break
        seg_start = i + 2
        seg_end = i + seg_len
        if marker == 0xE1 and data[seg_start:seg_start+6] == b"Exif\x00\x00":
            o2, d2 = parse_tiff_exif(data[seg_start+6:seg_end])
            if o2: orient = o2
            if d2: dt = d2
        elif marker in (0xC0, 0xC1, 0xC2, 0xC3, 0xC5, 0xC6, 0xC7, 0xC9, 0xCA, 0xCB) and seg_start + 5 <= n:
            h, w = struct.unpack(">HH", data[seg_start+1:seg_start+5])
            progressive = marker in (0xC2, 0xC6, 0xCA)
        i = seg_end
    return w, h, orient, progressive, dt

def parse_png(path):
    with open(path, "rb") as f:
        hdr = f.read(24)
    if len(hdr) >= 24 and hdr[:8] == b"\x89PNG\r\n\x1a\n":
        w, h = struct.unpack(">II", hdr[16:24])
        return w, h, 1, False, ""
    return 0, 0, 1, False, ""

def parse_bmp(path):
    with open(path, "rb") as f:
        hdr = f.read(26)
    if len(hdr) >= 26 and hdr[:2] == b"BM":
        w, h = struct.unpack("<ii", hdr[18:26])
        return abs(w), abs(h), 1, False, ""
    return 0, 0, 1, False, ""

def parse_heif(path):
    """Best-effort ISO BMFF parser for ispe (dims), irot (rotation), and embedded Exif."""
    w = h = 0
    orient = 1
    dt = ""
    with open(path, "rb") as f:
        data = f.read(524288)
    # Find largest ispe box
    pos = 0
    while True:
        idx = data.find(b"ispe", pos)
        if idx == -1 or idx + 16 > len(data):
            break
        try:
            bw, bh = struct.unpack(">II", data[idx+8:idx+16])
            if 64 <= bw <= 30000 and 64 <= bh <= 30000 and bw * bh > w * h:
                w, h = bw, bh
        except Exception:
            pass
        pos = idx + 4
    # Check embedded Exif
    eidx = data.find(b"Exif\x00\x00")
    if eidx != -1:
        o2, d2 = parse_tiff_exif(data[eidx+6:eidx+65536])
        if o2: orient = o2
        if d2: dt = d2
    return w, h, orient, False, dt

def parse_webp(path):
    with open(path, "rb") as f:
        hdr = f.read(32)
    if len(hdr) >= 30 and hdr[:4] == b"RIFF" and hdr[8:12] == b"WEBP":
        chunk = hdr[12:16]
        if chunk == b"VP8X":
            w = 1 + int.from_bytes(hdr[24:27], "little")
            h = 1 + int.from_bytes(hdr[27:30], "little")
            return w, h, 1, False, ""
    return 0, 0, 1, False, ""

def inspect_file(path, fmt):
    if fmt == "jpg": return parse_jpeg(path)
    if fmt == "png": return parse_png(path)
    if fmt == "bmp": return parse_bmp(path)
    if fmt in ("heic", "heif", "avif"): return parse_heif(path)
    if fmt == "webp": return parse_webp(path)
    return 0, 0, 1, False, ""

def display_dims(w, h, orient):
    return (h, w) if orient in (5, 6, 7, 8) else (w, h)

def main():
    parser = argparse.ArgumentParser(description="Build NativeFrame JSON manifests from album folders.")
    parser.add_argument("--photos", default=DEFAULT_PHOTOS, help="directory containing originals/ (default: photos)")
    parser.add_argument("--base-url", default=DEFAULT_base_url, help="HTTP URL that serves the originals directory (example: http://192.168.1.10:8080/originals)")
    parser.add_argument("--out", default=None, help="output directory for manifests (default: <photos>/manifests)")
    args = parser.parse_args()
    orig_dir = os.path.join(args.photos, "originals")
    out_dir = args.out or os.path.join(args.photos, "manifests")
    base_url = args.base_url.rstrip("/")
    os.makedirs(out_dir, exist_ok=True)
    albums = sorted(d for d in os.listdir(orig_dir) if os.path.isdir(os.path.join(orig_dir, d)))

    all_photos = []
    stats = {
        "albums": {},
        "total_files_scanned": 0,
        "skipped_non_photo": 0,
        "heic_twins_excluded": 0,
        "heic_twins_by_basename": 0,
        "heic_twins_by_exif": 0,
        "heic_orphans": [],
        "formats": Counter(),
        "progressive_jpegs": 0,
        "orientations": Counter(),
        "c4_supported": 0,
        "c4_skipped": 0,
        "c4_skip_reasons": Counter(),
        "c1_supported": 0,
        "c1_skipped": 0,
        "c1_skip_reasons": Counter(),
        "max_file_bytes": 0,
        "over_10mb": 0,
        "over_5mb": 0,
    }

    for album in albums:
        album_root = os.path.join(orig_dir, album)
        raw_items = []
        non_photo = 0
        for dp, _, fns in os.walk(album_root):
            for fn in sorted(fns):
                if fn.startswith(".") or fn in ("Thumbs.db", "desktop.ini"):
                    non_photo += 1
                    continue
                stats["total_files_scanned"] += 1
                ext = os.path.splitext(fn)[1].lower()
                fmt = EXT_MAP.get(ext)
                if not fmt:
                    non_photo += 1
                    continue
                full = os.path.join(dp, fn)
                rel = os.path.relpath(full, orig_dir).replace(os.sep, "/")
                sz = os.path.getsize(full)
                w, h, orient, prog, dt = inspect_file(full, fmt)
                raw_items.append({
                    "full": full, "rel": rel, "dir": dp,
                    "stem": os.path.splitext(fn)[0].lower(),
                    "album": album, "fmt": fmt, "w": w, "h": h,
                    "orient": orient, "prog": prog, "dt": dt, "size": sz,
                })
        stats["skipped_non_photo"] += non_photo

        # Build JPEG twin indexes for this album
        jpg_dir_stems = set()
        jpg_album_stems = set()
        jpg_dt_dims = set()
        for it in raw_items:
            if it["fmt"] == "jpg":
                jpg_dir_stems.add((it["dir"], it["stem"]))
                jpg_album_stems.add(it["stem"])
                if it["dt"] and it["w"] > 0 and it["h"] > 0:
                    dw, dh = display_dims(it["w"], it["h"], it["orient"])
                    jpg_dt_dims.add((it["dt"], it["w"], it["h"]))
                    jpg_dt_dims.add((it["dt"], dw, dh))

        album_photos = []
        alb_heic_twins = 0
        for it in raw_items:
            if it["fmt"] in ("heic", "heif"):
                is_twin = False
                if (it["dir"], it["stem"]) in jpg_dir_stems or it["stem"] in jpg_album_stems:
                    is_twin = True
                    stats["heic_twins_by_basename"] += 1
                elif it["dt"] and it["w"] > 0 and it["h"] > 0:
                    dw, dh = display_dims(it["w"], it["h"], it["orient"])
                    if (it["dt"], it["w"], it["h"]) in jpg_dt_dims or (it["dt"], dw, dh) in jpg_dt_dims:
                        is_twin = True
                        stats["heic_twins_by_exif"] += 1
                if is_twin:
                    stats["heic_twins_excluded"] += 1
                    alb_heic_twins += 1
                    continue
                stats["heic_orphans"].append(it["rel"])

            url = base_url + "/" + "/".join(urllib.parse.quote(seg) for seg in it["rel"].split("/"))
            entry = {
                "url": url,
                "path": it["rel"],
                "album": album,
                "width": it["w"],
                "height": it["h"],
                "orientation": it["orient"],
                "format": it["fmt"],
                "progressive": it["prog"],
                "size": it["size"],
            }
            album_photos.append(entry)
            all_photos.append(entry)

            stats["formats"][it["fmt"]] += 1
            if it["fmt"] == "jpg" and it["prog"]:
                stats["progressive_jpegs"] += 1
            stats["orientations"][str(it["orient"])] += 1
            if it["size"] > stats["max_file_bytes"]:
                stats["max_file_bytes"] = it["size"]
            if it["size"] >= 10 * 1024 * 1024:
                stats["over_10mb"] += 1
            if it["size"] >= 5 * 1024 * 1024:
                stats["over_5mb"] += 1

            for tv in ("c4", "c1"):
                if can_decode(tv, it["fmt"], it["prog"], it["w"], it["h"]):
                    stats[f"{tv}_supported"] += 1
                else:
                    stats[f"{tv}_skipped"] += 1
                    reason = f"{it['fmt']}{'_prog' if it['prog'] else ''}"
                    stats[f"{tv}_skip_reasons"][reason] += 1

        stats["albums"][album] = {
            "manifest_photos": len(album_photos),
            "heic_twins_excluded": alb_heic_twins,
            "non_photo_skipped": non_photo,
        }
        with open(os.path.join(out_dir, f"{album}.json"), "w") as f:
            json.dump({"album": album, "count": len(album_photos), "photos": album_photos}, f)

    with open(os.path.join(out_dir, "all.json"), "w") as f:
        json.dump({"album": "all", "count": len(all_photos), "albums": albums, "photos": all_photos}, f)

    # Convert Counters to dicts for JSON
    for k in ("formats", "orientations", "c4_skip_reasons", "c1_skip_reasons"):
        stats[k] = dict(stats[k])
    with open(os.path.join(out_dir, "stats.json"), "w") as f:
        json.dump(stats, f, indent=2)

    print(json.dumps(stats, indent=2))

if __name__ == "__main__":
    main()

