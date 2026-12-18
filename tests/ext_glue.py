from pathlib import Path
import os, re, subprocess, tempfile
# Functions of work/plug_ext.h that have no fragment under work/glue (glue_test.py compiles those): each is taken from
# plug_ext.h by its signature, up to the closing brace at column 0, and compiled against the doubles below. One line
# per test, then "passed N failed M".
ext = Path("work/plug_ext.h").read_text()
maint = Path("work/glue/maint.h").read_text()
yml = Path("work/plugm-full.yaml").read_text()
def lam(name):  # the one-line lambda of the entity `name` in work/plugm-full.yaml
    j = yml.index("lambda: ", yml.index(f'name: "{name}"'))
    return yml[j + 8:yml.index("\n", j)]
def fn(sig, text=None):
    text = ext if text is None else text
    i = text.index(sig)
    return text[i:text.index("\n}\n", i) + 3]
def between(a, b):
    return ext[ext.index(a):ext.index(b)]
src = r'''
#include <cinttypes>
#include <cstdio>
#include <algorithm>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include "plug_logic.h"
namespace plugext {
using namespace plogic;
template<class... A> void log_sink_(A&&...) {}
static const char *const PX_TAG = "t";
#define ESP_LOGI(...) log_sink_(__VA_ARGS__)
#define ESP_LOGW(...) log_sink_(__VA_ARGS__)
#define ESP_LOGE(...) log_sink_(__VA_ARGS__)
// ESPHome's ESP32 preferences: save() queues the bytes (a second save of the key replaces them), sync() writes the
// queue; a failed write keeps the entry queued, so a later sync (global_preferences->sync(), shutdown) writes it.
template<class T> struct Pref {
  T disk{}, queued{}; bool have=false, good=true; int fails=0;  // good false: every write fails; fails: the next n
  bool save(const T *t){queued=*t; have=true; return true;}
  bool sync(){
    if(!good) return false;
    if(fails>0){fails--; return false;}
    if(have){disk=queued; have=false;}
    return true;
  }
};
struct Fixture {
  Controller ctrl{};
  SchedCfg sched_cfg{}; Pref<SchedCfg> sched_cfg_pref; std::string sched_state{"applied"};
  Accounting acct{}; Pref<Checkpoint> cp_pref; Pref<Extra> extra_pref;
  struct {VqRecord r{};} vq; Pref<VqRecord> vq_pref;
  bool acct_ready=true, nvs_known=true, vq_dirty=false; uint32_t nvs_free=5000, cp_failures=0; uint64_t cp_ok_ms=0;
} p;
Fixture &P(){return p;}
uint64_t now_ms(){return 1000;}
int64_t epoch_now(){return 1798754400;}
bool open_ok=true;
namespace hist_ns {void nvs_tick_(){} bool save_open(){return open_ok;}}
// alert() of plug_ext.h queues with these flags; the queue gives the priority from the title and the trip flag.
int alert_prio=0; bool alert_click=false;
void alert(const char *what, const char *, bool trip = false, bool click = false){
  alert_prio=alert_priority(what, trip); alert_click=click;
}
constexpr uint32_t HOPEN_BYTES = 4 + 3 * sizeof(Bucket);
SchedCfg entities{};
SchedCfg sched_from_entities_(){return entities;}
void sched_state_update_(){p.sched_state="applied";}
// The unit's NVS namespace: fail_len makes the length read of that key fail with an error other than "not found".
using nvs_handle_t=int; using esp_err_t=int;
enum {ESP_OK=0, ESP_FAIL=-1, ESP_ERR_NVS_NOT_FOUND=0x1102, ESP_ERR_NVS_INVALID_LENGTH=0x110c, NVS_READWRITE=1};
static const char *const UNIT_NS="plugunit";
std::map<std::string,std::string> nvs; std::string fail_len;
int nvs_open(const char*,int,nvs_handle_t *h){*h=1; return ESP_OK;}
void nvs_close(nvs_handle_t){}
int nvs_commit(nvs_handle_t){return ESP_OK;}
int nvs_erase_key(nvs_handle_t,const char *k){return nvs.erase(k)?ESP_OK:ESP_ERR_NVS_NOT_FOUND;}
int nvs_set_str(nvs_handle_t,const char *k,const char *v){nvs[k]=v; return ESP_OK;}
int nvs_get_str(nvs_handle_t,const char *k,char *v,size_t *n){
  auto it=nvs.find(k);
  if(it==nvs.end()) return ESP_ERR_NVS_NOT_FOUND;
  if(!v && fail_len==k) return ESP_FAIL;
  size_t need=it->second.size()+1;
  if(v){if(*n<need) return ESP_ERR_NVS_INVALID_LENGTH; memcpy(v,it->second.c_str(),need);}
  *n=need; return ESP_OK;
}
''' + fn("inline void apply_schedule()") + between("static const char *const PROV_KEYS", "inline bool prov_write_") + \
    fn("inline bool prov_commit_staged_()") + fn("inline void save_checkpoint_()") + \
    fn("inline const char *maint_block_()", maint) + fn("inline bool cal_allowed_()") + \
    fn("inline void json_off_in_(") + r'''
int passed=0, failed=0;
void check(const char *name, bool ok){printf("%s %s\n", ok?"PASS":"FAIL", name); (ok?passed:failed)++;}
SchedCfg sched(bool en1){
  SchedCfg c{}; c.version=SCHED_CFG_VERSION; c.en1=en1; c.on1=0; c.off1=60; c.check=sched_cfg_check(c); return c;
}
// A schedule whose save failed is not applied, and it is not written later either: the last applied one is queued
// again, so the next sync writes that one (the boot loads it).
void schedule_failed_save(){
  p=Fixture{}; p.sched_cfg=sched(false); p.sched_cfg_pref.disk=p.sched_cfg; entities=sched(true);
  p.sched_cfg_pref.good=false; apply_schedule();
  bool refused=!p.sched_cfg.en1 && p.sched_state=="save failed: verify schedule after restart";
  p.sched_cfg_pref.good=true; p.sched_cfg_pref.sync();
  check("schedule_failed_save", refused && sched_cfg_loaded_ok(p.sched_cfg_pref.disk) && !p.sched_cfg_pref.disk.en1);
  p=Fixture{}; p.sched_cfg=sched(false); p.sched_cfg_pref.disk=sched(true); entities=sched(true);
  p.sched_cfg_pref.fails=1; apply_schedule();
  check("schedule_failed_save_restored", !p.sched_cfg.en1 && p.sched_state=="not applied: save failed" &&
        !p.sched_cfg_pref.have && !p.sched_cfg_pref.disk.en1);
  p=Fixture{}; p.sched_cfg=sched(false); entities=sched(true); apply_schedule();
  check("schedule_saved", p.sched_cfg.en1 && p.sched_cfg_pref.disk.en1 && p.sched_state=="applied");
}
// apply_unit: a staged value that cannot be read (an error other than "not found") or is not valid writes nothing and
// answers false; the staged values stay for another apply (the next boot drops them).
void staged(){
  nvs={{"web_user","old"},{"s_web_user","vnext"},{"s_web_pass","vsecret-pass"}}; fail_len="s_web_pass";
  auto before=nvs;
  check("staged_read_error", !prov_commit_staged_() && nvs==before);
  fail_len="";
  nvs={{"web_user","old"},{"s_web_user","vnext"},{"s_web_pass","vshort"}}; before=nvs;
  check("staged_invalid", !prov_commit_staged_() && nvs==before);
  nvs={{"web_user","old"},{"s_web_user","vnext"},{"ssh_pass","oldvalue"},{"s_ssh_pass","x"},{"s_gotify","x"}};
  check("staged_valid", prov_commit_staged_() && nvs.size()==1 && nvs.at("web_user")=="next");
}
// Every checkpoint attempt has its own save number: totals of one failed attempt and Extra of another (each part
// failed once) differ at boot ("checkpoint parts differ"); a complete save gives both the same number again.
void checkpoint_generation(){
  p=Fixture{};
  p.acct.c.pulses=1; p.acct.x.unpriced=1; p.extra_pref.good=false; save_checkpoint_();
  p.acct.c.pulses=2; p.acct.x.unpriced=2; p.cp_pref.good=false; p.extra_pref.good=true; save_checkpoint_();
  check("checkpoint_mixed", p.cp_pref.disk.pulses==1 && p.extra_pref.disk.unpriced==2 &&
        cp_gen(p.cp_pref.disk.flags)!=cp_gen(p.extra_pref.disk.flags) && p.cp_failures==2);
  p.cp_pref.good=true; save_checkpoint_();
  check("checkpoint_repair", cp_gen(p.cp_pref.disk.flags)==cp_gen(p.extra_pref.disk.flags) &&
        cp_gen(p.acct.c.flags)==cp_gen(p.cp_pref.disk.flags) && p.cp_failures==0 && p.cp_pref.disk.pulses==2);
}
// A load while the relay is off (a stuck contact?) goes out at priority 8, clickable: the call as in plug_ext.h.
void load_while_off_priority(){
  char buf[8]="x";
  ALERT_CALL
  check("load_while_off_priority", alert_prio==8 && alert_click);
}
// A calibration edit needs the whole maintenance state: relay off, no start pending, no storage fault.
void cal(){
  p=Fixture{}; p.ctrl.dirty=true; bool dirty=!cal_allowed_();
  p.ctrl.dirty=false; p.ctrl.ret_active=true; bool pending=!cal_allowed_();
  p.ctrl.ret_active=false; p.ctrl.cmd=true; bool on=!cal_allowed_();
  p.ctrl.cmd=false;
  check("cal_maintenance", dirty && pending && on && cal_allowed_());
}
// "Next schedule event": the minute the event acts (a sun ON at 18:04:59 acts at 18:05), and only on a time synced
// in this boot (the schedules wait for it). The text branch of schedule_tick as in plug_ext.h, with a clock that
// prints the epoch.
struct ESPTime {
  time_t t;
  bool is_valid() const {return true;}
  static ESPTime from_epoch_local(time_t t){return {t};}
  void strftime(char *out, size_t n, const char *) const {snprintf(out, n, "%lld", (long long) t);}
};
std::string preview(bool synced_now){
  struct {struct {ClockState clock=ClockState::SYNCED;} sched; std::string next_event;} p;
  ESPTime now{60}; int64_t ts=60; bool synced=synced_now; (void) now; (void) synced;
  static const char *const SLOT[]={"1","2","sunset","sunrise"};
  Event ev[]={{119,2,true},{239,3,false}}; int n=2;
  PREVIEW
  return p.next_event;
}
void next_event_text(){
  std::string a=preview(true), b=preview(false);
  check("next_event_minute", a=="ON 120 (sunset); then OFF 180 (sunrise)");
  check("next_event_unsynced", b=="clock not synced");
}
// "Checkpoint failed" (its lambda in the YAML): on from the first attempt that was skipped for room or had a part
// not saved, off again after a complete checkpoint.
bool checkpoint_failed(){ CP_FAILED_LAMBDA }
void checkpoint_failed_sensor(){
  p=Fixture{}; bool ok=true;
  auto attempt=[&](bool want){save_checkpoint_(); ok=ok && checkpoint_failed()==want;};
  p.nvs_free=10; attempt(true); p.nvs_free=5000; attempt(false);
  p.cp_pref.good=false; attempt(true); p.cp_pref.good=true; attempt(false);
  p.extra_pref.good=false; attempt(true); p.extra_pref.good=true; attempt(false);
  open_ok=false; attempt(true); open_ok=true; attempt(false);
  p.vq_dirty=true; p.vq_pref.good=false; attempt(true); p.vq_pref.good=true; attempt(false);
  check("checkpoint_failed_sensor", ok && !p.vq_dirty);
}
// /state.json "off_in_ms": the next armed OFF of the running relay (auto-off, timed OFF, scheduled stop), 0 when
// due, null with the relay off (also with a start pending), after a cancel and after a restart.
struct NullIo : Io {void pin(bool) override {} bool save(const Record &) override {return true;}};
std::string off_in(const Controller &k, uint64_t now){std::string o; json_off_in_(o, k, now); return o;}
void off_in(){
  NullIo io; Ctx c{}; c.auto_off_ms=60000;
  Controller k; k.rec=Controller::blank();
  bool ok=off_in(k,1000)=="\"off_in_ms\":null,";
  k.start_timer(true,30000,1000,io);
  ok=ok && k.pending_start() && off_in(k,2000)=="\"off_in_ms\":null,";
  k.cancel_timer(io);
  ok=ok && k.request(true,Source::SCHEDULE,20000,c,io).accepted && off_in(k,20000)=="\"off_in_ms\":60000,";
  k.start_timer(false,30000,20000,io);
  ok=ok && off_in(k,25000)=="\"off_in_ms\":25000,";
  k.arm_stop(50000);
  ok=ok && off_in(k,25000)=="\"off_in_ms\":25000,";
  k.cancel_timer(io);
  ok=ok && off_in(k,25000)=="\"off_in_ms\":25000,";
  ok=ok && off_in(k,90000)=="\"off_in_ms\":0,";
  Controller after; after.rec=k.rec; after.boot(BootKind::SOFTWARE,true,0,c,io);
  ok=ok && off_in(after,1000)=="\"off_in_ms\":null,";
  check("off_in_ms", ok);
}
}
int main(){
  using namespace plugext;
  off_in();
  checkpoint_failed_sensor();
  next_event_text();
  cal();
  load_while_off_priority();
  checkpoint_generation();
  schedule_failed_save();
  staged();
  printf("passed %d failed %d\n", passed, failed);
  return failed ? 1 : 0;
}
'''
src = src.replace("ALERT_CALL", re.search(r'alert\("load detected while off",[^;]+;', ext)[0])
src = src.replace("CP_FAILED_LAMBDA", lam("Checkpoint failed"))
i = ext.index('p.next_event = "clock not synced"')
src = src.replace("PREVIEW", ext[ext.rindex("  if (", 0, i):ext.index("\n}\n", i)])
with tempfile.TemporaryDirectory() as d:
    p = Path(d) / "ext.cpp"
    p.write_text(src)
    exe = Path(d) / "ext"
    subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-Iwork", str(p),
                    "-o", str(exe)], check=True)
    raise SystemExit(subprocess.run([exe], env=dict(os.environ, TZ="TST-2TDT,M3.5.0/3,M10.5.0/4")).returncode)
