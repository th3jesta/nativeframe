#!/bin/sh
# NativeFrame screensaver hook (webOS 6 & webOS 25/26)
# Supports renderer: "photorenderer" (default web) and "videoplane" (native 4K Ken Burns on webOS 26)
# Usage: apply.sh [apply|revert]
set -u

SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$(readlink -f -- "$0" 2>/dev/null || echo "$0")")" && pwd)"
APP_ID="com.webos.app.screensaver"
APP_DIR="/usr/palm/applications/$APP_ID"
VA_ID="com.webos.app.videoads"
VA_DIR="/usr/palm/applications/$VA_ID"
VA_STAGE="/tmp/nativeframe-videoads"
VP_STAGE="/tmp/nativeframe-vp-screensaver"
PERSIST_DIR="/var/lib/webosbrew/nativeframe"
PERSIST_CFG="$PERSIST_DIR/config.json"
LS2_DEV="/var/luna-service2-dev"
VP_ROLE="$LS2_DEV/roles.d/nativeframe-vp.role.json"
VP_VA_ROLE="$LS2_DEV/roles.d/nativeframe-vp-videoads.role.json"
VP_PERM="$LS2_DEV/client-permissions.d/nativeframe-vp.perm.json"
VP_MF="$LS2_DEV/manifests.d/com.webos.app.screensaver.vp.json"
SAM="luna://com.webos.applicationManager"
BLOCK_SCHEMA="/etc/palm/schemas/sam/applicationManager.blockSystemApp.schema"
LOCK="/tmp/nativeframe-apply.lock"

if timeout 1 true >/dev/null 2>&1; then
  TIMEOUT="timeout 8"
elif timeout -t 1 true >/dev/null 2>&1; then
  TIMEOUT="timeout -t 8"
else
  TIMEOUT=""
fi

luna_call() {
  reply="$($TIMEOUT luna-send -n 1 "$1" "$2" </dev/null 2>/dev/null || true)"
  echo "$reply" | grep -qiE "$3"
}

sam_call() {
  luna_call "$SAM/$1" "$2" "$3"
}

sam_reports() {
  i=1
  while [ "$i" -le 20 ]; do
    sam_call getAppInfo "{\"id\":\"$1\"}" "$2" && return 0
    [ "$i" -lt 20 ] && sleep 1
    i=$((i + 1))
  done
  return 1
}

release_block() {
  tries="$2"
  [ -n "$tries" ] || tries=3
  i=1
  while [ "$i" -le "$tries" ]; do
    sam_call releaseBlockSystemApp "{\"id\":\"$1\"}" '"returnValue": *true|"errorText": *"[^"]*not +blocked' && return 0
    [ "$i" -lt "$tries" ] && sleep 1
    i=$((i + 1))
  done
  return 1
}

request_reload() {
  echo "not an ipk" > /tmp/nativeframe-reread.ipk
  luna_call "luna://com.webos.appInstallService/dev/install" "{\"id\":\"$1\",\"ipkUrl\":\"/tmp/nativeframe-reread.ipk\",\"subscribe\":false}" . || true
  rm -f /tmp/nativeframe-reread.ipk
}

sam_reread() {
  force=""
  if grep -q '"forceBlockSystemApp"' "$BLOCK_SCHEMA" 2>/dev/null; then
    force=',"forceBlockSystemApp":false'
  fi
  if ! sam_call blockSystemApp "{\"id\":\"$1\"$force}" '"returnValue": *true|"errorText": *"[^"]*already +blocked'; then
    release_block "$1" 1 || true
    request_reload "$1"
    sam_reports "$1" "$2"
    return $?
  fi
  release_block "$1" 3 || return 2
  sam_reports "$1" "$2"
}

sync_config() {
  mkdir -p "$PERSIST_DIR"
  if [ -f "$PERSIST_CFG" ]; then
    cp -f "$PERSIST_CFG" "$SCRIPT_DIR/config.json"
  elif [ -f "$SCRIPT_DIR/config.json" ]; then
    cp -f "$SCRIPT_DIR/config.json" "$PERSIST_CFG"
  fi
}

config_renderer() {
  sed -n 's/.*"renderer" *: *"\([^"]*\)".*/\1/p' "$SCRIPT_DIR/config.json" 2>/dev/null | head -n 1
}

