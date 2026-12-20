#!/usr/bin/env bash
# Host tests: test_logic.cpp (work/plug_logic.h and the shared glue includes, with the reproductions against
# tests/old_logic.h and tests/old_overload.h), the further programs (glue_test.py, ops.py, import_cases.py,
# plug-rules-test.yml), ext_glue.py (functions of plug_ext.h outside work/glue, the /state.json formatters of glue/state_json.h), state_scope.py (the real state_json_ compiled in its one scope and executed), landing_test.js (the LAN page), trip_trace.cpp (the readings before a trip), provision_store.cpp (the credential banks), stack_report.py (the build's stack report, against synthetic frames, and the SSH task stack floor of work/components/ssh_console), libssh_patch.py (the libssh pin and the sntrup761.c generated at build time: its CMake under cmake -P), the dashboard queries through promtool (dashboard_check.py) and static checks of work/. One line per test, then "passed N failed M".
# Exit 1 on any failed test, on a nonzero or missing child status, on a summary that does not match the lines, and on
# a missing tool (g++, node, python3 with PyYAML, cmake, promtool or the prom/prometheus:v3.7.3 image).
# Build output goes to a new directory under ${TMPDIR:-out}/plug-tests, removed at the end.
set -u
R="$(cd "$(dirname "$0")/.." && pwd)"
T="$R/tests"
base="${TMPDIR:-$R/out}/plug-tests"
mkdir -p "$base"
S="$(mktemp -d -p "$base")"
trap 'rm -rf "$S"' EXIT
# Test zone: UTC+2, UTC+3 from the last Sunday of March to the last Sunday of October (POSIX rule, no place name).
export TZ=TST-2TDT,M3.5.0/3,M10.5.0/4
export TMPDIR="$S"
cd "$R" || exit 1
passed=0
failed=0

check() {
  local name="$1" rc="$2" detail="${3:-}"
  if [ "$rc" -eq 0 ]; then
    echo "PASS $name"
    passed=$((passed + 1))
  else
    echo "FAIL $name${detail:+: $detail}"
    failed=$((failed + 1))
  fi
}
finish() {
  echo "passed $passed failed $failed"
  [ "$failed" -eq 0 ] && [ "$passed" -gt 0 ]
  exit $?
}

# A child program: its PASS and FAIL lines are counted, its own "passed N failed M" must match them, N > 0, and its
# exit status must be 0 exactly when it reports no failure.
program() {
  local name="$1"
  shift
  local log="$S/$name.log" rc p f sum
  "$@" > "$log" 2>&1
  rc=$?
  grep -E '^(PASS|FAIL|SKIP) ' "$log"
  p=$(grep -c '^PASS ' "$log")
  f=$(grep -c '^FAIL ' "$log")
  sum=$(grep -E '^(passed [0-9]+ )?failed [0-9]+$' "$log" | tail -1)
  case "$sum" in failed*) sum="passed $p $sum" ;; esac
  passed=$((passed + p))
  failed=$((failed + f))
  local why=""
  [ "$rc" -eq 0 ] || why="exit status $rc"
  [ -n "$sum" ] || why="$why no summary"
  [ -z "$sum" ] || [ "$sum" = "passed $p failed $f" ] || why="$why summary '$sum' but lines passed $p failed $f"
  [ "$p" -gt 0 ] || why="$why no test ran"
  [ "$f" -eq 0 ] || [ "$rc" -ne 0 ] || why="$why failures with status 0"
  if [ -n "$why" ]; then
    tail -15 "$log" | grep -vE '^(PASS|FAIL|SKIP) '
  fi
  echo "COUNT $name passed $p failed $f"
  check "program_$name" "$([ -z "$why" ]; echo $?)" "$why"
}

# Tools. A missing tool is a failure, not a skip.
for tool in g++ node python3 cmake; do
  command -v "$tool" > /dev/null 2>&1
  check "tool_$tool" $? "$tool not found"
done
python3 -c 'import yaml' > /dev/null 2>&1
check tool_python3_yaml $? "PyYAML not importable"
if command -v promtool > /dev/null 2>&1; then
  PROMTOOL=(promtool)
elif command -v docker > /dev/null 2>&1 && docker image inspect prom/prometheus:v3.7.3 > /dev/null 2>&1; then
  PROMTOOL=(docker run --rm --pull never --network none --entrypoint promtool -v "$R:/w:ro" -w /w prom/prometheus:v3.7.3)
