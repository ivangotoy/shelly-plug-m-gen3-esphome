#!/usr/bin/env bash
# Run scripts/provision.py for one unit (UNIT, work/units/$UNIT.yaml) through an SSH tunnel to the plug's API port,
# by hand only (never automatic). Options are passed on: --enroll (first key, within 5 min after one button
# press on the plug with the relay off), --clear-key (relay off), --repair-credentials (relay off, alone), --force,
# --no-apply.
# Usage: scripts/provision.sh [--enroll | --clear-key | --repair-credentials] [--force] [--no-apply]
set -eu
for a in "$@"; do
  case "$a" in --enroll|--clear-key|--repair-credentials|--force|--no-apply) ;; *) echo "unknown argument: $a"; exit 2 ;; esac
done
. "$(dirname "$0")/common.sh"
python3 -I scripts/unitfile.py check "$UF" || exit 1
lock_run
trap tunnel_close EXIT
tunnel_open -L "127.0.0.1:16053:$PLUG:6053"
docker run --rm --network host -v "$R:/config:ro" -v free-shelly-esphome-cache:/cache --user "$(id -u):$(id -g)" \
  -e HOME=/cache/home --entrypoint python3 \
  "$IMG" /config/scripts/provision.py --unit "/config/$UF" --host 127.0.0.1 --port 16053 "$@"