write_vp_role() {
  exe="$1"
  app="$2"
  dst="$3"
  cat > "$dst" <<ROLE
{
  "exeName": "$exe",
  "type": "regular",
  "trustLevel": "partner",
  "allowedNames": [
    "com.webos.rm.client.*",
    "com.webos.media.client.*",
    "com.webos.pipeline.*",
    "com.webos.avconnector.*",
    "$app",
    "$app-*",
    ""
  ],
  "permissions": [
    {"service": "com.webos.rm.client.*",    "outbound": ["com.webos.media", "*"], "inbound": ["com.webos.media", "*"]},
    {"service": "com.webos.media.client.*", "outbound": ["com.webos.media", "*"], "inbound": ["com.webos.media", "*"]},
    {"service": "com.webos.pipeline.*",     "outbound": ["com.webos.pipelinectrl.*", "*"], "inbound": ["com.webos.pipelinectrl.*", "*"]},
    {"service": "com.webos.avconnector.*",  "outbound": ["*"], "inbound": ["*"]},
    {"service": "$app*",                    "outbound": ["*"], "inbound": ["*"]}
  ]
}
ROLE
}

install_vp_ls2() {
  [ -d "$LS2_DEV/roles.d" ] || return 0
  mkdir -p "$LS2_DEV/roles.d" "$LS2_DEV/client-permissions.d" "$LS2_DEV/manifests.d"
  write_vp_role "$APP_DIR/nativeframe-vp" "$APP_ID" "$VP_ROLE"
  roles="\"$VP_ROLE\""
  if [ -d "$VA_DIR" ]; then
    write_vp_role "$VA_DIR/nativeframe-vp" "$VA_ID" "$VP_VA_ROLE"
    roles="\"$VP_ROLE\", \"$VP_VA_ROLE\""
  fi
  cat > "$VP_PERM" <<'PERM'
{
  "com.webos.rm.client.*": ["all"],
  "com.webos.media.client.*": ["all"],
  "com.webos.pipeline.*": ["all"],
  "com.webos.avconnector.*": ["all"],
  "com.webos.app.screensaver": ["all"],
  "com.webos.app.screensaver-*": ["all"],
  "com.webos.app.videoads": ["all"],
  "com.webos.app.videoads-*": ["all"]
}
PERM
  cat > "$VP_MF" <<MF
{
  "id": "com.webos.app.screensaver.vp",
  "version": "1.0.0",
  "roleFiles": [$roles],
  "clientPermissionFiles": ["$VP_PERM"]
}
MF
  ls-control scan-services >/dev/null 2>&1 || true
}

remove_vp_ls2() {
  if [ -f "$VP_MF" ] || [ -f "$VP_ROLE" ] || [ -f "$VP_VA_ROLE" ] || [ -f "$VP_PERM" ]; then
    rm -f "$VP_MF" "$VP_ROLE" "$VP_VA_ROLE" "$VP_PERM"
    ls-control scan-services >/dev/null 2>&1 || true
  fi
}

