from pathlib import Path
import tempfile, os, subprocess
# The glue of plug_ext.h is compiled from its fragments under work/glue (no text extraction). SSH and the
# scrape handler are still taken from their component sources, the result branch of alert_pump_, the NVS count
# (nvs_tick_, before a history slot), eval_protection_ with on_power up to it and on_temperature, the boot line of
# the relay the boot report says was wanted, the boot lines that seed a run kept on through the upload restart, the
# boot lines of the update check record and shutdown() from plug_ext.h.
def extract_ssh(name):
    return extract(name,Path("work/components/ssh_console/ssh_console.cpp").read_text())
def extract_prom(name):
    return extract(name,Path("work/components/prometheus/prometheus_handler.cpp").read_text())
def extract(name,ext):
    start = ext.index(name)
    end = ext.index("\n}", start) + 2
    return ext[start:end] + (";" if ext[end:end+1] == ";" else "") + "\n"
# The result branch of alert_pump_ in plug_ext.h, up to the idle check.
pext = Path("work/plug_ext.h").read_text()
pump_at = pext.index("  if (p.sender.state.load() == 2) {", pext.index("inline void alert_pump_("))
pump_result = pext[pump_at:pext.index("  if (!p.sender.idle()) return;", pump_at)]
# The command state of the SSH console (header members from the request phases through the restart), for the
# restart and relay harness.
sshh = Path("work/components/ssh_console/ssh_console.h").read_text()
# The boot lines of plug_ext.h right after pin_boot that seed the run of a relay kept on through the upload restart.
seed_at = pext.index("\n", pext.index("  pin_boot(p.ctrl, p.boot_kind, on, now_ms(), ctx(), p.io, pin_was_held);")) + 1
kept_seed = pext[seed_at:pext.index("  if (cycle_recorded) {", seed_at)]
# The boot line of plug_ext.h that keeps the relay state the boot wanted (the boot report reads it).
wanted_at = pext.index("  p.boot_on_wanted = ")
boot_wanted = pext[wanted_at:pext.index("\n", wanted_at) + 1]
# The boot lines of plug_ext.h that load the update check record and save the boot's change to it.
upd_boot_at = pext.index("  bool upd_changed = false;")
upd_boot_lines = pext[upd_boot_at:pext.index("\n", pext.index('p.upd_why = "restart during the check";', upd_boot_at)) + 1]
ssh_state = sshh[sshh.index("  // One request of the console to the main loop"):sshh.index("\n", sshh.index("  uint32_t restart_at_{0};")) + 1]
# cmd_relay with a hook (preempt) right after it took its request, before it reads the restart flag.
relay_src = extract_ssh("int SSHConsole::cmd_relay(")
point = "Request &r = off ? console->relay_stop_ : console->relay_start_;"
assert relay_src.count(point) == 1
relay_src = relay_src.replace(point, point + " if (preempt) preempt();")
src = r'''
#include "test_logic.cpp"
#include <atomic>
#include <cinttypes>
#include <chrono>
#include <cstdarg>
#include <functional>
#include <thread>
#include <cerrno>
#include <climits>
#include <array>
#include <map>
#include <new>
// Array allocations without exceptions (the task list harness): the next one can be refused, and the blocks handed out
// are counted until delete[], with the scheduler depth at each allocation.
namespace alloc_watch {
int refuse_in=-1;  // >= 0: this many more succeed, then one is refused
int live=0, bad_depth=0;
int *depth=nullptr;  // the fake scheduler's depth, while a harness watches
void *blocks[16];
}
void *operator new[](size_t n, const std::nothrow_t &) noexcept {
  using namespace alloc_watch;
  if(depth && *depth!=0) bad_depth++;
  if(refuse_in==0){refuse_in=-1; return nullptr;}
  if(refuse_in>0) refuse_in--;
  void *b=::operator new(n, std::nothrow);
  if(b && depth) for(void *&s:blocks) if(!s){s=b; live++; break;}
  return b;
}
void operator delete[](void *b) noexcept {
  using namespace alloc_watch;
  if(b && depth && *depth!=0) bad_depth++;
  for(void *&s:blocks) if(b && s==b){s=nullptr; live--;}
  ::operator delete(b);
}
void operator delete[](void *b, size_t) noexcept {::operator delete[](b);}
namespace harness_glue {
template<class... A> void log_sink_(A&&...) {}
static const char *const PX_TAG = "t";
#define ESP_LOGI(...) log_sink_(__VA_ARGS__)
#define ESP_LOGE(...) ((void)0)
#define id(x) x
struct Number {float state;};
Number power_limit{3000},current_limit{13},temp_limit{95},voltage_limit_high{253},voltage_limit_low{207};
Number min_off_time{},button_lock{},auto_off_after{},expected_load_threshold{5},expected_load_delay{1};
Number monthly_budget{},two_tariff{},price_night{.15f},price_day{.2f};
struct Time {
  bool valid=true; int timestamp=1798754400;
  int year=2027, month=1, day_of_month=1, hour=0;
  bool is_valid() const {return valid;}
  Time now() const {return *this;}
  static Time from_epoch_local(time_t){return {};}
} ntp_time;
using ESPTime=Time;
// disk is what a load reads back; stale: save answers true but the flash keeps the old value; refuse: save answers
// false although the flash takes the value.
// queue: ESPHome's preferences as plug_ext.h (apply_schedule) and glue/io.h (DevIo::save) describe them: save()
// queues the bytes (a second save replaces them), sync() writes the queue, a failed write stays queued and a later
// sync (flush) writes it. saves: the outcome of the next saves, one character each ('o' queued, 'd' answered false,
// nothing queued); syncs: of the next syncs ('o' written, 'w' written but answered false (the write landed, the
// commit failed), 'f' answered false, nothing written); when empty, every save is queued and good decides each sync.
struct Pref {
  bool good=true, stale=false, refuse=false;
  bool queue=false, have=false; std::string saves, syncs;
  std::vector<unsigned char> disk, pend;
  static char next_(std::string& s, char dflt){if(s.empty()) return dflt; char c=s[0]; s.erase(0,1); return c;}
  template<typename T> bool save(T* v) {
    if(queue){
      if(next_(saves,'o')=='d') return false;
      pend.resize(sizeof(T)); memcpy(pend.data(),v,sizeof(T)); have=true; return true;
    }
    if(!stale){disk.resize(sizeof(T)); memcpy(disk.data(),v,sizeof(T));}
    return !refuse;
  }
  bool sync(){
    if(!queue) return good;
    char c=next_(syncs,good?'o':'f');
    if(c!='f' && have){disk=pend; have=false;}
    return c=='o';
  }
  void flush(){if(have){disk=pend; have=false;}}
  template<typename T> bool load(T* v) {
    if(disk.size()!=sizeof(T)) return false;
    memcpy(v,disk.data(),sizeof(T)); return true;
  }
};
namespace number {struct Number {float state; void write_name_to(char* b,size_t){*b=0;}};}
struct Mail {
  int v=0;
  void store(int x){v=x;}
  int exchange(int x){int old=v; v=x; return old;}
  bool compare_exchange_strong(int& e,int x){if(v==e){v=x;return true;} e=v; return false;}
};
struct Fixture {
  Mail remote{}; bool pair_import=false; number::Number* revert_n=nullptr; float revert_v=0;
  bool booted=true, safe_mode=false, led_have=false; uint64_t enroll_until=0;
  bool nvs_known=false; unsigned nvs_used=0, nvs_free=0;
  struct {uint64_t prot_last_ms=0; uint32_t prot_gap_max_ms=0;} diag;
  uint8_t prev_faults=0; TripTrace trace;
  bool fv_set=true, fi_set=true; float fv=230, fi=0;
  Inputs in{}; Protection prot{}; Controller ctrl{}; MockIo io{};
  uint64_t on_since=0, net_grace_until=0; LoadAbsent labs{}; RunMin run_min{}; LoadLearn learn=learn_blank();
  Standby standby{}; DoneDetector done{}; Pref learn_pref,upd_pref,net_pref,cnt_pref;
  NetGuard net{}; Counters cnt{}; Scheduler sched{};
  NetBudget net_budget=net_blank(); bool ota_active=false; uint32_t snap_hash=0,snap_rev=0; NonceBook nonce; uint16_t boot_id=1;
  Upd upd_now=Upd::RUNNING; UpdRecord upd{}; const char *upd_why="";
  Accounting acct{}; bool acct_ready=true; EnergyCounter ec{}; PulseScale pscale{};
  struct {float gp=1;} cal; float price=0;
  RunReceipt receipt{};
  BootKind boot_kind=BootKind::CRASH; bool boot_on_wanted=false;
} f;
Fixture& P(){return f;}
uint64_t t=0;
uint64_t now_ms(){return t;}
bool unit_commissioned(){return true;}
bool key_set=true;
bool api_key_set(){return key_set;}
struct UnitStub {bool pending=false, stage_bad=false;} unit_stub;
UnitStub& U(){return unit_stub;}
bool clock_valid(){return ntp_time.valid;}
int64_t epoch_now(){return ntp_time.valid?ntp_time.timestamp:0;}
void save_checkpoint_(){}
void publish_relay_(){}
void log_last_(){}
std::vector<std::string> alert_titles;
std::string last_alert_body;
void alert(const char*t,const char*m){alert_titles.push_back(t); last_alert_body=m;}
namespace wifi {
struct WiFiAP {std::string password; void set_password(const char* p){password=p;}};
struct Wi {bool is_connected(){return true;} WiFiAP ap{"fleet-ap-pass"};
  WiFiAP get_ap(){return ap;} void set_ap(const WiFiAP& a){ap=a;}} wi;
Wi *global_wifi_component=&wi;
}
using esp_ping_handle_t=void*;
struct ip4_addr_t {uint32_t addr;};
struct esp_ping_config_t {
  int count,interval_ms,timeout_ms,data_size,tos,ttl,task_stack_size,task_prio,interface;
  uint32_t target_addr;
};
struct esp_ping_callbacks_t {
  void* cb_args;
  void (*on_ping_success)(void*,void*),(*on_ping_timeout)(void*,void*),(*on_ping_end)(void*,void*);
};
#define ip_addr_copy_from_ip4(dst,a) ((dst)=(a).addr)
constexpr int ESP_OK=0;
int calls=0;
int esp_ping_new_session(esp_ping_config_t*,esp_ping_callbacks_t*,void** h){
  if(++calls==2) return -1;
  static int handles[8]; *h=&handles[calls%8]; return ESP_OK;  // one handle per session
}
void esp_ping_stop(void*){}
void esp_ping_delete_session(void*){}
int esp_ping_start(void*){return ESP_OK;}
enum {HTTP_GET,HTTP_POST};
struct Http;
struct AsyncWebServerRequest {
  operator Http*();
  static constexpr int URL_BUF_SIZE=80;
  std::string url; int rc=0; size_t size=0; std::string query="";
  std::string url_to(char*) const {return url;}
  int method() const {return HTTP_POST;}
  size_t contentLength() const {return size;}
  std::string ctype="application/json";
  template<size_t N> size_t get_header_to(const char*,char(&b)[N]) const {if(ctype.size()>=N) return SIZE_MAX; memcpy(b,ctype.c_str(),ctype.size()+1); return ctype.size();}
  std::string arg(std::string x) const {return x=="apply"?"1":"bad";}
  void send(int c,const char*,const char*){rc=c;}
};
struct AsyncWebHandler {
  virtual bool canHandle(AsyncWebServerRequest*) const=0;
  virtual void handleBody(AsyncWebServerRequest*,uint8_t*,size_t,size_t,size_t)=0;
  virtual void handleRequest(AsyncWebServerRequest*)=0;
};
// The web job hand-over (plug_ext.h web_job_): records the job; job_busy answers like a busy loop (503).
int submitted=0; uint64_t sub_arg=0; std::string sub_from, sub_body; bool job_busy=false;
void web_job_(AsyncWebServerRequest*r,int k,std::string&&in,uint64_t a=0,const char*from=""){
  if(job_busy){r->send(503,"text/plain","busy"); return;}
  submitted=k; sub_arg=a; sub_from=from; sub_body=in; r->rc=200;}
const char *req_query_(AsyncWebServerRequest*r){return r->query.c_str();}
#define ESP_LOGW(...) ((void)0)
struct AppStub {
  void reboot(){throw 1;}
  void safe_reboot(){throw 1;}
} App;
struct Lamp {void set_level(float){}} led_red,led_green,led_blue;
bool loop_owner=true;
bool on_loop_task_(){return loop_owner;}
void snap_(){}
constexpr int ENTITY_NAME_BUF_SIZE=32;
int net_mode_idx=2;  // 0 Off, 1 Shared AP monitor, 2 Separate modem
struct Mode {struct Choice {int value_or(int){return net_mode_idx;}};
  Choice active_index(){return {};}
} net_mode;
Number wd_pause{0},modem_off_time{30},wd_fails{5};
struct {float state=1; void turn_off(){state=0;}} net_permit;
struct Target {std::string state="";} wd_target,net_modem,net_probe1,net_probe2;
bool ip4addr_aton(const char*,ip4_addr_t*){return false;}
void cnt_save_(){}
// GPIO0 pad model: the register takes every write; a held pad keeps its level until the hold is released,
// then it follows the register. ev lists the calls in order; low records any moment the pad went low.
enum gpio_num_t {GPIO_NUM_0}; enum gpio_mode_t {GPIO_MODE_OUTPUT};
struct Gpio0 {int reg=0,pad=0; bool held=false,low=false; std::string ev;
  void set_pad(int l){pad=l; if(!l) low=true;}} g0;
int gpio_reset_pin(gpio_num_t){g0.ev+="reset,"; return 0;}
int gpio_set_direction(gpio_num_t,gpio_mode_t){return 0;}
int gpio_set_level(gpio_num_t,int l){g0.reg=l; if(!g0.held) g0.set_pad(l); g0.ev+="level"+std::to_string(l)+","; return 0;}
// fail_en / fail_dis: the next call fails (returns an error, the pad unchanged).
int fail_en=0,fail_dis=0;
int gpio_hold_en(gpio_num_t){if(fail_en){fail_en--; g0.ev+="hold_err,"; return -1;}
  g0.held=true; g0.ev+="hold,"; return 0;}
int gpio_hold_dis(gpio_num_t){if(fail_dis){fail_dis--; g0.ev+="release_err,"; return -1;}
  g0.held=false; g0.set_pad(g0.reg); g0.ev+="release,"; return 0;}
// After a planned restart with the relay on: pad held high, register low (ESPHome's ALWAYS_OFF setup wrote it).
void g0_held_high(){g0=Gpio0{}; g0.pad=1; g0.held=true;}
struct Pin {int closes=0;void turn_on(){closes++; gpio_set_level(GPIO_NUM_0,1);}
  void turn_off(){gpio_set_level(GPIO_NUM_0,0);}} relay_out;
struct ESPPreferenceObject {
  Record queued{},disk{};
  bool save(const Record* r){queued=*r; return true;}
  int commits=0, bad_reads=0;
  bool sync(){if(commits<=0) return false; --commits; disk=queued; return true;}
  bool load(Record* r){if(bad_reads){--bad_reads; return false;} *r=disk; return true;}
  void global_flush(){disk=queued;}
};
using TaskHandle_t=void*;
using esp_err_t=int;
using esp_http_client_handle_t=void*;
enum {HTTP_EVENT_ON_HEADER,HTTP_EVENT_ON_DATA,HTTP_METHOD_POST,pdTRUE,portMAX_DELAY,pdPASS};
struct esp_http_client_event_t {
  void* user_data; int event_id; const char *header_key,*header_value,*data; int data_len;
};
struct esp_http_client_config_t {
  const char *url,*cert_pem; int method,timeout_ms,crt_bundle_attach;
  int (*event_handler)(esp_http_client_event_t*); void* user_data;
  bool disable_auto_redirect;
};
int esp_crt_bundle_attach=1;
int ulTaskNotifyTake(int,int){return 0;}
int xTaskCreate(void (*)(void*),const char*,int,void*,int,void**){return pdPASS;}
void xTaskNotifyGive(void*){}
esp_http_client_config_t config{};
const char* reply="";
// The failure paths of the alert POST, set per test (HttpReset). The defaults are today's server: init and the
// headers work, perform delivers `reply`, the status is 200. The error values are those of ESP-IDF v6.1.1
// (esp_http_client.h, esp_tls_errors.h); the handshake value is only a distinct stand-in.
#define ESP_ERR_HTTP_CONNECT 0x7002
#define ESP_ERR_HTTP_EAGAIN 0x7007
#define ESP_ERR_HTTP_CONNECTION_CLOSED 0x7008
#define ESP_ERR_HTTP_READ_TIMEOUT 0x700b
#define ESP_ERR_HTTP_INCOMPLETE_DATA 0x700c
#define ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME 0x8001
#define ESP_ERR_ESP_TLS_FAILED_CONNECT_TO_HOST 0x8004
#define ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT 0x8006
#define ESP_ERR_MBEDTLS_SSL_HANDSHAKE_FAILED 0x8019
struct HttpX {
  bool init_null=false, post_fail=false; int header_fail=0;  // header_fail: the n-th set_header call fails
  int err=0, status=200, tls=0, tls_code=0, tls_flags=0, sock_errno=0;
  int headers=0, performs=0, getters=0, late_getters=0, cleanups=0;  // late_getters: called after cleanup
} httpx;
struct HttpReset {HttpReset(){httpx=HttpX{};} ~HttpReset(){httpx=HttpX{};}};
void* esp_http_client_init(esp_http_client_config_t* c){config=*c; return httpx.init_null?nullptr:&config;}
int esp_http_client_set_header(void*,const char*,const char*){return ++httpx.headers==httpx.header_fail?-1:0;}
int esp_http_client_set_post_field(void*,const char*,int){return httpx.post_fail?-1:0;}
int esp_http_client_perform(void*){
  httpx.performs++;
  if(httpx.err) return httpx.err;
  esp_http_client_event_t e{config.user_data,HTTP_EVENT_ON_DATA,nullptr,nullptr,reply,int(strlen(reply))};
  return config.event_handler(&e);
}
int esp_http_client_get_status_code(void*){return httpx.status;}
esp_err_t esp_http_client_get_and_clear_last_tls_error(void*,int* code,int* flags){
  httpx.getters++; httpx.late_getters+=httpx.cleanups;
  *code=httpx.tls_code; *flags=httpx.tls_flags; int e=httpx.tls; httpx.tls=httpx.tls_code=httpx.tls_flags=0; return e;}
int esp_http_client_get_errno(void*){httpx.getters++; httpx.late_getters+=httpx.cleanups; return httpx.sock_errno;}
void esp_http_client_cleanup(void*){httpx.cleanups++;}
const char* esp_err_to_name(esp_err_t e){
  switch(e){
    case ESP_OK: return "ESP_OK";
    case ESP_ERR_HTTP_CONNECT: return "ESP_ERR_HTTP_CONNECT";
    case ESP_ERR_HTTP_EAGAIN: return "ESP_ERR_HTTP_EAGAIN";
    case ESP_ERR_HTTP_CONNECTION_CLOSED: return "ESP_ERR_HTTP_CONNECTION_CLOSED";
    case ESP_ERR_HTTP_READ_TIMEOUT: return "ESP_ERR_HTTP_READ_TIMEOUT";
    case ESP_ERR_HTTP_INCOMPLETE_DATA: return "ESP_ERR_HTTP_INCOMPLETE_DATA";
    default: return "UNKNOWN ERROR";
  }
}
#define RTC_NOINIT_ATTR
struct Hist {int nvs=1; bool nvs_ok=true; int write_fail=0;} hist_obj;
Hist& hist(){return hist_obj;}
uint32_t fnv1_hash(const char*){return 1;}
constexpr auto HIST_VERSION=1u;
#define PLUG_GLUE_INSIDE
#include "glue/io.h"
inline void save_took_(uint32_t){}
int step_reseeds=0, step_edges=0;  // re-seeds of the load step log (plug_ext.h, history), those as a relay edge
namespace hist_ns {inline void step_reseed(bool relay_edge){step_reseeds++; step_edges+=relay_edge;}}
#include "glue/ctl.h"
const char *&prov_err_(){static const char *e="";return e;}
bool commit_ok=true;  // false: the staged values are refused (glue/creds.h)
bool commit_unsure=false;  // with commit_ok false: the selector was written but not read back
bool prov_commit_staged_(bool *unconfirmed=nullptr){if(unconfirmed) *unconfirmed=commit_unsure; return commit_ok;}
// The credential repair (glue/creds.h, tested in provision_store.cpp): repairs counts the calls; repair_none: the
// reader has no note.
int repairs=0; bool repair_none=false;
bool cred_repair_(bool *unconfirmed=nullptr,bool *nothing=nullptr){
  repairs++; if(unconfirmed) *unconfirmed=false; if(nothing) *nothing=repair_none; return !repair_none;}
namespace noise { using psk_t=std::array<uint8_t,32>;
struct Ctx {bool has=false; psk_t k{}; bool has_psk() const {return has;} void load_psk(psk_t& o) const {o=k;}}; }
namespace api { struct Server {noise::Ctx ctx; noise::psk_t saved{}, flash{}; bool pend=false; int saves=0;
  noise::Ctx& get_noise_ctx(){return ctx;}
  // like APIServer: compares with the active saved key, writes flash, activates 100 ms later (activate())
  bool save_noise_psk(noise::psk_t p,bool){if(saved==p) return true; flash=p; pend=true; saves++; return true;}
  void set_active(uint8_t b){ctx.k.fill(b); ctx.has=true; saved=ctx.k;}
  void clear(){ctx.k.fill(0); ctx.has=false; saved=ctx.k;}
  void activate(){if(pend){ctx.k=flash; ctx.has=true; saved=flash; pend=false;}}};
Server srv; Server* global_api_server=&srv; }
// The credential reader (glue/creds.h, tested in provision_store.cpp) for safe_mode_unit_ap_(): unit_nvs holds what
// it returns.
std::map<std::string,std::string> unit_nvs;
bool cred_value_(Cred c,char* out,size_t n){
  auto it=unit_nvs.find("ap_pass");
  if(c!=Cred::AP_PASS||it==unit_nvs.end()||it->second.empty()){out[0]=0; return false;}
  snprintf(out,n,"%s",it->second.c_str()); return true;}
#include "glue/maint.h"
// The minute energy of the history (plug_ext.h): the last call from on_energy and the number of calls.
struct MinuteCall {uint64_t ms; int64_t epoch; bool dated, back; uint32_t d;} minute_call{}; int minute_calls=0;
namespace hist_ns {inline void collect_(const ESPTime &) {}}
namespace hist_ns {inline void energy_minute(uint64_t ms,int64_t epoch,bool dated,bool back,uint32_t d){
  minute_call={ms,epoch,dated,back,d}; minute_calls++;}}
#include "glue/energy.h"
inline bool month_partial_(){return false;}
#include "glue/upd.h"
#include "glue/net.h"
#include "glue/watchdog.h"
#include "glue/web.h"
#include "glue/sender.h"
#include "glue/hist_types.h"
#include "glue/hist_open.h"
int load_hours=1;  // hours in the previous format's record
struct Preferences {
  template<typename T> Preferences make_preference(uint32_t,bool){return {};}
  bool load(HistData* h){
    *h=HistData{}; h->version=1;
    for(int k=0;k<load_hours;k++) h->hours[k]={3600000u*(k+1),1,1};
    return true;
  }
  bool sync(){f.upd_pref.flush(); return true;}  // writes every queued record (shutdown())
} gprefs;
auto* global_preferences=&gprefs;
bool marked=false;
int blob_calls=0, stats_calls=0;
bool blob_ok=false;  // slot writes succeed and use their entries in the stats double below
int blob_fail_at=0;  // > 0: that slot write fails after using its entries
constexpr int ESP_ERR_NVS_NOT_FOUND=0x1102;
int marker_read=ESP_ERR_NVS_NOT_FOUND, slot_read=ESP_ERR_NVS_NOT_FOUND;
uint32_t slot_key=1048;  // key of the sealed bucket the slot read returns
int nvs_get_u8(int,const char*,uint8_t*){return marker_read;}
int nvs_get_blob(int,const char*,void *p,size_t *len){
  SlotRec r=seal(Bucket{slot_key,3,1,0});
  if(slot_read==ESP_OK){memcpy(p,&r,sizeof r); *len=sizeof r;}
  return slot_read;
}
int nvs_set_u8(int,const char*,uint8_t){marked=true;return ESP_OK;}
int nvs_set_blob(int,const char*,void*,size_t);
int nvs_commit(int){return ESP_OK;}
uint32_t day_key_(ESPTime){return 0;}
// The NVS count of plug_ext.h (nvs_tick_) against a stats double: stats_rc is its result, stats_avail the available
// entries it reports (also on an error, as partial counters).
struct nvs_stats_t {size_t used_entries, free_entries, available_entries, total_entries, namespace_count;};
int stats_rc=ESP_OK; size_t stats_avail=300;
int nvs_get_stats(const char*,nvs_stats_t* st){
  stats_calls++; *st=nvs_stats_t{100,stats_avail+126,stats_avail,1386,3}; return stats_rc;
}
int nvs_set_blob(int,const char*,void*,size_t){
  blob_calls++;
  if(!blob_ok) return -1;
  stats_avail-=3; return blob_calls==blob_fail_at ? -1 : ESP_OK;
}
''' + extract("inline void nvs_tick_() {", pext) + extract("inline void shutdown() {", pext) + r'''
// A boot (the update check lines of boot(), build "a"): RAM lost, the record read from flash.
static void upd_boot_lines_(){
  f.upd=UpdRecord{}; f.upd_now=Upd::NONE; f.upd_why=""; upd_restore_at_()=0; f.upd_pref.have=false;
  auto &p=P(); const char *elf="a";
''' + upd_boot_lines + r'''}
#include "glue/hist_slots.h"
void pair_at(uint64_t ms,float v=230,float w=0,float temp=40){
  f=Fixture{}; t=ms;
  f.in.on_frame(v-0.1f,0,w,t-2000);
  f.in.on_frame(v,0,w,t);
  f.in.on_temp(temp,1,t);
  f.prot.evaluate(f.in,limits(),t);
}
bool close_now(){return f.ctrl.request(true,Source::USER,t,ctx(),f.io).accepted;}
namespace revision_test {
Number timer_minutes{30};
struct SelectStub {
  SelectStub active_index() const {return {};}
  int value_or(int v) const {return v;}
} power_on_state;
uint32_t esp_random(){return 1;}
''' + extract('inline uint32_t snap_rev_()',pext) + extract('inline int nonce_issue_(',pext) + r'''
TEST(min_off_revision){
  pair_at(20000);
  std::string s; min_off_time.state=0;
  auto rev=snap_rev_();
  CHECK(nonce_issue_(rev,s)==200);
  min_off_time.state=5;
  int rc=nonce_issue_(rev,s);
  min_off_time.state=0;
  CHECK(rc==409 && s.find("changed")!=std::string::npos);
}
}
namespace timeout_edges {
Number voltage_auto_recovery{0}, ntc_adc{1};
int alerts=0; std::string alert_title;  // the alerts eval_protection_ sends and the title of the last one
void alert(const char *title,const char*,bool,bool){alerts++; alert_title=title;}
''' + extract('inline void eval_protection_(',pext) + extract('inline void on_temperature(',pext) + \
    extract('inline void on_power(',pext).split('  plogic::Ctx c = ctx();')[0] + r'''
}
void power_peak(float w){
  auto &p=P(); bool trusted=true;
''' + pext[pext.rindex("  if (trusted) {",0,pext.index("  hist_ns::power_frame(w,")):pext.index("  hist_ns::power_frame(w,")] + r'''
}
TEST(first_day_peaks){
  pair_at(20000); ntp_time=Time{}; f.acct.roll(2026,12,31);
  power_peak(1700); on_energy(0);
  CHECK(f.acct.c.peak_w==1700 && f.acct.x.peak_epoch==ntp_time.timestamp);
  pair_at(20000); f.acct.roll(2026,12,31);
  on_temperature(62); period_check_();
  CHECK(f.acct.x.peak_t==62);
}
// A meter frame (or, temp, a temperature) that comes exactly at its time limit after the last one, or 1 ms after it,
// before a 1 s tick saw the gap. The relay is on (a trip: latched, one pin write, one trip counted, one alert), or off
// with a pending power cycle return or a pending timed ON (cancelled, one "meter fault" alert, no pin write).
enum class Gap {RELAY_ON, CYCLE_RETURN, TIMED_ON};
void run_gap(bool temp, Gap g=Gap::RELAY_ON){
  for(int late : {0,1}){
    pair_at(20000); alerts=0; alert_title.clear();
    if(g==Gap::TIMED_ON){
      Ctx c=ctx(); CHECK(f.ctrl.start_timer(true,60000,t,f.io,&c).accepted && f.ctrl.tmr_active);
    } else {
      CHECK(close_now());
      if(g==Gap::CYCLE_RETURN) CHECK(f.ctrl.power_cycle(Source::USER,20000,t,ctx(),f.io).accepted && f.ctrl.ret_active);
    }
    int pins=f.io.pin_on+f.io.pin_off;
    t+=temp?15000:5000;
    if(temp) for(uint64_t ms=22000;ms<=34000;ms+=2000){
      f.in.on_frame(231,0,0,ms); eval_protection_(ms);
    }
    eval_protection_(t);
    CHECK(f.ctrl.cmd==(g==Gap::RELAY_ON) && alerts==0);
    t+=late;
    if(temp) on_temperature(40); else on_power(0);
    CHECK(alerts==late && (!late || alert_title=="meter fault"));
    if(g==Gap::RELAY_ON){
      CHECK(f.ctrl.cmd==!late && f.ctrl.latched()==bool(late) && f.cnt.trips==unsigned(late));
      CHECK(!late || ((f.ctrl.rec.trip_bits & F_METER) && f.io.pin_off==1));
    } else {
      CHECK(!f.ctrl.cmd && !f.ctrl.latched() && f.cnt.trips==0 && f.io.pin_on+f.io.pin_off==pins);
      CHECK(g==Gap::CYCLE_RETURN ? f.ctrl.ret_active==!late && bool(f.ctrl.rec.reserved & RF_RETURN_PENDING)==!late
                                 : f.ctrl.tmr_active==!late);
    }
  }
}
TEST(voltage_recovery_meter_gap){
  for(bool temp : {false,true}) for(int late : {0,1}){
    pair_at(20000); CHECK(close_now());
    CHECK(f.ctrl.trip(F_OVERVOLT,260,0,0,40,0,true,t,ctx(),f.io));
    CHECK(f.ctrl.vperm);
    if(temp){
      for(t=22000;t<=34000;t+=2000){
        f.in.on_frame(231,0,0,t); eval_protection_(t);
      }
      t=35000+late; on_temperature(40);
    } else t+=5000+late;
    for(int k=0;k<=15;k++,t+=2000){
      if(k%5==1) on_temperature(40);
      f.fv_set=f.fi_set=true; f.fv=230+(k%2); f.fi=0;
      on_power(0);
      Decision d{};
      f.ctrl.recovery_frame(f.in.v,207,253,true,t,ctx(),f.io,d);
      f.ctrl.tick(t,ctx(),f.io);
    }
    CHECK(f.ctrl.cmd==!late && f.ctrl.latched()==bool(late) && f.io.pin_on==2-late);
  }
}
TEST(frame_gap_before_tick){run_gap(false);}
TEST(temp_gap_before_tick){run_gap(true);}
TEST(frame_gap_cancels_power_cycle_return){run_gap(false,Gap::CYCLE_RETURN);}
TEST(temp_gap_cancels_power_cycle_return){run_gap(true,Gap::CYCLE_RETURN);}
TEST(frame_gap_cancels_timed_on){run_gap(false,Gap::TIMED_ON);}
TEST(temp_gap_cancels_timed_on){run_gap(true,Gap::TIMED_ON);}
}
// The automatic switch-on after a pure voltage trip stays (option, off by default);
// every other trip, a trip taken with the option off and a recovery whose save fails stay latched.
TEST(ctrl_latch_survives_good_voltage){
  auto good=[](Controller& k,MockIo& io){
    Decision d{};
    for(uint64_t m=10000;m<=40000;m+=2000) k.recovery_frame(230,207,253,true,m,ready_ctx(),io,d);
  };
  MockIo io; auto k=tripped_v(io,false); good(k,io);
  CHECK(k.latched() && !k.cmd && io.pin_on==1);
  Controller k2; MockIo io2; k2.request(true,Source::SCHEDULE,1000,ready_ctx(),io2);
  k2.trip(F_UNDERVOLT|F_OVERHEAT,170,1,200,99,0,true,2000,ready_ctx(),io2); good(k2,io2);
  CHECK(k2.latched() && !k2.cmd && io2.pin_on==1);
  MockIo io3; auto k3=tripped_v(io3,true); io3.save_ok=false; good(k3,io3);
  CHECK(k3.latched() && !k3.cmd && io3.pin_on==1);
  MockIo io4; auto k4=tripped_v(io4,true); good(k4,io4);
  CHECK(!k4.latched() && k4.cmd && io4.pin_on==2 && (io4.last.reserved & RF_TRIP_RESET));
}
TEST(ctrl_unsafe_reset){
  MockIo io; auto k=tripped_v(io,false); Ctx c; c.volt_ok=false;
  CHECK(!k.reset_trip(30000,c,40,95,io).accepted && k.latched());
}
TEST(untrusted_close){pair_at(4000,230,3300); CHECK(!close_now());}
TEST(close_first_hot_sample){pair_at(14000,230,0,96); CHECK(!close_now());}
TEST(close_rating){pair_at(14000,245); CHECK(!close_now());}
TEST(close_rail){pair_at(14000); f.in.on_temp(40,2.50f,++t); CHECK(!close_now());}
TEST(close_after_frame_gap){
  pair_at(14000); t=23000; f.in.on_frame(231,0,0,t);
  f.prot.evaluate(f.in,limits(),t); CHECK(!close_now());
}
TEST(close_changed_limit){
  pair_at(14000,230,200); power_limit.state=100;
  CHECK(!close_now()); power_limit.state=3000;
}
TEST(close_moving_current){
  Inputs i;
  for(unsigned j=0;j<35;j++) i.on_frame(230,j%2,230*(j%2),12000+j*2000);
  CHECK(!i.frozen());
}
TEST(trip_failed_reset){
  MockIo io; auto k=tripped_v(io,false); io.save_ok=false;
  CHECK(!k.reset_trip(50000,{},40,95,io).accepted && k.latched());
}
TEST(trip_failed_timed_off){
  Controller k; MockIo io;
  k.request(true,Source::USER,20000,{},io); io.save_ok=false;
  CHECK(!k.start_timer(false,60000,21000,io).accepted || !k.cmd);
}
// Last state restores after a real power return; the failed trip save opens the
// pin, shows a storage fault and is written again until it lands; a crash or software restart from the older
// record stays off.
TEST(lost_trip){
  Controller k; MockIo io; k.request(true,Source::USER,20000,{},io);
  auto durable=io.last; io.save_ok=false;
  k.trip(F_OVERLOAD,230,14,3220,40,0,false,21000,{},io);
  CHECK(io.pin_off==1 && k.latched() && k.store_fault());
  k.tick(22000,{},io); io.save_ok=true; k.tick(35000,{},io);
  CHECK(!k.store_fault() && io.last.trip_bits==F_OVERLOAD && !io.last.wanted);
  Controller crash; crash.rec=durable; MockIo d1;
  crash.boot(BootKind::CRASH,durable.wanted,0,{},d1); crash.tick(15000,{},d1);
  Controller sw; sw.rec=durable; MockIo d2;
  sw.boot(BootKind::SOFTWARE,sw_restore_wanted(durable,false),0,{},d2); sw.tick(15000,{},d2);
  CHECK(!crash.cmd && !sw.cmd && d1.pin_on==0 && d2.pin_on==0);
}
TEST(manual_stop){
  Controller k; MockIo io;
  k.request(false,Source::USER,20000,{},io);
  k.start_timer(true,60000,21000,io); k.cancel_timer(io);
  CHECK(k.manual_stop() && !k.request(true,Source::SCHEDULE,30000,{},io).accepted);
}
TEST(stop_button_pending){
  Controller k; MockIo io; k.start_timer(true,60000,20000,io);
  k.button_press(21000,{},io);
  CHECK(!k.cmd && !k.tmr_active && k.manual_stop());
}
// Service hold is gone: a record an older image saved with it on (the byte after `wanted`) does not stop a timed ON.
TEST(stop_old_hold_byte_timer){
  Controller k; MockIo io; reinterpret_cast<uint8_t*>(&k.rec)[5]=1;
  CHECK(k.start_timer(true,60000,21000,io).accepted);
  k.tick(81000,{},io); CHECK(k.cmd);
}
TEST(stop_fault_marker){
  Controller k; MockIo io; k.request(true,Source::USER,20000,{},io);
  k.power_cycle(Source::CYCLE,60000,21000,{},io); k.fault_rise_off();
  CHECK(!k.ret_active && !(k.rec.reserved & RF_RETURN_PENDING));
}
TEST(timer_armed_off){
  Ctx c; c.auto_off_ms=60000; Controller k; MockIo io;
  k.request(true,Source::USER,20000,c,io); c.auto_off_ms=0;
  k.tick(80000,c,io); CHECK(!k.cmd);
}
TEST(timer_cycle_loses_stop){
  Controller k; MockIo io; k.request(true,Source::SCHEDULE,20000,{},io);
  k.arm_stop(70000); CHECK(!k.power_cycle(Source::CYCLE,60000,21000,{},io).accepted);
}
TEST(timer_modem_ignores_deadline){
  pair_at(15000); CHECK(close_now()); f.ctrl.arm_stop(50000);
  CHECK(*net_blocked_()!=0);
}
TEST(boot_retry){
  Controller k; MockIo io; k.boot(true,true,0,{},io);
  io.save_ok=false; k.tick(15000,{},io); io.save_ok=true; k.tick(80000,{},io);
  CHECK(!k.cmd && !k.boot_pending);
}
TEST(boot_late){
  Controller k; MockIo io; k.boot(true,true,0,{},io); k.tick(61000,{},io);
  CHECK(!k.cmd && !k.boot_pending);
}
TEST(boot_interrupted_schedule){
  Controller k; MockIo io; k.request(true,Source::SCHEDULE,20000,{},io);
  k.arm_stop(70000); Controller next; next.rec=io.last;
  next.boot(io.last.wanted,true,0,{},io); next.tick(15000,{},io);
  CHECK(!next.cmd);
}
TEST(boot_old_schedule_after_restart){
  Scheduler s; Pick p{}; s.hw_min=100; Event e{105*60,0,true};
  CHECK(s.step(&e,1,110*60,true,77,false,p)!=Scheduler::ACT);
}
TEST(schedule_preview){
  Event e[]={{600,0,true},{630,3,false},{1200,1,true}};
  Pick p=next_event(e,3,300); CHECK(p.any && !p.ev.on);
}
TEST(schedule_second_preview){
  Event e[]={{600,0,true},{600,1,false},{1200,1,true}};
  Pick a=next_event(e,3,300), b=next_event_after(e,3,300,&a);
  CHECK(b.any && b.ev.epoch==1200);
}
TEST(schedule_end){
  Event e[]={{600,0,true},{900,1,false},{1200,0,false}}; int64_t end=0;
  CHECK(run_end(e,3,e[0],end) && end==900);
}
namespace reset_log {
std::string info;
#undef ESP_LOGI
#define ESP_LOGI(tag,fmt,...) info+=fmt
''' + extract('inline void net_reset_lockout()',pext) + r'''
#undef ESP_LOGI
#define ESP_LOGI(...) log_sink_(__VA_ARGS__)
TEST(reset_log_matches_budget){
  f=Fixture{}; f.net_budget.lockout=1; f.net_budget.attempts[0]=42;
  net_reset_lockout();
  CHECK(!f.net_budget.lockout && f.net_budget.attempts[0]==42 && info.find("retained")!=std::string::npos);
  info.clear(); f.net_budget.lockout=1; f.net_pref.good=false;
  net_reset_lockout(); CHECK(info.empty());
}
}
TEST(netprobe_local_failure){
  NetPinger np; calls=0; np.begin(10000); NetPinger::on_reply(np.ping,&np);
  bool complete=np.step(10100);
  CHECK(!(complete && np.ok[0] && !np.ok[1] && !np.ok[2] && !np.ok[3]));
}
struct Probe {
  NetGuard g{}; NetBudget b=net_blank(); uint64_t ms=300000;
  NetAct run(NetRound r,bool permit=true){
    ms+=30000; return g.round(r,ms,NET_EPOCH+ms/1000,true,permit,"",b);
  }
  void arm(){for(int j=0;j<11;j++) run(round_ok());}
};
TEST(netprobe_silent_modem){
  Probe p; for(int j=0;j<11;j++) p.run({true,false,true,true}); CHECK(!p.g.armed);
}
TEST(netprobe_no_banked_time){
  Probe p; p.arm(); for(int j=0;j<20;j++) p.run(round_modem_down(),false);
  CHECK(p.run(round_modem_down())!=NetAct::CYCLE);
}
TEST(probe_after_long_gap){
  Probe p; p.arm(); for(int j=0;j<19;j++) p.run(round_modem_down());
  p.ms+=3600000; CHECK(p.run(round_modem_down())!=NetAct::CYCLE);
}
// Network observer (glue/watchdog.h), shared AP monitor: today's behaviour.
struct WdRun {
  Watchdog w;
  WdRun(const char* target,float fails){
    f=Fixture{}; alert_titles.clear(); calls=100; net_mode_idx=1;
    wd_target.state=target; wd_pause.state=0; wd_fails.state=fails; t=300000;
  }
  ~WdRun(){net_mode_idx=2; wd_target.state=""; wd_pause.state=0;}
  // the live session answers (1) or times out (2), then the next 30 s tick
  void step(int r){
    if(r==1) Watchdog::on_reply(w.ping,&w);
    if(r==2) Watchdog::on_timeout(w.ping,&w);
    t+=30000; w.tick();
  }
};
TEST(watchdog_states){
  WdRun r("192.0.2.1",3); t=299000; r.w.tick();
  CHECK(r.w.status=="boot grace" && r.w.ping==nullptr);
  net_mode_idx=0; r.w.tick(); CHECK(r.w.status=="off (network mode)");
  net_mode_idx=2; r.w.tick(); CHECK(r.w.status=="separate modem mode: see Network guard");
  net_mode_idx=1; wd_target.state=""; r.w.tick(); CHECK(r.w.status=="disabled");
  wd_target.state="not-an-ip"; r.w.tick(); CHECK(r.w.status=="invalid target" && r.w.ping==nullptr);
}
TEST(watchdog_lost_and_back){
  WdRun r("192.0.2.1",3); r.w.tick();
  CHECK(r.w.ping!=nullptr && r.w.ping_busy && r.w.status=="ok");
  r.step(2); r.step(2); CHECK(alert_titles.empty() && r.w.status=="failing 2/3");
  r.step(2);
  CHECK(r.w.lost && alert_titles.size()==1 && alert_titles[0]=="network lost" && f.cnt.net_lost==1);
  r.step(2); CHECK(alert_titles.size()==1 && f.cnt.net_lost==1);
  r.step(1);
  CHECK(!r.w.lost && r.w.fails==0 && alert_titles.size()==2 && alert_titles[1]=="network back" && r.w.status=="ok");
}
TEST(watchdog_pause){
  WdRun r("192.0.2.1",3); r.w.tick(); r.step(2); CHECK(r.w.fails==1 && r.w.last_ping==330000);
  wd_pause.state=1;
  r.step(2);
  CHECK(r.w.status=="paused (maintenance)" && r.w.fails==0 && alert_titles.empty() && r.w.last_ping==330000);
}
TEST(watchdog_target_change_resets){
  WdRun r("192.0.2.1",1); r.w.tick(); r.step(2); CHECK(r.w.lost);
  wd_target.state="192.0.2.2"; t+=1000; r.w.tick();
  CHECK(!r.w.lost && r.w.fails==0 && r.w.ping!=nullptr && r.w.ping_busy && r.w.last_ping==t);
}
// 2b (the observer): a late callback of a stopped session (target changed, or target cleared with no new
// session yet) does not count for the next one; the live session's callbacks still do.
TEST(watchdog_late_callback_of_stopped_session){
  WdRun r("192.0.2.1",1); r.w.tick(); void* old=r.w.ping;
  wd_target.state="192.0.2.2"; t+=1000; r.w.tick(); CHECK(r.w.ping!=old);
  Watchdog::on_timeout(old,&r.w); t+=30000; r.w.tick();
  CHECK(!r.w.lost && r.w.fails==0 && alert_titles.empty());
  Watchdog::on_reply(old,&r.w); r.step(2);
  CHECK(r.w.lost && alert_titles.size()==1 && alert_titles[0]=="network lost");
  Watchdog::on_reply(old,&r.w); t+=30000; r.w.tick();
  CHECK(r.w.lost && alert_titles.size()==1);
  void* last=r.w.ping; wd_target.state=""; t+=1000; r.w.tick(); CHECK(r.w.ping==nullptr);
  Watchdog::on_timeout(last,&r.w); wd_target.state="192.0.2.2"; t+=1000; r.w.tick();
  CHECK(!r.w.lost && r.w.fails==0 && alert_titles.size()==1);
}
// A ping sent before "Watchdog pause" whose timeout comes during the pause (before or after a paused tick) is not
// counted after the pause; the first ping after it is a new one and counts as usual.
TEST(watchdog_pause_drops_ping_of_before){
  WdRun r("192.0.2.1",1); r.w.tick(); void* old=r.w.ping;
  wd_pause.state=1; r.step(2);
  Watchdog::on_timeout(old,&r.w); t+=30000; r.w.tick();
  wd_pause.state=0; t+=30000; r.w.tick();
  CHECK(!r.w.lost && r.w.fails==0 && alert_titles.empty() && r.w.ping_busy && r.w.last_ping==t);
  r.step(2);
  CHECK(r.w.lost && alert_titles.size()==1 && alert_titles[0]=="network lost");
}
TEST(sync_lockout_reset){
  Probe p; p.b.attempts[0]=NET_EPOCH; p.b.attempts[1]=NET_EPOCH+60;
  p.b.lockout=1; p.b.check=net_check(p.b); p.g.reset_lockout(p.b);
  CHECK(net_attempts_24h(p.b,NET_EPOCH+120)==2);
}
TEST(upd_deadline){
  const char* why="";
  CHECK(upd_step(Upd::RUNNING,UPD_WINDOW_MS+1,true,true,true,true,why)==Upd::FAILED);
}
TEST(upd_old_plan){
  UpdRecord r{}; bool ch; upd_boot(r,false,"a",ch); upd_plan(r);
  upd_boot(r,true,"b",ch); CHECK(upd_boot(r,true,"b",ch)==Upd::FAILED);
}
TEST(upd_early){
  f=Fixture{}; f.in.on_temp(40,1,1000); f.in.on_frame(230,0,0,2000);
  upd_tick_(2000); CHECK(f.upd_now!=Upd::PASSED);
}
TEST(upd_stale){
  pair_at(14000); f.in.temp_ms=1000; f.in.on_frame(231,0,0,22000);
  upd_tick_(22000); CHECK(f.upd_now!=Upd::PASSED);
}
TEST(settings_reused_body){
  SettingsHandler h; AsyncWebServerRequest a{"/confirm"},b{"/settings"};
  uint8_t s[]="{}"; a.size=2; h.handleBody(&a,s,2,0,2); h.handleRequest(&a);
  submitted=0; h.handleRequest(&b); CHECK(submitted!=3 && b.rc>=400);
}
TEST(settings_incomplete){
  SettingsHandler h; AsyncWebServerRequest a{"/settings"};
  uint8_t s[]="{}"; a.size=100; h.handleBody(&a,s,2,0,100);
  submitted=0; h.handleRequest(&a); CHECK(submitted!=3 && a.rc>=400);
}
TEST(settings_form_refused){
  SettingsHandler h; uint8_t s[]="{}";
  AsyncWebServerRequest a{"/settings"}; a.query="apply=0"; a.size=2; a.ctype="application/x-www-form-urlencoded";
  h.handleBody(&a,s,2,0,2); submitted=0; h.handleRequest(&a); CHECK(submitted==0 && a.rc==415);
  AsyncWebServerRequest m{"/settings"}; m.query="apply=0"; m.size=2; m.ctype="";
  h.handleBody(&m,s,2,0,2); submitted=0; h.handleRequest(&m); CHECK(submitted==0 && m.rc==415);
  AsyncWebServerRequest b{"/settings"}; b.query="apply=0"; b.size=2;
  h.handleBody(&b,s,2,0,2); submitted=0; h.handleRequest(&b); CHECK(submitted==2);
}
// Settings route matrix: exact answer codes of POST /settings through the handler (body in 1024 B chunks, as the
// web server hands it over). The login is checked before the handler by ESPHome's guard (add_handler): a refused
// request gets 401 and no body chunk reaches the handler, so the next request starts clean.
static int post_settings_(SettingsHandler &h, const char *q, size_t total, bool authed = true) {
  AsyncWebServerRequest a{"/settings"}; a.query=q; a.size=total;
  std::string body(total,'x');
  for(size_t i=0;i<total;i+=1024){
    size_t n=std::min<size_t>(1024,total-i);
    if(authed) h.handleBody(&a,reinterpret_cast<uint8_t*>(&body[i]),n,i,total);
  }
  submitted=0; sub_arg=0; sub_from.clear(); sub_body.clear();
  if(!authed){a.send(401,"text/plain",""); return a.rc;}
  h.handleRequest(&a); return a.rc;
}
TEST(settings_route_matrix){
  SettingsHandler h;
  CHECK(post_settings_(h,"apply=0",4096)==200 && submitted==2 && sub_body.size()==4096 && sub_from=="");
  CHECK(post_settings_(h,"apply=1&check=0123abcd&from=plugmg3-a1b2c3",2)==200 && submitted==3 &&
        sub_arg==0x0123abcdULL+1 && sub_from=="plugmg3-a1b2c3");
  CHECK(post_settings_(h,"apply=0&from=abcdefghijklmnopqrstuvw",2)==200 && submitted==2 &&
        sub_from=="abcdefghijklmnopqrstuvw");
  CHECK(post_settings_(h,"apply=1&check=0123abcd&from=plugmg3-a1b2c3&",2)==400 && submitted==0);
  CHECK(post_settings_(h,"apply=1&check=0123abcg",2)==400 && submitted==0);
  CHECK(post_settings_(h,"apply=0&from=abcdefghijklmnopqrstuvwx",2)==400 && submitted==0);
  CHECK(post_settings_(h,"apply=0",4097)==413 && submitted==0);
  CHECK(post_settings_(h,"apply=0",2,false)==401 && submitted==0);
  CHECK(post_settings_(h,"apply=0",0)==400 && submitted==0);
  job_busy=true;
  CHECK(post_settings_(h,"apply=1&check=0123abcd&from=plugmg3-a1b2c3",2)==503 && submitted==0);
  job_busy=false;
  CHECK(post_settings_(h,"apply=0",2)==200 && submitted==2);
}
// GET /trip_trace: a loop job (7) like /state.json, no arguments and no body.
TEST(trip_trace_route){
  SettingsHandler h; AsyncWebServerRequest a{"/trip_trace"};
  a.query=""; submitted=0; h.handleRequest(&a); CHECK(submitted==7);
  a.query="x=1"; a.rc=0; submitted=0; h.handleRequest(&a); CHECK(submitted==0 && a.rc==400);
}
TEST(import_off_grid){CHECK(number_check(86399.95f,1,86400,1)!=nullptr);}
TEST(import_below_zero){CHECK(number_check(-0.0000005f,0,1,.00001f)!=nullptr);}
TEST(committed_but_unreadable){
  for(int writes : {2,1}){
    Controller k; DevIo io; io.ready=true; relay_out.closes=0;
    k.rec=Controller::blank(); k.rec.reserved=RF_MANUAL_STOP;
    io.pref.disk=io.durable=k.rec;
    io.pref.commits=writes; io.pref.bad_reads=1;
    auto d=k.request(true,Source::USER,20000,{},io);
    CHECK(!d.accepted && d.reason==Reason::SAVE_FAILED && !k.cmd && !relay_out.closes);
    CHECK(k.store_fault()==(writes==1));
    if(writes==1){io.pref.commits=1; k.tick(40000,{},io);}
    Controller fresh; MockIo pins;
    fresh.rec=io.pref.disk;
    CHECK(fresh.rec.version==RECORD_VERSION);
    fresh.boot(BootKind::POWER_ON,fresh.rec.wanted!=0,0,{},pins);
    fresh.tick(15000,{},pins);
    CHECK(!fresh.cmd && !pins.pin_on);
    CHECK(!k.store_fault() && !io.pref.disk.wanted && (io.pref.disk.reserved&RF_MANUAL_STOP));
  }
  // A running relay whose permissive save (timed OFF) and put-back both fail stays on: the fault shows and the retry
  // tick writes the record.
  Controller k; DevIo io; io.ready=true;
  k.rec=Controller::blank(); k.rec.wanted=1; k.cmd=true; io.pref.disk=io.durable=k.rec;
  gpio_set_level(GPIO_NUM_0,1);
  CHECK(k.start_timer(false,60000,20000,io).reason==Reason::SAVE_FAILED && k.cmd && g0.reg==1 && k.store_fault());
  io.pref.commits=1; k.tick(40000,{},io);
  CHECK(k.cmd && g0.reg==1 && !k.store_fault() && io.pref.disk.wanted==1);
}
TEST(trip_candidate_leak){
  Controller k; DevIo io; io.ready=true; relay_out.closes=0;
  auto result=k.request(true,Source::USER,20000,{},io);
  io.pref.global_flush();
  CHECK(!result.accepted && relay_out.closes==0 && !io.pref.disk.wanted);
}
TEST(net_first_session_fails){
  f=Fixture{}; net_mode_idx=2; wd_pause.state=0; f.net.armed=true;
  f.net.healthy=f.net.p1_seen=f.net.p2_seen=true; f.net.fail_since=300000; f.net.fail_rounds=3;
  wd_target.state="192.0.2.1"; net_modem.state="192.0.2.2";
  net_probe1.state="192.0.2.3"; net_probe2.state="192.0.2.4";
  auto &np=npinger(); np.stop(); np.last_round=0; calls=1;
  net_tick_(330000);
  CHECK(calls==2 && !np.running && !np.lost && !f.net.armed && !f.net.rounds);
  CHECK(!f.net.healthy && !f.net.p1_seen && !f.net.p2_seen && !f.net.fail_since && !f.net.fail_rounds);
  CHECK(net_text()=="ping could not start: round not counted" && !f.io.pin_off);
  net_tick_(330001); CHECK(calls==2);
  net_tick_(360000); CHECK(calls==3 && np.running);
  np.stop();
  wd_target.state=net_modem.state=net_probe1.state=net_probe2.state="";
  np.last_round=0; calls=0;
}
TEST(net_observe_only_counts_first_failure){
  f=Fixture{}; net_mode_idx=2; net_permit.state=0; alert_titles.clear();
  auto &np=npinger();
  for(uint64_t ms : {330000u,360000u}){
    np.running=true; np.idx=4; np.ok[0]=true;
    np.ok[1]=np.ok[2]=np.ok[3]=false;
    net_tick_(ms);
  }
  CHECK(f.cnt.net_lost==1 && f.io.pin_off==0 && alert_titles.size()==1);
  CHECK(last_alert_body.find("10 min")==std::string::npos);
  net_permit.state=1;
}
// A refusal from the first failed round (observe only, not armed, relay off): every outage gets its reason, a
// healthy round between two outages with the same reason does not drop it, each outage counts once.
TEST(net_refusal_repeats_per_incident){
  for(int mode=0;mode<3;mode++){
    f=Fixture{}; net_mode_idx=2; net_permit.state=mode!=0; alert_titles.clear();
    ntp_time.valid=true; f.sched.clock=ClockState::SYNCED;
    auto &np=npinger();
    for(int i=0;i<5;i++){
      f.net.armed=mode==2;
      np.running=true; np.idx=4; np.ok[0]=true;
      np.ok[1]=np.ok[2]=np.ok[3]=i==2;
      net_tick_(330000+30000*i);
    }
    CHECK(f.cnt.net_lost==2 && !f.io.pin_off);
    CHECK(alert_titles==std::vector<std::string>{"modem cycle refused","network back","modem cycle refused"});
    CHECK(last_alert_body.find(mode==0?"no permission":mode==1?"not armed":"relay off")!=std::string::npos);
  }
  net_permit.state=1;
  // The outage also ends with the probes answering while the modem address does not.
  Probe p;
  CHECK(p.run(round_modem_down(),false)==NetAct::REFUSED && p.run(round_modem_down(),false)==NetAct::NONE);
  CHECK(p.run({true,false,true,true})==NetAct::BACK_ALERT && p.run(round_modem_down(),false)==NetAct::REFUSED);
}
// A refusal that comes only after the 10 min qualification (armed, permitted, relay on, no valid clock): the second
// outage gets the reason again after its "modem not answering"; each outage counts once.
TEST(net_refusal_after_qualifying_repeats_per_incident){
  Probe trace; trace.arm();
  pair_at(trace.ms); CHECK(close_now());
  f.net=trace.g; f.net_budget=trace.b; net_mode_idx=2; net_permit.state=1; alert_titles.clear();
  ntp_time.valid=false;
  auto &np=npinger(); uint64_t ms=trace.ms;
  auto round=[&](bool up){
    ms+=30000; np.running=true; np.idx=4; np.ok[0]=true; np.ok[1]=np.ok[2]=np.ok[3]=up; net_tick_(ms);
  };
  for(int i=0;i<25;i++) round(false);
  round(true);
  for(int i=0;i<25;i++) round(false);
  CHECK(alert_titles==std::vector<std::string>{"modem not answering","modem cycle refused","network back",
                                               "modem not answering","modem cycle refused"});
  CHECK(last_alert_body.find("attempt history unknown (clock)")!=std::string::npos);
  CHECK(f.cnt.net_lost==2 && f.ctrl.cmd && !f.io.pin_off);
  ntp_time.valid=true;
}
TEST(no_open_after_failed_sync){
  Probe trace; trace.arm();
  for(int j=0;j<20;j++) trace.run(round_modem_down());
  pair_at(trace.ms+30000); CHECK(close_now()); f.sched.clock=ClockState::SYNCED;
  f.net=trace.g; f.net_budget=trace.b; f.net_pref.good=false;
  ntp_time.timestamp=int(NET_EPOCH+t/1000);
  auto &np=npinger(); np.running=true; np.idx=4; np.ok[0]=true;
  net_tick_(t); CHECK(f.ctrl.cmd && f.io.pin_off==0 && !f.ctrl.ret_active);
}
// The attempt record must read back as saved before the relay opens: a save that leaves the old valid record in
// flash (synced, but not this attempt) refuses the cycle, so a restart cannot lose the counted attempt.
static void net_cycle_due_(bool stale){
  Probe trace; trace.arm();
  for(int j=0;j<20;j++) trace.run(round_modem_down());
  pair_at(trace.ms+30000); CHECK(close_now()); f.sched.clock=ClockState::SYNCED;
  f.net=trace.g; f.net_budget=trace.b;
  CHECK(f.net_pref.save(&f.net_budget) && net_ok(f.net_budget));  // the record before this attempt
  f.net_pref.stale=stale;
  ntp_time.timestamp=int(NET_EPOCH+t/1000);
  auto &np=npinger(); np.running=true; np.idx=4; np.ok[0]=true;
}
TEST(net_cycle_refused_when_attempt_record_reads_back_stale){
  net_cycle_due_(true);
  net_tick_(t); CHECK(f.ctrl.cmd && f.io.pin_off==0 && !f.ctrl.ret_active);
  CHECK(!net_budget_save_(true));  // the attempt still counts in RAM, flash has the old record
}
TEST(net_cycle_runs_when_attempt_record_reads_back){
  net_cycle_due_(false);
  net_tick_(t); CHECK(f.io.pin_off==1 && f.ctrl.ret_active);
  NetBudget back{}; CHECK(f.net_pref.load(&back) && memcmp(&back,&f.net_budget,sizeof back)==0);
  CHECK(net_budget_save_(true));
}
// A save that reports a failure is a failed record even when the flash reads back the same bytes: no cycle.
TEST(net_cycle_refused_when_attempt_save_reports_failure){
  net_cycle_due_(false);
  f.net_pref.refuse=true;
  net_tick_(t); CHECK(f.ctrl.cmd && f.io.pin_off==0 && !f.ctrl.ret_active);
  CHECK(!net_budget_save_(true));
}
// A record that fails its own check is never confirmed, also when the flash holds exactly those bytes.
TEST(net_budget_sync_refuses_record_failing_its_check){
  f=Fixture{}; f.net_budget=net_blank(); f.net_budget.check^=1;
  CHECK(!net_budget_save_(true));
  f.net_budget=net_blank();
  CHECK(net_budget_save_(true));
}
TEST(positive_good_close){
  pair_at(18000); CHECK(close_now() && f.io.pin_on==1);
}
TEST(upd_positive_ready){
  // A pass needs the unit commissioned without a storage fault; the relay state does not count (the load may be
  // switched on during the check).
  pair_at(18000); CHECK(close_now()); upd_tick_(18000); CHECK(f.upd_now==Upd::PASSED);
}
TEST(upd_waits_on_storage_fault){
  pair_at(18000); f.ctrl.dirty=true; upd_tick_(18000); CHECK(f.upd_now==Upd::RUNNING);
  f.ctrl.dirty=false; upd_tick_(18000); CHECK(f.upd_now==Upd::PASSED);
}

TEST(upd_same_build_retry){
  f=Fixture{}; f.upd.version=1; f.upd.state=(uint8_t)Upd::PASSED; f.upd.check=upd_check(f.upd);
  ota_end(true); CHECK(f.upd.fresh==1 && upd_ok(f.upd));
  bool ch; CHECK(upd_boot(f.upd,true,f.upd.build,ch)==Upd::RUNNING && ch);
}
TEST(upd_planned_restart_keeps_window){
  UpdRecord r{}; bool ch; upd_boot(r,false,"x",ch); upd_boot(r,true,"a",ch); CHECK(upd_plan(r,200000) && r.used2s==100);
  CHECK(upd_boot(r,true,"a",ch)==Upd::RUNNING && upd_window(r)==100000);
  const char* why="";
  CHECK(upd_step(Upd::RUNNING,100001,true,true,true,true,why,true,upd_window(r))==Upd::FAILED);
}
TEST(key_change_needs_maintenance){
  f=Fixture{}; api::srv=api::Server{}; api::srv.set_active(0xAA); alert_titles.clear(); t=1000; f.ctrl.cmd=true;
  key_guard_tick_();                                  // the key at boot
  api::srv.set_active(0xBB); key_guard_tick_();       // changed with the relay on: restore saved
  CHECK(api::srv.saves==1 && api::srv.flash[0]==0xAA && alert_titles.size()==1);
  t+=50; key_guard_tick_(); t+=40; key_guard_tick_();  // restore not active yet: no second write, no second alert
  CHECK(api::srv.saves==1 && alert_titles.size()==1);
  api::srv.activate(); t+=20; key_guard_tick_();
  CHECK(api::srv.saves==1 && api::srv.ctx.k[0]==0xAA);
  api::srv.clear(); t+=1000; key_guard_tick_(); api::srv.activate(); t+=20; key_guard_tick_();  // cleared with the relay on: undone
  CHECK(api::srv.saves==2 && api::srv.ctx.has && api::srv.ctx.k[0]==0xAA && alert_titles.size()==2);
  api::srv.set_active(0xDD); t+=1000; key_guard_tick_();   // a restore that never activates: 3 tries, then one alert
  for(int k=0;k<10;k++){t+=2500; key_guard_tick_();}
  CHECK(api::srv.saves==5 && alert_titles.size()==4);
  f.ctrl.cmd=false; api::srv.set_active(0xAA); key_guard_tick_();  // back to the approved key
  api::srv.clear(); key_guard_tick_();                // under maintenance (relay off, nothing pending): kept
  CHECK(api::srv.saves==5 && !api::srv.ctx.has);
  f.ctrl.cmd=true; api::srv.set_active(0xCC); key_guard_tick_();  // first key
  CHECK(api::srv.saves==5 && api::srv.ctx.k[0]==0xCC);
}
// An upload needs the relay off and nothing pending (and the unit key); Service hold is gone.
// An upload is taken with the relay on (it is held on through the restart); a pending start still refuses
// it, and maintenance (apply_unit, key changes) still needs the relay off.
TEST(upload_with_relay_on){
  pair_at(14000); CHECK(close_now());
  CHECK(ota_admit() && maint_block_()!=nullptr);
  try{ota_begin();}catch(int){}
  CHECK(f.ota_active);
  f.ota_active=false;
  CHECK(f.ctrl.request(false,Source::USER,t,ctx(),f.io).accepted);
  f.ctrl.ret_active=true;
  CHECK(!ota_admit());
  bool reboot=false;
  try{ota_begin();}catch(int){reboot=true;}
  CHECK(reboot && !f.ota_active);
  f.ctrl.ret_active=false;
}
// A trip whose save failed lives in RAM only: no upload and no apply_unit restart may drop it before the retry saved
// it; then both are open again.
TEST(unit_dirty){
  pair_at(14000); CHECK(close_now()); f.io.save_ok=false;
  CHECK(f.ctrl.trip(F_OVERLOAD,230,14,3220,40,0,false,t,ctx(),f.io));
  unit_stub.pending=true; apply_reboot_at_()=0;
  CHECK(f.ctrl.store_fault() && f.io.durable.wanted && !ota_admit() && maint_block_()!=nullptr);
  CHECK(!apply_unit() && apply_reboot_at_()==0);
  f.io.save_ok=true; t+=11000; f.ctrl.tick(t,ctx(),f.io);
  CHECK(f.io.durable.trip_bits==F_OVERLOAD && !f.io.durable.wanted && ota_admit() && maint_block_()==nullptr);
  CHECK(apply_unit() && apply_reboot_at_()!=0);
  unit_stub.pending=false; apply_reboot_at_()=0;
}
// The repeat check before the apply_unit restart sees a storage fault that arose in the 1 s delay.
TEST(unit_apply_dirty) {
  pair_at(14000); unit_stub.pending=true; apply_reboot_at_()=0;
  f.ctrl.dirty=true;
  bool accepted=apply_unit(); bool scheduled=apply_reboot_at_()!=0;
  f.ctrl.dirty=false; apply_reboot_at_()=0;
  bool clean=apply_unit(); t+=1000; f.ctrl.dirty=true;
  bool restarted=false;
  try {apply_unit_tick_();} catch (int) {restarted=true;}
  unit_stub.pending=false; apply_reboot_at_()=0;
  CHECK(!accepted && !scheduled && clean && !restarted);
}
// The planned-restart mark of the self-check is saved only right before the apply restart: a refused apply or a
// cancelled restart leaves the record unplanned, so a later unplanned boot is still a restart during the check.
static void apply_with_check_running_(uint64_t ms){
  pair_at(ms); bool ch;
  upd_boot(f.upd,false,"x",ch); upd_boot(f.upd,true,"a",ch);
  CHECK(f.upd.state==(uint8_t)Upd::RUNNING && f.upd_pref.save(&f.upd));
  unit_stub.pending=true; apply_reboot_at_()=0; commit_ok=true;
}
static bool upd_disk_planned_(){UpdRecord back{}; CHECK(f.upd_pref.load(&back)); return back.planned!=0;}
static bool apply_tick_restarts_(){bool r=false; try{apply_unit_tick_();}catch(int){r=true;} return r;}
static void apply_cleanup_(){
  unit_stub=UnitStub{}; apply_reboot_at_()=0; upd_restore_at_()=0; commit_ok=true; commit_unsure=false; key_set=true;
}
TEST(apply_refused_commit_leaves_check_unplanned){
  apply_with_check_running_(160000); commit_ok=false;
  CHECK(!apply_unit() && apply_reboot_at_()==0);
  CHECK(!f.upd.planned && !upd_disk_planned_() && upd_window(f.upd)==UPD_WINDOW_MS);
  apply_cleanup_();
}
// A staging write or the boot cleanup failed in this boot: apply commits nothing until a restart.
TEST(apply_refused_while_staging_incomplete){
  apply_with_check_running_(160000); unit_stub.stage_bad=true;
  CHECK(!apply_unit() && apply_reboot_at_()==0);
  CHECK(std::string(prov_err_())=="incomplete staging, restart before provisioning");
  unit_stub.pending=false;  // the failed write was the first of this boot, or the boot cleanup failed
  CHECK(!apply_unit() && apply_reboot_at_()==0);
  CHECK(std::string(prov_err_())=="incomplete staging, restart before provisioning");
  apply_cleanup_();
}
// The unit key is checked again at apply, not only by the setters.
TEST(apply_refused_without_unit_key){
  apply_with_check_running_(160000); key_set=false;
  CHECK(!apply_unit() && apply_reboot_at_()==0 && std::string(prov_err_())=="no unit key");
  apply_cleanup_();
}
// A selector written but not read back: the outcome is unknown, so no restart and no "not committed".
TEST(apply_unconfirmed_selector_reported_as_such){
  apply_with_check_running_(160000); commit_ok=false; commit_unsure=true;
  CHECK(!apply_unit() && apply_reboot_at_()==0);
  std::string e=prov_err_();
  CHECK(e.find("unconfirmed")!=std::string::npos && e.find("not committed")==std::string::npos);
  apply_cleanup_();
}
TEST(apply_restart_cancelled_leaves_check_unplanned){
  apply_with_check_running_(160000);
  CHECK(apply_unit() && apply_reboot_at_()!=0 && close_now());
  t+=1000; CHECK(!apply_tick_restarts_());
  CHECK(!f.upd.planned && !upd_disk_planned_() && upd_window(f.upd)==UPD_WINDOW_MS);
  apply_cleanup_();
}
TEST(apply_restart_plans_check_right_before_reboot){
  apply_with_check_running_(160000);
  CHECK(apply_unit() && !f.upd.planned && !upd_disk_planned_());
  t=170000; CHECK(apply_tick_restarts_());
  UpdRecord back{}; CHECK(f.upd_pref.load(&back) && back.planned && back.used2s==85 && f.upd.planned);
  bool ch; CHECK(upd_boot(back,true,"a",ch)==Upd::RUNNING && upd_window(back)==UPD_WINDOW_MS-170000);
  apply_cleanup_();
}
TEST(apply_restart_cancelled_when_plan_not_saved){
  apply_with_check_running_(160000);
  CHECK(apply_unit());
  f.upd_pref.good=false; t+=1000; CHECK(!apply_tick_restarts_());
  CHECK(!f.upd.planned && !upd_disk_planned_() && apply_reboot_at_()==0);
  apply_cleanup_();
}
// The plan not saved and the old record not saved back either: the plan may be in flash (the failed sync wrote it
// and its commit failed) or still queued (the restore was not taken). The restore is tried again from the tick until
// saved and synced: the flash ends with the old record, at once (a power loss then) and after a later sync of the
// queue.
static void apply_restore_fails_(int how){
  apply_with_check_running_(160000); f.upd_pref.queue=true;
  CHECK(apply_unit());
  if(how==0){f.upd_pref.syncs="wf";} else {f.upd_pref.saves="od"; f.upd_pref.syncs="f";}
  t+=1000; CHECK(!apply_tick_restarts_() && !f.upd.planned);
}
TEST(apply_failed_restore_retried_until_saved){
  for(int how=0;how<2;how++){
    apply_restore_fails_(how);
    f.upd_pref.good=false; t+=10000; CHECK(!apply_tick_restarts_());  // the first retry fails as well
    f.upd_pref.good=true; t+=10000; CHECK(!apply_tick_restarts_());  // the next one is saved and synced
    CHECK(!upd_disk_planned_() && !f.upd_pref.have);
    f.upd_pref.flush();
    CHECK(!upd_disk_planned_() && f.upd_pref.disk.size()==sizeof(UpdRecord));
    apply_cleanup_();
  }
}
// While the restore is pending apply_unit is refused (no new plan); once it is saved an apply restarts again.
TEST(apply_refused_while_restore_pending){
  apply_restore_fails_(1);
  CHECK(!apply_unit() && apply_reboot_at_()==0);
  CHECK(std::string(prov_err_()).find("update check record")!=std::string::npos);
  t+=10000; CHECK(!apply_tick_restarts_());
  CHECK(apply_unit() && apply_reboot_at_()!=0);
  t+=1000; CHECK(apply_tick_restarts_() && upd_disk_planned_());
  apply_cleanup_();
}
// Every software restart (a restart by hand, an upload, apply_unit) runs on_shutdown, shutdown() of plug_ext.h, whose
// final sync tries every queued record once: with the restore pending it is tried there first, so that sync writes
// the old record, not a plan still queued, also when the restore's own sync fails.
TEST(apply_pending_restore_tried_at_shutdown){
  for(int how=0;how<2;how++){
    apply_restore_fails_(how);
    f.upd_pref.good=false; shutdown();
    CHECK(!upd_disk_planned_() && !f.upd_pref.have && f.upd_pref.disk.size()==sizeof(UpdRecord));
    apply_cleanup_();
  }
}
// The boot after a planned restart clears the plan in RAM. When that save fails the plan stays in flash, so the save
// is tried again (the retry of glue/maint.h) until saved and synced: a crash boot after it is a restart during the
// check (FAILED), not a planned one.
TEST(upd_boot_failed_save_retried_until_saved){
  apply_with_check_running_(160000);
  CHECK(apply_unit()); t=170000; CHECK(apply_tick_restarts_() && upd_disk_planned_());
  apply_cleanup_();
  f.upd_pref.queue=true; f.upd_pref.saves="d"; upd_boot_lines_();
  CHECK(f.upd_now==Upd::RUNNING && !f.upd.planned && upd_disk_planned_());
  f.upd_pref.good=false; t+=10000; CHECK(!apply_tick_restarts_());  // the first retry fails as well
  f.upd_pref.good=true; t+=10000; CHECK(!apply_tick_restarts_());  // the next one is saved and synced
  upd_boot_lines_();  // a crash
  CHECK(f.upd_now==Upd::FAILED && std::string(f.upd_why)=="restart during the check");
  apply_cleanup_();
}
// repair_credentials takes the guards of apply_unit (unit key, maintenance, no failed staging) before it touches the
// store, answers "nothing to repair" when the reader has no note, and never restarts.
TEST(repair_credentials_guarded_no_restart){
  apply_with_check_running_(160000); unit_stub.pending=false; repairs=0; repair_none=false;
  key_set=false; CHECK(!repair_credentials() && std::string(prov_err_())=="no unit key");
  key_set=true; unit_stub.stage_bad=true;
  CHECK(!repair_credentials() && std::string(prov_err_())=="incomplete staging, restart before provisioning");
  unit_stub.stage_bad=false; CHECK(close_now());
  CHECK(!repair_credentials() && std::string(prov_err_())=="the relay is on" && repairs==0);
  CHECK(f.ctrl.request(false,Source::USER,t,ctx(),f.io).accepted);
  repair_none=true; CHECK(!repair_credentials() && std::string(prov_err_())=="nothing to repair" && repairs==1);
  repair_none=false; CHECK(repair_credentials() && repairs==2 && apply_reboot_at_()==0);
  t+=2000; CHECK(!apply_tick_restarts_());
  apply_cleanup_();
}
// The pad is held only by a committed upload with the relay on, never by a failed one or with the relay off.
TEST(hold_only_committed_upload_relay_on){
  pair_at(14000); CHECK(close_now()); g0=Gpio0{}; g0.pad=g0.reg=1;
  ota_end(false); CHECK(!g0.held && !rtc_pin_was_held());
  ota_end(true); CHECK(g0.held && rtc_pin_was_held() && rtc_pin_was_on());
  pin_write(true); CHECK(!g0.held && !rtc_pin_was_held() && rtc_pin_was_on());
  CHECK(f.ctrl.request(false,Source::USER,t,ctx(),f.io).accepted);
  g0=Gpio0{}; ota_end(true); CHECK(!g0.held && !rtc_pin_was_held() && g0.ev.find("hold")==std::string::npos);
}
// A cut-off, trip or OFF by hand after the hold lands at once: the level, then the release.
TEST(off_releases_hold){
  for(int trip=0;trip<2;trip++){
    g0=Gpio0{}; g0.pad=g0.reg=1; Controller k; k.cmd=true; k.rec.wanted=1; DevIo io; io.ready=true;
    CHECK(pin_hold_for_restart(k.cmd) && g0.held);
    if(trip) k.trip(F_OVERLOAD,230,18,4000,40,0,false,1000,ready_ctx(),io);
    else CHECK(k.request(false,Source::USER,1000,ready_ctx(),io).accepted);
    CHECK(!k.cmd && !g0.held && g0.pad==0 && g0.ev=="hold,level0,release," && !rtc_pin_was_held());
  }
}
// Boot after the planned restart: the pin is driven on first, then the hold is released; the pad never goes low and
// no switching cycle is counted.
TEST(hold_kept_boot_drives_then_releases){
  g0_held_high(); pin_held_=true; Controller k; k.rec.wanted=1; uint32_t closes=k.rec.closes; DevIo io; io.ready=true;
  Ctx c; c.ready=Ready::WAIT_METER;
  pin_boot(k,BootKind::SOFTWARE,true,0,c,io,true);
  CHECK(k.cmd && k.kept_pending && g0.pad==1 && !g0.held && !g0.low && g0.ev=="level1,release," &&
        k.rec.closes==closes && !pin_held_);
}
// A crash after the hold (or any reset that is not the planned one): the pin is driven off, then released.
TEST(hold_crash_boot_releases_off){
  g0_held_high(); pin_held_=true; Controller k; k.rec.wanted=1; DevIo io; io.ready=true;
  pin_boot(k,BootKind::CRASH,true,0,ready_ctx(),io,true);
  CHECK(!k.cmd && g0.pad==0 && !g0.held && g0.ev=="level0,release,");
  g0_held_high(); pin_held_=true; Controller k2; k2.rec.wanted=1; DevIo io2; io2.ready=true;
  pin_boot(k2,BootKind::SOFTWARE,true,0,ready_ctx(),io2,false);  // button restart: no hold was set
  CHECK(!k2.cmd && k2.boot_pending && g0.pad==0 && !g0.held && g0.ev=="level0,release,");
}
// Safe mode: the hold is released before the pin is driven low (a held pad ignores the level).
TEST(safe_mode_releases_hold){
  g0_held_high();
  safe_mode_entered();
  CHECK(!g0.held && g0.pad==0 && g0.ev.rfind("release,",0)==0 && g0.ev.find("level0")!=std::string::npos);
  CHECK(!pin_hold_for_restart(true) && !g0.held);
  f.safe_mode=false; pin_direct_=false; unit_nvs.clear();
}
// A failed hold is not recorded as held (no held bit, false); a failed release keeps pin_held_ so the next pin write
// releases again; the RTC word still records the level written. Normal and safe-mode path.
TEST(hold_errors){
  g0=Gpio0{}; g0.pad=g0.reg=1; pin_held_=false; rtc_pin_state_=RTC_PIN_MAGIC|1u; fail_en=1;
  CHECK(!pin_hold_for_restart(true) && !g0.held && !pin_held_ && !rtc_pin_was_held() && rtc_pin_was_on());
  CHECK(pin_hold_for_restart(true) && g0.held && pin_held_ && rtc_pin_was_held());
  fail_dis=1; pin_write(false);
  CHECK(pin_held_ && g0.held && g0.pad==1 && !rtc_pin_was_on() && !rtc_pin_was_held());
  pin_write(false);
  CHECK(!pin_held_ && !g0.held && g0.pad==0);
  for(int i=0;i<2;i++) pin_write(false);
  CHECK(g0.ev=="hold_err,hold,level0,release_err,level0,release,level0,level0,");
  g0_held_high(); pin_held_=true; pin_direct_=true; fail_dis=1; pin_write(false);
  CHECK(pin_held_ && g0.held && g0.pad==1);
  pin_write(false);
  CHECK(!pin_held_ && !g0.held && g0.pad==0);
  pin_direct_=false; fail_en=fail_dis=0;
}
// Safe mode drives the pin off once: a release that fails the first time is tried again there (no later pin write
// comes in safe mode), so the pad does not stay held high.
TEST(safe_mode_first_release){
  g0_held_high(); pin_held_=true; fail_dis=1;
  safe_mode_entered();
  CHECK(!g0.held && !pin_held_ && g0.pad==0);
  pin_direct_=false; f.safe_mode=false; pin_held_=false; fail_dis=0; unit_nvs.clear();
}
// An uncommissioned unit (e.g. its web login missing after the upload restart) does not keep a held relay on: the
// pin is driven off, then the hold is released.
TEST(unit_identity){
  Controller k; MockIo io; Ctx c; c.commissioned=false; k.rec.wanted=1;
  k.boot(BootKind::SOFTWARE,true,0,c,io,true); CHECK(!k.cmd && !io.pin_on && io.pin_off);
  g0_held_high(); pin_held_=true; Controller k2; k2.rec.wanted=1; DevIo io2; io2.ready=true;
  pin_boot(k2,BootKind::SOFTWARE,true,0,c,io2,true);
  CHECK(!k2.cmd && !k2.kept_pending && g0.pad==0 && !g0.held && g0.ev=="level0,release," && !pin_held_);
}
// A voluntary restart (SSH "restart", the Restart button and its 3-6 s button press) is refused on a storage fault:
// the trip or scheduled end still in RAM only would be lost. Once the retry saved it, a restart with the relay on
// goes ahead (the software restart brings the relay back).
// The seed of a run kept on through the upload restart: the boot lines of plug_ext.h after pin_boot.
void kept_seed(){auto &p=P(); (void) p;
''' + kept_seed + r'''}
// The relay the boot wanted (boot report): after a crash the saved wanted or a pending power cycle return, not the
// policy `on`; otherwise `on`. The boot line of plug_ext.h.
void boot_wanted(bool on){auto &p=P();
''' + boot_wanted + r'''}
TEST(boot_on_wanted_after_crash){
  f=Fixture{}; f.boot_kind=BootKind::CRASH; f.ctrl.rec.wanted=0; f.ctrl.rec.reserved|=RF_RETURN_PENDING;
  boot_wanted(false); CHECK(f.boot_on_wanted);
  f=Fixture{}; f.boot_kind=BootKind::CRASH; f.ctrl.rec.wanted=0;
  boot_wanted(true); CHECK(!f.boot_on_wanted);
  f=Fixture{}; f.boot_kind=BootKind::SOFTWARE; f.ctrl.rec.wanted=0;
  boot_wanted(true); CHECK(f.boot_on_wanted);
}
TEST(restart_storage_fault){
  pair_at(14000); CHECK(close_now()); f.ctrl.dirty=true;
  int reboots=0; const char *why=nullptr;
  try{why=request_restart();}catch(int){reboots++;}
  CHECK(reboots==0 && why!=nullptr && strcmp(why,"storage fault")==0 && request_restart(false)!=nullptr);
  f.ctrl.dirty=false;
  CHECK(request_restart(false)==nullptr && reboots==0);
  try{request_restart();}catch(int){reboots++;}
  CHECK(reboots==1 && f.ctrl.cmd);
}
// The receipt of the last run is taken by after_() at the relay edges: the OFF by hand ends it with its decision.
TEST(receipt_glue){
  pair_at(14000); CHECK(request(true,Source::USER).accepted && f.ctrl.cmd && f.receipt.running);
  f.acct.add(20,0.2f); t+=60000;
  CHECK(request(false,Source::USER).accepted);
  CHECK(f.receipt.have && !f.receipt.running && f.receipt.last.end==Source::USER &&
        f.receipt.last.decision==f.ctrl.last.seq && f.receipt.last.pulses==20 && f.receipt.last.elapsed_s==60);
}
// Each relay edge re-seeds the load step log as a relay edge (no step from the level before the edge, the first
// trusted frame after it is no plateau); a decision without an edge does not.
TEST(relay_edge_reseeds_load_steps){
  pair_at(14000); int n=step_reseeds, e=step_edges;
  CHECK(request(true,Source::USER).accepted && f.ctrl.cmd && step_reseeds==n+1);
  request(true,Source::USER); CHECK(f.ctrl.cmd && step_reseeds==n+1);
  t+=1000; CHECK(request(false,Source::USER).accepted && !f.ctrl.cmd && step_reseeds==n+2 && step_edges==e+2);
}
TEST(empty_apply){
  f=Fixture{}; bool reboot=false;
  try{apply_unit();}catch(int){reboot=true;}
  CHECK(!reboot);
}
TEST(remote_lost_off){
  pair_at(14000); CHECK(close_now()); loop_owner=false;
  request(false,Source::USER); request(true,Source::USER); loop_owner=true;
  int r=f.remote.exchange(0); if(r) request(r==2,Source::USER);
  CHECK(!f.ctrl.cmd);
}
// After a boot that kept the relay on (upload restart), the first OFF is an edge for after_(): it cancels a start
// that another task handed over before it, sets the manual stop and closes the partial run.
TEST(kept_boot_first_off_cancels_queued_start){
  pair_at(14000); after_(); CHECK(!f.ctrl.cmd);
  f.ctrl.boot(BootKind::SOFTWARE,true,t,ctx(),f.io,true); kept_seed();
  CHECK(f.ctrl.cmd && f.ctrl.kept_pending && f.receipt.running);
  loop_owner=false; CHECK(request(true,Source::USER).accepted); loop_owner=true;
  t+=1000; CHECK(request(false,Source::USER).accepted);
  CHECK(!f.ctrl.cmd && f.remote.v==0 && f.ctrl.manual_stop());
  CHECK(f.receipt.have && !f.receipt.running && f.receipt.last.partial && f.receipt.last.end==Source::USER);
  int r=f.remote.exchange(0); if(r) request(r==2,Source::USER);
  CHECK(!f.ctrl.cmd && f.ctrl.manual_stop());
}
// A run kept on through the upload restart started before the boot: the run minimum learns neither its end nor its
// first 6 h segment (frames every 2 s at 40 W, as on_power feeds them); a later full segment is learned. The grace of
// the alerts counts from the boot.
void kept_frames(uint64_t to){for(; t<=to; t+=2000){f.run_min.frame(f.ctrl.cmd,f.on_since,40,t);
  if(f.run_min.segment(t,expected_load_threshold.state,f.learn)) f.learn_pref.save(&f.learn);}}
TEST(kept_run_is_not_learned){
  pair_at(14000); f.ctrl.boot(BootKind::SOFTWARE,true,t,ctx(),f.io,true); kept_seed();
  CHECK(f.ctrl.cmd);
  kept_frames(14000+10*60000);
  t+=1000; CHECK(request(false,Source::USER).accepted && !f.ctrl.cmd && f.learn.n==0);
  CHECK(f.on_since==14000);
  pair_at(14000); f.ctrl.boot(BootKind::SOFTWARE,true,t,ctx(),f.io,true); kept_seed();
  kept_frames(14000+60000+LEARN_SEGMENT_MS+2000); CHECK(f.learn.n==0);
  kept_frames(14000+60000+2*LEARN_SEGMENT_MS+2000); CHECK(f.learn.n==1);
}
// A run switched on after the boot is learned at its end.
TEST(normal_run_is_learned){
  pair_at(14000); CHECK(request(true,Source::USER).accepted && f.ctrl.cmd && f.on_since==14000);
  kept_frames(14000+10*60000);
  t+=1000; CHECK(request(false,Source::USER).accepted && f.learn.n==1 && f.learn.w[0]==40);
}
TEST(import_two_bad_edits){
  f=Fixture{}; number::Number a{3}, b{20}, c{207}, d{253};
  auto write=[](number::Number& x, float v, number::Number& y){
    if(check_pair(&x,v,true,&y)) x.state=v;
  };
  write(a,30,b); write(c,260,d);
  if(f.revert_n) f.revert_n->state=f.revert_v;
  CHECK(a.state<b.state && c.state<d.state);
}
constexpr int SSH_ERROR=-1;
struct SSHConsole {void *channel_=this; bool write_(const char*,size_t);};
size_t taken=0;
int ssh_channel_write(void*,const char*,size_t){taken++; return 1;}
''' + extract_ssh("bool SSHConsole::write_(") + r'''
TEST(ssh_short_write){
  SSHConsole s; taken=0; bool ok=s.write_("1234",4); CHECK(!ok || taken==4);
}
// The refused password login logs the client's user name: no control character reaches the log, and the name is cut.
namespace sshauth {
std::string logged;
template<class... A> void log_(const char*, const char* fmt, A... a){
  char b[512]; snprintf(b,sizeof b,fmt,a...); logged+=b; logged+="\n";
}
#undef ESP_LOGW
#undef ESP_LOGI
#define ESP_LOGW(...) log_(__VA_ARGS__)
#define ESP_LOGI(...) log_(__VA_ARGS__)
static const char *const TAG = "ssh_console";
using ssh_session = void*;
constexpr int SSH_AUTH_DENIED=1, SSH_AUTH_SUCCESS=0;
struct SSHConsole {
  std::string username_="admin", password_="long enough pass";
  bool authenticated_=false;
  static int auth_password_cb(ssh_session, const char*, const char*, void*);
};
''' + extract_ssh("int SSHConsole::auth_password_cb(") + r'''
#undef ESP_LOGW
#undef ESP_LOGI
#define ESP_LOGW(...) ((void)0)
#define ESP_LOGI(...) log_sink_(__VA_ARGS__)
TEST(SSH_refused_user_name_logged_printable){
  SSHConsole c; logged.clear();
  std::string user="x\x1b[2J\r\nssh_console: password auth accepted for user 'admin'"+std::string(200,'y');
  CHECK(SSHConsole::auth_password_cb(nullptr,user.c_str(),"wrong password",&c)==SSH_AUTH_DENIED && !c.authenticated_);
  bool clean=!logged.empty();
  for(size_t k=0;k+1<logged.size();k++) clean&=logged[k]>=0x20 && logged[k]<0x7f;
  CHECK(clean && logged.back()=='\n' && logged.size()<120);
  logged.clear();
  CHECK(SSHConsole::auth_password_cb(nullptr,"admin","long enough pass",&c)==SSH_AUTH_SUCCESS && c.authenticated_);
  CHECK(logged.find("'admin'")!=std::string::npos);
}
}
// The SSH host key made on the plug: written only with room for it above the NVS reserve, the same room as a
// provisioned value (plogic::NVS_FREE_RESERVE plus plogic::nvs_str_entries of the key with its terminator); too
// little room or no count keeps SSH off with the reason logged, nothing written. The key double is 416 characters,
// 13 entries of 32 bytes: its terminator takes one entry more, so a room check without the terminator lets it in.
namespace sshhostkey {
std::string logged;
template<class... A> void log_(const char*, const char* fmt, A... a){
  char b[512]; snprintf(b,sizeof b,fmt,a...); logged+=b; logged+="\n";
}
bool has(const std::string &s,const char *x){return s.find(x)!=std::string::npos;}
#undef ESP_LOGE
#undef ESP_LOGI
#define ESP_LOGE(...) log_(__VA_ARGS__)
#define ESP_LOGI(...) log_(__VA_ARGS__)
static const char *const TAG = "ssh_console";
using nvs_handle_t = int;
using esp_err_t = int;
constexpr int ESP_ERR_NVS_NOT_FOUND = 0x1102, NVS_READWRITE = 1, SSH_OK = 0, SSH_KEYTYPE_ED25519 = 3;
using ssh_key = int*;
const size_t KEY_LEN = 416;
int key_obj=0, sets=0, commits=0, stats_rc=ESP_OK; size_t stats_avail=1000;
int ssh_pki_generate_key(int, void*, ssh_key *k){*k=&key_obj; return SSH_OK;}
int ssh_pki_export_privkey_base64(ssh_key, void*, void*, void*, char **b){
  *b=static_cast<char*>(malloc(KEY_LEN+1)); memset(*b,'k',KEY_LEN); (*b)[KEY_LEN]='\0'; return SSH_OK;
}
void ssh_string_free_char(char *b){free(b);}
void ssh_key_free(ssh_key){}
int nvs_open(const char*, int, nvs_handle_t *h){*h=1; return ESP_OK;}
void nvs_close(nvs_handle_t){}
int nvs_get_str(nvs_handle_t, const char*, char*, size_t*){return ESP_ERR_NVS_NOT_FOUND;}
int nvs_set_str(nvs_handle_t, const char*, const char *){sets++; return ESP_OK;}
int nvs_commit(nvs_handle_t){commits++; return ESP_OK;}
struct nvs_stats_t {size_t used_entries, free_entries, available_entries, total_entries, namespace_count;};
int nvs_get_stats(const char*, nvs_stats_t *st){*st=nvs_stats_t{100,stats_avail+126,stats_avail,1386,3}; return stats_rc;}
struct SSHConsole {
  std::string host_key_;
  bool load_or_make_host_key_();
};
''' + extract_ssh("bool SSHConsole::load_or_make_host_key_(") + r'''
#undef ESP_LOGE
#undef ESP_LOGI
#define ESP_LOGE(...) ((void)0)
#define ESP_LOGI(...) log_sink_(__VA_ARGS__)
TEST(SSH_host_key_written_only_with_nvs_room){
  const size_t need=NVS_FREE_RESERVE+nvs_str_entries(KEY_LEN+1);
  struct Case {int rc; size_t avail; bool ok; const char *why;};
  const Case cases[]={{ESP_OK,need-1,false,"not enough NVS room"},{-1,1000,false,"NVS room not known"},
                      {ESP_OK,need,true,"generated and saved"}};
  for(const Case &k:cases){
    SSHConsole c; logged.clear(); sets=commits=0; stats_rc=k.rc; stats_avail=k.avail;
    bool ok=c.load_or_make_host_key_();
    if(k.ok) CHECK(ok && sets==1 && commits==1 && c.host_key_==std::string(KEY_LEN,'k') && has(logged,k.why));
    else CHECK(!ok && sets==0 && commits==0 && c.host_key_.empty() && has(logged,k.why) &&
               has(logged,"SSH stays off"));
  }
  stats_rc=ESP_OK; stats_avail=1000;
}
}
namespace shell_idle {
using ssh_channel=int;
constexpr int MAX_LINE_LEN=256, READ_TIMEOUT_MS=200, SSH_ERROR=-1;
constexpr uint32_t IDLE_EXIT_MS=600000;
uint32_t t, reads;
uint32_t millis(){return t;}
bool ssh_channel_is_open(int){return true;}
bool ssh_channel_is_eof(int){return false;}
int ssh_channel_read_timeout(int, char *c, int, int, int ms){
  t+=ms;
  if(++reads==2000){*c='a'; return 1;}
  if(reads>5500) return SSH_ERROR;
  return reads%2 ? -2 : 0;
}
struct SSHConsole {
  std::string prompt_;
  bool write_(const char *, size_t=0){return true;}
  void run_line_(char *){}
  void console_loop_(ssh_channel);
};
''' + extract_ssh("void SSHConsole::console_loop_(") + r'''
TEST(SSH_idle_releases_session){
  t=UINT32_MAX-100000; reads=0;
  SSHConsole c; c.console_loop_(0);
  CHECK(reads==5000);
}
}
// The SSH restart, relay and led commands: the real loop(), the request handshake (claim_, answered_, await_) and the
// commands with the command state of ssh_console.h, a fake clock and a fake task delay that can run a step of the
// main loop. The console answers from the loop's answer to its own request only, and "withdrawn" means the request
// can no longer be done.
namespace sshrestart {
std::atomic<uint32_t> now{0};
std::function<void()> preempt;
std::atomic<int> delays{0};
std::function<void()> on_delay, on_millis, on_guard, on_perform;
uint32_t millis(){
  uint32_t t=now.load();
  if(on_millis && t>2000){auto step=on_millis; on_millis=nullptr; step();}
  return t;
}
constexpr uint32_t pdMS_TO_TICKS(uint32_t ms){return ms;}
void vTaskDelay(uint32_t ticks){
  now+=ticks; delays++;
  if(on_delay) on_delay();
  std::this_thread::yield();
}
struct ssh_server_callbacks_struct{};
struct ssh_channel_callbacks_struct{};
using ssh_channel=void*;
struct Light {
  bool on=false;
  struct Values {Light *l; bool is_on() const {return l->on;}} remote_values{this};
  struct Call {Light *l; bool v=false; Call &set_state(bool s){v=s; return *this;}
    void perform(){if(on_perform) on_perform(); l->on=v;}};
  Call make_call(){return Call{this};}
};
struct Relay {bool state=false;};
struct SSHConsole {
  using RestartRequest = const char *(*)(bool now);
  void loop();
  static int cmd_restart(void *context, int argc, char **argv);
  static int cmd_relay(void *context, int argc, char **argv);
  static int cmd_led(void *context, int argc, char **argv);
  std::function<bool(int, uint32_t)> relay_request_;
  Relay relay_obj_;
  Relay *relay_=&relay_obj_;
  Light led_obj_;
  Light *led_=&led_obj_;
  uint32_t status_ms_{0};
  std::string out;
  void write_(const char *text){out+=text;}
  void printf_(const char *fmt, ...) __attribute__((format(printf, 2, 3)));
''' + ssh_state + r'''};
void SSHConsole::printf_(const char *fmt, ...){
  char b[256]; va_list ap; va_start(ap,fmt); vsnprintf(b,sizeof b,fmt,ap); va_end(ap); out+=b;
}
void SSHConsole::snapshot_(){
  status_ms_=millis(); relay_on_.store(relay_->state); led_on_.store(led_->remote_values.is_on());
}
''' + extract_ssh("void SSHConsole::loop()") + extract_ssh("bool SSHConsole::claim_(") + \
      extract_ssh("void SSHConsole::answered_(") + extract_ssh("SSHConsole::Wait SSHConsole::await_(") + \
      extract_ssh("int SSHConsole::cmd_restart(") + relay_src + \
      extract_ssh("int SSHConsole::cmd_led(") + r'''
int asks=0, restarts=0;
const char *answer=nullptr;
const char *guard(bool now_restart){
  if(now_restart){restarts++; return answer;}
  asks++; if(on_guard) on_guard(); return answer;
}
void reset(){now=0; delays=0; on_delay=on_millis=on_guard=on_perform=nullptr; asks=restarts=0; answer=nullptr;}
int run(SSHConsole &c){return SSHConsole::cmd_restart(&c,1,nullptr);}
int cmd(SSHConsole &c,int (*f)(void *,int,char **),const char *verb,const char *arg){
  char a0[16], a1[16]; snprintf(a0,sizeof a0,"%s",verb); snprintf(a1,sizeof a1,"%s",arg);
  char *argv[]={a0,a1}; return f(&c,2,argv);
}
int relay(SSHConsole &c,const char *arg){return cmd(c,&SSHConsole::cmd_relay,"relay",arg);}
int led(SSHConsole &c,const char *arg){return cmd(c,&SSHConsole::cmd_led,"led",arg);}
bool has(const std::string &s,const char *x){return s.find(x)!=std::string::npos;}
// The relay controller double: records the actions and the ages of the requests, runs on_relay once (inside the
// request, as the loop's step), then refuses while `refuse` is set, else switches.
std::vector<int> actions;
std::vector<uint32_t> ages;
bool refuse=false;
std::function<void()> on_relay;
std::function<bool(int, uint32_t)> controller(SSHConsole &c){
  return [&c](int action, uint32_t age){
    actions.push_back(action); ages.push_back(age);
    if(on_relay){auto step=on_relay; on_relay=nullptr; step();}
    if(refuse) return false;
    c.relay_->state = action == 2 ? !c.relay_->state : action == 1;
    return true;
  };
}
void reset_relay(){reset(); actions.clear(); ages.clear(); refuse=false; on_relay=nullptr;}
// A start typed at 100 ms and taken by the loop at 600 ms reaches the controller with its age, 500 ms (the controller
// refuses a start older than the last OFF by it).
TEST(SSH_relay_start_reaches_the_controller_with_its_age){
  reset_relay(); SSHConsole c; c.relay_request_=controller(c);
  now=100;
  on_delay=[&]{if(now==600) c.loop();};
  relay(c,"on");
  CHECK(has(c.out,"relay: on\r\n") && actions==std::vector<int>{1} && ages==std::vector<uint32_t>{500});
  reset_relay();
}
// The relay and the LED change again after the loop answered and before the console reads the answer: the printed
// state is the answer's, not the state at the time of reading.
TEST(SSH_relay_and_led_print_the_answered_state){
  reset_relay(); SSHConsole c; c.relay_request_=controller(c);
  on_delay=[&]{
    c.loop();
    c.relay_obj_.state=!c.relay_obj_.state; c.led_obj_.on=!c.led_obj_.on; c.snapshot_();
  };
  relay(c,"on");
  CHECK(has(c.out,"relay: on\r\n") && !c.relay_obj_.state);
  c.out.clear();
  on_delay=[&]{
    c.loop();
    c.relay_obj_.state=!c.relay_obj_.state; c.led_obj_.on=!c.led_obj_.on; c.snapshot_();
  };
  led(c,"on");
  CHECK(has(c.out,"led: on\r\n") && !c.led_obj_.on);
  reset_relay();
}
// A start whose post finds the request no longer free (taken between the check and the post) is busy: the console
// never waits for another request's answer. The delay double ends a wait after 200 turns.
TEST(SSH_relay_start_whose_post_fails_is_busy){
  reset_relay(); SSHConsole c; c.relay_request_=controller(c);
  now=5000;
  on_millis=[&]{c.relay_start_.phase.store(SSHConsole::Phase::PHASE_LEFT);};
  on_delay=[&]{if(delays>200) c.relay_start_.phase.store(SSHConsole::Phase::PHASE_ANSWERED);};
  relay(c,"on");
  CHECK(has(c.out,"relay busy") && delays==0 && actions.empty());
  reset_relay();
}
// An LED command left with the loop by a call that timed out, then a relay start the controller refuses: the loop
// takes the LED command just before the start is posted. The start's answer is the loop's answer to that start
// ("(refused)"), not the state and verdict before it was handled.
TEST(SSH_relay_answer_is_its_own_after_a_left_led_command){
  reset_relay(); SSHConsole c; c.relay_request_=controller(c); refuse=true;
  led(c,"on");
  CHECK(has(c.out,"led: request waiting for the main loop") && !c.led_obj_.on);
  c.out.clear();
  on_millis=[&]{c.loop();};
  on_delay=[&]{c.loop();};
  relay(c,"on");
  CHECK(has(c.out,"relay: off (refused)") && actions==std::vector<int>{1} && c.led_obj_.on);
  reset_relay();
}
// A relay start and an LED command handled in one loop: each command prints its own answer.
TEST(SSH_relay_and_led_in_one_loop_answer_each_their_own){
  reset_relay(); SSHConsole c; c.relay_request_=controller(c);
  led(c,"on");
  c.out.clear();
  on_delay=[&]{c.loop();};
  relay(c,"on");
  CHECK(has(c.out,"relay: on\r\n") && actions==std::vector<int>{1} && c.led_obj_.on);
  c.out.clear(); led(c,"off");
  CHECK(has(c.out,"led: off\r\n") && !c.led_obj_.on);
  reset_relay();
}
// An OFF left waiting by a call that timed out refuses a start, also while the loop is switching it off (taken, not
// answered yet); the start never runs after the OFF.
TEST(SSH_relay_start_refused_while_an_off_is_with_the_loop){
  reset_relay(); SSHConsole c; c.relay_request_=controller(c); c.relay_obj_.state=true;
  relay(c,"off");
  CHECK(has(c.out,"relay: request waiting for the main loop"));
  c.out.clear(); relay(c,"on");
  CHECK(has(c.out,"refused: an OFF is still waiting") && actions.empty());
  std::string during;
  on_relay=[&]{c.out.clear(); relay(c,"on"); during=c.out;};
  c.loop();
  CHECK(has(during,"refused: an OFF is still waiting") && actions==std::vector<int>{0} && !c.relay_obj_.state);
  c.loop(); now+=1000; c.loop();
  CHECK(actions==std::vector<int>{0} && !c.relay_obj_.state);
  reset_relay();
}
// A start the loop did not take in 2 s is withdrawn and never runs later. A left OFF or LED command is done by the
// next loop; until then the same command again is busy.
TEST(SSH_relay_start_not_taken_is_withdrawn_left_commands_are_done){
  reset_relay(); SSHConsole c; c.relay_request_=controller(c);
  relay(c,"on");
  CHECK(has(c.out,"start withdrawn"));
  c.loop(); now+=1000; c.loop();
  CHECK(actions.empty() && !c.relay_obj_.state);
  c.out.clear(); c.relay_obj_.state=true;
  relay(c,"off"); led(c,"on");
  CHECK(has(c.out,"relay: request waiting") && has(c.out,"led: request waiting"));
  c.out.clear(); relay(c,"off"); led(c,"off");
  CHECK(has(c.out,"relay busy") && has(c.out,"led busy"));
  c.loop();
  CHECK(actions==std::vector<int>{0} && !c.relay_obj_.state && c.led_obj_.on);
  c.out.clear(); on_delay=[&]{c.loop();}; led(c,"toggle");
  CHECK(has(c.out,"led: off\r\n") && !c.led_obj_.on);
  reset_relay();
}
// The console times out while the loop is still switching a start: the outcome is not known (the start may still
// happen), never "withdrawn"; another start meanwhile is busy; once the loop has answered the next start is taken.
// Hand-over by flags as in the restart case above; the wall-clock deadline only ends a broken run.
TEST(SSH_relay_start_claimed_at_the_timeout_is_outcome_unknown){
  reset_relay(); SSHConsole c; c.relay_request_=controller(c);
  std::atomic<bool> posted{false}, claimed{false}, first_done{false}, hold{true};
  std::string first, second, third;
  auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
  auto wait_for=[&](std::atomic<bool> &flag){
    while(!flag && std::chrono::steady_clock::now()<deadline) std::this_thread::yield();
  };
  on_delay=[&]{if(hold.exchange(false)){posted=true; wait_for(claimed); now+=2100;}};
  on_relay=[&]{
    claimed=true; wait_for(first_done);
    first=c.out; c.out.clear();
    relay(c,"on"); second=c.out; c.out.clear();
  };
  std::thread console([&]{relay(c,"on"); first_done=true;});
  wait_for(posted);
  c.loop();
  console.join();
  on_delay=[&]{c.loop();};
  relay(c,"toggle"); third=c.out;
  CHECK(first_done && has(first,"unknown") && !has(first,"withdrawn"));
  CHECK(has(second,"busy"));
  CHECK(has(third,"relay: off\r\n") && actions==std::vector<int>{1,2});
  reset_relay();
}
// A relay request the loop finds posted when the restart is due is done first (a toggle that switches off is posted
// as a start): the restart waits for the next loop. Posted here by hand: a command admitted before the restart was
// scheduled and still with the loop when the restart is due.
TEST(SSH_toggle_off_before_due_restart){
  reset_relay(); SSHConsole c; c.restart_request_=&guard; c.relay_request_=controller(c);
  c.relay_->state=true;
  on_delay=[&]{c.loop();};
  run(c);
  CHECK(asks==1 && !restarts);
  now+=310;
  int restarts_at_toggle=-1;
  on_relay=[&]{restarts_at_toggle=restarts;};
  c.relay_start_.cmd.store(2); c.relay_start_ms_.store(now);
  c.relay_start_.phase.store(SSHConsole::Phase::PHASE_POSTED);
  c.loop();
  CHECK(restarts_at_toggle==0 && !c.relay_->state && !restarts);
  c.loop();
  CHECK(restarts==1);
  on_relay=nullptr;
  reset_relay();
}
// The same for an OFF the console left to the loop at its timeout (LEFT): done first, the restart in the next loop.
TEST(SSH_left_stop_before_due_restart){
  reset_relay(); SSHConsole c; c.restart_request_=&guard; c.relay_request_=controller(c);
  c.relay_->state=true; on_delay=[&]{c.loop();};
  CHECK(run(c)==0);
  now+=310;
  c.relay_stop_.phase.store(SSHConsole::Phase::PHASE_LEFT);
  c.loop();
  CHECK(!c.relay_->state && !restarts && actions==std::vector<int>{0});
  c.loop(); CHECK(restarts==1);
  reset_relay();
}
TEST(SSH_stop_before_due_restart){
  reset_relay(); SSHConsole c; c.restart_request_=&guard; c.relay_request_=controller(c);
  c.relay_->state=true;
  on_delay=[&]{c.loop();};
  run(c);
  CHECK(asks==1 && !restarts);
  now+=299; c.loop();
  CHECK(!restarts);
  now+=11;
  c.relay_stop_.phase.store(SSHConsole::Phase::PHASE_POSTED);
  c.loop();
  CHECK(!c.relay_->state && !restarts && actions==std::vector<int>{0});
  c.loop();
  CHECK(restarts==1);
  reset_relay();
}
// The loop runs (on a second thread, restart due) while the console is between taking its request and reading the
// restart flag: it neither runs the command nor restarts, the command is refused and the restart follows.
TEST(SSH_preempt_restart_guard){
  for(const char *arg : {"on","toggle","off"}){
    reset_relay(); SSHConsole c; c.restart_request_=&guard; c.relay_request_=controller(c);
    bool initial=std::string(arg)=="off";
    c.relay_->state=initial;
    on_delay=[&]{c.loop();};
    CHECK(run(c)==0 && c.restart_pending_.load());
    c.out.clear(); now+=310;
    bool paused=false;
    preempt=[&]{paused=true; std::thread loop([&]{c.loop();}); loop.join();};
    int rc=relay(c,arg);
    preempt=nullptr;
    CHECK(paused && rc==1 && has(c.out,"a restart is scheduled"));
    CHECK(actions.empty() && c.relay_->state==initial && !restarts);
    c.loop(); CHECK(restarts==1);
  }
  reset_relay();
}
// Once a restart is scheduled a relay command (off, on, toggle) is refused and not posted: the restart cannot take
// it in the moment it fires. The relay is not changed and the restart still goes ahead.
TEST(SSH_relay_commands_refused_once_restart_is_scheduled){
  for(const char *arg : {"off","on","toggle"}){
    reset_relay(); SSHConsole c; c.restart_request_=&guard; c.relay_request_=controller(c);
    c.relay_->state=true;
    on_delay=[&]{c.loop();};
    run(c);
    CHECK(has(c.out,"restarting") && asks==1 && !restarts);
    c.out.clear();
    int rc=relay(c,arg);
    CHECK(rc==1 && has(c.out,"refused: a restart is scheduled, relay not changed"));
    CHECK(actions.empty() && c.relay_->state);
    CHECK(c.relay_stop_.phase.load()==SSHConsole::Phase::PHASE_IDLE &&
          c.relay_start_.phase.load()==SSHConsole::Phase::PHASE_IDLE);
    on_delay=nullptr; now+=310; c.loop();
    CHECK(restarts==1);
  }
  reset_relay();
}
// An OFF posted before the restart was scheduled is done in the same loop and answered; the restart comes after it.
TEST(SSH_stop_posted_before_the_restart_is_done_first){
  reset_relay(); SSHConsole c; c.restart_request_=&guard; c.relay_request_=controller(c);
  c.relay_->state=true;
  int restarts_at_stop=-1;
  on_relay=[&]{restarts_at_stop=restarts;};
  bool restart_typed=false;
  on_delay=[&]{
    if(restart_typed){c.loop(); return;}
    restart_typed=true; run(c);
  };
  relay(c,"off");
  CHECK(has(c.out,"restarting") && has(c.out,"relay: off\r\n") && !has(c.out,"refused"));
  CHECK(restarts_at_stop==0 && !c.relay_->state && actions==std::vector<int>{0});
  on_delay=nullptr; now+=310; c.loop();
  CHECK(restarts==1);
  reset_relay();
}
// A restart refused when it fires (a storage fault meanwhile) is no longer scheduled: a relay command is taken again.
TEST(SSH_relay_taken_again_after_the_restart_is_refused_at_fire_time){
  reset_relay(); SSHConsole c; c.restart_request_=&guard; c.relay_request_=controller(c);
  c.relay_->state=true;
  on_delay=[&]{c.loop();};
  run(c);
  CHECK(has(c.out,"restarting") && !restarts);
  answer="storage fault"; now+=310; c.loop();
  CHECK(restarts==1);
  c.out.clear();
  int rc=relay(c,"off");
  CHECK(rc==0 && has(c.out,"relay: off\r\n") && actions==std::vector<int>{0} && !c.relay_->state);
  reset_relay();
}
// An earlier command of the session that timed out is done by the loop in the same step: its answer is no answer to
// the restart.
TEST(SSH_restart_waits_for_the_loop_answer_not_another_command){
  reset(); SSHConsole c; c.restart_request_=&guard; answer="storage fault";
  led(c,"on"); c.out.clear(); delays=0;
  on_delay=[&]{if(delays==1) c.loop();};
  run(c);
  CHECK(has(c.out,"restart refused: storage fault") && !has(c.out,"restarting") && asks==1 && c.led_obj_.on);
  reset();
}
// Never taken in 2 s: withdrawn, and the loop does not restart later.
TEST(SSH_restart_not_taken_is_withdrawn){
  reset(); SSHConsole c; c.restart_request_=&guard;
  run(c);
  CHECK(has(c.out,"withdrawn"));
  c.loop(); now+=1000; c.loop();
  CHECK(asks==0 && restarts==0);
  reset();
}
// The loop takes the restart in the moment of the timeout: the restart goes ahead, so the answer is not "withdrawn".
TEST(SSH_restart_taken_at_the_timeout_is_not_withdrawn){
  reset(); SSHConsole c; c.restart_request_=&guard;
  on_millis=[&]{c.loop();};
  run(c);
  now+=1000; c.loop();
  CHECK(asks==1 && restarts==1 && !has(c.out,"withdrawn"));
  reset();
}
// The console times out while the loop is still checking the restart: the outcome is not known (it may still
// restart), never "withdrawn"; another restart meanwhile is busy; the loop never waits for the console, and once it
// has answered the next restart is not busy ("already scheduled" while the restart is due). The two threads hand
// over by flags, so no outcome depends on scheduling: the console's delay holds until the loop has claimed the
// request and then jumps the clock to the timeout; the guard holds the loop in the claim until the console is done.
// The wall-clock deadline only ends a broken run.
TEST(SSH_restart_claimed_by_the_loop_at_the_timeout_is_not_withdrawn){
  reset(); SSHConsole c; c.restart_request_=&guard;
  std::atomic<bool> claimed{false}, first_done{false}, hold{true};
  std::string first, second, third;
  auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
  auto wait_for=[&](std::atomic<bool> &flag){
    while(!flag && std::chrono::steady_clock::now()<deadline) std::this_thread::yield();
  };
  on_delay=[&]{if(hold.exchange(false)){wait_for(claimed); now+=2100;}};
  on_guard=[&]{
    claimed=true; wait_for(first_done);
    first=c.out; c.out.clear();
    run(c); second=c.out; c.out.clear();
  };
  std::thread console([&]{run(c); first_done=true;});
  while(c.restart_phase_.load()!=SSHConsole::Phase::PHASE_POSTED && !first_done &&
        std::chrono::steady_clock::now()<deadline) std::this_thread::yield();
  c.loop();
  console.join();
  c.loop();
  on_delay=[&]{c.loop();};
  run(c); third=c.out;
  on_delay=nullptr; now+=1000; c.loop();
  CHECK(first_done && asks==1 && restarts==1 && !has(first,"withdrawn") && has(first,"unknown"));
  CHECK(has(second,"busy"));
  CHECK(!has(third,"busy") && has(third,"already scheduled"));
  reset();
}
// A restart while one is already scheduled is not checked or scheduled again.
TEST(SSH_restart_already_scheduled_is_not_scheduled_twice){
  reset(); SSHConsole c; c.restart_request_=&guard;
  on_delay=[&]{c.loop();};
  run(c);
  CHECK(has(c.out,"restarting") && asks==1);
  c.out.clear(); run(c);
  CHECK(has(c.out,"already scheduled") && asks==1);
  on_delay=nullptr; now+=1000; c.loop();
  CHECK(restarts==1);
  reset();
}
}
// The task list: diag_tick_() of plug_ext.h and the SSH tasks command against a fake scheduler. The fake
// uxTaskGetSystemState suspends and resumes the scheduler itself, as FreeRTOS does; the names it returns point into
// the task records, and whenever the scheduler runs again (depth back to 0) the task is deleted and its record reused
// ("gone"). A name read after that is the wrong name.
namespace tasklist {
typedef unsigned UBaseType_t;
typedef int BaseType_t;
constexpr int configMAX_TASK_NAME_LEN=16;
enum eTaskState {eRunning, eReady, eBlocked, eSuspended, eDeleted, eInvalid};
struct TaskStatus_t {
  void *xHandle; const char *pcTaskName; UBaseType_t xTaskNumber; eTaskState eCurrentState;
  UBaseType_t uxCurrentPriority, uxBasePriority; uint32_t ulRunTimeCounter; void *pxStackBase;
  uint32_t usStackHighWaterMark;
};
int depth=0;
UBaseType_t tasks=2;
char record[24][configMAX_TASK_NAME_LEN];
void reuse_records(){for(auto &r:record) snprintf(r,sizeof r,"gone");}
// grow_to, when set: other tasks create tasks until the scheduler is next suspended (they take effect then).
UBaseType_t grow_to=0;
void vTaskSuspendAll(){
  if(depth==0 && grow_to){tasks=grow_to; grow_to=0;}
  depth++;
}
BaseType_t xTaskResumeAll(){if(--depth==0) reuse_records(); return 0;}
UBaseType_t uxTaskGetNumberOfTasks(){return tasks;}
UBaseType_t uxTaskGetSystemState(TaskStatus_t *st, UBaseType_t size, uint32_t *){
  vTaskSuspendAll();
  UBaseType_t n=tasks<=size?tasks:0;
  for(UBaseType_t k=0;k<n;k++){
    st[k]=TaskStatus_t{};
    st[k].pcTaskName=record[k]; st[k].eCurrentState=eBlocked; st[k].uxCurrentPriority=5;
    st[k].usStackHighWaterMark=k==0?84:900;
  }
  xTaskResumeAll();
  return n;
}
struct Diag {uint32_t loop_max_ms{0}; uint32_t stack_min[5]{UINT32_MAX,UINT32_MAX,UINT32_MAX,UINT32_MAX,UINT32_MAX};
  uint32_t task_list_failures{0};};
struct Plug {Diag diag;} plug;
Plug &P(){return plug;}
struct {float state;} loop_time{12};
struct SSHConsole {
  std::string out;
  int bad_writes=0;
  void write_(const char *text){bad_writes+=depth!=0; out+=text;}
  void printf_(const char *fmt, ...) __attribute__((format(printf, 2, 3)));
  static int cmd_tasks(void *context, int argc, char **argv);
};
void SSHConsole::printf_(const char *fmt, ...){
  bad_writes+=depth!=0;
  char b[256]; va_list ap; va_start(ap,fmt); vsnprintf(b,sizeof b,fmt,ap); va_end(ap); out+=b;
}
''' + extract("inline void diag_tick_()", pext) + extract_ssh("int SSHConsole::cmd_tasks(") + r'''
void reset(){
  depth=0; tasks=2; grow_to=0; plug=Plug{};
  snprintf(record[0],sizeof record[0],"ssh_console"); snprintf(record[1],sizeof record[1],"httpd");
  for(int k=2;k<24;k++) snprintf(record[k],sizeof record[k],"t%d",k);
  alloc_watch::refuse_in=-1; alloc_watch::live=0; alloc_watch::bad_depth=0; alloc_watch::depth=&depth;
}
void done(){alloc_watch::depth=nullptr;}
bool has(const std::string &s,const char *x){return s.find(x)!=std::string::npos;}
// The watermark of the SSH task is recorded although the task is deleted as soon as the scheduler runs again.
TEST(diag_task_names_compared_before_the_scheduler_runs){
  reset(); diag_tick_();
  CHECK(plug.diag.stack_min[1]==84 && plug.diag.stack_min[2]==900 && plug.diag.task_list_failures==0);
  CHECK(depth==0 && alloc_watch::live==0 && alloc_watch::bad_depth==0);
  done();
}
// Tasks created between a count and the snapshot make the table too small: counted while the scheduler is suspended,
// so the snapshot that does not fit is a failure, not an empty list.
TEST(diag_task_list_counts_the_tasks_in_the_suspended_section){
  reset(); grow_to=25; diag_tick_();
  CHECK(plug.diag.task_list_failures==1 && plug.diag.stack_min[1]==UINT32_MAX && depth==0);
  CHECK(alloc_watch::live==0 && alloc_watch::bad_depth==0);
  done();
}
// Exactly as many tasks as the table holds fit: listed, no failure.
TEST(diag_task_list_of_exactly_24_tasks_fits){
  reset(); tasks=24; diag_tick_();
  CHECK(plug.diag.task_list_failures==0 && plug.diag.stack_min[1]==84 && plug.diag.stack_min[2]==900 && depth==0);
  CHECK(alloc_watch::live==0 && alloc_watch::bad_depth==0);
  done();
}
TEST(diag_task_list_without_memory_counts_a_failure){
  reset(); alloc_watch::refuse_in=0; diag_tick_();
  CHECK(plug.diag.task_list_failures==1 && plug.diag.stack_min[1]==UINT32_MAX && depth==0 && alloc_watch::live==0);
  done();
}
// The tasks command prints the names as they were in the snapshot, and writes only while the scheduler runs.
TEST(ssh_tasks_prints_names_copied_before_the_scheduler_runs){
  reset(); SSHConsole c;
  CHECK(SSHConsole::cmd_tasks(&c,1,nullptr)==0);
  CHECK(has(c.out,"ssh_console") && has(c.out,"httpd") && has(c.out,"   84") && !has(c.out,"gone"));
  CHECK(c.bad_writes==0 && depth==0 && alloc_watch::live==0 && alloc_watch::bad_depth==0);
  done();
}
TEST(ssh_tasks_without_memory_is_busy_and_keeps_nothing){
  for(int k=0;k<2;k++){
    reset(); SSHConsole c; alloc_watch::refuse_in=k;
    CHECK(SSHConsole::cmd_tasks(&c,1,nullptr)==1);
    CHECK(has(c.out,"busy: no memory") && c.bad_writes==0 && depth==0 && alloc_watch::live==0);
  }
  done();
}
TEST(ssh_tasks_of_exactly_24_tasks_are_listed){
  reset(); SSHConsole c; tasks=24;
  CHECK(SSHConsole::cmd_tasks(&c,1,nullptr)==0);
  CHECK(has(c.out,"ssh_console") && has(c.out,"t23") && !has(c.out,"busy") && depth==0 && alloc_watch::live==0);
  done();
}
TEST(ssh_tasks_more_than_the_table_is_busy){
  reset(); SSHConsole c; tasks=25;
  SSHConsole::cmd_tasks(&c,1,nullptr);
  CHECK(has(c.out,"busy: more than 24 tasks") && c.bad_writes==0 && depth==0 && alloc_watch::live==0);
  done();
}
}
struct Http {int handle=0;};
struct AsyncResponseStream {
  std::string content_;
  explicit AsyncResponseStream(AsyncWebServerRequest*){}
};
using httpd_req_t=Http;
Http http;
AsyncWebServerRequest::operator Http*(){return &http;}
int httpd_req_to_sockfd(Http*){return 1;}
bool closed=false;
void httpd_sess_trigger_close(int,int){closed=true;}
int httpd_resp_send_chunk(Http*,const char*,size_t n){return n?0:-1;}
''' + extract_prom("class ChunkStream :") + r'''
namespace sensor_rows {
#define ESPHOME_F(x) x
using ProgmemStr=const char *;
struct AsyncResponseStream {std::string s; void print(const char *p){s+=p;}};
struct EntityBase {};
namespace sensor {
struct Sensor: EntityBase {
  float state=1; bool is_internal(){return false;}
  int get_accuracy_decimals(){return 0;}
  std::string get_unit_of_measurement_ref(){return "W";}
};
}
constexpr int VALUE_ACCURACY_MAX_LEN=32;
void value_accuracy_to_buf(char *b,float v,int){snprintf(b,32,"%.0f",v);}
struct PrometheusHandler {
  bool include_internal_=false;
  using A=AsyncResponseStream;
  void add_area_label_(A*s,std::string&){s->print("\",area=\"a");}
  void add_node_label_(A*s,std::string&){s->print("\",node=\"n");}
  void add_friendly_name_label_(A*s,std::string&){s->print("\",friendly_name=\"f");}
  void print_relabel_id_(A*s,EntityBase*){s->print("p");}
  void print_relabel_name_(A*s,EntityBase*){s->print("Power");}
  void print_metric_labels_(A*,ProgmemStr,EntityBase*,std::string&,std::string&,std::string&);
  void sensor_row_(A*,sensor::Sensor*,std::string&,std::string&,std::string&);
};
''' + extract_prom("void PrometheusHandler::print_metric_labels_(") + extract_prom("void PrometheusHandler::sensor_row_(") + r'''
TEST(sensor_wire_equivalence){
  PrometheusHandler h; sensor::Sensor p; AsyncResponseStream a; std::string x;
  h.sensor_row_(&a,&p,x,x,x); p.state=NAN; h.sensor_row_(&a,&p,x,x,x);
  const std::string l="{id=\"p\",area=\"a\",node=\"n\",friendly_name=\"f\",name=\"Power\"";
  const std::string want="esphome_sensor_failed"+l+"} 0\nesphome_sensor_value"+l+",unit=\"W\"} 1\n"
                         "esphome_sensor_failed"+l+"} 1\n";
  CHECK(a.s==want);
}
#undef ESPHOME_F
}
TEST(metrics_end_chunk){
  AsyncWebServerRequest r{"/metrics"}; ChunkStream s(&r); s.content_="a 1\n"; s.finish();
  CHECK(closed);
}
TEST(sender_nested_id){
  Sender s; s.start("https://example.invalid/message","fixture",""); reply=R"({"meta":{"id":5}})";
  s.post_(); CHECK(!s.confirmed);
}
TEST(sender_space){
  Sender s; s.start("https://example.invalid/message","fixture",""); reply=R"({"id" : 5})";
  s.post_(); CHECK(s.confirmed && config.disable_auto_redirect);
}
// An undelivered alert names its cause. The code stays -1 for every failure without an HTTP answer (retry rules
// unchanged); the raw values follow the cause, and the TLS and errno readers run before the client is freed.
namespace alert_cause {
bool has_(const char *s,const char *x){return strstr(s,x)!=nullptr;}
bool starts_(const char *s,const char *x){return strncmp(s,x,strlen(x))==0;}
bool read_before_free_(){return httpx.getters==2 && httpx.late_getters==0 && httpx.cleanups==1;}
TEST(dns){
  HttpReset g; Sender s; s.start("https://example.invalid/message","fixture","");
  httpx.err=ESP_ERR_HTTP_CONNECT; httpx.tls=ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME;
  CHECK(s.post_()==-1 && starts_(s.why,"DNS: host name not resolved (ESP_ERR_HTTP_CONNECT 0x7002, tls 0x8001")
    && read_before_free_());
}
TEST(certificate){
  HttpReset g; Sender s; s.start("https://example.invalid/message","fixture","");
  httpx.err=ESP_ERR_HTTP_CONNECT; httpx.tls=ESP_ERR_MBEDTLS_SSL_HANDSHAKE_FAILED; httpx.tls_code=0x2700;
  httpx.tls_flags=0x8;
  CHECK(s.post_()==-1 && starts_(s.why,"certificate rejected: flags 0x8 (") && read_before_free_());
}
TEST(tls_handshake){
  HttpReset g; Sender s; s.start("https://example.invalid/message","fixture","");
  httpx.err=ESP_ERR_HTTP_CONNECT; httpx.tls=ESP_ERR_MBEDTLS_SSL_HANDSHAKE_FAILED; httpx.tls_code=0x7780;
  CHECK(s.post_()==-1 && starts_(s.why,"TLS handshake failed: mbedTLS -0x7780 (") && read_before_free_());
}
TEST(connect_timeout){
  HttpReset g; Sender s; s.start("https://example.invalid/message","fixture","");
  httpx.err=ESP_ERR_HTTP_CONNECT; httpx.tls=ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT;
  CHECK(s.post_()==-1 && starts_(s.why,"connect timeout (") && read_before_free_());
}
TEST(refused){
  HttpReset g; Sender s; s.start("https://example.invalid/message","fixture","");
  httpx.err=ESP_ERR_HTTP_CONNECT; httpx.tls=ESP_ERR_ESP_TLS_FAILED_CONNECT_TO_HOST; httpx.sock_errno=ECONNREFUSED;
  CHECK(s.post_()==-1 && starts_(s.why,"connection refused (") && read_before_free_());
  char other[64]; snprintf(other,sizeof other,"connect failed: errno %d (",EHOSTUNREACH);
  httpx.tls=ESP_ERR_ESP_TLS_FAILED_CONNECT_TO_HOST; httpx.sock_errno=EHOSTUNREACH;
  CHECK(s.post_()==-1 && starts_(s.why,other));
}
TEST(no_answer){
  HttpReset g; Sender s; s.start("https://example.invalid/message","fixture","");
  httpx.err=ESP_ERR_HTTP_EAGAIN;
  CHECK(s.post_()==-1 && starts_(s.why,"no answer within 10 s (ESP_ERR_HTTP_EAGAIN 0x7007") && read_before_free_());
  httpx.err=ESP_ERR_HTTP_READ_TIMEOUT;
  CHECK(s.post_()==-1 && starts_(s.why,"no answer within 10 s (ESP_ERR_HTTP_READ_TIMEOUT 0x700b"));
}
TEST(closed_and_other){
  HttpReset g; Sender s; s.start("https://example.invalid/message","fixture","");
  httpx.err=ESP_ERR_HTTP_CONNECTION_CLOSED;
  CHECK(s.post_()==-1 && starts_(s.why,"connection closed (ESP_ERR_HTTP_CONNECTION_CLOSED 0x7008"));
  httpx.err=ESP_ERR_HTTP_INCOMPLETE_DATA; httpx.sock_errno=104;
  CHECK(s.post_()==-1 && strcmp(s.why,
    "ESP_ERR_HTTP_INCOMPLETE_DATA (ESP_ERR_HTTP_INCOMPLETE_DATA 0x700c, tls 0x0 code 0 flags 0x0 errno 104)")==0);
}
// The widest raw values still fit: the last field (errno) is not cut.
TEST(raw_fields_fit){
  HttpReset g; Sender s; s.start("https://example.invalid/message","fixture","");
  httpx.err=ESP_ERR_HTTP_INCOMPLETE_DATA; httpx.tls=ESP_ERR_MBEDTLS_SSL_HANDSHAKE_FAILED; httpx.tls_code=INT_MIN;
  httpx.tls_flags=-1; httpx.sock_errno=INT_MIN;
  s.post_(); const char *tail=" errno -2147483648)"; size_t n=strlen(s.why), k=strlen(tail);
  CHECK(starts_(s.why,"certificate rejected: flags 0xffffffff (ESP_ERR_HTTP_INCOMPLETE_DATA 0x700c")
    && n>=k && strcmp(s.why+n-k,tail)==0);
}
TEST(setup_failure){
  HttpReset g; Sender s; s.start("https://example.invalid/message","fixture","");
  httpx.init_null=true;
  CHECK(s.post_()==-1 && strcmp(s.why,"client setup failed")==0 && httpx.performs==0 && httpx.getters==0
    && httpx.cleanups==0);
  for(int k=1;k<=3;k++){
    httpx=HttpX{}; if(k<3) httpx.header_fail=k; else httpx.post_fail=true;
    CHECK(s.post_()==-1 && strcmp(s.why,"client setup failed")==0 && httpx.performs==0 && httpx.getters==0
      && httpx.cleanups==1);
  }
}
TEST(http_status){
  HttpReset g; Sender s; s.start("https://example.invalid/message","fixture",""); reply=R"({"id":7})";
  httpx.status=503;
  CHECK(s.post_()==503 && strcmp(s.why,"HTTP 503")==0 && httpx.getters==0);
  httpx.status=200;
  CHECK(s.post_()==200 && s.why[0]==0 && s.confirmed);
}
TEST(no_stale_cause){
  HttpReset g; Sender s; s.start("https://example.invalid/message","fixture",""); reply=R"({"id":7})";
  httpx.err=ESP_ERR_HTTP_CONNECT; httpx.tls=ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME;
  s.post_(); bool first=s.why[0]!=0;
  httpx=HttpX{};
  CHECK(first && s.post_()==200 && s.why[0]==0);
}
}
// The result branch of alert_pump_ (plug_ext.h, up to the idle check) logs the cause; the queue still gets -1.
namespace pump {
std::string logged;
template<class... A> void log_(const char*, const char* fmt, A... a){
  char b[512]; snprintf(b,sizeof b,fmt,a...); logged+=b; logged+="\n";
}
#undef ESP_LOGW
#define ESP_LOGW(...) log_(__VA_ARGS__)
struct Queue {int code=0; void result(int c,uint64_t,uint32_t,bool){code=c;}};
struct Pump {Sender sender; Queue alerts;} pf;
Pump& P(){return pf;}
void pump_result_(uint64_t now){
  auto &p = P();
''' + pump_result + r'''}
#undef ESP_LOGW
#define ESP_LOGW(...) ((void)0)
TEST(pump_logs_cause){
  snprintf(pf.sender.why,sizeof pf.sender.why,"%s","DNS: host name not resolved (raw)");
  pf.sender.code.store(-1); pf.sender.state.store(2); logged.clear();
  pump_result_(0);
  CHECK(logged=="alert not delivered: DNS: host name not resolved (raw)\n" && pf.alerts.code==-1
    && pf.sender.state.load()==0);
}
}
TEST(conversion_retry_keeps_newer){
  f=Fixture{}; blob_ok=true; load_hours=1; stats_rc=ESP_OK;
  for(int mode=0;mode<3;mode++){
    marker_read=mode==0 ? -1 : ESP_ERR_NVS_NOT_FOUND;
    slot_read=mode==1 ? -1 : ESP_OK;
    marked=false; blob_calls=0; stats_avail=300;
    nvs_tick_(); convert_v1_();
    CHECK(blob_calls==0 && marked==(mode==2));
  }
  for(uint32_t key : {1000u, 952u}){  // the converted hour is 1000: an equal slot is kept, an older one replaced
    slot_key=key; marked=false; blob_calls=0; stats_avail=300;
    nvs_tick_(); convert_v1_();
    CHECK(blob_calls==(key<1000 ? 1 : 0) && marked);
  }
  slot_key=1048; marker_read=slot_read=ESP_ERR_NVS_NOT_FOUND; marked=false; blob_ok=false;
}
TEST(nvs_conversion){
  f=Fixture{}; f.nvs_known=true; f.nvs_free=300; marked=false;
  convert_v1_(); CHECK(!marked);
}
TEST(nvs_reserve){
  f=Fixture{}; f.nvs_known=true; f.nvs_free=33; stats_rc=ESP_OK; stats_avail=33; blob_calls=0;
  write_slot_('h',48,{100,1,1,0}); CHECK(blob_calls==0);
  stats_avail=300;
}
// The conversion counts the free entries once, before it (as setup does), and keeps the reserve for every slot on
// that count, lowered by each slot written: 10 slots, one count; with room for 4 slots above the reserve, 4 are
// written and the conversion is not marked done.
TEST(history_conversion_counts_nvs_once){
  f=Fixture{}; marked=false; stats_rc=ESP_OK; stats_avail=300; blob_calls=0; stats_calls=0; blob_ok=true; load_hours=10;
  nvs_tick_(); convert_v1_();
  CHECK(stats_calls==1 && blob_calls==10 && marked && f.nvs_known && f.nvs_free==270);
  f=Fixture{}; marked=false; stats_avail=32+3*4; blob_calls=0; stats_calls=0;
  nvs_tick_(); convert_v1_();
  CHECK(stats_calls==1 && blob_calls==4 && !marked && f.nvs_free==32);
  blob_ok=false; load_hours=1; stats_avail=300; blob_calls=0;
}
// A slot write of the conversion that fails may have used entries the count lowered per slot does not know of: the
// count is unknown after it, no further slot is written and the conversion is tried again at the next boot.
TEST(history_conversion_stops_after_a_failed_slot_write){
  f=Fixture{}; marked=false; stats_rc=ESP_OK; stats_avail=300; blob_calls=0; stats_calls=0; blob_ok=true; load_hours=10;
  blob_fail_at=3;
  nvs_tick_(); convert_v1_();
  CHECK(stats_calls==1 && blob_calls==3 && !marked && !f.nvs_known);
  blob_ok=false; blob_fail_at=0; load_hours=1; stats_avail=300; blob_calls=0;
}
// A slot write counts the free entries itself: a cached count with room does not cover what other writers used since.
TEST(slot_write_uses_a_fresh_nvs_count){
  f=Fixture{}; f.nvs_known=true; f.nvs_free=300; stats_rc=ESP_OK; stats_avail=33; blob_calls=0;
  write_slot_('h',48,{100,1,1,0}); CHECK(blob_calls==0 && f.nvs_known && f.nvs_free==33);
  stats_avail=300;
}
// A failed count makes the free entries unknown: no slot is written on the previous count.
TEST(slot_write_refused_after_a_failed_nvs_count){
  f=Fixture{}; f.nvs_known=true; f.nvs_free=300; stats_rc=-1; stats_avail=300; blob_calls=0;
  write_slot_('h',48,{100,1,1,0}); CHECK(blob_calls==0 && !f.nvs_known);
  stats_rc=ESP_OK;
}

TEST(confirm_handler_on_only_exact_args){
  SettingsHandler h; AsyncWebServerRequest a{"/confirm"},b{"/nonce"},c{"/state.json"};
  const char *badq[]={"action=off&nonce=0000000000000001","action=on&nonce=1","action=on&nonce=0000000000000001&x=1",
    "action=on&action=on&nonce=0000000000000001","action=on&nonce=+000000000000001",""};
  for(const char *q:badq){a.query=q; submitted=0; a.rc=0; h.handleRequest(&a); CHECK(submitted==0 && a.rc==400);}
  a.query="action=on&nonce=00000000000000aB"; submitted=0; h.handleRequest(&a); CHECK(submitted==5);
  b.query="action=on"; submitted=0; h.handleRequest(&b); CHECK(submitted==0 && b.rc==400);
  b.query="action=off&rev=3"; submitted=0; h.handleRequest(&b); CHECK(submitted==0 && b.rc==400);
  b.query="action=on&rev=3"; submitted=0; h.handleRequest(&b); CHECK(submitted==4);
  c.query="x=1"; submitted=0; h.handleRequest(&c); CHECK(submitted==0 && c.rc==400);
  c.query=""; submitted=0; h.handleRequest(&c); CHECK(submitted==6);
}
TEST(confirm_unrelated_nonce){
  NonceBook n; auto token=n.issue(42,1,2,false,1000);
  n.use(43,1,2,false,1001); CHECK(n.use(token,1,2,false,1002)==NonceCheck::OK);
}
TEST(sender_distinct_trips){
  AlertQueue q; q.push("overload","run 1",true,true,100,0);
  q.push("overload","run 2",true,true,101,1000); CHECK(q.count()==2);
}
TEST(energy_midnight){
  f=Fixture{}; t=16000; ntp_time.valid=true; f.acct.roll(2026,12,31);
  f.ec.feed(0,t-2000); on_energy(float(5/PULSES_PER_KWH));
  CHECK(f.acct.c.pulses==5 && f.acct.c.yday_pulses==0 && f.acct.c.last_month_pulses==0);
}
TEST(energy_undated){
  f=Fixture{}; t=16000; f.acct.roll(2026,12,31); ntp_time.valid=false;
  on_energy(float(5/PULSES_PER_KWH)); ntp_time.valid=true; period_check_();
  CHECK(f.acct.x.unpriced==5 && f.acct.c.yday_pulses<=0);
}
// Every acquisition gives the minute energy the delta the accounting added and the timestamp it was dated with; a zero
// delta too, and an undated one goes as undated, with the clock state "stepped back" as a step back (it clears).
TEST(minute_energy_gets_the_accounting_delta){
  f=Fixture{}; t=16000; ntp_time.valid=true; ntp_time.timestamp=1798754461; f.acct.roll(2027,1,1);
  f.ec.feed(0,t-2000); int n=minute_calls;
  on_energy(float(5/PULSES_PER_KWH));
  CHECK(minute_calls==n+1 && minute_call.d==5 && f.acct.c.pulses==5 && minute_call.ms==16000 &&
        minute_call.epoch==1798754461 && minute_call.dated && !minute_call.back);
  t=18000; on_energy(float(5/PULSES_PER_KWH));
  CHECK(minute_calls==n+2 && minute_call.d==0 && minute_call.dated);
  t=20000; ntp_time.valid=false; on_energy(float(8/PULSES_PER_KWH)); ntp_time.valid=true;
  CHECK(minute_calls==n+3 && minute_call.d==3 && !minute_call.dated && !minute_call.back && f.acct.x.unpriced==3);
  f.sched.clock=ClockState::STEPPED_BACK; t=22000; on_energy(float(9/PULSES_PER_KWH));
  CHECK(minute_calls==n+4 && minute_call.d==1 && !minute_call.dated && minute_call.back && f.acct.x.unpriced==4);
  ntp_time.timestamp=1798754400;
}
// The clock stepped behind the UTC minute the scheduler last processed, before the next schedule tick has seen it
// (its state still "synced"): the acquisition is undated (lifetime total and unpriced only, no day energy, no cost)
// and goes to the minute energy as a step back. The processed minute itself is not behind: dated and priced.
TEST(step_back_before_schedule_tick){
  f=Fixture{}; t=16000; ntp_time.valid=true; f.acct.roll(2027,1,1);
  f.sched.clock=ClockState::SYNCED; f.sched.hw_min=ntp_time.timestamp/60+1;
  f.ec.feed(0,t-2000); on_energy(float(5/PULSES_PER_KWH));
  CHECK(f.acct.c.pulses==5 && f.acct.x.unpriced==5 && f.acct.c.cost==0);
  CHECK(minute_call.back && !minute_call.dated && f.acct.kwh_today()==0);
  f.sched.hw_min=ntp_time.timestamp/60; t=18000; on_energy(float(10/PULSES_PER_KWH));
  CHECK(f.acct.c.pulses==10 && f.acct.x.unpriced==5 && f.acct.c.cost>0 && minute_call.dated && !minute_call.back);
}
TEST(budget_both_stages){
  f=Fixture{}; t=16000; ntp_time.valid=true; monthly_budget.state=10.0f;
  period_check_(); f.acct.c.cost+=12.0; alert_titles.clear(); period_check_();
  monthly_budget.state=0.0f;
  CHECK(alert_titles.size()==2 && alert_titles[0]=="budget 80 %" && alert_titles[1]=="budget 100 %");
}
TEST(series_month_drift){
  Series<2> s; Bucket x{}; s.advance(100,x);
  for(int j=0;j<259200;j++) s.add(13/PULSES_PER_KWH,0);
  double exact=259200.0*13/PULSES_PER_KWH;
  printf("month %.9f exact %.9f\n",s.b[1].kwh,exact);
  CHECK(std::fabs(s.b[1].kwh-exact)<1/PULSES_PER_KWH);
}
TEST(series_missing_with_data){
  Series<2> s; s.b[1]={100,0,0,B_MISSING}; s.add(1.0,0);
  CHECK(!(s.b[1].flags&B_MISSING) && (s.b[1].flags&B_PARTIAL));
}
TEST(learn_short_open){
  pair_at(20000); CHECK(close_now()); after_();
  f.standby.frame(true,true,1,5,60000,t);
  for(t=22000;t<79000;t+=2000){
    f.in.on_frame(230+float(t%4000)/2000,0,1,t); f.in.on_temp(40,1,t);
    CHECK(!f.standby.frame(true,true,1,5,60000,t));
  }
  t=79000; f.ctrl.request(false,Source::USER,t,{},f.io); after_();
  t=80000; f.in.on_frame(231,0,1,t); f.in.on_temp(40,1,t);
  CHECK(close_now()); after_(); CHECK(!f.standby.frame(true,true,1,5,60000,t));
}
TEST(learn_sparse_run){
  RunMin r; LoadLearn l=learn_blank(); r.frame(true,10000,100,70000);
  CHECK(!r.end(900000,60000,5,l) && l.n==0);
}
TEST(health_missing_day_gap){
  HealthState h=health_blank(0); h.alerted=1; h.normal_streak=1; h.last_day=1009;
  auto days=health_days(12,2); days[10].flags=B_MISSING; health_eval(h,days);
  CHECK(h.normal_streak==0);
}
// Safe mode skips unit_boot; the fallback access point must take the unit's own password, not the
// fleet one, so the fleet password does not open the portal of a provisioned unit.
TEST(safe_mode_unit_ap_password){
  wifi::wi.ap.password="fleet-ap-pass"; unit_nvs["ap_pass"]="unit-own-ap-pass";
  safe_mode_entered();
  CHECK(f.safe_mode && wifi::wi.ap.password=="unit-own-ap-pass");
  f.safe_mode=false; pin_direct_=false; unit_nvs.clear(); wifi::wi.ap.password="fleet-ap-pass";
}
TEST(safe_mode_without_unit_ap_keeps_fleet){
  wifi::wi.ap.password="fleet-ap-pass"; unit_nvs.clear();
  safe_mode_entered();
  CHECK(f.safe_mode && wifi::wi.ap.password=="fleet-ap-pass");
  f.safe_mode=false; pin_direct_=false;
}
// The SSH status: the real snapshot_() with fake entities and one 64-bit clock behind millis() (its low 32 bits, as
// on the plug) and millis_64(). The uptime keeps counting past the 32-bit wrap of millis() at 49.7 days.
namespace sshuptime {
uint64_t clock64=0;
uint32_t millis(){return static_cast<uint32_t>(clock64);}
uint64_t millis_64(){return clock64;}
uint32_t esp_get_free_heap_size(){return 100000;}
struct Mutex {};
struct LockGuard {explicit LockGuard(Mutex&){}};
struct Entity {bool state=false;};
struct Value {float state=0;};
struct Led {struct {bool is_on() const {return false;}} remote_values;};
struct SSHConsole {
  void snapshot_();
  uint32_t status_ms_{0};
  std::atomic<bool> relay_on_{false}, led_on_{false};
  Entity relay_obj_; Led led_obj_; Value value_obj_;
  Entity *relay_=&relay_obj_; Led *led_=&led_obj_;
  Value *voltage_=&value_obj_, *current_=&value_obj_, *power_=&value_obj_, *ntc_=&value_obj_;
  Mutex status_mu_;
  char status_buf_[1024]{};
};
''' + extract_ssh("void SSHConsole::snapshot_()") + r'''
TEST(SSH_status_uptime_counts_past_the_32_bit_millis_wrap){
  SSHConsole c;
  clock64=4294967295ULL; c.snapshot_();
  CHECK(strstr(c.status_buf_,"uptime:    4294967 s\r\n")!=nullptr);
  clock64=4294968296ULL; c.snapshot_();
  CHECK(strstr(c.status_buf_,"uptime:    4294968 s\r\n")!=nullptr);
}
}
TEST(measure_baseline){
  printf("bytes cp=%zu extra=%zu open=%zu slot=%zu control=%zu vq=%zu counters=%zu budget=%zu\n",
    sizeof(Checkpoint),sizeof(Extra),sizeof(HistOpen),sizeof(SlotRec),sizeof(Record),
    sizeof(VqRecord),sizeof(Counters),sizeof(NetBudget));
  EnergyCounter ec; unsigned wrong=0, step2=0;
  for(unsigned i=0;i<COUNTER_MOD;i++){
    auto n=ec.feed(float(i)/4754.98f,2000ULL*(i+1));
    wrong+=ec.last_raw!=i; step2+=n>1;
  }
  printf("raw mismatches=%u multi=%u resets=%u\n",wrong,step2,ec.resets);
  CHECK(ec.resets==0);
}
}

'''
with tempfile.TemporaryDirectory() as d:
    p=Path(d)/"prog.cpp"
    p.write_text(src)
    exe=Path(d)/"prog"
    subprocess.run(["g++","-std=c++17","-pthread","-Wall","-Wextra","-Werror","-Wno-unused-parameter","-Iwork","-Itests",
                    str(p),"-o",str(exe)],check=True)
    raise SystemExit(subprocess.run([exe],env=dict(os.environ,TZ="TST-2TDT,M3.5.0/3,M10.5.0/4")).returncode)
