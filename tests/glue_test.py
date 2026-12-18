from pathlib import Path
import tempfile, os, subprocess
# The glue of plug_ext.h is compiled from its fragments under work/glue (no text extraction). SSH and the
# scrape handler are still taken from their component sources.
def extract_ssh(name):
    return extract(name,Path("work/components/ssh_console/ssh_console.cpp").read_text())
def extract_prom(name):
    return extract(name,Path("work/components/prometheus/prometheus_handler.cpp").read_text())
def extract(name,ext):
    start = ext.index(name)
    end = ext.index("\n}", start) + 2
    return ext[start:end] + (";" if ext[end:end+1] == ";" else "") + "\n"
src = r'''
#include "test_logic.cpp"
#include <atomic>
#include <array>
#include <map>
namespace r2 {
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
struct Pref {
  bool good=true;
  template<typename T> bool save(T*) {return true;}
  bool sync(){return good;}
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
  bool nvs_known=false; unsigned nvs_free=0;
  Inputs in{}; Protection prot{}; Controller ctrl{}; MockIo io{};
  uint64_t on_since=0, net_grace_until=0; LoadAbsent labs{}; RunMin run_min{}; LoadLearn learn=learn_blank();
  Standby standby{}; DoneDetector done{}; Pref learn_pref,upd_pref,net_pref,cnt_pref;
  NetGuard net{}; Counters cnt{}; Scheduler sched{};
  NetBudget net_budget=net_blank(); bool ota_active=false;
  Upd upd_now=Upd::RUNNING; UpdRecord upd{}; const char *upd_why="";
  Accounting acct{}; bool acct_ready=true; EnergyCounter ec{}; PulseScale pscale{};
  struct {float gp=1;} cal; float price=0;
  RunReceipt receipt{};
} f;
Fixture& P(){return f;}
uint64_t t=0;
uint64_t now_ms(){return t;}
bool unit_commissioned(){return true;}
bool api_key_set(){return true;}
struct UnitStub {bool pending=false;} unit_stub;
UnitStub& U(){return unit_stub;}
bool clock_valid(){return ntp_time.valid;}
int64_t epoch_now(){return ntp_time.valid?ntp_time.timestamp:0;}
void save_checkpoint_(){}
void publish_relay_(){}
void log_last_(){}
std::vector<std::string> alert_titles;
void alert(const char*t,const char*){alert_titles.push_back(t);}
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
  bool sync(){return false;}
  bool load(Record* r){*r=disk; return true;}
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
void* esp_http_client_init(esp_http_client_config_t* c){config=*c; return &config;}
int esp_http_client_set_header(void*,const char*,const char*){return 0;}
int esp_http_client_set_post_field(void*,const char*,int){return 0;}
int esp_http_client_perform(void*){
  esp_http_client_event_t e{config.user_data,HTTP_EVENT_ON_DATA,nullptr,nullptr,reply,int(strlen(reply))};
  return config.event_handler(&e);
}
int esp_http_client_get_status_code(void*){return 200;}
void esp_http_client_cleanup(void*){}
#define RTC_NOINIT_ATTR
struct Hist {int nvs=1; bool nvs_ok=true; int write_fail=0;} hist_obj;
Hist& hist(){return hist_obj;}
uint32_t fnv1_hash(const char*){return 1;}
constexpr auto HIST_VERSION=1u;
#define PLUG_GLUE_INSIDE
#include "glue/io.h"
inline void save_took_(uint32_t){}
#include "glue/ctl.h"
const char *&prov_err_(){static const char *e="";return e;}
bool prov_commit_staged_(){return true;}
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
#include "glue/energy.h"
inline bool month_partial_(){return false;}
#include "glue/upd.h"
#include "glue/net.h"
#include "glue/watchdog.h"
#include "glue/web.h"
#include "glue/sender.h"
#include "glue/hist_types.h"
#include "glue/hist_open.h"
struct Preferences {
  template<typename T> Preferences make_preference(uint32_t,bool){return {};}
  bool load(HistData* h){h->version=1; h->hours[0]={3600000,1,1}; return true;}
} gprefs;
auto* global_preferences=&gprefs;
bool marked=false;
int blob_calls=0;
int nvs_get_u8(int,const char*,uint8_t*){return -1;}
int nvs_set_u8(int,const char*,uint8_t){marked=true;return ESP_OK;}
int nvs_set_blob(int,const char*,void*,size_t){blob_calls++;return -1;}
int nvs_commit(int){return ESP_OK;}
uint32_t day_key_(ESPTime){return 0;}
#include "glue/hist_slots.h"
void pair_at(uint64_t ms,float v=230,float w=0,float temp=40){
  f=Fixture{}; t=ms;
  f.in.on_frame(v-0.1f,0,w,t-2000);
  f.in.on_frame(v,0,w,t);
  f.in.on_temp(temp,1,t);
  f.prot.evaluate(f.in,limits(),t);
}
bool close_now(){return f.ctrl.request(true,Source::USER,t,ctx(),f.io).accepted;}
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
TEST(netprobe_local_failure){
  NetPinger np; calls=0; np.begin(10000); NetPinger::on_reply(np.ping,&np);
  bool complete=np.step(10100);
  CHECK(!(complete && np.ok[0] && !np.ok[1] && !np.ok[2] && !np.ok[3]));
}
struct Probe {
  NetGuard g{}; NetBudget b=net_blank(); uint64_t ms=300000;
  NetAct run(NetRound r,bool permit=true){
    ms+=30000; return g.round(r,ms,S2_EPOCH+ms/1000,true,permit,"",b);
  }
  void arm(){for(int j=0;j<11;j++) run(s2_ok());}
};
TEST(netprobe_silent_modem){
  Probe p; for(int j=0;j<11;j++) p.run({true,false,true,true}); CHECK(!p.g.armed);
}
TEST(netprobe_no_banked_time){
  Probe p; p.arm(); for(int j=0;j<20;j++) p.run(s2_modem_down(),false);
  CHECK(p.run(s2_modem_down())!=NetAct::CYCLE);
}
TEST(probe_after_long_gap){
  Probe p; p.arm(); for(int j=0;j<19;j++) p.run(s2_modem_down());
  p.ms+=3600000; CHECK(p.run(s2_modem_down())!=NetAct::CYCLE);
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
  Probe p; p.b.attempts[0]=S2_EPOCH; p.b.attempts[1]=S2_EPOCH+60;
  p.b.lockout=1; p.b.check=net_check(p.b); p.g.reset_lockout(p.b);
  CHECK(net_attempts_24h(p.b,S2_EPOCH+120)==2);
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
TEST(Q2_settings_route_matrix){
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
TEST(N3_trip_trace_route){
  SettingsHandler h; AsyncWebServerRequest a{"/trip_trace"};
  a.query=""; submitted=0; h.handleRequest(&a); CHECK(submitted==7);
  a.query="x=1"; a.rc=0; submitted=0; h.handleRequest(&a); CHECK(submitted==0 && a.rc==400);
}
TEST(import_off_grid){CHECK(number_check(86399.95f,1,86400,1)!=nullptr);}
TEST(import_below_zero){CHECK(number_check(-0.0000005f,0,1,.00001f)!=nullptr);}
TEST(trip_candidate_leak){
  Controller k; DevIo io; io.ready=true; relay_out.closes=0;
  auto result=k.request(true,Source::USER,20000,{},io);
  io.pref.global_flush();
  CHECK(!result.accepted && relay_out.closes==0 && !io.pref.disk.wanted);
}
TEST(no_open_after_failed_sync){
  Probe trace; trace.arm();
  for(int j=0;j<20;j++) trace.run(s2_modem_down());
  pair_at(trace.ms+30000); CHECK(close_now()); f.sched.clock=ClockState::SYNCED;
  f.net=trace.g; f.net_budget=trace.b; f.net_pref.good=false;
  ntp_time.timestamp=int(S2_EPOCH+t/1000);
  auto &np=npinger(); np.running=true; np.idx=4; np.ok[0]=true;
  net_tick_(t); CHECK(f.ctrl.cmd && f.io.pin_off==0 && !f.ctrl.ret_active);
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
TEST(nvs_conversion){
  f=Fixture{}; f.nvs_known=true; f.nvs_free=300; marked=false;
  convert_v1_(); CHECK(!marked);
}
TEST(nvs_reserve){
  f=Fixture{}; f.nvs_known=true; f.nvs_free=33; blob_calls=0;
  write_slot_('h',48,{100,1,1,0}); CHECK(blob_calls==0);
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
  auto days=s2_days(12,2); days[10].flags=B_MISSING; s2_eval(h,days);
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
    subprocess.run(["g++","-std=c++17","-Wall","-Wextra","-Werror","-Wno-unused-parameter","-Iwork","-Itests",
                    str(p),"-o",str(exe)],check=True)
    raise SystemExit(subprocess.run([exe],env=dict(os.environ,TZ="TST-2TDT,M3.5.0/3,M10.5.0/4")).returncode)
