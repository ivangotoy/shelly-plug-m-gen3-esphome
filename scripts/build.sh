#!/usr/bin/env bash
# Build the firmware: compiles work/plugm-full.yaml with ESPHome in Docker and packs it with free-shelly-ota.
# Usage: scripts/build.sh [tag]
# The package lands in free-shelly-ota's out/ folder. It contains your secrets in plain text: do not share it.
set -eu
R="$(cd "$(dirname "$0")/.." && pwd)"
TOOL="${SHELLY_OTA_TOOL:-$R/../free-shelly-ota/ota.py}"
IMG="${ESPHOME_IMAGE:-ghcr.io/esphome/esphome:2026.12.0}"
TAG="${1:-$(date +%Y%m%d-%H%M%S)}"
cd "$R"
test -s work/secrets.yaml || { echo "work/secrets.yaml is missing (see work/secrets.yaml.example)"; exit 1; }
test -f "$TOOL" || { echo "free-shelly-ota not found at $TOOL (set SHELLY_OTA_TOOL)"; exit 1; }
python3 "$TOOL" build PlugMG3 --compile work/plugm-full.yaml --tag "$TAG" --image "$IMG"
