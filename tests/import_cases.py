from pathlib import Path
import tempfile, os, subprocess
src=r'''
#include "test_logic.cpp"
#include <optional>
using std::optional;
#ifdef REAL_AJ
#include <ArduinoJson.h>
namespace json {
JsonDocument parse_json(const uint8_t* b,size_t n){
  JsonDocument d;
  if(deserializeJson(d,b,n)) d.clear();
  return d;
}
template<class F> std::string build_json(F fn){
  JsonDocument d; fn(d.to<JsonObject>());
  std::string s; serializeJson(d,s); return s;
}
}
#else
struct JsonObject;
struct JsonArray {void add(const std::string&){}};
// The "check" string of the answer, kept so that build_json gives it back as the real library would.
static std::string response_check;
struct JsonVariant {
  std::string s;
  char type=0;
  bool isNull()const{return !type;}
  template<class T> bool is()const{return false;}
  template<class T> T as()const;
  template<class T> T to(){return {};}
  bool check_field=false;
  JsonVariant& operator=(const char *v){if(check_field) response_check=v; return *this;}
  JsonVariant& operator=(bool){return *this;}
};
struct JsonPair {
  std::string k; JsonVariant v;
  const std::string& key()const{return k;}
  JsonVariant value()const{return v;}
};
struct JsonObject {
  char which=0;
  bool isNull()const{return !which;}
  std::vector<JsonPair>& members()const{
    static std::vector<JsonPair> root,fields;
    return which=='r'?root:fields;
  }
  auto begin(){return members().begin();}
  auto end(){return members().end();}
  JsonVariant operator[](const char* k){
    if(which=='o') return {"",0,strcmp(k,"check")==0};
    for(auto &p:members()) if(p.k==k) return p.v;
    return {};
  }
};
template<> bool JsonVariant::is<float>()const{return type=='n';}
template<> bool JsonVariant::is<bool>()const{return type=='b';}
template<> float JsonVariant::as<float>()const{return std::stof(s);}
template<> bool JsonVariant::as<bool>()const{return s=="true";}
template<> const char* JsonVariant::as<const char*>()const{return type=='s'?s.c_str():nullptr;}
template<> JsonObject JsonVariant::as<JsonObject>()const{return {type=='o'?'f':char(0)};}
struct JsonDocument {template<class T> T as()const{return T{'r'};}};
namespace json {
JsonDocument parse_json(const uint8_t*,size_t){return {};}
template<class F> std::string build_json(F fn){
  response_check.clear(); fn(JsonObject{'o'});
  return response_check.empty() ? "{}" : std::string("{\"check\":\"")+response_check+"\"}";
}
}
#endif
namespace test_import {
#define id(x) x
#define ESP_LOGI(...) ((void)0)
struct Call {
  float* state=nullptr; float next=0;
  Call& set_value(float v){next=v; return *this;}
  Call& set_value(const std::string&){return *this;}
  Call& set_index(int){return *this;}
  Call& set_time(int,int,int){return *this;}
  void perform(){if(state && next>=0 && next<=1) *state=next;}
};
namespace number {
struct Number {
  float state;
  struct Traits {
    float get_min_value(){return 0;}
    float get_max_value(){return 1;}
    float get_step(){return .00001f;}
  } traits{};
  Call make_call(){return {&state};}
};
}
namespace switch_ {struct Switch {
  bool state=false;
  void turn_on(){state=true;}
  void turn_off(){state=false;}
};}
namespace datetime {struct TimeEntity {int hour=21,minute=0; Call make_call(){return {};}};}
namespace text {struct Text {
  std::string state; struct {int get_max_length(){return 15;}} traits;
  Call make_call(){return {};}
};}
int ip4addr_aton(const char*,int*){return 0;}
using ip4_addr_t=int;
'''
src+=r'''
// The settings fragments of plug_ext.h are compiled as they are (no text extraction).
#define PLUG_GLUE_INSIDE
static const char *const PX_TAG = "t";
#define ESP_LOGW(...) ((void)0)
namespace select {struct Select {
  optional<size_t> active_index(){return 0;}
  const char* option_at(size_t){return "";}
  optional<size_t> index_of(const char*){return {};}
  Call make_call(){return {};}
};}
#include "glue/settings_types.h"
struct State {bool pair_import=false; Controller ctrl;} state;
State& P(){return state;}
struct Unit {const char* name="plugmg3";} unit;
Unit& U(){return unit;}
number::Number price_day{.2f},done_idle_power{3},done_run_power{20},sag_threshold{207},surge_threshold{253};
switch_::Switch night_mode;
datetime::TimeEntity night_start;
const SDef* sdefs_(int& n){
  static SDef d[]={{"night_mode",SK::SW,&night_mode},{"price_day",SK::NUM,&price_day},
                   {"night_start",SK::TIME,&night_start}};
  n=3; return d;
}
#include "glue/settings.h"
'''
src+=r'''
int check_case(int k,bool apply=false,const char* unitname="plugmg3",const char* from=""){
  night_mode.state=false; price_day.state=.2f; state.ctrl.cmd=false;
  std::string fmt="shelly-plug-settings";
  std::string body=std::string(R"({"unit":")")+unitname+R"(",)";
  if(k!=1)body+=R"("format":"shelly-plug-settings",)";
  body+=k==2?R"("version":2,)":R"("version":1,)";
  if(k==3)body+=R"("extra":5,)";
  body+=R"("settings":{)";
  if(k==4)body+=R"("night_start":"08:00\u0000x")";
  else if(k==5)body+=R"("night_mode\u0000x":true)";
  else if(k==6)body+=R"("night_mode":true,"price_day":-0.0000005)";
  else if(k==7)body+=R"("night_mode":true,"night_mode":false)";
  else if(k==8)body+=R"(night_mode:true)";
  else if(k==10)body+=R"("power_limit":200)";
  else body+=R"("night_mode":true)";
  body+="}}";
  if(k==9)body+="{}";
#ifndef REAL_AJ
  auto& r=JsonObject{'r'}.members(); auto& d=JsonObject{'f'}.members();
  r={{"unit",{unitname,'s'}},{"version",{k==2?"2":"1",'n'}},{"settings",{"",'o'}}};
  if(k!=1)r.push_back({"format",{fmt,'s'}});
  if(k==3)r.push_back({"extra",{"5",'n'}});
  d={{"night_mode",{"true",'b'}}};
  if(k==4)d={{"night_start",{std::string("08:00\0x",7),'s'}}};
  if(k==5)d={{std::string("night_mode\0x",12),{"true",'b'}}};
  if(k==6)d.push_back({"price_day",{"-0.0000005",'n'}});
  if(k==10)d={{"power_limit",{"200",'n'}}};
#endif
  std::string out;
  // A check that passes answers its digest as "check", the token an apply sends back.
  if(!apply){
    int code=settings_import_(body,false,out,from);
    if(code==200){
      char expected[9];
      snprintf(expected,sizeof(expected),"%08lx",(unsigned long)settings_check_digest_());
      if(out.find(std::string("\"check\":\"")+expected+"\"")==std::string::npos) return -1;
    }
    return code;
  }
  // An apply goes with the digest of its check.
  int c=settings_import_(body,false,out,from);
  if(c!=200) return settings_import_(body,true,out,from,1);
  return settings_import_(body,true,out,from,(uint64_t)settings_check_digest_()+1);
}
// A storage fault refuses the apply (409, nothing changed); the check alone still answers.
TEST(apply_dirty){
  night_mode.state=false; state.ctrl.dirty=true;
  CHECK(check_case(0)==200 && check_case(0,true)==409 && !night_mode.state);
  state.ctrl.dirty=false;
}
TEST(import_positive){CHECK(check_case(0)==200 && !night_mode.state);}
TEST(import_control_unknown){CHECK(check_case(10,true)==400 && !night_mode.state);}
TEST(import_missing_format){CHECK(check_case(1)==400);}
TEST(import_version){CHECK(check_case(2)==400);}
TEST(import_unknown_root){CHECK(check_case(3)==400);}
TEST(import_time_nul){CHECK(check_case(4)==400);}
TEST(import_key_nul){CHECK(check_case(5)==400);}
TEST(import_partial){CHECK(check_case(6,true)==400 && !night_mode.state && price_day.state==.2f);}
// The apply needs the relay off and nothing pending (Service hold is gone), and reads the values back.
TEST(import_apply_relay_off){CHECK(check_case(0,true)==200 && night_mode.state);}
TEST(import_apply_needs_relay_off){
  night_mode.state=false; state.ctrl.cmd=true; std::string out;
  std::string body=R"({"unit":"plugmg3","format":"shelly-plug-settings","version":1,"settings":{"night_mode":true}})";
#ifndef REAL_AJ
  auto& r=JsonObject{'r'}.members(); auto& d=JsonObject{'f'}.members();
  r={{"unit",{"plugmg3",'s'}},{"version",{"1",'n'}},{"settings",{"",'o'}},{"format",{"shelly-plug-settings",'s'}}};
  d={{"night_mode",{"true",'b'}}};
#endif
  CHECK(settings_import_(body,false,out)==200);
  CHECK(settings_import_(body,true,out,"",(uint64_t)settings_check_digest_()+1)==409 && !night_mode.state);
  state.ctrl.cmd=false;
}
// An apply without the digest of its check, or after the current values changed, changes nothing;
// a file of another unit needs from= with that unit.
TEST(import_apply_needs_check){
  check_case(0);
  std::string out, body;
  uint32_t dg=settings_check_digest_();
  CHECK(dg!=0);
  night_mode.state=false; state.ctrl.cmd=false;
  std::string b=std::string(R"({"unit":"plugmg3","format":"shelly-plug-settings","version":1,"settings":{"night_mode":true}})");
  CHECK(settings_import_(b,true,out)==409 && !night_mode.state);
  CHECK(settings_import_(b,true,out,"",(uint64_t)(dg^1)+1)==409 && !night_mode.state);
}
TEST(import_other_unit){
  CHECK(check_case(0,false,"plugmg3-aabbcc")==400);
  CHECK(check_case(0,false,"plugmg3-aabbcc","plugmg3-ddeeff")==400);
  CHECK(check_case(0,true,"plugmg3-aabbcc","plugmg3-aabbcc")==200 && night_mode.state);
}
#ifdef REAL_AJ
TEST(import_duplicate){CHECK(check_case(7)==400);}
TEST(import_unquoted){CHECK(check_case(8)==400);}
TEST(import_trailing){CHECK(check_case(9)==400);}
#endif
}
'''
with tempfile.TemporaryDirectory() as d:
    p=Path(d)/"import.cpp"
    p.write_text(src)
    exe=Path(d)/"check"
    aj=os.getenv("ARDUINOJSON_SRC")
    opt=["-DREAL_AJ","-I"+aj] if aj else []
    subprocess.run(["g++","-std=c++17","-Wall","-Wextra","-Iwork","-Itests",*opt,str(p),"-o",str(exe)],check=True)
    raise SystemExit(subprocess.run([exe],env=dict(os.environ,TZ="TST-2TDT,M3.5.0/3,M10.5.0/4")).returncode)