do_revert() {
  sam_call closeByAppId "{\"id\":\"$APP_ID\"}" . || true
  sam_call closeByAppId "{\"id\":\"$VA_ID\"}" . || true
  if findmnt "$APP_DIR" >/dev/null 2>&1; then
    umount -l "$APP_DIR" || true
  fi
  if findmnt "$VA_DIR" >/dev/null 2>&1; then
    umount -l "$VA_DIR" || true
  fi
  rm -rf "$VA_STAGE" "$VP_STAGE"
  remove_vp_ls2
  if systemctl is-active -q sam.service 2>/dev/null; then
    release_block "$APP_ID" 3 || true
    stock_type="$(sed -n 's/.*"type" *: *"\([^"]*\)".*/\1/p' "$APP_DIR/appinfo.json" 2>/dev/null | head -n 1)"
    if [ -n "$stock_type" ]; then
      request_reload "$APP_ID"
      sam_reports "$APP_ID" "\"type\": *\"$stock_type\"" || true
    fi
    if [ -d "$VA_DIR" ]; then
      : # do not fake-install videoads; dummy ipk logs IPK Extraction Failure
    fi
  fi
  echo "[+] NativeFrame screensaver reverted to stock" >&2
}

apply_videoplane() {
  rm -rf "$VP_STAGE"
  mkdir -p "$VP_STAGE"
  cp -f "$SCRIPT_DIR/appinfo-vp.json" "$VP_STAGE/appinfo.json"
  cp -f "$SCRIPT_DIR/nativeframe-vp" "$SCRIPT_DIR/libturbojpeg.so.0" "$SCRIPT_DIR/config.json" "$VP_STAGE/"
  chmod +x "$VP_STAGE/nativeframe-vp"
  mount --bind "$VP_STAGE" "$APP_DIR"
  install_vp_ls2

  if systemctl is-active -q sam.service 2>/dev/null; then
    if ! sam_reread "$APP_ID" '"type": *"native"'; then
      release_block "$APP_ID" 3 || true
      umount -l "$APP_DIR" || true
      rm -rf "$VP_STAGE"
      remove_vp_ls2
      echo "[-] SAM did not pick up NativeFrame videoplane screensaver; falling back to photorenderer" >&2
      return 1
    fi
  fi

  if [ -d "$VA_DIR" ] && [ -f "$VA_DIR/appinfo.json" ]; then
    if findmnt "$VA_DIR" >/dev/null 2>&1; then
      umount -l "$VA_DIR" || true
    fi
    rm -rf "$VA_STAGE"
    mkdir -p "$VA_STAGE"
    cp -f "$SCRIPT_DIR/nativeframe-vp" "$SCRIPT_DIR/libturbojpeg.so.0" "$SCRIPT_DIR/config.json" "$VA_STAGE/"
    chmod +x "$VA_STAGE/nativeframe-vp"
    sed 's/"com.webos.app.screensaver"/"com.webos.app.videoads"/' "$SCRIPT_DIR/appinfo-vp.json" > "$VA_STAGE/appinfo.json"
    # Leave LG videoads unmounted. It is the ad-insertion container, not the idle screensaver.
    if systemctl is-active -q sam.service 2>/dev/null; then
      : # do not fake-install videoads; dummy ipk logs IPK Extraction Failure
    fi
  fi
  echo "[+] NativeFrame screensaver applied (renderer: videoplane)" >&2
  return 0
}

apply_photorenderer() {
  remove_vp_ls2
  mount --bind "$SCRIPT_DIR" "$APP_DIR"

  if systemctl is-active -q sam.service 2>/dev/null; then
    if ! sam_reread "$APP_ID" '"type": *"web"'; then
      release_block "$APP_ID" 3 || true
      umount -l "$APP_DIR" || true
      echo "[-] SAM did not pick up NativeFrame web screensaver" >&2
      exit 1
    fi
  fi

  if [ -d "$VA_DIR" ] && [ -f "$VA_DIR/appinfo.json" ]; then
    if findmnt "$VA_DIR" >/dev/null 2>&1; then
      umount -l "$VA_DIR" || true
    fi
    rm -rf "$VA_STAGE"
    mkdir -p "$VA_STAGE"
    cp -f "$SCRIPT_DIR/screensaver.html" "$SCRIPT_DIR/scaling.js" "$SCRIPT_DIR/screensaver.js" "$SCRIPT_DIR/config.json" "$VA_STAGE/"
    sed 's/"com.webos.app.screensaver"/"com.webos.app.videoads"/' "$SCRIPT_DIR/appinfo.json" > "$VA_STAGE/appinfo.json"
    # Leave LG videoads unmounted. It is the ad-insertion container, not the idle screensaver.
    if systemctl is-active -q sam.service 2>/dev/null; then
      : # do not fake-install videoads; dummy ipk logs IPK Extraction Failure
    fi
  fi
  echo "[+] NativeFrame screensaver applied (renderer: photorenderer)" >&2
}

do_apply() {
  sync_config
  sam_call closeByAppId "{\"id\":\"$APP_ID\"}" . || true
  sam_call closeByAppId "{\"id\":\"$VA_ID\"}" . || true

  if findmnt "$APP_DIR" >/dev/null 2>&1; then
    umount -l "$APP_DIR" || true
  fi

  renderer="$(config_renderer)"
  if [ "$renderer" = "videoplane" ] && [ -x "$SCRIPT_DIR/nativeframe-vp" ] && [ -f "$SCRIPT_DIR/appinfo-vp.json" ] && [ -e /dev/vo ] && [ -e /dev/hma ]; then
    if apply_videoplane; then
      return 0
    fi
  fi
  apply_photorenderer
}

mkdir "$LOCK" 2>/dev/null || { echo "[-] Already running" >&2; exit 1; }
trap 'rmdir "$LOCK" 2>/dev/null || true' EXIT

ACTION="apply"
[ "$#" -ge 1 ] && ACTION="$1"
case "$ACTION" in
  revert) do_revert ;;
  apply) do_apply ;;
  *) echo "Usage: $0 [apply|revert]" >&2; exit 2 ;;
esac
