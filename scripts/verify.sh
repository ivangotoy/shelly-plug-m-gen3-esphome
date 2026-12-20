#!/usr/bin/env bash
# Verification after a committed upload, with one monotonic 7 min deadline.
# First the upload receipt (out/receipt.json), before the plug is asked: unit $UNIT, the sha256 and ELF of
# out/firmware.ota.bin, transfer committed or started_unknown (lost end acknowledgement: read only, no rollback whatever
# ROLLBACK says), preflight slot app_0 or app_1, or legacy (an older image, no /state.json: no slot comparison); else
# fail (a --recovery upload has no slot proof). Then, in this order: "Unit ID" is $UNIT (else fail, no rollback); /state.json of the new image: same unit, the
# full ELF digest of out/firmware.ota.bin (frozen by build.sh, its bytes checked again here), commissioned (the relay
# may be on: it is held on through the upload restart), self-check state 2; /metrics with the unit login complete
# (end marker, required samples valid) and 401 without it; a second /state.json 2 s later with the same boot and a
# higher uptime (no restart in between); "Partition layout" equals work/PlugMG3-stock-2.2.0.csv (label, offset, size,
# type, subtype, flags), checked right after the identity, before any recovery upload; /state.json also gives the MAC
# (checked when the unit file has one) and the running slot (must differ from the slot the preflight saw). A curl
# error after an HTTP code (e.g. a 200 cut off by the timeout) counts as no answer.
# Pass: the image becomes the unit's last verified one: a new generation directory with last-good.bin and
# last-good.json, selected by one atomic rename of the link $LAST_GOOD_DIR/$UNIT/current; the receipt is kept next to
# it. Fail: no rollback on wrong identity, telemetry, timeout,
# layout or any doubt. Only a positively identified new image whose self-check failed (state 3) gets one upload of
# the last verified image of this unit, under the same gates (upload.sh), followed by its own check (its full ELF in a
# slot other than the one its own preflight saw, else unverified); the run still fails.
# Usage: scripts/verify.sh   (UNIT, PLUG_IP, PLUG_JUMP, ESPHOME_IMAGE, LAST_GOOD_DIR; ROLLBACK=0 for a read-only
# check after an uncertain transfer)
set -eu
[ "$#" -eq 0 ] || { echo "usage: scripts/verify.sh"; exit 2; }
. "$(dirname "$0")/common.sh"
lock_run  # before the image is read: build.sh replaces out/ under the same lock
KEEP="${LAST_GOOD_DIR:-$HOME/shelly-plug-firmware}/$UNIT"
ROLLBACK="${ROLLBACK:-1}"
test -s "$OUT/firmware.ota.bin" && test -s "$OUT/image.txt" || { echo "FAIL: no frozen image in out/ (scripts/build.sh)"; exit 1; }
info="$(python3 -I scripts/plugcheck.py image "$OUT/firmware.ota.bin")" || { echo "FAIL: $info"; exit 1; }
[ "$info" = "$(cat "$OUT/image.txt")" ] || { echo "FAIL: out/firmware.ota.bin changed since the build"; exit 1; }
read -r sha size elf <<< "$info"
echo "image: $size bytes, sha256 $sha, elf $elf"
uget name >/dev/null || exit 1
S="$(mktemp -d)"
trap 'tunnel_close; rm -rf "$S"; lease_drop' EXIT
ucurl > "$S/auth" || exit 1
CHK() { python3 -I "$R/scripts/plugcheck.py" "$@"; }
MAC="$(uget mac)" || exit 1
# The receipt of the upload this run checks, before anything is asked of the plug or written to the receipt.
rfile="$OUT/receipt.json"
t="$(CHK field "$rfile" transfer)" || t=""
if [ "$t" = not_started ]; then
  echo "FAIL: no transfer recorded in the receipt (transfer $t)"
  exit 1
fi
for kv in "unit=$UNIT" "upload_sha256=$sha" "upload_elf=$elf"; do
  v="$(CHK field "$rfile" "${kv%%=*}")" || v=""
  [ "$v" = "${kv#*=}" ] || { echo "FAIL: missing or mismatched upload receipt (${kv%%=*})"; exit 1; }
