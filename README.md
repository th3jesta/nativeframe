# NativeFrame

**Native 4K (3840×2160) still-photo slideshow and screensaver for rooted LG webOS TVs.**

NativeFrame shows original photos on LG's dedicated 3840×2160 photo plane. It does not pre-render videos, and it does not downscale photos to the 1920×1080 graphics layer used by ordinary web apps.

## Why NativeFrame?

On LG webOS TVs, including the webOS 6 C1 and webOS 26 C4, the browser and graphics overlay are locked to **1920×1080**. Standard web photo viewers therefore downsample 4K photos.

NativeFrame uses LG's hardware photo pipeline (`<video><source src="photo://" type="service/webos-photo"></video>` and `luna://com.webos.service.photorenderer`), the same path used by LG's photo apps, to decode and present stills at **3840×2160**.

### Verified 4K output

The contact sheet below was captured with `com.webos.service.photorenderer/capturePhoto` from a **synthetic test pattern only**. It shows intact 1-pixel 3840×2160 gratings, small text, and chroma stripes. No personal photos are included.

![Synthetic 4K verification contact sheet](docs/verify-4k-contact-sheet.png)

Tested on a C1 (webOS 6.5.3) and a C4 (webOS 26).

## Features

- **True 3840×2160 output** via `com.webos.service.photorenderer` (baseline JPEG and PNG; progressive JPEG and HEIC/HEIF/AVIF on newer webOS releases).
- **Originals:** streams original photos over LAN HTTP. `photorenderer` honors EXIF orientation.
- **Per-TV decode filtering:** uses manifest metadata (`format`, `progressive`, `width`, `height`) and skips files the TV cannot decode, plus runtime skip on decode or network errors.
- **Smooth playback:** preloads the next image (default 4.5 s before the transition) and uses a `fadeInOut` transition.
- **Two modes:**
  - **Screensaver mode** (`app/screensaver/`): replaces `com.webos.app.screensaver` with a bind mount and an application-manager reread. Supports webOS 6 and webOS 25/26. Dismisses on a remote key or pointer event. Does not keep the idle timer alive. Can turn the panel off after `panelOffAfterMin`.
  - **Standalone app mode** (`app/` plus the elevated companion service `service/`): launched from the TV launcher, with Play/Pause, Next/Prev, and Shuffle.

Screensaver mode requires root (Homebrew Channel).

## Manifest format

Serve a JSON manifest over HTTP on your LAN. Restrict the server to your TVs if you can.

Example manifest. `192.168.1.10` is an example address; use your own server.

```json
{
  "album": "all",
  "count": 1,
  "photos": [
    {
      "url": "http://192.168.1.10:8080/originals/vacation/IMG_0001.jpg",
      "path": "vacation/IMG_0001.jpg",
      "album": "vacation",
      "width": 4032,
      "height": 3024,
      "orientation": 6,
      "format": "jpg",
      "progressive": false,
      "size": 4123456
    }
  ]
}
```

| Field | Meaning |
|---|---|
| `url` | HTTP URL of the original photo |
| `path` | Path relative to the originals directory |
| `album` | Album name |
| `width`, `height` | Stored pixel size, before EXIF rotation |
| `orientation` | EXIF orientation, 1–8 |
| `format` | `jpg`, `png`, `bmp`, `heic`, `heif`, `avif`, or `webp` |
| `progressive` | `true` for progressive JPEG |
| `size` | File size in bytes |

### Building a manifest

`scripts/build_manifest.py` scans `<photos>/originals/<album>/` without modifying the files. It records dimensions, EXIF orientation, format, and progressive JPEG status, and it skips a HEIC/HEIF file when the same album already has a JPEG twin.

```bash
python3 scripts/build_manifest.py \
  --photos ./photos \
  --base-url http://192.168.1.10:8080/originals
```

`--base-url` is an example. Point it at the URL that serves your `originals` directory. Manifests are written to `<photos>/manifests/`, including `all.json` and one file per album.

Expected layout:

