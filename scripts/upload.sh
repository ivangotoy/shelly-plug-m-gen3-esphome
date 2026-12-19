#!/usr/bin/env bash
# Upload the frozen app image to one unit over ESPHome's OTA port 3232, through an SSH tunnel to the jump host.
# Unit file: work/units/$UNIT.yaml (UNIT defaults to plugmg3).
# Every scripted transfer (also --recovery) sends only an image that releases the relay pin hold at boot
# (plugcheck.py holdsafe; an older image would keep a held relay on with no cut-off), whatever the relay reads: the
# relay can close between the read and the OTA admission. Preflight, read only (any doubt refuses): "Unit ID" is
# $UNIT. The relay may be on: the plug holds it on through the restart after the upload. The relay counts as on when
# the switch or the relay field of /state.json is not a clean false. The plug checks again before it
# takes the upload (nothing pending, the unit key). --recovery skips the web preflight: safe mode only (relay off).
# The upload is encrypted with the unit key (api_key, given to esphome as ESPHOME_OTA_KEY in the environment).
# Result: transfer not_started, started_unknown or committed (out/receipt.json and, in CI, the step outputs
# "transfer" and "committed"); right after the lock the receipt is reset to not_started, so a run that stops early
# leaves nothing verify.sh accepts. No provisioning here (scripts/provision.sh).
# Usage: scripts/upload.sh [--file PATH] [--recovery]
# The run lock (common.sh) is taken before the image is read; without --file, out/image.txt of the build must match.
#   --file PATH   upload that app image (inside the repo) instead of out/firmware.ota.bin
#   --recovery    only with --file, by hand: the plug's web server does not answer (safe mode): no web preflight; the
#                 image still needs the relay pin hold and the plug the unit key. Never used automatically.
set -eu
FILE=""
RECOVERY=0
while [ "$#" -gt 0 ]; do
  case "$1" in
    --file) [ "$#" -ge 2 ] || { echo "--file needs a path"; exit 2; }; FILE="$2"; shift 2 ;;
    --recovery) RECOVERY=1; shift ;;
    *) echo "unknown argument: $1 (usage: scripts/upload.sh [--file PATH] [--recovery])"; exit 2 ;;
  esac