done
case "$t" in
  committed) ;;
  started_unknown) ROLLBACK=0 ;;  # the end acknowledgement was lost: read only, never a rollback
  *) echo "FAIL: no transfer recorded in the receipt (transfer ${t:-missing})"; exit 1 ;;
esac
PRE_SLOT="$(CHK field "$rfile" pre_slot)" || PRE_SLOT=""
case "$PRE_SLOT" in
  app_0|app_1) ;;
  legacy) PRE_SLOT="" ;;  # an older image has no /state.json: no slot to compare
  *) echo "FAIL: unknown preflight slot '$PRE_SLOT' (the upload saw no running slot)"; exit 1 ;;
esac
receipt phase=verify  # before the network: a failed tunnel leaves no result of an earlier run as current
tunnel_open -L "127.0.0.1:18081:$PLUG:80"
get() { curl -sS -m 5 --digest -K "$S/auth" -o "$S/r" -w '%{http_code}' "http://127.0.0.1:18081$1" 2>/dev/null || printf failed; }
end=$((SECONDS + 420))

# Poll /state.json until state 2 or 3, or the deadline. Sets upd boot uptime slot of the last good read.
poll_state() {  # want_elf not_slot
  local i st
  why="no answer from the plug"
  for i in $(seq 1 84); do
    [ "$SECONDS" -lt "$end" ] || { why="deadline: $why"; return 1; }
    if [ "$(get /state.json)" = 200 ] && st="$(CHK state "$S/r" "$UNIT" "$1" "$MAC" "$2")"; then
      read -r upd boot uptime slot <<< "$st"
      case "$upd" in
        2|3) return 0 ;;
        *) why="self-check not finished (state $upd)" ;;
      esac
    else
      why="${st:-no /state.json}"
    fi
    sleep 5
  done
  return 1
}

fail() {
  echo "FAIL: $1"
  receipt phase=failed why="$1"
  exit 1
}

# 1. Identity first.
uid=""
for i in $(seq 1 84); do
  [ "$SECONDS" -lt "$end" ] || break
  if [ "$(get '/text_sensor/Unit%20ID')" = 200 ]; then uid="$(CHK field "$S/r" state || true)"; break; fi
  sleep 5
done
[ "$uid" = "$UNIT" ] || fail "Unit ID is '${uid:-no answer}', not $UNIT (no rollback)"

# 1b. Partition layout, before anything is written again.
[ "$(get '/text_sensor/Partition%20layout')" = 200 ] && lay="$(CHK field "$S/r" state)" || fail "no Partition layout (no rollback)"
l="$(CHK layout work/PlugMG3-stock-2.2.0.csv "$lay")" || fail "$l (no rollback: another image does not change the table)"
echo "partition layout as in work/PlugMG3-stock-2.2.0.csv ($l)"