```text
photos/
  originals/
    vacation/
      IMG_0001.jpg
  manifests/
    all.json
    vacation.json
```

## Configuration

Edit `/var/lib/webosbrew/nativeframe/config.json` on the TV. This file survives app updates and takes precedence over the bundled `app/screensaver/config.json`.

Example configuration. The manifest URL is an example.

```json
{
  "manifestUrl": "http://192.168.1.10:8080/manifests/all.json",
  "intervalSec": 20,
  "shuffle": true,
  "transitionType": "fadeInOut",
  "transitionMs": 500,
  "preloadLeadMs": 4500,
  "panelOffAfterMin": 120,
  "autoExifRotation": true,
  "scaleMode": "fill",
  "portraitScaleMode": "fit"
}
```

| Setting | Default | Meaning |
|---|---|---|
| `manifestUrl` | example URL above | Manifest to load |
| `intervalSec` | `20` | Seconds each photo stays on screen |
| `shuffle` | `true` | Shuffle the playlist |
| `transitionType` | `fadeInOut` | Transition between photos |
| `transitionMs` | `500` | Transition duration in milliseconds |
| `preloadLeadMs` | `4500` | How early to preload the next photo |
| `panelOffAfterMin` | `120` | Minutes of screensaver before turning the panel off. `0` disables this. |
| `autoExifRotation` | `true` | Let the photo renderer apply EXIF orientation |
| `scaleMode` | `fill` | Scaling for landscape and square images |
| `portraitScaleMode` | `fit` | Scaling for portrait images |

### Scaling

Both `scaleMode` and `portraitScaleMode` accept:

- `"fill"`: like the Windows desktop wallpaper **Fill** option. The image is scaled uniformly until it covers the 3840×2160 screen, and the overflow is cropped equally from opposite sides.
- `"fit"`: like the Windows desktop wallpaper **Fit** option. The whole image is shown, centered, with dark bars where needed.

Orientation is decided after EXIF rotation. NativeFrame swaps `width` and `height` for EXIF orientations 5–8. A displayed width/height ratio below 1 is a portrait and uses `portraitScaleMode`. A ratio of 1 or more, including squares, uses `scaleMode`. If scaling fails, NativeFrame falls back to fit.

Scaling uses `setScaleProperty` (uniform `scaleFactor`) and `setTranslationProperty` (the center of the visible region). Original photo files are not changed.

Restart the screensaver after editing the configuration.

The standalone app reads the persistent screensaver configuration first, then its saved settings, then `scaleMode` and `portraitScaleMode` launch parameters.

## Install

Requires a rooted LG webOS TV with Homebrew Channel.

```bash
# Build the .ipk (Python 3)
npm run package
```

