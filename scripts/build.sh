#!/usr/bin/env bash
# Build the ESPHome app image (one image for every unit) and freeze it: the bytes are copied out
# of the build cache at once into out/firmware.ota.bin, and out/image.txt records "sha256 size elf". upload.sh and
# verify.sh use exactly these bytes. Only the app image: no package, bootloader or partition table. Between the
# compile and the copy, tests/generated_gate.py checks the upload gate in the generated source and
# tests/stack_report.py prints the stack frames of the web handlers and the largest ones; a web server task frame
# larger than its stack minus 1500 B, or an SSH console frame over 1536 B or dynamic, stops here, like a failed gate.
# Needs work/secrets.yaml (fleet values) only; no unit file, no jump host. Usage: scripts/build.sh
set -eu
[ "$#" -eq 0 ] || { echo "usage: scripts/build.sh"; exit 2; }
. "$(dirname "$0")/common.sh"
test -s work/secrets.yaml && grep -q '^[a-z_]*:' work/secrets.yaml || { echo "work/secrets.yaml is missing or empty (see work/secrets.yaml.example)"; exit 1; }
lock_run
mkdir -p "$OUT"
rm -f "$OUT/firmware.ota.bin" "$OUT/image.txt"
docker run --rm -v "$R/work:/config" -v free-shelly-esphome-cache:/cache --user "$(id -u):$(id -g)" \
  -e ESPHOME_DATA_DIR=/cache/data -e ESPHOME_ESP_IDF_PREFIX=/cache/idf -e HOME=/cache/home \
  "$IMG" compile /config/plugm-full.yaml
# The upload gate in the source just generated (tests/generated_gate.py): read only, no network, nothing printed but
# the verdict.
docker run --rm --pull never --network none --read-only \
  --user "$(id -u):$(id -g)" --entrypoint python3 \
  -v free-shelly-esphome-cache:/cache:ro -v "$R/tests:/t:ro" \
  "$IMG" -IB /t/generated_gate.py /cache/data/build/plugmg3/src
# Stack frames (components/stack_usage builds the project sources with -fstack-usage): read only, no network, only
# function names, bytes and qualifiers printed.
docker run --rm --pull never --network none --read-only \
  --user "$(id -u):$(id -g)" --entrypoint python3 \
  -v free-shelly-esphome-cache:/cache:ro -v "$R/tests:/t:ro" \
  "$IMG" -IB /t/stack_report.py /cache/data/build/plugmg3/build /cache/data/build/plugmg3/src
docker run --rm -v free-shelly-esphome-cache:/cache -v "$OUT:/out" --user "$(id -u):$(id -g)" --entrypoint cp \
  "$IMG" /cache/data/build/plugmg3/build/firmware.ota.bin /out/firmware.ota.bin
python3 -I scripts/plugcheck.py image "$OUT/firmware.ota.bin" > "$OUT/image.txt"
read -r sha size elf < "$OUT/image.txt"
rm -f "$OUT/receipt.json"
receipt revision="$(git rev-parse HEAD 2>/dev/null || echo unknown)" image_sha256="$sha" image_bytes="$size" \
  elf="$elf" esphome_image="$IMG" phase=built
echo "built out/firmware.ota.bin: $size bytes, sha256 $sha, elf $elf"