else
  PROMTOOL=()
fi
check tool_promtool "$([ "${#PROMTOOL[@]}" -gt 0 ]; echo $?)" "no promtool and no local prom/prometheus:v3.7.3 image"
[ "$failed" -eq 0 ] || finish

if ! g++ -std=c++17 -Wall -Wextra -Werror -I "$R/work" -I "$T" -o "$S/test_logic" "$T/test_logic.cpp" \
    2> "$S/test_logic.build.log"; then
  cat "$S/test_logic.build.log"
  check build_test_logic 1
  finish
fi
program test_logic "$S/test_logic"
# A broken unit test binary stops here: the programs below include the same file.
[ "$failed" -eq 0 ] || finish

if g++ -std=c++17 -Wall -Wextra -Werror -I "$R/work" -o "$S/trip_trace" "$T/trip_trace.cpp" 2> "$S/trip_trace.build.log"; then
  program trip_trace "$S/trip_trace"
else
  cat "$S/trip_trace.build.log"
  check build_trip_trace 1
fi
if g++ -std=c++17 -Wall -Wextra -Werror -I "$R/work" -o "$S/provision_store" "$T/provision_store.cpp" \
    2> "$S/provision_store.build.log"; then
  program provision_store "$S/provision_store"
else
  cat "$S/provision_store.build.log"
  check build_provision_store 1
fi
program glue_test python3 "$T/glue_test.py"
program import_cases python3 "$T/import_cases.py"
program ops python3 "$T/ops.py"
program scripts python3 "$T/scripts_test.py"
program adapter python3 "$T/adapter_test.py"
program ota_gate python3 "$T/ota_gate_test.py"
program ext_glue python3 "$T/ext_glue.py"
program state_scope python3 "$T/state_scope.py"
program history_render node "$T/history_render.js"
program landing node "$T/landing_test.js"
program generated_gate python3 "$T/generated_gate.py"
program stack_report python3 "$T/stack_report.py"
program libssh_patch python3 -I "$T/libssh_patch.py"
"${PROMTOOL[@]}" test rules tests/plug-rules-test.yml > "$S/promtool.log" 2>&1
rc=$?
[ "$rc" -eq 0 ] || tail -15 "$S/promtool.log"
check promtool_rules "$rc"
"${PROMTOOL[@]}" test rules tests/plug-rules-units-test.yml > "$S/promtool2.log" 2>&1
rc=$?
[ "$rc" -eq 0 ] || tail -15 "$S/promtool2.log"
check promtool_rules_units "$rc"
python3 "$T/monitoring_check.py" > "$S/monitoring.log" 2>&1
rc=$?
[ "$rc" -eq 0 ] || head -20 "$S/monitoring.log"
check monitoring_selectors "$rc"
# Dashboard queries evaluated by Prometheus itself (promtool, offline): every target returns data while the unit is
# scraped, every current-state target returns nothing while it is not, the closing margin and the net unpriced energy
# have their values, and four broken copies (group_left() on "and", a dropped up gate, either subtraction turned into
# an addition) must fail, so the check cannot pass without evaluating the queries.
DD="$(mktemp -d -p "$S")"
chmod 755 "$DD"
promtool_dd() {
  if [ "${PROMTOOL[0]}" = promtool ]; then
    promtool test rules "$DD/$1"
  else
    docker run --rm --pull never --network none --entrypoint promtool -v "$DD:/d:ro" -w /d prom/prometheus:v3.7.3 \
      test rules "/d/$1"
  fi
}
dash_case() {
  local name="$1" file="$2" expect="$3" pattern="$4"
  shift 4
  local rc out
  if ! python3 "$T/dashboard_check.py" "$DD/$file" "$@" > "$S/$name.gen.log" 2>&1; then
    cat "$S/$name.gen.log"
    check "$name" 1 "generator failed"
    return
  fi
  chmod 644 "$DD/$file"
  out="$(promtool_dd "$file" 2>&1)"
  rc=$?
  if [ "$expect" = pass ]; then
    [ "$rc" -eq 0 ] || printf '%s\n' "$out" | tail -20
    check "$name" "$rc" "$(cat "$S/$name.gen.log")"
  else
    [ "$rc" -ne 0 ] && printf '%s\n' "$out" | grep -q -- "$pattern"
    rc=$?
    [ "$rc" -eq 0 ] || printf '%s\n' "$out" | tail -20
    check "$name" "$rc" "promtool did not fail with: $pattern"
  fi
}
dash_case dashboard_promql dash.yml pass ""
dash_case dashboard_rejects_group_left dash-gl.yml fail 'no grouping allowed for "and" operation' --mutate group_left
dash_case dashboard_rejects_ungated dash-ungated.yml fail 'exp: nil' --mutate ungate
dash_case dashboard_rejects_margin_sign dash-margin.yml fail 'got: {} 4.789E+03' --mutate margin_sign
dash_case dashboard_rejects_net_sign dash-net.yml fail 'got: {} 8E+00' --mutate net_sign
# work/components/prometheus is a changed copy of ESPHome's component. Its upstream files in the build
# image must still be the ones the copy was made from (UPSTREAM.sha256); a new image fails here until the copy is
# compared with the new upstream files and the hashes are renewed.
IMG="${ESPHOME_IMAGE:-ghcr.io/esphome/esphome:2026.12.1}"
if docker image inspect "$IMG" > /dev/null 2>&1; then
  docker run --rm --pull never --network none --entrypoint sh -v "$R/work/components/prometheus:/w:ro" "$IMG" \
    -c 'cd /esphome/esphome/components/prometheus && sha256sum -c /w/UPSTREAM.sha256' > "$S/upstream.log" 2>&1
  rc=$?
else
  echo "no local $IMG" > "$S/upstream.log"
  rc=1
fi
[ "$rc" -eq 0 ] || cat "$S/upstream.log"
check prometheus_upstream_unchanged "$rc"

N="$R/work"

# relay_out (GPIO0) is written in exactly one function: plugext::pin_write() in glue/io.h.
writes_all=$(grep -rnE 'relay_out\)?\.(turn_on|turn_off|toggle|write_state|publish_state)|switch\.(turn_on|turn_off|toggle):[[:space:]]*relay_out' \
  "$N" --include='*.h' --include='*.cpp' --include='*.yaml' --include='*.py' --exclude=secrets.yaml --exclude-dir=.esphome --exclude-dir=units | wc -l)
writes_fn=$(awk '/^inline void pin_write\(/{f=1} f&&/relay_out\)\.(turn_on|turn_off)/{c++} f&&/^}/{f=0} END{print c+0}' "$N"/*.h "$N"/glue/*.h)
fns=$(grep -rcE '^inline void pin_write\(' "$N" --include='*.h' | awk -F: '{s+=$2} END{print s+0}')
check static_relay_out_single_writer $([ "$writes_all" -eq "$writes_fn" ] && [ "$writes_fn" -ge 1 ] && [ "$fns" -eq 1 ]; echo $?) \
  "writes total $writes_all, in pin_write $writes_fn, pin_write definitions $fns"
gpio0=$(grep -cE 'pin:[[:space:]]*GPIO0' "$N/plugm-full.yaml")
check static_gpio0_only_relay_out $([ "$gpio0" -eq 1 ] && grep -B4 -E 'pin:[[:space:]]*GPIO0' "$N/plugm-full.yaml" | grep -q 'id: relay_out'; echo $?) "GPIO0 pins: $gpio0"

# No direct relay switching outside the controller glue: no id(relay).turn_on/turn_off/toggle, no YAML switch
# actions on relay, no switch method called through a component pointer (the SSH console); the Relay switch actions
# call plugext::request().
direct=$(grep -rnE 'id\(relay\)\.(turn_on|turn_off|toggle)|switch\.(turn_on|turn_off|toggle):[[:space:]]*relay[[:space:]]*$|relay_->(turn_on|turn_off|toggle|publish_state)' \
  "$N" --include='*.h' --include='*.cpp' --include='*.yaml' --exclude=secrets.yaml --exclude-dir=.esphome --exclude-dir=units)
check static_no_direct_relay_calls $([ -z "$direct" ]; echo $?) "$(printf '%s' "$direct" | head -3 | tr '\n' ' ')"
acts=$(awk '/^  - platform:/{if(r)exit; t=($0 ~ /template$/); next} t&&/^    id: relay$/{r=1} r&&/_action:/{a++} r&&/plugext::request\((true|false), plogic::Source::USER\)/{q++} END{print a+0, q+0}' "$N/plugm-full.yaml")
check static_relay_switch_actions_use_controller $([ "$acts" = "2 2" ]; echo $?) "turn actions / controller calls: $acts"

# Voluntary restarts go through plugext::request_restart() (refused on a storage fault): the Restart button is a
# template button calling it (the 3-6 s button press presses that button), the SSH console asks the handler set in
# plug_ext.h and never restarts by itself.
rs=$( { grep -nE 'platform: restart$' "$N/plugm-full.yaml"
  grep -nE 'App\.(safe_)?reboot' "$N/components/ssh_console/ssh_console.cpp"; } || true)
check static_restart_paths_guarded $([ -z "$rs" ] && grep -qF 'lambda: plugext::request_restart();' "$N/plugm-full.yaml" &&
  grep -qF 'id(ssh).set_restart_request(&request_restart);' "$N/plug_ext.h" &&
  grep -qF 'this->restart_request_(' "$N/components/ssh_console/ssh_console.cpp"; echo $?) "$(printf '%s' "$rs" | head -3 | tr '\n' ' ')"

# Every entity name of an earlier work/plugm-full.yaml (frozen in tests/kept_names.txt) still exists. Removed on
# purpose: "Auto-on after", "Watchdog off time" and "Watchdog cycles" (the watchdog only observes).
missing=""
while IFS= read -r nm; do
  grep -qF -- "name: $nm" "$N/plugm-full.yaml" || missing="$missing $nm"
done < "$T/kept_names.txt"
check static_entity_names_kept $([ -z "$missing" ]; echo $?) "missing:$missing"
# Ids of kept entities too (Prometheus series, landing page and history.js use them).
missing_ids=""
for i in relay overload overheating overvoltage undervoltage meter_fault energy_total energy_today energy_month \
  switching_cycles total_runtime cost_total_sensor cost_today_sensor cost_month_sensor power_on_state led; do
  grep -qE "^[[:space:]]+(- )?id: $i\$" "$N/plugm-full.yaml" || missing_ids="$missing_ids $i"
done
check static_entity_ids_kept $([ -z "$missing_ids" ]; echo $?) "missing:$missing_ids"
# One image for every unit: the YAML takes only fleet secrets; no unit key, login, SSH key or token is
# compiled in (they are provisioned at run time).
secrets=$(grep -oE '!secret[[:space:]]+[A-Za-z0-9_]+' "$N/plugm-full.yaml" | awk '{print $2}' | sort -u | tr '\n' ' ')
check static_yaml_fleet_secrets_only $([ "$secrets" = "ap_password gotify_action_url gotify_ca gotify_url ntp_server " ]; echo $?) \
  "secrets used: $secrets"
apikey=$(awk '/^api:/{f=1;next} /^[a-z_]+:/{f=0} f&&/^    key:/' "$N/plugm-full.yaml" | wc -l)
check static_no_api_key_in_yaml $([ "$apikey" -eq 0 ] && grep -qE '^  encryption: \{\}' "$N/plugm-full.yaml"; echo $?) \
  "api key lines: $apikey"
hv=$(grep -rc 'static const uint32_t HIST_VERSION = 1;' "$N" --include='*.h' | awk -F: '{s+=$2} END{print s+0}')
check static_history_format_version_1 $([ "$hv" -eq 1 ]; echo $?)
# Service hold is removed: no entity, no "hold" key in /state.json, no script that reads or switches
# it (provision.py's API paths have no host harness).
hold=$( { grep -nE 'name: "Service hold"|service_hold_sw|json_bool_\(o, "hold"' "$N/plugm-full.yaml" "$N/plug_ext.h" "$N/glue/state_json.h"
  grep -nF 'Service hold' "$R/scripts/upload.sh" "$R/scripts/verify.sh" "$R/scripts/plugcheck.py" "$R/scripts/provision.py"
  grep -nF 'Service%20hold' "$R/scripts/upload.sh"; } || true)
check static_no_service_hold $([ -z "$hold" ]; echo $?) "$(printf '%s' "$hold" | head -3 | tr '\n' ' ')"
# upload.sh sends only an image with the relay pin hold, relay on or off (plugcheck.py holdsafe looks for
# HOLD_MARK, a reason text of plug_logic.h): the text must stay there.
hm=$(sed -n 's/^HOLD_MARK = b"\(.*\)"$/\1/p' "$R/scripts/plugcheck.py")
check static_hold_mark_in_firmware $([ -n "$hm" ] && grep -qF "\"$hm\"" "$N/plug_logic.h"; echo $?) "$hm"

node --check "$N/history.js" > "$S/node_check.log" 2>&1
check static_history_js_node_check $? "$(head -3 "$S/node_check.log" | tr '\n' ' ')"

finish