done
[ "$RECOVERY" = 0 ] || [ -n "$FILE" ] || { echo "--recovery needs --file"; exit 2; }
. "$(dirname "$0")/common.sh"
lock_run  # before the image is read: build.sh replaces out/ under the same lock
mkdir -p "$OUT"
receipt transfer=not_started pre_slot=unknown phase=start  # a run that stops early leaves no committed receipt behind
IMGF="${FILE:-out/firmware.ota.bin}"
# One in-tree relative name for the checks and the container (the repository is /config there), also for an absolute --file.
resolved="$(realpath -m -- "$IMGF")"
case "$resolved" in
  "$R"/*) IMGF="${resolved#"$R"/}" ;;
  *) echo "$IMGF is not inside the repo"; exit 2 ;;
esac
test -s "$IMGF" || { echo "$IMGF is missing or empty (scripts/build.sh)"; exit 1; }
info="$(python3 -I scripts/plugcheck.py image "$IMGF")" || { echo "FAIL: $info"; exit 1; }
read -r sha size elf <<< "$info"
if [ -z "$FILE" ] && [ ! -s "$OUT/image.txt" ]; then
  echo "FAIL: missing out/image.txt (scripts/build.sh)"; exit 1
fi
if [ -z "$FILE" ] && [ "$(cat "$OUT/image.txt")" != "$sha $size $elf" ]; then
  echo "FAIL: out/firmware.ota.bin changed since the build"; exit 1
fi
KEY="$(uget api_key)" || exit 1
uget name >/dev/null || exit 1
S="$(mktemp -d)"
trap 'tunnel_close; rm -rf "$S"' EXIT
ucurl > "$S/auth" || exit 1
outp() { [ -n "${GITHUB_OUTPUT:-}" ] && printf '%s=%s\n' "$1" "$2" >> "$GITHUB_OUTPUT"; return 0; }
outp transfer not_started
outp committed false
receipt unit="$UNIT" upload_sha256="$sha" upload_elf="$elf" transfer=not_started phase=preflight pre_slot=unknown
hs="$(python3 -I scripts/plugcheck.py holdsafe "$IMGF")" || { echo "refused: $hs"; receipt phase=refused why=hold; exit 1; }

tunnel_open -L "127.0.0.1:3232:$PLUG:3232" -L "127.0.0.1:18080:$PLUG:80"
# The curl status goes to $S/rc: a failed request must reach the refusal text below, not end the script silently.
# The body file is emptied first (no answer of an earlier request is read again); a nonzero curl status with an HTTP
# code (e.g. a 200 cut off by the timeout, curl 28) prints "failed".
get() {
  local code
  rc=0
  : > "$S/r.json"
  code="$(curl -sS -m 10 --digest -K "$S/auth" -o "$S/r.json" -w '%{http_code}' "http://127.0.0.1:18080$1" 2>/dev/null)" || rc=$?
  echo "$rc" > "$S/rc"
  if [ "$rc" -ne 0 ] && [ "$code" != 000 ]; then code=failed; fi
  printf '%s' "$code"
}
if [ "$RECOVERY" = 0 ]; then
  [ "$(get '/text_sensor/Unit%20ID')" = 200 ] && [ "$(python3 -I scripts/plugcheck.py field "$S/r.json" state)" = "$UNIT" ] ||
    { echo "refused: the plug at $PLUG does not answer as $UNIT"; receipt phase=refused why=identity; exit 1; }
  [ "$(get '/switch/Relay')" = 200 ] && relay="$(python3 -I scripts/plugcheck.py field "$S/r.json" value)" ||
    { echo "refused: the relay state is unknown"; receipt phase=refused why=relay; exit 1; }
  # The partition table before writing (an older image's text has no type columns), the MAC of the unit file and the
  # running slot when the plug has /state.json (newer images).
  [ "$(get '/text_sensor/Partition%20layout')" = 200 ] && lay="$(python3 -I scripts/plugcheck.py field "$S/r.json" state)" &&
    l="$(python3 -I scripts/plugcheck.py layout work/PlugMG3-stock-2.2.0.csv "$lay" legacy)" ||
    { echo "refused: partition layout differs or unknown: ${l:-no answer}"; receipt phase=refused why=layout; exit 1; }
  MAC="$(uget mac)" || exit 1
  sc="$(get /state.json)"
  if [ "$sc" = 200 ]; then
    pre="$(python3 -I scripts/plugcheck.py pre "$S/r.json" "$UNIT" "$MAC")" ||
      { echo "refused: $pre"; receipt phase=refused why=state; exit 1; }
    read -r slot srelay <<< "$pre"
    [ "$srelay" = false ] || relay=true
    receipt pre_slot="$slot"
  elif [[ "$lay" != *:* ]] && { [ "$sc" = 404 ] || { [ "$sc" = 000 ] && [ "$(cat "$S/rc")" = 52 ]; }; }; then
    # only an older image (its layout text has no type columns): it closes the connection on an unknown path
    # (curl 52, empty reply) instead of answering 404; a typed layout without /state.json refuses
    echo "preflight: no /state.json (an older image shows no MAC): MAC and slot are checked after the update"
    receipt pre_slot=legacy
  else
    echo "refused: /state.json answers HTTP $sc (curl status $(cat "$S/rc"))"; receipt phase=refused why=state; exit 1
  fi
  # The relay counts as on when any reading (the switch, the relay field of /state.json) is not a clean false.
  echo "preflight: $UNIT, relay $([ "$relay" = false ] && echo off || echo on), layout ($l)"
  receipt phase=transfer
else
  echo "recovery upload of $IMGF without the web preflight (the plug's OTA gate still needs the unit key)"
  receipt phase=transfer recovery=yes
fi

[ "${PLUG_LOCK_HELD:-0}" = 1 ] || lease_set
set +e
ESPHOME_OTA_KEY="$KEY" docker run --rm --network host -v "$R:/config:ro" -v free-shelly-esphome-cache:/cache \
  --user "$(id -u):$(id -g)" -e ESPHOME_OTA_KEY -e ESPHOME_DATA_DIR=/cache/data -e ESPHOME_ESP_IDF_PREFIX=/cache/idf \
  -e HOME=/cache/home "$IMG" upload /config/work/plugm-full.yaml --device 127.0.0.1 --file "/config/$IMGF" 2>&1 |
  tee "$S/upload.log"
rc=${PIPESTATUS[0]}
set -e
if [ "$rc" = 0 ] && grep -q 'OTA successful' "$S/upload.log" && ! grep -q 'end acknowledgement not delivered' "$S/upload.log"; then
  t=committed
elif grep -q 'Handshake complete' "$S/upload.log"; then
  t=started_unknown
else
  t=not_started
fi
outp transfer "$t"
[ "$t" = committed ] && outp committed true
[ "$t" != not_started ] || [ "${PLUG_LOCK_HELD:-0}" = 1 ] || lease_drop
receipt transfer="$t" phase=transferred
echo "transfer: $t"
[ "$t" = committed ]
