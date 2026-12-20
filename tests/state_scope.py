from pathlib import Path
import json, subprocess, sys, tempfile
# The real state_json_() (GET /state.json), taken from work/glue/state_json.h by its signature, with its JSON
# formatters as one slice of that file, compiled in its one lexical scope against the real plogic types and stubs of
# the ESPHome, ESP-IDF and plug_ext.h names it uses, and executed. Catches a local name that collides with another declaration in that scope
# (ext_glue.py compiles only the formatters around it), and checks two answers parsed as JSON: a run just started
# (current_run with its unpriced energy, not partial; no last_run) and the same run completed (last_run with the
# energy and the decision number of its OFF, no current_run). The target build still owns generated names,
# preprocessor conditions and the SDK types. One line per test, then "passed N failed M".
R = Path(__file__).resolve().parent.parent
src = (R / "work/glue/state_json.h").read_text()
sig = "inline std::string state_json_()"
i = src.index(sig)
body = src[i:src.index("\n}\n", i) + 3]
# The names as the body sees them where plug_ext.h includes it: plugext with the plogic using-declarations of its
# top and ESPHome's MAC reader.
prelude = r'''
#include <atomic>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <string>
#include "plug_logic.h"
struct esp_partition_t { char label[17]; };
const esp_partition_t *esp_ota_get_running_partition();
uint32_t esp_get_minimum_free_heap_size();
namespace esphome {
void get_mac_address_raw(uint8_t *mac);
}
using namespace esphome;
namespace plugext {
using plogic::Decision;
using plogic::Reason;
using plogic::Source;
uint64_t now_ms();
struct Plug {
  uint16_t boot_id;
  plogic::Controller ctrl;
  plogic::Inputs in;
  plogic::Protection prot;
  plogic::Accounting acct;
  plogic::RunReceipt receipt;
  plogic::Upd upd_now;
  struct Diag {
    uint32_t loop_max_ms, stack_min[5]{0,6220,1496,0,UINT32_MAX}, prot_gap_max_ms, save_max_ms;
  } diag;
};
Plug &P();
struct Unit { char name[24]; };
Unit &U();
bool unit_commissioned();
std::atomic<uint32_t> &alloc_failures_();
std::string last_request_text();
std::string block_reason_text();
std::string next_on_text();
void elf_hex_(char *out, size_t digits);
uint32_t snap_rev_();
plogic::Ctx ctx();
Plug &P() { static Plug p{}; return p; }
Unit &U() { static Unit u{"plugmg3-123456"}; return u; }
uint64_t now_ms() { return 65000; }
bool unit_commissioned() { return true; }
std::atomic<uint32_t> &alloc_failures_() { static std::atomic<uint32_t> n{3}; return n; }
std::string last_request_text() { return "6 ON by user"; }
std::string block_reason_text() { return "none"; }
std::string next_on_text() { return "relay is on"; }
void elf_hex_(char *out, size_t digits) { std::string(digits, 'b').copy(out, digits); out[digits] = 0; }
uint32_t snap_rev_() { return 2; }
plogic::Ctx ctx() { return {}; }
'''
helpers = src[src.index("inline void json_str_"):src.index("inline int trip_trace_json_")]
# The host side of the names declared above, then three answers: one before the first meter frame, a run started at 0
# with 1000 pulses of undated energy read at 65 s, and the same run ended by decision 7 at 65 s.
tail = r"""}  // namespace plugext
uint32_t esp_get_minimum_free_heap_size() { return 54244; }
const esp_partition_t *esp_ota_get_running_partition() { static esp_partition_t p{"app_1"}; return &p; }
void esphome::get_mac_address_raw(uint8_t *mac) { for (int i = 0; i < 6; i++) mac[i] = i; }
int main() {
  using namespace plugext;
  auto &p = P();
  puts(state_json_().c_str());
  p.in.on_frame(230,1,230,63500);
  p.ctrl.cmd = true;
  p.receipt.observe(true, 0, p.acct, Source::USER, 6, false);
  p.acct.add(1000, NAN, false);
  puts(state_json_().c_str());
  p.in.frame_ms = 59000;
  p.ctrl.cmd = false;
  p.receipt.observe(false, 65000, p.acct, Source::USER, 7);
  puts(state_json_().c_str());
}
"""
with tempfile.TemporaryDirectory() as d:
    exe = str(Path(d) / "state")
    r = subprocess.run(["g++", "-std=c++17", "-I", str(R / "work"), "-x", "c++", "-", "-o", exe],
                       input=prelude + helpers + body + tail, text=True, capture_output=True)
    if r.returncode != 0:
        err = [l for l in r.stderr.splitlines() if "error:" in l]
        print(r.stderr, end="")
        print("FAIL state_scope_state_json: " + (err[0] if err else "g++ exit %d" % r.returncode))
        print("passed 0 failed 1")
        sys.exit(1)
    out = subprocess.run([exe], text=True, capture_output=True, check=True).stdout
z, a, b = map(json.loads, out.splitlines())
c = a.get("current_run") or {}
ok = (z["meter_age_s"] is None and z["power_w"] is None and a["relay"] and c.get("elapsed_s") == 65 and c.get("partial") is False and c.get("cost_partial") is True
      and c.get("kwh", 0) > 0 and c["kwh"] == c["unpriced_kwh"] and a["last_run"] is None
      and a["meter_age_s"] == 1.5 and a["power_w"] == 230
      and b["meter_age_s"] == 6 and b["power_w"] is None
      and not b["relay"] and b["current_run"] is None and b["last_run"]["decision"] == 7
      and b["last_run"]["kwh"] == c["kwh"])
ok = (ok and a["diag"]["heap_min"] == 54244 and a["diag"]["alloc_failures"] == 3
      and a["diag"]["stack_min"] == dict(loop=0,ssh=6220,httpd=1496,alerts=0,ping=None)
      and a["unit"] == "plugmg3-123456" and a["slot"] == "app_1" and a["elf"] == "b"*64)
if ok:
    print("PASS state_scope_state_json\npassed 1 failed 0")
    sys.exit(0)
print(out, end="")
print("FAIL state_scope_state_json: the answers of a started and a completed run")
print("passed 0 failed 1")
sys.exit(1)
