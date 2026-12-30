#!/bin/sh
# NativeFrame screensaver hook (webOS 6 & webOS 25/26)
# Usage: apply.sh [apply|revert]
set -u

SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$(readlink -f -- "$0" 2>/dev/null || echo "$0")")" && pwd)"
APP_ID="com.webos.app.screensaver"
APP_DIR="/usr/palm/applications/$APP_ID"
VA_ID="com.webos.app.videoads"
VA_DIR="/usr/palm/applications/$VA_ID"
VA_STAGE="/tmp/nativeframe-videoads"
PERSIST_DIR="/var/lib/webosbrew/nativeframe"
PERSIST_CFG="$PERSIST_DIR/config.json"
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

do_revert() {
  sam_call closeByAppId "{\"id\":\"$APP_ID\"}" . || true
  sam_call closeByAppId "{\"id\":\"$VA_ID\"}" . || true
  if findmnt "$APP_DIR" >/dev/null 2>&1; then
    umount -l "$APP_DIR" || true
  fi
  if findmnt "$VA_DIR" >/dev/null 2>&1; then
    umount -l "$VA_DIR" || true
  fi
  rm -rf "$VA_STAGE"
  if systemctl is-active -q sam.service 2>/dev/null; then
    release_block "$APP_ID" 3 || true
    stock_type="$(sed -n 's/.*"type" *: *"\([^"]*\)".*/\1/p' "$APP_DIR/appinfo.json" 2>/dev/null | head -n 1)"
    if [ -n "$stock_type" ]; then
      request_reload "$APP_ID"
      sam_reports "$APP_ID" "\"type\": *\"$stock_type\"" || true
    fi
    if [ -d "$VA_DIR" ]; then
      request_reload "$VA_ID"
    fi
  fi
  echo "[+] NativeFrame screensaver reverted to stock" >&2
}

do_apply() {
  sync_config
  sam_call closeByAppId "{\"id\":\"$APP_ID\"}" . || true

  if findmnt "$APP_DIR" >/dev/null 2>&1; then
    umount -l "$APP_DIR" || true
  fi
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
    mount --bind "$VA_STAGE" "$VA_DIR"
    if systemctl is-active -q sam.service 2>/dev/null; then
      request_reload "$VA_ID"
    fi
  fi

  echo "[+] NativeFrame screensaver applied" >&2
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
