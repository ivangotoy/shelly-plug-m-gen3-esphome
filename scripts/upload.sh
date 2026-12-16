#!/usr/bin/env bash
# Update a plug that already runs this firmware, over ESPHome's OTA port 3232.
# Usage: PLUG_IP=<plug address> scripts/upload.sh
# Optional PLUG_JUMP=<ssh host>: reach the plug through an SSH tunnel over that host.
set -eu
R="$(cd "$(dirname "$0")/.." && pwd)"
IMG="${ESPHOME_IMAGE:-ghcr.io/esphome/esphome:2026.12.0}"
PLUG="${PLUG_IP:?set PLUG_IP to the plug address}"
JUMP="${PLUG_JUMP:-}"
cd "$R"
DEV="$PLUG"
if [ -n "$JUMP" ]; then
  close_tunnel() {
    local p
    for p in $(pgrep -x ssh); do
      if tr '\0' ' ' < "/proc/$p/cmdline" | grep -q -- '-L 127.0.0.1:3232:'; then
        kill "$p" || true
      fi
    done
  }
  trap close_tunnel EXIT
  close_tunnel
  sleep 1
  ssh -o ControlMaster=no -o ControlPath=none -o ExitOnForwardFailure=yes -f -N -L "127.0.0.1:3232:$PLUG:3232" "$JUMP"
  sleep 1
  ss -ltn | grep -q '127.0.0.1:3232' || { echo "tunnel to $PLUG through $JUMP is not up"; exit 1; }
  DEV=127.0.0.1
fi
docker run --rm --network host -v "$R:/config" -v free-shelly-esphome-cache:/cache --user "$(id -u):$(id -g)" \
  -e ESPHOME_DATA_DIR=/cache/data -e ESPHOME_ESP_IDF_PREFIX=/cache/idf -e HOME=/cache/home \
  "$IMG" upload /config/work/plugm-full.yaml --device "$DEV"
