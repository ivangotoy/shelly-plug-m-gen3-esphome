from pathlib import Path
import json, os, re, subprocess, tempfile
# Functions of work/plug_ext.h that have no fragment under work/glue (glue_test.py compiles those), the /history.json
# formatter among them, the scheduler lines of the boot, the record write and the skipped-event log of schedule_tick, and the /state.json formatters of work/glue/state_json.h: each is taken from its file by its signature, up to the closing brace at
# column 0, and compiled against the doubles below (the provisioning setters and apply_unit with the real
# glue/creds.h, against a simulated NVS). One line per test, then "passed N failed M".
ext = Path("work/plug_ext.h").read_text()
maint = Path("work/glue/maint.h").read_text()
sj = Path("work/glue/state_json.h").read_text()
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
slots_h = Path("work/glue/hist_slots.h").read_text()
slot_line = slots_h[slots_h.index("inline void slot_name_("):slots_h.index("\n", slots_h.index("inline void slot_name_(")) + 1]
src = r'''
#include <cinttypes>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <algorithm>
#include <cstring>
#include <initializer_list>
#include <map>
#include <memory>
#include <new>
#include <string>
#include <utility>
#include <vector>
#include "plug_logic.h"
namespace plugext {
using namespace plogic;
// The log: the format string of every line, one per line (the arguments are left out).
std::string logged;
template<class T, class... A> void log_sink_(T&&, const char *fmt, A&&...) {logged += fmt; logged += '\n';}
static const char *const PX_TAG = "t";
#define ESP_LOGI(...) log_sink_(__VA_ARGS__)
#define ESP_LOGW(...) log_sink_(__VA_ARGS__)
#define ESP_LOGE(...) log_sink_(__VA_ARGS__)
// ESPHome's ESP32 preferences: save() queues the bytes (a second save of the key replaces them), sync() writes the
// queue; a failed write keeps the entry queued, so a later sync (global_preferences->sync(), shutdown) writes it.
// The global sync tries each queued entry once and then clears the queue: one that fails there needs a new save.
// load() reads the flash; assigning make_preference() (PrefTag) keeps the test's flash.
struct PrefTag {};
template<class T> struct Pref {
  T disk{}, queued{}; bool have=false, good=true; int fails=0;  // good false: every write fails; fails: the next n
  Pref &operator=(PrefTag){return *this;}
  bool load(T *t){*t=disk; return true;}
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
  Scheduler sched{}; Pref<SchedRecord> sched_pref;
  Accounting acct{}; Pref<Checkpoint> cp_pref; Pref<Extra> extra_pref;
  struct {VqRecord r{};} vq; Pref<VqRecord> vq_pref;
  bool acct_ready=true, nvs_known=true, vq_dirty=false; uint32_t nvs_used=0, nvs_free=5000, cp_failures=0; uint64_t cp_ok_ms=0;
} p;
Fixture &P(){return p;}
uint64_t now_ms(){return 1000;}
int64_t epoch_now(){return 1798754400;}
bool open_ok=true;
namespace hist_ns {bool save_open(){return open_ok;}}
// alert() of plug_ext.h queues with these flags; the queue gives the priority from the title and the trip flag.
int alert_prio=0; bool alert_click=false;
void alert(const char *what, const char *, bool trip = false, bool click = false){
  alert_prio=alert_priority(what, trip); alert_click=click;
}
constexpr uint32_t HOPEN_BYTES = 4 + 3 * sizeof(Bucket);
SchedCfg entities{};
SchedCfg sched_from_entities_(){return entities;}
void sched_state_update_(){p.sched_state="applied";}
// Provisioning: the setters and the boot cleanup of plug_ext.h, apply_unit of glue/maint.h and the real
// glue/creds.h against a simulated NVS of the unit namespace. fail_set, fail_erase: that key's write or erase fails;
// open_fail, commit_fail: every open or commit fails.
using nvs_handle_t = int;
using esp_err_t = int;
enum { ESP_OK = 0, ESP_FAIL = -1, ESP_ERR_NVS_NOT_FOUND = 0x1102, ESP_ERR_NVS_TYPE_MISMATCH = 0x1103,
       ESP_ERR_NVS_INVALID_LENGTH = 0x110c, NVS_READONLY = 0, NVS_READWRITE = 1 };
struct nvs_stats_t {size_t used_entries, free_entries, available_entries, total_entries, namespace_count;};
static const char *const UNIT_NS = "plugunit";
std::map<std::string, std::pair<bool, std::string>> nvs;  // key: (blob, data without a string's terminator)
std::string fail_set, fail_erase; bool open_fail=false, commit_fail=false;
int nvs_open(const char *, int, nvs_handle_t *h){*h=1; return open_fail ? ESP_FAIL : ESP_OK;}
void nvs_close(nvs_handle_t){}
int nvs_commit(nvs_handle_t){return commit_fail ? ESP_FAIL : ESP_OK;}
int nvs_set_str(nvs_handle_t, const char *k, const char *v){
  if(fail_set==k) return ESP_FAIL;
  nvs[k]={false, v}; return ESP_OK;
}
int nvs_set_blob(nvs_handle_t, const char *k, const void *v, size_t n){
  if(fail_set==k) return ESP_FAIL;
  nvs[k]={true, std::string(static_cast<const char *>(v), n)}; return ESP_OK;
}
int nvs_erase_key(nvs_handle_t, const char *k){
  if(fail_erase==k) return ESP_FAIL;
  return nvs.erase(k) ? ESP_OK : ESP_ERR_NVS_NOT_FOUND;
}
int get_(const char *k, bool blob, void *out, size_t *n){
  auto it=nvs.find(k);
  if(it==nvs.end()) return ESP_ERR_NVS_NOT_FOUND;
  if(it->second.first!=blob) return ESP_ERR_NVS_TYPE_MISMATCH;
  size_t need=it->second.second.size()+(blob?0:1);
  if(out!=nullptr){
    if(*n<need) return ESP_ERR_NVS_INVALID_LENGTH;
    memcpy(out, it->second.second.c_str(), need);
  }
  *n=need; return ESP_OK;
}
int nvs_get_str(nvs_handle_t, const char *k, char *out, size_t *n){return get_(k, false, out, n);}
int nvs_get_blob(nvs_handle_t, const char *k, void *out, size_t *n){return get_(k, true, out, n);}
// stats_rc: the result of the NVS count, stats_avail: the available entries it reports (also on an error, as
// partial counters); stats_seq, when not empty: the available entries of the next counts, one per call. The real
// nvs_tick_ of plug_ext.h and the staging write read it.
int stats_rc=ESP_OK; size_t stats_avail=1000; std::vector<size_t> stats_seq;
int nvs_get_stats(const char *, nvs_stats_t *st){
  size_t a=stats_avail;
  if(!stats_seq.empty()){a=stats_seq.front(); stats_seq.erase(stats_seq.begin());}
  *st=nvs_stats_t{386, a+126, a, 1386, 3}; return stats_rc;
}
namespace hist_ns {
''' + fn("inline void nvs_tick_() {") + r'''}
#define PLUG_GLUE_INSIDE
#include "glue/creds.h"
struct StringRef {
  std::string s;
  StringRef(const char *v): s(v) {}
  const char *c_str() const {return s.c_str();}
  size_t size() const {return s.size();}
};
struct Unit {bool pending=false, stage_bad=false;} unit;
Unit &U(){return unit;}
bool key_set=true;
bool api_key_set(){return key_set;}
''' + fn("inline bool prov_write_(") + fn("inline void prov_drop_staged_() {") + fn("inline const char *&prov_err_()") + \
    fn("inline const char *maint_block_()", maint) + fn("inline bool prov_check_(") + fn("inline bool prov_done_(") + \
    fn("inline bool prov_web_login(") + fn("inline bool prov_gotify_token(") + \
    fn("inline uint64_t &apply_reboot_at_()", maint) + \
    fn("inline uint64_t &upd_restore_at_()", maint) + fn("inline bool apply_unit()", maint) + \
    fn("inline void apply_schedule()") + fn("inline void save_checkpoint_()") + fn("inline void tick_5min()") + fn("inline bool cal_allowed_()") + \
    fn("inline void json_off_in_(", sj) + fn("inline void json_num_(", sj) + r'''
int passed=0, failed=0;
void check(const char *name, bool ok){printf("%s %s\n", ok?"PASS":"FAIL", name); (ok?passed:failed)++;}
namespace nonce_test {
struct Fake {Controller ctrl; NonceBook nonce; uint16_t boot_id=0x0abc;} fake;
Fake &P(){return fake;}
Ctx ctx(){return {};}
uint32_t snap_rev_(){return 2;}
uint32_t esp_random(){return 1;}
''' + fn("inline int nonce_issue_(") + r'''
void run(){
  std::string s;
  check("nonce_boot", nonce_issue_(2,s)==200 &&
        s==R"({"ok":true,"nonce":")"+s.substr(20,16)+R"(","action":"on","rev":2,"boot":"0abc","ttl_s":60})");
}
}
// A boot: RAM state cleared, then the cleanup of staged values left by an earlier boot.
void prov_boot(){unit=Unit{}; apply_reboot_at_()=0; upd_restore_at_()=0; prov_drop_staged_();}
std::string cred(Cred c){char b[160]; return cred_value_(c, b, sizeof(b)) ? std::string(b) : "-";}
bool staging_refused(){return std::string(prov_err_())=="incomplete staging, restart before provisioning";}
// A credential set in use: web login old-user / old-pass-123, no Gotify token; then a new boot.
bool prov_applied_old(){
  nvs.clear(); fail_set=fail_erase=""; open_fail=commit_fail=false; key_set=true;
  prov_boot();
  bool ok=prov_web_login("old-user", "old-pass-123") && apply_unit();
  prov_boot();
  return ok && cred(Cred::WEB_USER)=="old-user" && cred(Cred::WEB_PASS)=="old-pass-123";
}
// A login whose second write fails leaves its first value staged next to an earlier setter's: no setter and no apply
// is taken until a restart, so the mixed set (new user, old password) is never committed; the restart drops it.
void prov_failed_login_write(){
  bool setup=prov_applied_old();
  bool token=prov_gotify_token("tok.EN-1");
  fail_set="s_web_pass";
  bool login=prov_web_login("new-user", "new-pass-456");
  fail_set="";
  bool later=!prov_gotify_token("tok.EN-2") && staging_refused();
  bool refused=!apply_unit() && staging_refused() && apply_reboot_at_()==0;
  bool same=cred(Cred::WEB_USER)=="old-user" && cred(Cred::WEB_PASS)=="old-pass-123" && cred(Cred::GOTIFY_TOKEN)=="-";
  prov_boot();
  bool clean=!nvs.count("s_web_user") && !nvs.count("s_gotify") && prov_gotify_token("tok.EN-3");
  if(!(setup && token && !login && later && refused && same && clean))
    printf("setup %d token %d login %d later %d refused %d same %d clean %d\n", setup, token, login, later, refused,
           same, clean);
  check("prov_failed_login_write_blocks_apply", setup && token && !login && later && refused && same && clean);
}
// Boot cleanup that cannot remove an earlier boot's staged value (open, erase other than "not found", commit): no
// setter and no apply in this boot, so the left-over value is never committed. The log says "not dropped" only, never
// "dropped" (a second staged value that erases fine is not enough); a cleanup that works logs "dropped" only.
bool has_log(const char *x){return logged.find(x)!=std::string::npos;}
void prov_failed_boot_cleanup(){
  bool ok=true;
  for(int how=0; how<3; how++){
    bool setup=prov_applied_old();
    nvs["s_gotify"]={false, "vtok.LEFT-1"};
    nvs["s_web_user"]={false, "vleft-user"};
    open_fail=how==0; fail_erase=how==1 ? "s_gotify" : ""; commit_fail=how==2;
    logged.clear();
    prov_boot();
    open_fail=commit_fail=false; fail_erase="";
    bool log=!has_log("provisioned values without apply_unit dropped") &&
             (how==0 ? has_log("NVS not opened") : has_log("staged values not dropped, provisioning blocked"));
    bool setter=!prov_web_login("new-user", "new-pass-456") && staging_refused();
    unit.pending=true;
    bool refused=!apply_unit() && staging_refused() && apply_reboot_at_()==0;
    bool same=cred(Cred::GOTIFY_TOKEN)=="-" && cred(Cred::WEB_USER)=="old-user";
    if(!(setup && setter && refused && same && log)){
      printf("cleanup case %d: setup %d setter %d apply %d same %d log %d\n", how, setup, setter, refused, same, log);
      ok=false;
    }
  }
  prov_applied_old();
  nvs["s_gotify"]={false, "vtok.LEFT-1"};
  logged.clear();
  prov_boot();
  bool clean=has_log("provisioned values without apply_unit dropped") && !has_log("not dropped") &&
             !nvs.count("s_gotify") && !unit.stage_bad;
  if(!clean) printf("clean cleanup: log or state wrong\n");
  check("prov_failed_boot_cleanup_blocks_apply", ok && clean);
}
// Staging keeps the NVS reserve of the control records: "tok.EN-1" is staged as "vtok.EN-1" (10 bytes with the
// terminator, one data entry), so it needs the reserve, a header and one data entry: 32 + 1 + 1 = 34 available
// entries. Too little room or no count: nothing is written and the setter is refused without blocking staging; a
// login whose second value finds no room after its first was staged is a mixed login: staging is blocked.
void prov_staging_room(){
  bool setup=prov_applied_old();
  stats_avail=33;
  bool low=!prov_gotify_token("tok.EN-1") && !nvs.count("s_gotify") &&
           std::string(prov_err_())=="not enough NVS room" && !unit.stage_bad && !unit.pending;
  stats_avail=34;
  bool fits=prov_gotify_token("tok.EN-1") && nvs.count("s_gotify") && unit.pending;
  stats_rc=ESP_FAIL; stats_avail=1000;
  bool uncounted=!prov_web_login("new-user", "new-pass-456") && !nvs.count("s_web_user") && !unit.stage_bad &&
                 std::string(prov_err_())=="NVS room not known";
  stats_rc=ESP_OK;
  stats_seq={1000, 33};
  bool mixed=!prov_web_login("new-user", "new-pass-456") && nvs.count("s_web_user") && !nvs.count("s_web_pass") &&
             unit.stage_bad && !prov_gotify_token("tok.EN-2") && staging_refused();
  stats_seq.clear();
  prov_boot();
  if(!(setup && low && fits && uncounted && mixed))
    printf("setup %d low %d fits %d uncounted %d mixed %d\n", setup, low, fits, uncounted, mixed);
  check("prov_staging_keeps_nvs_reserve", setup && low && fits && uncounted && mixed);
}
// The room counts the staged string with its terminator: a 31-character token is staged as 32 characters, 33 bytes
// with the terminator, two data entries: it needs 32 + 1 + 2 = 35 available entries; 34 refuses it.
void prov_staging_room_counts_terminator(){
  bool setup=prov_applied_old();
  std::string tok(31, 't');
  stats_avail=34;
  bool low=!prov_gotify_token(tok.c_str()) && !nvs.count("s_gotify") && std::string(prov_err_())=="not enough NVS room";
  stats_avail=35;
  bool fits=prov_gotify_token(tok.c_str()) && nvs.count("s_gotify") && nvs["s_gotify"].second.size()==32;
  stats_avail=1000;
  prov_boot();
  if(!(setup && low && fits)) printf("setup %d low %d fits %d\n", setup, low, fits);
  check("prov_staging_room_counts_terminator", setup && low && fits);
}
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
  stats_avail=10; attempt(true); stats_avail=1000; attempt(false);
  p.cp_pref.good=false; attempt(true); p.cp_pref.good=true; attempt(false);
  p.extra_pref.good=false; attempt(true); p.extra_pref.good=true; attempt(false);
  open_ok=false; attempt(true); open_ok=true; attempt(false);
  p.vq_dirty=true; p.vq_pref.good=false; attempt(true); p.vq_pref.good=true; attempt(false);
  check("checkpoint_failed_sensor", ok && !p.vq_dirty);
}
// A failed NVS count after a good one makes the free entries unknown: the checkpoint is skipped (counted as a
// failure), nothing is written and the last good checkpoint time stays.
void checkpoint_after_failed_nvs_count(){
  p=Fixture{}; stats_rc=ESP_OK; stats_avail=1000;
  p.acct.c.pulses=1; save_checkpoint_();
  bool first=p.nvs_known && p.cp_failures==0 && p.cp_pref.disk.pulses==1;
  p.cp_ok_ms=7; p.acct.c.pulses=2; stats_rc=ESP_FAIL; save_checkpoint_(); stats_rc=ESP_OK;
  bool skipped=!p.nvs_known && p.cp_failures==1 && p.cp_ok_ms==7 && p.cp_pref.disk.pulses==1 && !p.cp_pref.have;
  if(!(first && skipped)) printf("first %d skipped %d\n", first, skipped);
  check("checkpoint_after_failed_nvs_count", first && skipped);
}
// A voltage quality change with nothing else changed (no energy, runtime below the 15 min floor) is saved by the
// next 5 min checkpoint; a 5 min tick with nothing changed after it writes nothing (no new generation).
void quality_only_checkpoint(){
  p=Fixture{}; stats_rc=ESP_OK; stats_avail=1000;
  p.vq.r.sags=3; p.vq_dirty=true;
  tick_5min();
  uint32_t gen=cp_gen(p.acct.c.flags);
  bool saved=!p.vq_dirty && p.vq_pref.disk.sags==3 && gen!=0 && !checkpoint_failed();
  tick_5min();
  bool idle=cp_gen(p.acct.c.flags)==gen;
  if(!(saved && idle)) printf("saved %d idle %d\n", saved, idle);
  check("quality_only_checkpoint", saved && idle);
}
void live_receipt(){
  struct {RunReceipt receipt; Accounting acct;} p{};
  uint64_t now=66000;
  p.receipt.observe(true, 1000, p.acct, Source::BOOT, 1, true);
  p.acct.add(10000, 0.2f);
  p.acct.add(10000, NAN, false);
  auto read = [&](){
    std::string o;
''' + sj[sj.index("  char rcpt["):sj.index("  char names[",sj.index("  char rcpt["))] + r'''
    return o;
  };
  (void)now;
  std::string s=read();
  bool live=s.find("\"current_run\":{\"elapsed_s\":65,\"kwh\":4.206,\"cost_eur\":0.421,\"unpriced_kwh\":2.103,"
                   "\"cost_partial\":true,\"partial\":true},\"last_run\":null,")==0 &&
            p.receipt.running && !p.receipt.have;
  p.receipt.observe(false,67000,p.acct,Source::USER,2);
  check("live_run_read", live && read().find("\"current_run\":null,")==0 && p.receipt.last.pulses==20000);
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
// /state.json numbers: "key":value, as before for ordinary values; the largest float (39 digits) is whole and keeps
// its comma, a value that does not fit the buffer and a value that is not finite are null.
std::string num(const char *key, float v, const char *fmt){std::string o; json_num_(o, key, v, fmt); return o;}
std::string printed(float v, const char *fmt){char b[64]; snprintf(b, sizeof(b), fmt, (double) v); return b;}
void json_number_members(){
  bool plain=num("power_w",0.0f,"%.1f")=="\"power_w\":0.0," && num("power_w",-12.34f,"%.1f")=="\"power_w\":-12.3," &&
             num("voltage_v",230.46f,"%.1f")=="\"voltage_v\":230.5," && num("current_a",1.2344f,"%.3f")=="\"current_a\":1.234," &&
             []{std::string o; json_num_(o,"x",0.5f); return o;}()=="\"x\":0.50,";
  std::string big=num("voltage_v",3.4028234e38f,"%.1f"), low=num("current_a",-3.4028234e38f,"%.3f");
  bool huge=big=="\"voltage_v\":"+printed(3.4028234e38f,"%.1f")+"," &&
            low=="\"current_a\":"+printed(-3.4028234e38f,"%.3f")+",";
  bool over=num("voltage_v",3.4028234e38f,"%.10f")=="\"voltage_v\":null,";
  bool nan=num("voltage_v",NAN,"%.1f")=="\"voltage_v\":null," && num("power_w",-INFINITY,"%.1f")=="\"power_w\":null,";
  if(!(plain && huge && over && nan)) printf("plain %d huge %d (%s %s) over %d nan %d\n", plain, huge, big.c_str(), low.c_str(), over, nan);
  check("json_number_members", plain && huge && over && nan);
}
// The buffer edge of a number: 47 characters and the terminator fill its 48 bytes and are kept whole; 48 characters
// do not fit and are null, never cut.
void json_number_buffer_edge(){
  const float big=3.4028234e38f;
  std::string fits=printed(big,"%.7f"), over=printed(big,"%.8f");
  bool sizes=fits.size()==47 && over.size()==48;
  bool kept=num("x",big,"%.7f")=="\"x\":"+fits+",";
  bool null=num("x",big,"%.8f")=="\"x\":null,";
  if(!(sizes && kept && null)) printf("sizes %zu %zu kept %d null %d\n", fits.size(), over.size(), kept, null);
  check("json_number_buffer_edge", sizes && kept && null);
}
// Expected load absent: the real learning, threshold choice and alert of on_power in plug_ext.h, with the real
// minutes_ms of glue/ctl.h, the switch, the set threshold (floor) and the learned runs; frames every 2 s.
namespace loadt {
struct Num {float state;};
struct Sw {bool state;};
Num expected_load_threshold{5}, expected_load_delay{1};
Sw expected_load{true};
template<class T> T &id(T &x){return x;}
MINUTES_MS
struct LPref {int saves=0; bool save(const LoadLearn *){saves++; return true;}};
struct LFixture {struct {bool cmd=true;} ctrl; uint64_t on_since=0; LoadAbsent labs{}; RunMin run_min{};
                 LoadLearn learn=learn_blank(); LPref learn_pref;} lp;
int alerts=0; std::string text;
void alert(const char *what, const char *t){if(std::string(what)=="expected load absent"){alerts++; text=t;}}
void frame(float w, uint64_t now, bool trusted=true){
  auto &p=lp;
LOAD_ABSENT
}
// A fresh relay-on at 0 with `runs` learned runs of minimum `run_w`; frames of `w` from `from` to `to` s.
void start(float floor, uint32_t runs, float run_w, bool on=true){
  lp=LFixture{}; alerts=0; text.clear();
  expected_load_threshold.state=floor; expected_load_delay.state=1; expected_load.state=on;
  for(uint32_t k=0; k<runs; k++) learn_add(lp.learn, run_w);
}
void frames(float w, uint64_t from, uint64_t to, bool trusted=true){
  for(uint64_t t=from; t<=to; t+=2) frame(w, t * 1000, trusted);
}
bool has(const char *part){return text.find(part)!=std::string::npos;}
void recovery_frame_before_close(){
  start(5,0,0);
  lp.on_since=120005;
  frame(0,120000);
  bool ignored=!lp.run_min.active && !lp.labs.counting;
  frames(0,122,178);
  frames(90,180,244);
  bool learned=lp.run_min.end(244000,60000,5,lp.learn);
  check("recovery_frame_before_close", ignored && learned && lp.learn.w[0]==90 && !alerts);
}
void expected_load_floor_while_learning(){
  start(5, 0, 0); frames(0, 0, 118); bool before=alerts==0;
  frames(0, 120, 150);
  bool fired=before && alerts==1 && has("below 5.0 W (set) for 1 min");
  if(!fired) printf("alerts %d text '%s'\n", alerts, text.c_str());
  check("expected_load_floor_while_learning", fired);
  start(5, 2, 40); frames(4, 0, 150);
  check("expected_load_floor_with_two_runs", alerts==1 && has("below 5.0 W (set)"));
  start(5, 3, 40); frames(10, 0, 150);
  bool learned=alerts==1 && has("below 20.0 W (learned)");
  start(5, 3, 8); frames(4.5f, 0, 150);  // half the median under the floor: the floor counts
  bool floor=alerts==1 && has("below 5.0 W (set)");
  start(NAN, 3, 40); frames(10, 0, 150);  // no floor: the learned value
  bool nofloor=alerts==1 && has("below 20.0 W (learned)");
  if(!(learned && floor && nofloor)) printf("learned %d floor %d nofloor %d text '%s'\n", learned, floor, nofloor,
                                           text.c_str());
  check("expected_load_learned_from_three_runs", learned && floor && nofloor);
}
// A load that stays on (30 W, relay never opens) with one 3 min dip in the first 6 h segment: one alert, only that
// segment is not learned, the next three are (3 runs after 24 h).
void expected_load_alert_keeps_learning(){
  start(5, 0, 0);
  for(uint64_t t=0; t<=25ull * 3600; t+=2) frame(t >= 3600 && t < 3780 ? 0.0f : 30.0f, t * 1000);
  bool ok=alerts==1 && lp.learn.n==3 && lp.learn_pref.saves==3;
  // An absence that runs over a segment end (8 W, below the learned 20 W) keeps that next segment out too.
  start(5, 3, 40);
  for(uint64_t t=0; t<=13ull * 3600; t+=2) frame(t >= 21000 && t < 22200 ? 8.0f : 40.0f, t * 1000);
  bool span=alerts==1 && lp.learn.n==3;
  for(uint64_t t=13ull * 3600 + 2; t<=19ull * 3600; t+=2) frame(40.0f, t * 1000);
  span=span && lp.learn.n==4 && std::fabs(learn_median(lp.learn) - 40.0f) < 1e-4f;
  if(!(ok && span)) printf("alerts %d learned %u saves %d span %d\n", alerts, (unsigned) lp.learn.n, lp.learn_pref.saves,
                           span);
  check("expected_load_alert_keeps_learning", ok && span);
}
// With 3 runs learned at 40 W the alert threshold is 20 W: a dip to 8 W (above the set 5 W) shorter than the delay
// raises no alert, and the 6 h segment or the run it is in is not learned at 8 W. Without the dip both are learned.
void expected_load_dip_below_alert_threshold(){
  auto run=[](bool dip, uint64_t to){
    start(5, 3, 40);
    for(uint64_t t=0; t<=to; t+=2) frame(dip && t >= 600 && t < 630 ? 8.0f : 40.0f, t * 1000);
  };
  run(true, 6 * 3600 + 62);
  bool seg=alerts==0 && lp.learn.n==3 && lp.learn_pref.saves==0;
  run(false, 6 * 3600 + 62);
  bool seg_ok=lp.learn.n==4;
  run(true, 900);
  bool end=alerts==0 && !lp.run_min.end(900 * 1000, (uint32_t) minutes_ms(expected_load_delay.state),
                                        expected_load_threshold.state, lp.learn) && lp.learn.n==3;
  run(false, 900);
  bool end_ok=lp.run_min.end(900 * 1000, (uint32_t) minutes_ms(expected_load_delay.state),
                             expected_load_threshold.state, lp.learn) && lp.learn.n==4;
  if(!(seg && seg_ok && end && end_ok)) printf("segment %d %d end %d %d learned %u median %.1f\n", seg, seg_ok, end,
                                               end_ok, (unsigned) lp.learn.n, learn_median(lp.learn));
  check("expected_load_dip_below_alert_threshold_segment", seg && seg_ok);
  check("expected_load_dip_below_alert_threshold_end", end && end_ok);
}
// 3 runs learned at 1000 W (alert threshold 500 W), then the appliance draws 40 W (above the set 5 W): each long run
// raises the alert and none is learned, so the learned level stays until "Relearn appliance". A run at 1000 W after
// them is learned.
void expected_load_low_appliance_not_learned(){
  start(5, 3, 1000);
  auto run=[](float w, uint64_t base){  // relay on at `base` s, 15 min of `w`, then off
    lp.ctrl.cmd=true; lp.on_since=base * 1000; lp.run_min=RunMin{};
    frames(w, base, base + 900);
    lp.ctrl.cmd=false; frame(0, (base + 902) * 1000);
    return lp.run_min.end((base + 902) * 1000, (uint32_t) minutes_ms(expected_load_delay.state),
                          expected_load_threshold.state, lp.learn);
  };
  int fired=0; bool kept=true;
  for(int k=0; k<4; k++){
    int before=alerts;
    kept=!run(40, 2000ull * k) && kept && lp.learn.n==3;
    fired+=alerts==before + 1 && has("below 500.0 W (learned)");
  }
  bool back=run(1000, 10000) && lp.learn.n==4;
  if(!(fired==4 && kept && back)) printf("fired %d kept %d back %d learned %u text '%s'\n", fired, kept, back,
                                         (unsigned) lp.learn.n, text.c_str());
  check("expected_load_low_appliance_not_learned", fired==4 && kept && back);
}
void expected_load_alarm_gates(){
  start(5, 0, 0, false); frames(0, 0, 300); bool off=alerts==0;
  start(0, 0, 0); frames(0, 0, 300); bool zero=alerts==0;
  start(5, 0, 0); frames(0, 0, 300, false); bool untrusted=alerts==0;
  start(5, 0, 0); frames(5, 0, 300); bool equal=alerts==0;           // |W| at the threshold is the load
  start(5, 3, 40); frames(20, 0, 300); bool equal_learned=alerts==0;
  start(5, 0, 0); lp.on_since=100000; frames(0, 100, 218); bool grace=alerts==0;
  frames(0, 220, 222); grace=grace && alerts==1;
  start(5, 0, 0); frames(0, 0, 100); frames(0, 110, 168); bool gap=alerts==0;  // a 10 s gap restarts the delay
  frames(0, 170, 172); gap=gap && alerts==1;
  start(5, 2, 40); frames(0, 0, 150); learn_add(lp.learn, 40); frames(0, 152, 400);
  bool once=alerts==1;  // the third run during the episode raises no second alert
  if(!(off && zero && untrusted && equal && equal_learned && grace && gap && once))
    printf("off %d zero %d untrusted %d equal %d %d grace %d gap %d once %d\n", off, zero, untrusted, equal,
           equal_learned, grace, gap, once);
  check("expected_load_alarm_gates", off && zero && untrusted && equal && equal_learned && grace && gap && once);
}
}
// History: the real Hist and hist_ns::tick of plug_ext.h with the real series, a clock that is synced or not, and
// slot writes that only count.
namespace histt {
struct Mutex {};
struct LockGuard {explicit LockGuard(Mutex &){}};
struct ESPTime {
  time_t timestamp{0}; int year{0}, month{0}, day_of_month{0}; bool valid{false};
  bool is_valid() const {return valid;}
};
struct Clock {
  time_t t{0}; bool valid{true};
  ESPTime now() const {
    ESPTime e; struct tm lt{}; localtime_r(&t, &lt);
    e.timestamp=t; e.year=lt.tm_year+1900; e.month=lt.tm_mon+1; e.day_of_month=lt.tm_mday; e.valid=valid; return e;
  }
} ntp_time;
Clock &id(Clock &c){return c;}
// Calibration (cal_store_): the record, its preference and counters of what a change resets.
struct Inputs {int meter=0, temp=0; void invalidate_meter(){meter++;} void invalidate_temp(){temp++;}};
struct RunMinFake {int drops=0; void drop(){drops++;}};
struct HFixture {
  float price=0.20f;
  Accounting acct{}; bool acct_ready=true; struct {ClockState clock=ClockState::SYNCED;} sched;
  Cal cal=cal_default(); Pref<Cal> cal_pref; Inputs in; RunMinFake run_min;
} hp;
int cal_publishes=0;
void cal_publish_(){cal_publishes++;}
HFixture &P(){return hp;}
// The answer stream of the web server: what the formatter prints, in one string.
struct AsyncResponseStream {
  std::string s;
  void print(const char *t){s+=t;}
  __attribute__((format(printf, 2, 3))) void printf(const char *f, ...){
    char b[512]; va_list a; va_start(a, f); vsnprintf(b, sizeof(b), f, a); va_end(a); s+=b;
  }
};
''' + between("struct Hist {", "inline Hist &hist()") + fn("inline Hist &hist() {") + r'''
int slots=0, open_saves=0;
namespace hist_ns {
inline bool write_slot_(char, uint32_t, const Bucket &){slots++; return true;}
inline bool save_open(){open_saves++; return true;}
''' + fn("inline void step_reseed(bool relay_edge) {") + fn("inline void minutes_clear() {") + r'''
''' + ext[ext.index("inline uint32_t day_key_("):ext.index("\n\n", ext.index("inline uint32_t day_key_("))] + "\n" + \
    between("// 10 s tick:", "inline int missing()") + slot_line + fn("template<int N> inline void load_series_(") + \
    fn("template<int N> inline void copy_series_(") + fn("inline void write_buckets_(") + fn("inline void write_json(") + r'''}
''' + fn("inline void cal_store_(") + r'''
void calibration_boot(){
  struct {Cal cal; struct {bool found; Cal data;
    bool load(Cal *out){*out=data; return found;}
  } cal_pref;} p{};
  auto boot=[&](){
    alert_prio=0; logged.clear();
''' + between("  plogic::Cal cal{};", "  p.health_pref =") + r'''
  };
  boot();
  bool empty=!alert_prio && logged.empty() && p.cal.gp==1;
  p.cal_pref.found=true; p.cal_pref.data=cal_default();
  cal_set(p.cal_pref.data,CalField::P,1.05f);
  boot();
  bool valid=!alert_prio && logged.empty() && p.cal.gp==1.05f;
  p.cal_pref.data.check^=1;
  boot();
  check("cal_boot_rejected", empty && valid && p.cal.gp==1 && alert_prio==7 &&
        logged.find("calibration rejected")!=std::string::npos);
}
// A calibration change (saved) re-seeds the load steps, clears the minute energy and marks the open buckets B_CAL; a
// change of the temperature offset only does the same. A failed save changes nothing of that and queues the old
// record again.
void cal_change_resets_history(){
  auto &h=hist();
  auto arm=[&h](){
    h=Hist{}; h.ready=true; h.steps.ready=true; h.minutes.open=true; h.minutes.count=3; open_saves=0;
    for(int k=0; k<4; k++) h.minutes.ring[k]=Minute{k ? 96+k : 100, 5, false};  // open 100, closed 99, 98, 97
    for(auto *b : {&h.hours.b[47], &h.days.b[61], &h.months.b[23]}) b->flags=0;
  };
  auto reset=[&h](){
    return !h.steps.ready && !h.steps.skip && !h.minutes.open && h.minutes.count==0 &&
           h.minutes.clear_why==MinuteClear::CALIBRATION && h.minutes.clear_minute==100 && h.minutes.clear_mask==0xF &&
           (h.hours.b[47].flags & B_CAL) &&
           (h.days.b[61].flags & B_CAL) && (h.months.b[23].flags & B_CAL) && open_saves==1;
  };
  hp=HFixture{}; arm();
  Cal c=hp.cal; cal_set(c, CalField::P, 1.05f); cal_store_(c, "changed");
  bool gain=hp.cal.gp==1.05f && hp.cal_pref.disk.gp==1.05f && reset() && hp.in.meter==1 && hp.in.temp==0 &&
            hp.run_min.drops==1;
  arm();
  c=hp.cal; cal_set(c, CalField::T, 2.0f); cal_store_(c, "changed");
  bool temp=hp.cal.toff==2.0f && reset() && hp.in.temp==1;
  arm(); hp.cal_pref.good=false;
  Cal before=hp.cal; int meter=hp.in.meter, drops=hp.run_min.drops; cal_publishes=0;
  c=hp.cal; cal_set(c, CalField::P, 0.95f); cal_store_(c, "changed");
  bool failed=hp.cal.gp==before.gp && hp.cal.rev==before.rev && h.steps.ready && h.minutes.open && h.minutes.count==3 &&
              h.minutes.clear_why==MinuteClear::NONE &&
              h.hours.b[47].flags==0 && open_saves==0 && hp.in.meter==meter && hp.run_min.drops==drops &&
              hp.cal_pref.have && hp.cal_pref.queued.gp==before.gp && hp.cal_pref.queued.rev==before.rev &&
              cal_publishes==1;  // the old record back in the queue, the entities show it again
  if(!(gain && temp && failed)) printf("gain %d temp %d failed %d\n", gain, temp, failed);
  check("calibration_change_resets_history", gain && temp);
  check("calibration_failed_save_keeps_history", failed);
}
// GET /history.json?series=power: the real formatter. The load steps follow the 10 s bins, oldest first, times in ms
// since boot like uptime_ms, then the minute energy, newest first; none is an empty list. Each answer is also printed
// as a JSON line for the parse check.
std::string power_answer(const char *name){
  AsyncResponseStream st; hist_ns::write_json(&st, "power");
  printf("JSON %s %s\n", name, st.s.c_str());
  return st.s;
}
void history_power_steps(){
  hist()=Hist{};
  auto &h=hist();
  h.ring.frame(100, 0); h.ring.frame(100, 2000); h.ring.tick(10000);
  const std::string head="{\"series\":\"power\",\"step_s\":10,\"uptime_ms\":1000,\"items\":[[100.0,2,0]]";
  bool none=power_answer("history_power_steps_0")==head+",\"steps\":[],\"open_utc_s\":null,\"minutes\":[],\"cleared\":null}";
  // Four entries, the oldest at ring[1] (the ring has wrapped).
  h.steps.ring[1]=LoadStep{30000, 100, 160, 3};
  h.steps.ring[2]=LoadStep{50000, 160, -40, 4};
  h.steps.ring[3]=LoadStep{90000, -40, 32767, 5};
  h.steps.ring[0]=LoadStep{5000000000ull, -32768, 0, 6};
  h.steps.head=1; h.steps.count=4;
  std::string four=power_answer("history_power_steps_4");
  bool all=four==head+",\"steps\":[{\"seq\":3,\"ms\":30000,\"from_w\":100,\"to_w\":160},"
    "{\"seq\":4,\"ms\":50000,\"from_w\":160,\"to_w\":-40},{\"seq\":5,\"ms\":90000,\"from_w\":-40,\"to_w\":32767},"
    "{\"seq\":6,\"ms\":5000000000,\"from_w\":-32768,\"to_w\":0}],\"open_utc_s\":null,\"minutes\":[],\"cleared\":null}";
  check("history_power_no_steps", none);
  check("history_power_four_steps_oldest_first", all);
}
// The minute energy: keys are the UTC start of the minute in epoch seconds, Wh by the accounting's conversion, the
// partial flag as in the buckets (2); a minute without acquisitions (here 29959998) is absent, a measured zero is 0.
// "open_utc_s" is the open minute the list counts back from, null without one.
void history_power_minutes(){
  hist()=Hist{};
  auto &h=hist();
  const std::string head="{\"series\":\"power\",\"step_s\":10,\"uptime_ms\":1000,\"items\":[],\"steps\":[]";
  bool none=power_answer("history_power_minutes_0")==head+",\"open_utc_s\":null,\"minutes\":[],\"cleared\":null}";
  // Three closed minutes around a wrapped ring: the open one at ring[1], the newest closed at ring[0].
  h.minutes.ring[1]=Minute{29960001, 9, true};
  h.minutes.ring[0]=Minute{29960000, 1000, false};
  h.minutes.ring[3]=Minute{29959999, 0, false};
  h.minutes.ring[2]=Minute{29959997, 47, true};
  h.minutes.head=1; h.minutes.count=3; h.minutes.open=true;
  bool three=power_answer("history_power_minutes_3")==head+",\"open_utc_s\":1797600060,\"minutes\":[{\"utc_s\":1797600000,\"wh\":210.306,"
    "\"f\":0},{\"utc_s\":1797599940,\"wh\":0.000,\"f\":0},{\"utc_s\":1797599820,\"wh\":9.884,\"f\":2}],"
    "\"cleared\":null}";
  // The last clear that dropped minutes: the newest dropped minute (UTC start), the mask of the dropped minutes back
  // from it (bit k: k minutes before) and the reason; none before one.
  h.minutes.clear_minute=29959999; h.minutes.clear_mask=0x9; h.minutes.clear_why=MinuteClear::CALIBRATION;
  bool cal=power_answer("history_power_minutes_cleared_3")==head+",\"open_utc_s\":1797600060,\"minutes\":[{\"utc_s\":1797600000,"
    "\"wh\":210.306,\"f\":0},{\"utc_s\":1797599940,\"wh\":0.000,\"f\":0},{\"utc_s\":1797599820,\"wh\":9.884,\"f\":2}],"
    "\"cleared\":{\"utc_s\":1797599940,\"mask\":9,\"why\":\"calibration\"}}";
  h.minutes.count=0; h.minutes.clear_minute=29960001; h.minutes.clear_mask=0xF; h.minutes.clear_why=MinuteClear::CLOCK;
  bool clock=power_answer("history_power_minutes_cleared_0")==head+",\"open_utc_s\":1797600060,\"minutes\":[],"
    "\"cleared\":{\"utc_s\":1797600060,\"mask\":15,\"why\":\"clock\"}}";
  check("history_power_no_minutes", none);
  check("history_power_three_minutes_newest_first", three);
  check("history_power_cleared_reason_and_minute", cal && clock);
}
bool partial(uint32_t flags){return (flags & B_PARTIAL) != 0;}
// One counted 10 s step (10 Wh) at epoch t with the clock in state `c`.
void step(time_t t, ClockState c=ClockState::SYNCED){
  hp.acct.c.pulses += (uint64_t) (PULSES_PER_KWH / 100); hp.acct.c.cost += 0.002;
  hp.sched.clock=c; ntp_time.t=t; hist_ns::tick();
}
// The first period after a boot (nothing rebuilt) and the first one after ticks without a synced clock that had
// energy are partial: the energy before them was not counted. A clean period after them is not, and other flags stay.
void first_period_partial(){
  hist()=Hist{}; hist().ready=true; hp=HFixture{};
  const time_t E=1800000000;  // an hour start
  step(E); step(E + 10);
  auto &h=hist();
  bool boot=h.hours.b[47].key==(uint32_t) (E / 3600) && partial(h.hours.b[47].flags) && partial(h.days.b[61].flags) &&
            partial(h.months.b[23].flags) && h.hours.b[47].kwh > 0.0f;
  step(E + 3600);
  bool clean=h.hours.b[47].flags==0 && partial(h.hours.b[46].flags) && partial(h.days.b[61].flags);
  h.days.b[61].flags=B_CAL; h.months.b[23].flags=0;  // the day and month start clean again
  step(E + 3610, ClockState::NOT_SYNCED);
  ntp_time.valid=false; step(E + 3620); ntp_time.valid=true;
  float before=h.hours.b[47].kwh;
  step(E + 2 * 3600 + 20);
  bool gap=h.hours.b[47].key==(uint32_t) (E / 3600 + 2) && partial(h.hours.b[47].flags) &&
           h.hours.b[46].kwh==before && partial(h.days.b[61].flags) && (h.days.b[61].flags & B_CAL) &&
           partial(h.months.b[23].flags);
  step(E + 3 * 3600);
  bool clean2=h.hours.b[47].flags==0;
  if(!(boot && clean && gap && clean2)) printf("boot %d clean %d gap %d clean2 %d\n", boot, clean, gap, clean2);
  check("history_first_period_after_boot_partial", boot && clean);
  check("history_first_period_after_unsynced_partial", gap && clean2);
}
// The period open when the clock is lost loses the energy up to the next counted tick: it is sealed partial (here a
// clean day D, then ticks after a clock step back, then the clock synced again on day D + 1).
void period_open_at_clock_loss_partial(){
  hist()=Hist{}; hist().ready=true; hp=HFixture{};
  const time_t E=1800000000;
  step(E); step(E + 10);
  auto &h=hist();
  uint32_t day=h.days.b[61].key;
  h.hours.b[47].flags=0; h.days.b[61].flags=B_CAL; h.months.b[23].flags=0;  // as if they had started before the boot
  for(int i=0; i<100; i++) step(E + 20 + 10 * i);
  bool clean=h.days.b[61].flags==B_CAL;
  for(int i=0; i<30; i++) step(E + 2000 + 10 * i, ClockState::STEPPED_BACK);
  step(E + 86400 + 5000); step(E + 86400 + 5010);
  bool sealed=h.days.b[60].key==day && partial(h.days.b[60].flags) && (h.days.b[60].flags & B_CAL) &&
              partial(h.days.b[61].flags) && partial(h.months.b[23].flags);
  if(!(clean && sealed)) printf("clean %d sealed %d (day flags %u)\n", clean, sealed, (unsigned) h.days.b[60].flags);
  check("history_period_open_at_clock_loss_partial", clean && sealed);
}
// The clock is lost in the last hour of a month and synced again in the next month: the hour, the day and the month
// open at the loss are all sealed partial (other flags stay), and the ones the resumed counting opens are partial.
void every_period_open_at_clock_loss_partial(){
  hist()=Hist{}; hist().ready=true; hp=HFixture{};
  const time_t E=1801429200;  // 2027-01-31 23:00 in the test zone
  step(E); step(E + 10);
  auto &h=hist();
  uint32_t hour=h.hours.b[47].key, day=h.days.b[61].key, month=h.months.b[23].key;
  h.hours.b[47].flags=0; h.days.b[61].flags=B_CAL; h.months.b[23].flags=0;  // as if they had started before the boot
  for(int i=0; i<10; i++) step(E + 20 + 10 * i);
  bool clean=h.hours.b[47].flags==0 && h.days.b[61].flags==B_CAL && h.months.b[23].flags==0;
  for(int i=0; i<10; i++) step(E + 600 + 10 * i, ClockState::NOT_SYNCED);
  step(E + 3600 + 60); step(E + 3600 + 70);
  bool sealed=h.hours.b[46].key==hour && partial(h.hours.b[46].flags) && h.days.b[60].key==day &&
              partial(h.days.b[60].flags) && (h.days.b[60].flags & B_CAL) && h.months.b[22].key==month &&
              partial(h.months.b[22].flags) && partial(h.hours.b[47].flags) && partial(h.days.b[61].flags) &&
              partial(h.months.b[23].flags);
  if(!(clean && sealed)) printf("clean %d sealed %d (flags hour %u day %u month %u)\n", clean, sealed,
                                (unsigned) h.hours.b[46].flags, (unsigned) h.days.b[60].flags, (unsigned) h.months.b[22].flags);
  check("history_every_period_open_at_clock_loss_partial", clean && sealed);
}
// One 10 s tick at epoch t without energy (an idle load: the pulses stay).
void idle(time_t t, ClockState c=ClockState::SYNCED){
  hp.sched.clock=c; ntp_time.t=t; hist_ns::tick();
}
// Ticks without a synced clock lose only the energy that came in them: a clock lost and regained with no pulse in
// between (in the same hour and across an hour) leaves the hour, day and month whole, so the day stays in the health
// baseline; pulses in those ticks (also only after an idle first one) make the periods open at the loss and the ones
// counted after them partial; the first counted tick after a boot is partial also when nothing moved since the boot.
void clock_loss_partial_only_with_lost_energy(){
  hist()=Hist{}; hist().ready=true; hp=HFixture{};
  const time_t E=1800000000;  // an hour start
  step(E); step(E + 10); step(E + 3600);
  auto &h=hist();
  h.days.b[61].flags=B_CAL; h.months.b[23].flags=0;  // the day and month start clean again
  for(int i=0; i<5; i++) idle(E + 3610 + 10 * i, ClockState::NOT_SYNCED);
  idle(E + 3700);
  bool same=h.hours.b[47].key==(uint32_t) (E / 3600 + 1) && h.hours.b[47].flags==0 && h.days.b[61].flags==B_CAL &&
            h.months.b[23].flags==0;
  h.days.b[61].flags=0;
  for(int i=0; i<5; i++) idle(E + 7180 + 10 * i, ClockState::NOT_SYNCED);  // across the hour
  idle(E + 7240);
  bool across=h.hours.b[46].key==(uint32_t) (E / 3600 + 1) && h.hours.b[46].flags==0 &&
              h.hours.b[47].key==(uint32_t) (E / 3600 + 2) && h.hours.b[47].flags==0 && h.days.b[61].flags==0 &&
              h.months.b[23].flags==0 && day_eligible(h.days.b[61], 0);
  // Idle when the clock is lost, then pulses on a later tick without a synced clock, then synced in the next hour.
  step(E + 7250);
  idle(E + 7260, ClockState::NOT_SYNCED); step(E + 7270, ClockState::NOT_SYNCED);
  idle(E + 3 * 3600 + 10);
  bool lost=h.hours.b[46].key==(uint32_t) (E / 3600 + 2) && partial(h.hours.b[46].flags) &&
            partial(h.hours.b[47].flags) && partial(h.days.b[61].flags) && partial(h.months.b[23].flags) &&
            !day_eligible(h.days.b[61], 0);
  hist()=Hist{}; hist().ready=true; hp=HFixture{};
  idle(E, ClockState::NOT_SYNCED); idle(E + 10, ClockState::NOT_SYNCED); idle(E + 20);
  bool boot=h.hours.b[47].key==(uint32_t) (E / 3600) && partial(h.hours.b[47].flags) && partial(h.days.b[61].flags) &&
            partial(h.months.b[23].flags);
  if(!(same && across && lost && boot)) printf("same %d across %d lost %d boot %d\n", same, across, lost, boot);
  check("history_clock_loss_without_energy_not_partial", same && across);
  check("history_clock_loss_energy_in_unsynced_ticks_partial", lost);
  check("history_first_counted_after_boot_partial_when_idle", boot);
}
void midnight_split(){
  hist()=Hist{}; hist().ready=true; hp=HFixture{}; ntp_time.valid=true;
  const time_t D=1800396000;
  step(D-15); step(D-5);
  double old=hist().days.b[61].kwh;
  auto take=[](time_t ts,uint32_t d){
    ntp_time.t=ts;
    auto &p=hp; bool dated=true;
    [[maybe_unused]] auto t=ntp_time.now();
''' + (lambda s:s[s.index("  p.acct.add("):s.index("  hist_ns::energy_minute(")])(Path("work/glue/energy.h").read_text()) + r'''
  };
  take(D-2,3); take(D+2,1); ntp_time.t=D+5; hist_ns::tick();
  auto &h=hist();
  check("midnight_split", std::fabs((h.days.b[60].kwh-old)*PULSES_PER_KWH-3)<0.001 &&
    std::fabs(h.days.b[61].kwh*PULSES_PER_KWH-1)<0.001 &&
    std::fabs(h.hours.b[47].eur*PULSES_PER_KWH-0.20)<0.001);
}
// Undated energy (no valid clock at the acquisition) between two counted ticks, with the clock synced again at the
// second: it is in no bucket, only the dated energy of the interval is counted, and the buckets open before and after
// that tick are partial.
void undated_between_ticks(){
  hist()=Hist{}; hist().ready=true; hp=HFixture{}; ntp_time.valid=true;
  const time_t E=1800000000;  // an hour start
  step(E); step(E + 10); step(E + 3600);
  hp.acct.add(3, NAN, false); hp.acct.add(2, 0.2f, true);
  ntp_time.t=E + 7200; hist_ns::tick();
  auto &b=hist().hours.b;
  check("undated_between_ticks", partial(b[46].flags) && partial(b[47].flags) &&
        std::fabs(b[47].kwh * PULSES_PER_KWH - 2) < 0.001 && b[47].eur > 0);
}
// The same with the second tick the first of a new local day: the day before and the new day are partial, as are
// the hour before and the new hour, which holds only the dated energy.
void undated_before_midnight(){
  hist()=Hist{}; hist().ready=true; hp=HFixture{}; ntp_time.valid=true;
  const time_t D=1800396000;  // 2027-01-20 00:00 local time
  step(D - 2 * 86400); step(D - 2 * 86400 + 10); step(D - 86400 + 3600); step(D - 3600); step(D - 10);
  auto &h=hist();
  bool clean=h.days.b[61].flags==0 && h.hours.b[47].flags==0;
  hp.acct.add(3, NAN, false); hp.acct.add(2, 0.2f, true);
  ntp_time.t=D + 5; hist_ns::tick();
  check("undated_before_midnight", clean && partial(h.days.b[60].flags) && partial(h.days.b[61].flags) &&
        partial(h.hours.b[46].flags) && partial(h.hours.b[47].flags) &&
        std::fabs(h.hours.b[47].kwh * PULSES_PER_KWH - 2) < 0.001);
}
// Clock loss and recovery on the real history tick, checkpoint and 5 min tick: dated energy, then energy without a
// valid clock across a tick with the clock stepped back and up to the tick where it is synced again (with dated
// energy in that interval too), a sag meanwhile, then dated energy. The acquisitions are Accounting::add with the
// dated flag on_energy gives them (on_energy itself is tested in glue_test.py). Only the dated energy is in the hour
// (partial), the lifetime total, cost and unpriced energy are exact, and the next 5 min tick saves all of it: at once
// with a clean save, or with a failed totals write first (the extra values and the sag record are saved by it, the
// totals stay changed and the following 5 min tick saves them). A 5 min tick with nothing changed after it writes
// nothing.
void clock_loss_recovery_checkpoint(bool fail){
  hist()=Hist{}; hist().ready=true; hp=HFixture{}; ntp_time.valid=true;
  p=Fixture{}; stats_rc=ESP_OK; stats_avail=1000; open_ok=true;
  const time_t E=1800000000;  // an hour start
  const uint32_t D=(uint32_t) (PULSES_PER_KWH / 100);  // 10 Wh
  auto tick=[](time_t t, ClockState c){hp.acct=p.acct; hp.sched.clock=c; ntp_time.t=t; hist_ns::tick();};
  tick(E, ClockState::SYNCED);
  p.acct.add(D, 0.2f, true); tick(E + 10, ClockState::SYNCED);
  p.acct.add(D, 0.2f, true); tick(E + 3600, ClockState::SYNCED);
  tick_5min();
  auto &b=hist().hours.b;
  bool before=b[47].flags==0 && p.cp_pref.disk.pulses==2 * D && !checkpoint_failed() && !p.acct.want_save();
  p.acct.add(3, NAN, false); tick(E + 3610, ClockState::STEPPED_BACK);
  p.vq.r.sags=1; p.vq_dirty=true;
  p.acct.add(4, NAN, false); p.acct.add(5, 0.2f, true); tick(E + 3620, ClockState::SYNCED);
  p.acct.add(D, 0.2f, true); tick(E + 3630, ClockState::SYNCED);
  const uint64_t total=3 * D + 12;
  bool counted=p.acct.c.pulses==total && p.acct.x.unpriced==7 &&
               std::fabs(p.acct.c.cost - (3 * D + 5) / PULSES_PER_KWH * 0.2) < 1e-9 &&
               partial(b[47].flags) && std::fabs(b[47].kwh * PULSES_PER_KWH - (2 * D + 5)) < 0.01;
  bool failed=true;
  if(fail){
    p.cp_pref.good=false; tick_5min(); p.cp_pref.good=true;
    failed=checkpoint_failed() && p.cp_pref.disk.pulses==2 * D && p.extra_pref.disk.unpriced==7 && !p.vq_dirty &&
           p.vq_pref.disk.sags==1 && p.acct.want_save();
  }
  tick_5min();
  uint32_t gen=cp_gen(p.acct.c.flags);
  bool saved=!checkpoint_failed() && p.cp_pref.disk.pulses==total && p.extra_pref.disk.unpriced==7 && !p.vq_dirty &&
             p.vq_pref.disk.sags==1 && !p.acct.want_save() && gen!=0;
  tick_5min();
  bool idle=cp_gen(p.acct.c.flags)==gen;
  if(!(before && counted && failed && saved && idle))
    printf("before %d counted %d failed %d saved %d idle %d\n", before, counted, failed, saved, idle);
  check(fail ? "clock_loss_recovery_failed_save" : "clock_loss_recovery_clean_save",
        before && counted && failed && saved && idle);
}
// A boot: the series rebuilt from the saved slots and open buckets, then the first ticks. A rebuilt open bucket that
// continues stays partial; a newest sealed slot (no open bucket saved) stays as sealed and the next period, the first
// one counted, is partial.
void hist_boot(const Bucket &oh, const Bucket &od, const Bucket &om){
  hist()=Hist{}; hist().ready=true; hist().nvs_ok=true; hp=HFixture{};
  hist_ns::load_series_<48>('h', hist().hours, oh);
  hist_ns::load_series_<62>('d', hist().days, od);
  hist_ns::load_series_<24>('m', hist().months, om);
}
void boot_after_rebuild(){
  const time_t E=1800000000;
  nvs.clear(); fail_set=fail_erase=""; open_fail=commit_fail=false;
  ntp_time.t=E; ESPTime t=ntp_time.now();
  uint32_t hk=(uint32_t) (E / 3600), dk=hist_ns::day_key_(t), mk=hist_ns::month_key_(t);
  hist_boot(Bucket{hk, 0.5f, 0.1f, 0}, Bucket{dk, 2.0f, 0.4f, 0}, Bucket{mk, 9.0f, 1.8f, 0});
  auto &h=hist();
  step(E + 20); step(E + 30);
  bool cont=h.hours.b[47].key==hk && partial(h.hours.b[47].flags) && h.hours.b[47].kwh > 0.5f &&
            h.days.b[61].key==dk && partial(h.days.b[61].flags) && h.months.b[23].key==mk && partial(h.months.b[23].flags);
  step(E + 3600);
  cont=cont && h.hours.b[47].flags==0 && partial(h.hours.b[46].flags);
  Bucket sealed{hk - 1, 0.7f, 0.2f, 0};
  SlotRec r=seal(sealed); char name[8]; hist_ns::slot_name_('h', sealed.key % 48, name);
  nvs_set_blob(1, name, &r, sizeof(r));
  hist_boot(Bucket{}, Bucket{}, Bucket{});
  bool kept=h.hours.b[47].key==hk - 1 && h.hours.b[47].flags==0;
  step(E + 20); step(E + 30);
  bool next=h.hours.b[46].key==hk - 1 && h.hours.b[46].flags==0 && h.hours.b[46].kwh==0.7f &&
            h.hours.b[47].key==hk && partial(h.hours.b[47].flags) && partial(h.days.b[61].flags);
  // Ticks without a synced clock after that boot leave the newest sealed slot as it was sealed, also once it closes.
  hist_boot(Bucket{}, Bucket{}, Bucket{});
  for(int i=0; i<5; i++) step(E + 20 + 10 * i, ClockState::NOT_SYNCED);
  bool unsynced=h.hours.b[47].key==hk - 1 && h.hours.b[47].flags==0;
  step(E + 80); step(E + 90);
  unsynced=unsynced && h.hours.b[46].key==hk - 1 && h.hours.b[46].flags==0 && partial(h.hours.b[47].flags);
  nvs.clear();
  if(!(cont && kept && next && unsynced)) printf("cont %d kept %d next %d unsynced %d\n", cont, kept, next, unsynced);
  check("history_boot_rebuilt_open_continues_partial", cont);
  check("history_boot_after_sealed_slot_next_partial", kept && next);
  check("history_sealed_slot_kept_through_unsynced_ticks", unsynced);
}
}
}
namespace plugext {
// The scheduler lines of boot() in plug_ext.h (saved high-water minute, applied schedule set) against stub entities.
namespace schedt {
struct Prefs {template<class T> PrefTag make_preference(uint32_t, bool){return {};}} prefs_, *global_preferences=&prefs_;
uint32_t fnv1_hash(const char *){return 0;}
int sched_last_event=0, sched2_last_event=0, sunset_last_event=0, sunrise_last_event=0;
struct Num {float state=0;} sched_on_hour, sched_on_minute, sched_off_hour, sched_off_minute, sched2_on_hour,
    sched2_on_minute, sched2_off_hour, sched2_off_minute;
namespace datetime {
struct TimeEntity {
  struct Call {Call &set_time(uint8_t, uint8_t, uint8_t){return *this;} void perform(){}};
  Call make_call(){return {};}
};
}
datetime::TimeEntity sched_on_time, sched_off_time, sched2_on_time, sched2_off_time;
#define id(x) (x)
void boot_sched(){
SCHED_BOOT
}
#undef id
// A boot with high-water minute 100 and an applied set A in flash, then the first valid time at minute 107 with a
// missed OFF at minute 105: with A still applied the OFF is carried out; with a set B applied before that time (no
// time sync yet) it is a change, which acts on nothing at once. Also after a restart before that time: the record says
// the scheduler had adopted A (hash | 1), the flash holds B, so B is a change at the first valid time (the same holds
// for a set applied after the sync whose record write was lost, and for a failed save of the set).
void applied_before_sync_is_a_change(){
  Scheduler::Result r[3]; int64_t hw[3];
  for(int changed=0; changed<3; changed++){
    p=Fixture{}; p.sched_pref.disk=SchedRecord{SCHED_VERSION, 0, 100}; p.sched_cfg_pref.disk=sched(false);
    if(changed==2){
      p.sched_pref.disk=SchedRecord{SCHED_VERSION, sched_cfg_hash(sched(false)) | 1u, 100};
      p.sched_cfg_pref.disk=sched(true);
    }
    entities=p.sched_cfg_pref.disk;
    boot_sched();
    if(changed==1) p.sched_cfg=sched(true);
    Event ev[]={{105*60, 0, false}}; Pick pick;
    r[changed]=p.sched.step(ev, 1, 107*60, true, sched_cfg_hash(p.sched_cfg), false, pick);
    hw[changed]=p.sched.hw_min;
  }
  if(!(r[0]==Scheduler::ACT && r[1]==Scheduler::NONE && hw[1]==107 && r[2]==Scheduler::NONE && hw[2]==107))
    printf("same set %d, changed set %d hw %lld, changed before a restart %d hw %lld\n", r[0], r[1], (long long) hw[1],
           r[2], (long long) hw[2]);
  check("schedule_same_set_applies_missed_off_at_boot", r[0]==Scheduler::ACT);
  check("schedule_applied_before_sync_is_a_change", r[1]==Scheduler::NONE && hw[1]==107);
  check("schedule_applied_before_restart_is_a_change", r[2]==Scheduler::NONE && hw[2]==107);
}
// The record write of schedule_tick (its hw_dirty block), then boots from what it wrote. An older record (no adopted
// set) is written again with the set in flash at the first tick, and the next boot with that set still carries out a
// missed OFF; a set B put in flash before the next restart (no valid time in between) is a change at the first valid
// time of the boot after it, and the record written then carries B.
void tick_save(){
SCHED_SAVE
}
void record_written_by_tick(){
  p=Fixture{}; p.sched_pref.disk=SchedRecord{SCHED_VERSION, 0, 100}; p.sched_cfg_pref.disk=sched(false);
  entities=sched(false);
  boot_sched(); tick_save(); p.sched_pref.sync();
  SchedRecord up=p.sched_pref.disk;
  bool upgraded=up.version==SCHED_VERSION && up.cfg==(sched_cfg_hash(sched(false)) | 1u) && up.hw_min==100 &&
                !p.sched.hw_dirty;
  Event ev[]={{105*60, 0, false}}; Pick pick;
  auto reboot=[&](const SchedCfg &flash){
    SchedRecord rec=p.sched_pref.disk; p=Fixture{}; p.sched_pref.disk=rec; p.sched_cfg_pref.disk=flash; entities=flash;
    boot_sched();
    return p.sched.step(ev, 1, 107*60, true, sched_cfg_hash(p.sched_cfg), false, pick);
  };
  auto same=reboot(sched(false));
  p.sched_pref.disk=up;
  auto changed=reboot(sched(true));
  tick_save(); p.sched_pref.sync();
  SchedRecord after=p.sched_pref.disk;
  bool carried=changed==Scheduler::NONE && after.cfg==(sched_cfg_hash(sched(true)) | 1u) && after.hw_min==107;
  if(!(upgraded && same==Scheduler::ACT && carried))
    printf("upgraded cfg %08x hw %lld, same set %d, changed set %d record cfg %08x hw %lld\n", (unsigned) up.cfg,
           (long long) up.hw_min, same, changed, (unsigned) after.cfg, (long long) after.hw_min);
  check("schedule_old_record_upgraded_at_first_tick", upgraded && same==Scheduler::ACT);
  check("schedule_record_written_carries_adopted_set", carried);
}
// The log of a skipped missed event (the SKIPPED branch of schedule_tick) names its cause: a missed ON is skipped
// after the boot, after the clock came back (not valid or stepped back before) or after a clock jump, with or without
// a switch by hand; a missed OFF is skipped only after a switch by hand in this boot.
// The line is the format string followed by its arguments (the slot name), each after " | ".
template<class T, class... A> void skip_sink_(T&&, const char *fmt, A&&... a){
  logged += fmt; ((logged += " | ", logged += a), ...); logged += '\n';
}
std::string skip_log(const Event &e, int64_t now_min, bool user_acted){
  static const char *const SLOT[4]={"schedule", "schedule 2", "sunset", "sunrise"};
  Pick pick; logged.clear();
  auto r=p.sched.step(&e, 1, now_min*60, true, 1, user_acted, pick);
#undef ESP_LOGI
#define ESP_LOGI(...) skip_sink_(__VA_ARGS__)
  if(r==Scheduler::ACT){
SKIPPED_LOG
#undef ESP_LOGI
#define ESP_LOGI(...) log_sink_(__VA_ARGS__)
  return r==Scheduler::SKIPPED ? logged : std::string("not skipped");
}
void boot_sched_at(int64_t hw){p=Fixture{}; p.sched.hw_min=hw; p.sched.cfg=1; p.sched.cfg_known=true;}
void skipped_log_names_cause(){
  const std::string hand="schedule: missed off (%s) not applied: the relay was switched by hand in this boot | schedule\n";
  const std::string on_boot="schedule: missed on (%s) skipped after the boot: no catch-up | ";
  const std::string back="schedule: missed on (%s) skipped after the clock came back: no catch-up | ";
  boot_sched_at(100);
  std::string boot=skip_log({105*60, 0, true}, 107, false);
  Pick pick; p.sched.step(nullptr, 0, 0, false, 1, false, pick);
  std::string resume=skip_log({109*60, 1, true}, 110, false);
  p.sched.step(nullptr, 0, 111*60, true, 1, false, pick);
  std::string jump=skip_log({118*60, 2, true}, 120, false);
  p.sched.step(nullptr, 0, 115*60, true, 1, false, pick);  // stepped back below the high-water minute 120
  std::string stepped=skip_log({121*60, 3, true}, 122, false);
  boot_sched_at(100);
  std::string off_hand=skip_log({105*60, 0, false}, 107, true);
  boot_sched_at(100);
  std::string on_hand=skip_log({105*60, 0, true}, 107, true);
  bool ok=boot==on_boot + "schedule\n" && resume==back + "schedule 2\n" &&
          jump=="schedule: missed on (%s) skipped after a clock jump: no catch-up | sunset\n" &&
          stepped==back + "sunrise\n" && off_hand==hand && on_hand==boot;
  if(!ok) printf("boot %sresume %sjump %sstepped back %soff by hand %son by hand %s", boot.c_str(), resume.c_str(),
                 jump.c_str(), stepped.c_str(), off_hand.c_str(), on_hand.c_str());
  check("schedule_skipped_log_names_cause", ok);
}
}
}
int main(){
  using namespace plugext;
  prov_failed_login_write();
  prov_failed_boot_cleanup();
  prov_staging_room();
  prov_staging_room_counts_terminator();
  off_in();
  loadt::expected_load_floor_while_learning();
  nonce_test::run();
  loadt::expected_load_alarm_gates();
  loadt::expected_load_alert_keeps_learning();
  loadt::expected_load_dip_below_alert_threshold();
  loadt::expected_load_low_appliance_not_learned();
  json_number_members();
  json_number_buffer_edge();
  histt::calibration_boot();
  histt::first_period_partial();
  histt::period_open_at_clock_loss_partial();
  histt::every_period_open_at_clock_loss_partial();
  histt::clock_loss_partial_only_with_lost_energy();
  histt::midnight_split();
  histt::undated_between_ticks();
  histt::undated_before_midnight();
  histt::clock_loss_recovery_checkpoint(false);
  histt::clock_loss_recovery_checkpoint(true);
  histt::boot_after_rebuild();
  histt::history_power_steps();
  live_receipt();
  histt::history_power_minutes();
  histt::cal_change_resets_history();
  checkpoint_failed_sensor();
  checkpoint_after_failed_nvs_count();
  quality_only_checkpoint();
  next_event_text();
  cal();
  loadt::recovery_frame_before_close();
  load_while_off_priority();
  checkpoint_generation();
  schedule_failed_save();
  schedt::applied_before_sync_is_a_change();
  schedt::skipped_log_names_cause();
  schedt::record_written_by_tick();
  printf("passed %d failed %d\n", passed, failed);
  return failed ? 1 : 0;
}
'''
src = src.replace("ALERT_CALL", re.search(r'alert\("load detected while off",[^;]+;', ext)[0])
src = src.replace("CP_FAILED_LAMBDA", lam("Checkpoint failed"))
la = ext.index("  if (!id(expected_load).state && p.run_min.active)")
src = src.replace("LOAD_ABSENT", ext[la:ext.index("  if (trusted) {\n", la)])
ctl = Path("work/glue/ctl.h").read_text()
src = src.replace("MINUTES_MS", ctl[ctl.index("inline float minutes_ms("):ctl.index("\n", ctl.index("inline float minutes_ms("))])
i = ext.index('p.next_event = "clock not synced"')
src = src.replace("PREVIEW", ext[ext.rindex("  if (", 0, i):ext.index("\n}\n", i)])
src = src.replace("SCHED_BOOT", between("  p.sched_pref = global_preferences", "  // Night times"))
src = src.replace("SCHED_SAVE", between("  if (p.sched.hw_dirty) {", "  if (r == plogic::Scheduler::ACT) {"))
src = src.replace("SKIPPED_LOG", between("  } else if (r == plogic::Scheduler::SKIPPED) {", "  // The text: only on a time synced"))
with tempfile.TemporaryDirectory() as d:
    p = Path(d) / "ext.cpp"
    p.write_text(src)
    exe = Path(d) / "ext"
    subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-Iwork", str(p),
                    "-o", str(exe)], check=True)
    r = subprocess.run([exe], env=dict(os.environ, TZ="TST-2TDT,M3.5.0/3,M10.5.0/4"), stdout=subprocess.PIPE, text=True)