# 2. The new image and its self-check.
upd=""
if ! poll_state "$elf" "$PRE_SLOT"; then fail "$why (no rollback)"; fi
if [ "$upd" = 3 ]; then
  echo "self-check of the new image failed"
  receipt verify=self_check_failed
  if [ "$ROLLBACK" != 1 ]; then fail "self-check failed (ROLLBACK=0: no rollback)"; fi
  # The generation the link selects, or the files of the older layout (bin with json or with its 16-digit elf).
  G="$KEEP"
  [ -L "$KEEP/current" ] && G="$KEEP/current"
  test -s "$G/last-good.bin" || fail "self-check failed; no verified image kept for $UNIT (recover by hand)"
  lg="$(CHK image "$G/last-good.bin")" || fail "self-check failed; kept image unreadable: $lg"
  read -r lsha lsize lelf <<< "$lg"
  if [ -s "$G/last-good.json" ]; then
    [ "$(CHK field "$G/last-good.json" sha256)" = "$lsha" ] || fail "self-check failed; kept image does not match its record (no rollback)"
  else
    [ "$(cut -c1-16 "$KEEP/last-good.elf" 2>/dev/null)" = "${lelf:0:16}" ] || fail "self-check failed; kept image has no record (no rollback)"
  fi
  echo "uploading the last verified image of $UNIT (elf $lelf) under the same gates"
  install -m 0600 "$G/last-good.bin" "$OUT/last-good.bin"
  tunnel_close
  rm -f "$OUT/recovery-receipt.json"
  PLUG_LOCK_HELD=1 RECEIPT_FILE="$OUT/recovery-receipt.json" bash scripts/upload.sh --file out/last-good.bin ||
    fail "self-check failed; the recovery upload did not commit"
  receipt recovery=unverified  # the transfer committed: recorded before the tunnel, which can still fail
  tunnel_open -L "127.0.0.1:18081:$PLUG:80"
  end=$((SECONDS + 420))
  # The full ELF of the kept image, in a slot other than the one the recovery upload's own preflight saw.
  rslot="$(CHK field "$OUT/recovery-receipt.json" pre_slot)" || rslot=""
  case "$rslot" in
    app_0|app_1) ;;
    *) fail "self-check of the new image failed; the recovery preflight did not identify the running app slot" ;;
  esac
  if poll_state "$lelf" "$rslot" && [ "$upd" = 2 ]; then
    receipt recovery=verified
    fail "self-check of the new image failed; the last verified image runs again and passed its self-check"
  fi
  fail "self-check of the new image failed; the recovery image is not confirmed ($why)"
fi
first_boot="$boot"
first_up="$uptime"
echo "plug $UNIT runs elf $elf, self-check passed (boot $boot)"

# 3. Metrics with and without the login.
[ "$(curl -sS -m 10 --digest -K "$S/auth" -o "$S/m" -w '%{http_code}' http://127.0.0.1:18081/metrics 2>/dev/null || printf failed)" = 200 ] ||
  fail "/metrics with the unit login does not return 200 (no rollback)"
m="$(CHK metrics "$S/m")" || fail "$m (no rollback)"
code="$(curl -s -m 5 -o /dev/null -w '%{http_code}' http://127.0.0.1:18081/metrics || printf failed)"
[ "$code" = 401 ] || fail "/metrics without credentials gives HTTP $code, not 401 (no rollback)"

# 4. Second sample, 2 s later (two quick reads can share one second of uptime): same boot, later uptime.
sleep 2
[ "$(get /state.json)" = 200 ] && st="$(CHK state "$S/r" "$UNIT" "$elf" "$MAC" "$PRE_SLOT")" || fail "second state read failed (no rollback)"
read -r upd boot uptime slot <<< "$st"
[ "$upd" = 2 ] && [ "$boot" = "$first_boot" ] && [ "$uptime" -gt "$first_up" ] ||
  fail "the plug restarted or changed during the check (boot $first_boot -> $boot, state $upd; no rollback)"

# 5. Promote: a new generation directory with the image and its record, then one atomic rename of the link
# "current" selects it. Older generations are removed after the switch; the files of the older layout stay
# until then as the fallback.
mkdir -p "$KEEP/receipts" "$KEEP/gen"
g="$(date -u +%Y%m%dT%H%M%SZ)-${sha:0:12}"
mkdir "$KEEP/gen/$g"
install -m 0600 "$OUT/firmware.ota.bin" "$KEEP/gen/$g/last-good.bin"
printf '{"sha256": "%s", "bytes": %s, "elf": "%s", "boot": "%s", "slot": "%s"}\n' "$sha" "$size" "$elf" "$boot" "$slot" > "$KEEP/gen/$g/last-good.json"
sync -f "$KEEP/gen/$g/last-good.json" 2>/dev/null || sync
ln -sfn "gen/$g" "$KEEP/current.new"
mv -T "$KEEP/current.new" "$KEEP/current"
for d in "$KEEP"/gen/*; do [ "$d" = "$KEEP/gen/$g" ] || rm -rf "$d"; done
receipt phase=promoted verify=passed boot="$boot" slot="$slot"
cp "$OUT/receipt.json" "$KEEP/receipts/$g.json"
echo "kept as the last verified image: $KEEP/current/last-good.bin"
