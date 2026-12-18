#pragma once
// OLD logic of an earlier work/plugm-full.yaml, for the reproductions in tests/run.sh.
// The function bodies between the BEGIN/END markers are copied unchanged from the YAML lambdas (only the YAML
// indentation removed); everything around them is the minimum stub set: id() maps to a struct field, ESPTime,
// optional, the relay, the alert script, millis() and the logger are replaced by host stand-ins.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <optional>
#include <string>

namespace oldlogic {

using std::optional;
using std::isnan;

struct ESPTime {
  int year{0}, month{0}, day_of_month{0}, hour{0}, minute{0}, second{0}, day_of_week{0};
  time_t timestamp{0};
  bool valid{false};
  bool is_valid() const { return this->valid; }
  static ESPTime from_tm_(const struct tm &t, time_t ts) {
    ESPTime e;
    e.year = t.tm_year + 1900;
    e.month = t.tm_mon + 1;
    e.day_of_month = t.tm_mday;
    e.hour = t.tm_hour;
    e.minute = t.tm_min;
    e.second = t.tm_sec;
    e.day_of_week = t.tm_wday + 1;  // ESPHome: 1 = Sunday
    e.timestamp = ts;
    e.valid = true;
    return e;
  }
  static ESPTime from_epoch_local(time_t ts) {
    struct tm t;
    localtime_r(&ts, &t);
    return from_tm_(t, ts);
  }
  static ESPTime from_epoch_utc(time_t ts) {
    struct tm t;
    gmtime_r(&ts, &t);
    return from_tm_(t, ts);
  }
};

struct BoolEnt { bool state{false}; };
struct NumEnt { float state{0}; };
struct SelEnt {
  size_t idx{0};
  optional<size_t> active_index() const { return this->idx; }
};
struct SunStub {  // solar slots are off in the reproductions
  optional<ESPTime> sunrise(ESPTime, double) { return {}; }
  optional<ESPTime> sunset(ESPTime, double) { return {}; }
};
struct TimeSrc {
  time_t t{0};
  ESPTime now() const { return ESPTime::from_epoch_local(this->t); }
};
struct RelayStub {
  bool state{false};
  int on_calls{0}, off_calls{0};
  void turn_on() { this->on_calls++; this->state = true; }
  void turn_off() { this->off_calls++; this->state = false; }
};
struct AlertStub {
  int calls{0};
  void execute(const std::string &, const std::string &, const std::string &) { this->calls++; }
};
struct TimersStub { void on_cutoff() {} };

inline void ESP_LOGI(const char *, const char *, ...) {}
inline void ESP_LOGW(const char *, const char *, ...) {}

struct SchedEnv {
  BoolEnt schedule_enabled, schedule2_enabled, sunset_on, sunrise_off;
  int sched_last_event{0}, sched2_last_event{0}, sunset_last_event{0}, sunrise_last_event{0};
  int sched_cfg{-1}, sched2_cfg{-1}, sunset_cfg{-1}, sunrise_cfg{-1};
  NumEnt sched_on_hour, sched_on_minute, sched_off_hour, sched_off_minute;
  NumEnt sched2_on_hour, sched2_on_minute, sched2_off_hour, sched2_off_minute;
  SelEnt sched_days, sched2_days;
  NumEnt sun_offset;
  SunStub sun_calc;
  TimeSrc ntp_time;
  RelayStub relay;
};

#define id(x) (env.x)

// earlier work/plugm-full.yaml, lines 1370-1468 (10 s schedule interval)
inline void schedule_tick(SchedEnv &env) {
// BEGIN verbatim
bool en[4] = {id(schedule_enabled).state, id(schedule2_enabled).state, id(sunset_on).state,
              id(sunrise_off).state};
int *last[4] = {&id(sched_last_event), &id(sched2_last_event), &id(sunset_last_event),
                &id(sunrise_last_event)};
int *cfgp[4] = {&id(sched_cfg), &id(sched2_cfg), &id(sunset_cfg), &id(sunrise_cfg)};
for (int s = 0; s < 4; s++) {
  if (!en[s]) *cfgp[s] = -1;
}
auto now = id(ntp_time).now();
if (!now.is_valid()) return;
int now_min = (int) (now.timestamp / 60);
int minutes = now.hour * 60 + now.minute;
int dow = now.day_of_week - 1;  // 0 = Sunday
int ev[4] = {0, 0, 0, 0};
int cfg[4] = {-1, -1, -1, -1};
// Schedule 1 and 2: the latest on or off time that has passed on an allowed day, as an absolute minute.
for (int s = 0; s < 2; s++) {
  if (!en[s]) continue;
  int on, off, days;
  optional<size_t> ai;
  if (s == 0) {
    on = (int) id(sched_on_hour).state * 60 + (int) id(sched_on_minute).state;
    off = (int) id(sched_off_hour).state * 60 + (int) id(sched_off_minute).state;
    ai = id(sched_days).active_index();
  } else {
    on = (int) id(sched2_on_hour).state * 60 + (int) id(sched2_on_minute).state;
    off = (int) id(sched2_off_hour).state * 60 + (int) id(sched2_off_minute).state;
    ai = id(sched2_days).active_index();
  }
  days = ai.has_value() ? (int) *ai : 0;  // 0 every day, 1 Mon-Fri, 2 Sat-Sun
  if (on == off) continue;
  int best = 0;
  for (int d = 0; d <= 7 && best == 0; d++) {
    int wd = ((dow - d) % 7 + 7) % 7;
    bool weekend = wd == 0 || wd == 6;
    if ((days == 1 && weekend) || (days == 2 && !weekend)) continue;
    int base = now_min - minutes - d * 1440;
    for (int k = 0; k < 2; k++) {
      int t = k == 0 ? on : off;
      int m = base + t;
      // A DST change between that day and now shifts local midnight: correct once by the local clock.
      if (d > 0) {
        ESPTime lt = ESPTime::from_epoch_local((time_t) m * 60);
        int diff = ((lt.hour * 60 + lt.minute - t) % 1440 + 1440) % 1440;
        if (diff > 720) diff -= 1440;
        m -= diff;
      }
      if (m > now_min) continue;
      int e = m * 2 + k;
      if (e > best) best = e;
    }
  }
  if (best == 0) continue;
  ev[s] = best;
  cfg[s] = on * 1440 + off + days * 2073600;
}
// Sunset on and sunrise off: the latest sunset or sunrise (plus the offset) that has passed.
float offset_state = id(sun_offset).state;
int off_min = isnan(offset_state) ? 0 : (int) offset_state;
for (int s = 2; s < 4; s++) {
  if (!en[s]) continue;
  bool rising = s == 3;
  time_t t0 = now.timestamp - (time_t) off_min * 60 - 2 * 86400;
  time_t best_t = 0;
  for (int n = 0; n < 4; n++) {
    ESPTime from = ESPTime::from_epoch_utc(t0);
    optional<ESPTime> e = rising ? id(sun_calc).sunrise(from, -0.83333) : id(sun_calc).sunset(from, -0.83333);
    if (!e.has_value()) break;
    time_t at = e->timestamp + (time_t) off_min * 60;
    if (at > now.timestamp) break;
    best_t = at;
    t0 = e->timestamp + 60;
  }
  if (best_t == 0) continue;
  ev[s] = (int) (best_t / 60) * 2 + (rising ? 1 : 0);
  cfg[s] = off_min + 1000;
}
int act = -1;
for (int s = 0; s < 4; s++) {
  if (ev[s] == 0) continue;
  if (cfg[s] != *cfgp[s] || *last[s] == 0) {
    *cfgp[s] = cfg[s];
    *last[s] = ev[s];
    continue;
  }
  // Up to 2 minutes of slack: the same event seen again one minute later is not a new one.
  if (abs(ev[s] - *last[s]) <= 4) continue;
  *last[s] = ev[s];
  if (act < 0 || ev[s] > ev[act]) act = s;
}
if (act < 0) return;
static const char *const SLOT[4] = {"schedule", "schedule 2", "sunset", "sunrise"};
if (ev[act] & 1) {
  id(relay).turn_off();
  ESP_LOGI("schedule", "relay off (%s)", SLOT[act]);
} else {
  id(relay).turn_on();
  ESP_LOGI("schedule", "relay on (%s)", SLOT[act]);
}
// END verbatim
}

struct RecoveryEnv {
  NumEnt alert_power_threshold, power, voltage, voltage_limit_high, voltage_limit_low;
  BoolEnt voltage_auto_recovery;
  bool power_alert_latched{false};
  bool vfault_active{false}, vfault_prev{false};
  int vfault_clear_count{0};
  RelayStub relay;
  AlertStub send_alert;
};

namespace plugext {
inline TimersStub &timers() {
  static TimersStub t;
  return t;
}
}  // namespace plugext

// earlier work/plugm-full.yaml, lines 523-526 (overvoltage on_press), then switch.turn_off: relay
inline void overvoltage_press(RecoveryEnv &env) {
// BEGIN verbatim
plugext::timers().on_cutoff();
if (!id(vfault_active)) id(vfault_prev) = id(relay).state;
id(vfault_active) = true;
id(vfault_clear_count) = 0;
// END verbatim
  env.relay.turn_off();
}

// earlier work/plugm-full.yaml, lines 1473-1497 (10 s power alert and voltage auto recovery interval)
inline void recovery_tick(RecoveryEnv &env) {
// BEGIN verbatim
float threshold = id(alert_power_threshold).state;
if (threshold > 0.0f && !isnan(id(power).state) && id(power).state > threshold) {
  if (!id(power_alert_latched)) {
    id(power_alert_latched) = true;
    char buf[120];
    snprintf(buf, sizeof(buf), "Power %.0f W is above the alert threshold %.0f W", id(power).state, threshold);
    id(send_alert).execute("Shelly Plug M Gen3: power", std::string(buf), std::string());
  }
} else if (threshold <= 0.0f || id(power).state < 0.8f * threshold) {
  id(power_alert_latched) = false;
}
if (!id(vfault_active) || !id(voltage_auto_recovery).state) return;
float v = id(voltage).state;
if (isnan(v) || v > id(voltage_limit_high).state || v < id(voltage_limit_low).state) {
  id(vfault_clear_count) = 0;
  return;
}
id(vfault_clear_count) = id(vfault_clear_count) + 1;
if (id(vfault_clear_count) < 3) return;
id(vfault_active) = false;
if (id(vfault_prev)) {
  id(relay).turn_on();
  ESP_LOGI("protect", "voltage in range for 30 s: relay on (auto recovery)");
  id(send_alert).execute("Shelly Plug M Gen3: voltage recovered", std::string("Relay on: voltage back in range"), std::string());
}
// END verbatim
}

struct MeterEnv {
  uint32_t meter_last_ms{0};
  NumEnt ntc_temperature;
  uint32_t now_ms{0};
  uint32_t millis() const { return this->now_ms; }
};

// earlier work/plugm-full.yaml, lines 573-575 (Meter fault lambda, before delayed_on)
inline bool meter_fault(MeterEnv &env) {
  auto millis = [&]() { return env.millis(); };
// BEGIN verbatim
uint32_t now = millis();
if (now < 30000) return false;
return (now - id(meter_last_ms)) > 30000 || isnan(id(ntc_temperature).state);
// END verbatim
}

struct EnergyEnv {
  bool energy_base_set{false};
  float energy_saved{0}, energy_base{0};
  NumEnt energy;
};

// earlier work/plugm-full.yaml, lines 1085-1091 (Energy total lambda)
inline float energy_total(EnergyEnv &env) {
// BEGIN verbatim
if (!id(energy_base_set)) {
  float saved = id(energy_saved);
  id(energy_base) = isnan(saved) ? 0.0f : saved;
  id(energy_base_set) = true;
  ESP_LOGI("energy", "energy total continues from %.3f kWh", id(energy_base));
}
return id(energy_base) + id(energy).state;
// END verbatim
}

#undef id

}  // namespace oldlogic