Install `org.skymeadow.nativeframe_0.3.0_all.ipk` from the [v0.3.0 release](https://github.com/th3jesta/nativeframe/releases/tag/v0.3.0), or with the developer installer:

```sh
luna-send -n 1 luna://com.webos.appInstallService/dev/install \
  '{"id":"org.skymeadow.nativeframe","ipkUrl":"/tmp/org.skymeadow.nativeframe_0.3.0_all.ipk","subscribe":false}' </dev/null
```

For standalone app mode, elevate the companion service:

```sh
/media/developer/apps/usr/palm/services/org.webosbrew.hbchannel.service/elevate-service org.skymeadow.nativeframe.service
```

Write your configuration to `/var/lib/webosbrew/nativeframe/config.json` before enabling the screensaver.

## Screensaver setup

The same hook works on webOS 6 (QML stock screensaver) and webOS 25/26 (Flutter stock screensaver). It bind-mounts NativeFrame's web screensaver over `com.webos.app.screensaver`. On releases that also use `com.webos.app.videoads` as a screensaver, it mirrors NativeFrame there too.

Do this only while the TV is idle or off.

```sh
mkdir -p /var/lib/webosbrew/nativeframe
# create /var/lib/webosbrew/nativeframe/config.json as shown above

chmod +x /media/developer/apps/usr/palm/applications/org.skymeadow.nativeframe/screensaver/apply.sh
ln -sf /media/developer/apps/usr/palm/applications/org.skymeadow.nativeframe/screensaver/apply.sh \
  /var/lib/webosbrew/init.d/50-nativeframe-screensaver
sh /var/lib/webosbrew/init.d/50-nativeframe-screensaver apply
```

The boot entry is a symlink to the script inside the app, so removing the app removes the target. If the application manager does not pick up the new screensaver, reboot the TV while it is idle.

Check the result:

```sh
luna-send -n 1 luna://com.webos.applicationManager/getAppInfo '{"id":"com.webos.app.screensaver"}' </dev/null
```

Expect `"type": "web"` and `"main": "screensaver.html"`.

### Replacing another custom screensaver

If another custom screensaver is active, revert it with its own revert command and remove only that screensaver's boot hooks. Then apply NativeFrame as above.

## Revert

Restore LG's stock screensaver:

```sh
sh /media/developer/apps/usr/palm/applications/org.skymeadow.nativeframe/screensaver/apply.sh revert
rm -f /var/lib/webosbrew/init.d/50-nativeframe-screensaver
```

Then uninstall the app if you want it removed:

```sh
luna-send -n 1 luna://com.webos.appInstallService/dev/remove '{"id":"org.skymeadow.nativeframe","subscribe":false}' </dev/null
rm -rf /var/lib/webosbrew/nativeframe
```

Revert the screensaver before uninstalling the app. Otherwise the boot symlink and the bind mount can be left pointing at files that are gone. A reboot after revert restores the stock screensaver if the application manager has not reread it yet.

## Updating an existing install

When updating a working NativeFrame screensaver:

1. Back up the installed application, its service, and `/var/lib/webosbrew/nativeframe/config.json`.
2. Close the screensaver and the standalone app.
3. Extract `data.tar.gz` from the new `.ipk` and copy the files into the installed application and service directories, in place, so the existing bind mount stays valid.
4. Merge new settings into the persistent configuration without discarding existing preferences, and copy that configuration to the installed `screensaver/config.json`.
5. If `/tmp/nativeframe-videoads` exists, update its HTML, JavaScript, and configuration copies as well.
6. Stop only the old NativeFrame companion service process so it restarts on the next request.

## Credits

- [throwaway96](https://github.com/throwaway96) and the [webOS Homebrew](https://github.com/webosbrew) project, for Homebrew Channel, root access, and the tools used to install and elevate apps.
- [nagstaku/lg-c4-demoscene](https://github.com/nagstaku) notes on the LG C4 photo pipeline and native 4K output.
- The Aerial screensaver hook pattern, from [aabytt/custom-screensaver-aerial](https://github.com/aabytt/custom-screensaver-aerial), which NativeFrame's bind-mount and application-manager reread follow.

## License

MIT. See [LICENSE](LICENSE).

## Video-Plane Ken Burns Renderer (`0.4.0-dev`, webOS 26 / C4, Opt-In)

NativeFrame `0.4.0-dev` adds an opt-in native 3840×2160 YUV420 video-plane renderer (`videoplane/`) for smooth 60 fps Ken Burns pan/zoom and crossfades on rooted LG webOS 26 TVs (tested on LG OLED65C4).

Enable it in `/var/lib/webosbrew/nativeframe/config.json` and re-run `apply.sh apply`:

```json
{
  "renderer": "videoplane",
  "kenBurns": {
    "enabled": true,
    "fps": 60,
    "zoomMin": 1.0,
    "zoomMax": 1.12,
    "portraitZoomMax": 1.05,
    "crossfadeMs": 1200
  }
}
```

- Default remains `"renderer": "photorenderer"` (web screensaver), and `apply.sh` automatically falls back to `photorenderer` on TVs without `/dev/vo` or `/dev/hma`.
- Honors all 8 EXIF orientations on the GPU, keeps fit-with-bars on portraits, dismisses on any key, never calls `keepAwake`, and enforces `panelOffAfterMin`.
- Build from source with the `arm-webos-linux-gnueabi` cross-toolchain: `./videoplane/build.sh`.