# "JSON <name>_<entries> <answer>": the answer must parse as JSON with that many load steps, each with exactly
# seq, ms, from_w and to_w (history_power_steps_*), or that many minutes, each with exactly utc_s, wh and f
# (history_power_minutes_*), "open_utc_s" an integer or null and "cleared" null or exactly an integer "utc_s", a
# "mask" (an odd integer up to 15: the newest dropped minute is always in it) and a "why" of "calibration" or "clock".
# These checks are added to the program's summary.
passed = failed = 0
summary = None
for line in r.stdout.splitlines():
    if line.startswith("JSON "):
        _, name, payload = line.split(" ", 2)
        try:
            d = json.loads(payload)
            field, keys = ("minutes", {"utc_s", "wh", "f"}) if name.startswith("history_power_minutes_") else \
                ("steps", {"seq", "ms", "from_w", "to_w"})
            items = d.get(field)
            ok = isinstance(items, list) and len(items) == int(name.rsplit("_", 1)[1]) and \
                all(set(e) == keys for e in items) and "open_utc_s" in d and \
                (d["open_utc_s"] is None or type(d["open_utc_s"]) is int) and "cleared" in d and \
                (d["cleared"] is None or (isinstance(d["cleared"], dict) and
                                          set(d["cleared"]) == {"utc_s", "mask", "why"} and
                                          type(d["cleared"]["utc_s"]) is int and
                                          type(d["cleared"]["mask"]) is int and d["cleared"]["mask"] in range(1, 16, 2) and
                                          d["cleared"]["why"] in ("calibration", "clock")))
        except ValueError:
            ok = False
        print(("PASS " if ok else "FAIL ") + name + "_valid_json")
        passed, failed = passed + ok, failed + (not ok)
    elif re.fullmatch(r"passed \d+ failed \d+", line):
        summary = [int(x) for x in re.findall(r"\d+", line)]
    else:
        print(line)
if summary is None:
    raise SystemExit(r.returncode or 1)
print(f"passed {summary[0] + passed} failed {summary[1] + failed}")
raise SystemExit(r.returncode or (1 if failed else 0))
