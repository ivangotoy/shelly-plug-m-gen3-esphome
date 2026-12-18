# Shared by build.sh, upload.sh, verify.sh and provision.sh (sourced, not run). one strict unit reader, one
# lock for the shared ports, cache and out/, an SSH tunnel owned through its own control socket (no process scan).
R="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
IMG="${ESPHOME_IMAGE:-ghcr.io/esphome/esphome:2026.12.1}"
PLUG="${PLUG_IP:-}"
JUMP="${PLUG_JUMP:-}"
UNIT="${UNIT:-plugmg3}"
UF="work/units/$UNIT.yaml"
OUT="$R/out"
cd "$R"

# Values of the unit file, checked first (scripts/unitfile.py). Secrets go through stdout into variables or files,
# never into argv.
uget() { python3 -I "$R/scripts/unitfile.py" get "$UF" "$1"; }
ucurl() { python3 -I "$R/scripts/unitfile.py" curl "$UF"; }

# One run at a time on this host: the forwarded ports, the build cache and out/ are shared. Held until exit.
# Between a transfer and its verification (two separate steps) a lease keeps other runs out: upload.sh sets it with
# a token in out/lease.token, verify.sh of the same out/ continues under it and ends it; it expires after 15 min.
LEASE="${LOCK_DIR:-$HOME/.cache}/shelly-plug-ota.lease"
lease_mine() { [ -s "$LEASE" ] && [ -s "$OUT/lease.token" ] && [ "$(cut -d' ' -f1 "$LEASE")" = "$(cat "$OUT/lease.token")" ]; }
lock_run() {
  [ "${PLUG_LOCK_HELD:-0}" = 1 ] && return 0  # set by verify.sh for its one recovery upload (it holds the lock)
  local d="${LOCK_DIR:-$HOME/.cache}" exp
  mkdir -p "$d"
  exec 9>"$d/shelly-plug-ota.lock"
  flock -w "${LOCK_WAIT:-600}" 9 || { echo "FAIL: another plug run holds $d/shelly-plug-ota.lock"; exit 1; }
  if [ -s "$LEASE" ] && ! lease_mine; then
    exp="$(cut -d' ' -f2 "$LEASE")"
    case "$exp" in ''|*[!0-9]*) exp=0 ;; esac
    [ "$(date +%s)" -ge "$exp" ] ||
      { echo "FAIL: an upload of another run waits for its verification (lease until $(date -d "@$exp" +%T))"; exit 1; }
  fi
}
lease_set() {
  mkdir -p "$OUT"
  od -An -N16 -tx1 /dev/urandom | tr -d ' \n' > "$OUT/lease.token"
  printf '%s %s\n' "$(cat "$OUT/lease.token")" "$(( $(date +%s) + 900 ))" > "$LEASE"
}
lease_drop() {
  if lease_mine; then rm -f "$LEASE"; fi
  rm -f "$OUT/lease.token"
}

# SSH tunnel through the jump host: ready when ssh returns (-f after the forwards are up, ExitOnForwardFailure), closed
# through its own control socket. A port in use or an unknown host key fails here.
CTL=""
tunnel_open() {
  local d
  [ -n "$PLUG" ] && [ -n "$JUMP" ] ||
    { echo "FAIL: set PLUG_IP (the plug's address) and PLUG_JUMP (an SSH host that reaches it, e.g. localhost)"; exit 1; }
  d="$(mktemp -d)"
  CTL="$d/ctl"
  ssh -o BatchMode=yes -o StrictHostKeyChecking=yes -o ExitOnForwardFailure=yes -o ConnectTimeout=10 \
    -o ControlMaster=yes -o ControlPath="$CTL" -o ControlPersist=no -f -N "$@" "$JUMP" </dev/null ||
    { echo "FAIL: SSH tunnel through $JUMP not up (port in use, host key or network)"; exit 1; }
}
tunnel_close() {
  if [ -n "$CTL" ]; then
    ssh -o ControlPath="$CTL" -O exit "$JUMP" >/dev/null 2>&1 || true
    rm -rf "$(dirname "$CTL")"
    CTL=""
  fi
}

# Receipt of this run: out/receipt.json, no credentials.
receipt() { python3 -I "$R/scripts/plugcheck.py" receipt "${RECEIPT_FILE:-$OUT/receipt.json}" "$@"; }
