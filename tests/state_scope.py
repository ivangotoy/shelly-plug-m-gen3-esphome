from pathlib import Path
import subprocess, sys
# The real body of state_json_() (GET /state.json), taken from work/glue/state_json.h by its signature up to the
# closing brace at column 0, compiled syntax-only in its one lexical scope against the real plogic types and stubs of
# the ESPHome, ESP-IDF and plug_ext.h names it uses. Catches a local name that collides with another declaration in that
# scope (ext_glue.py compiles only the formatters around it). The target build still owns generated names,
# preprocessor conditions and the SDK types. One line per test, then "passed N failed M".
R = Path(__file__).resolve().parent.parent
src = (R / "work/glue/state_json.h").read_text()
sig = "inline std::string state_json_()"
i = src.index(sig)
body = src[i:src.index("\n}\n", i) + 3]
# The names as the body sees them where plug_ext.h includes it: plugext with the plogic using-declarations of its
# top, the YAML id as a global pointer (plugext::meter_age() is declared only after state_json_), id() as ESPHome's.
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
template<typename T> T &id(T *value) { return *value; }
void get_mac_address_raw(uint8_t *mac);
}
using namespace esphome;
struct SensorStub { float state; };
extern SensorStub *meter_age;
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
    uint32_t loop_max_ms, stack_min[5], prot_gap_max_ms, save_max_ms;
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
void json_str_(std::string &o, const char *key, const std::string &v);
void json_num_(std::string &o, const char *key, float v, const char *fmt = "%.2f");
void json_bool_(std::string &o, const char *key, bool v);
void json_off_in_(std::string &o, const plogic::Controller &c, uint64_t now);
'''
r = subprocess.run(["g++", "-std=c++17", "-fsyntax-only", "-I", str(R / "work"), "-x", "c++", "-"],
                   input=prelude + body + "}  // namespace plugext\n", text=True, capture_output=True)
if r.returncode == 0:
    print("PASS state_scope_state_json\npassed 1 failed 0")
    sys.exit(0)
err = [l for l in r.stderr.splitlines() if "error:" in l]
print(r.stderr, end="")
print("FAIL state_scope_state_json: " + (err[0] if err else "g++ exit %d" % r.returncode))
print("passed 0 failed 1")
sys.exit(1)
