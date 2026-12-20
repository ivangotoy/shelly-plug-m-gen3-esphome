#pragma once
// Pure relay, protection, schedule, alert, energy and LED logic for plugm-full.yaml.
// Plain C++17 with standard headers only: no ESPHome or ESP-IDF include and no globals read. Every input and the
// time are arguments (monotonic time in uint64 ms since boot, wall time in epoch seconds), so the same code runs in
// the host tests (tests/run.sh) and on the plug. plug_ext.h is the ESPHome glue around it.
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace plogic {

// ---------------------------------------------------------------------------------------------------------------
// Request sources and decisions
enum class Source : uint8_t {
  BOOT,
  USER,  // web page, API, SSH console
  BUTTON,
  SCHEDULE,
  AUTO_OFF,
  TIMER,
  STANDBY,
  VRECOVERY,
  CYCLE,
  PROTECTION,
  CLOCK_STOP,  // monotonic end of a scheduled run when the clock is lost
  NETWORK,     // separate-modem network guard: off phase and return of its power cycle
};

inline const char *source_name(Source s) {
  switch (s) {
    case Source::BOOT: return "power-on state";
    case Source::USER: return "user";
    case Source::BUTTON: return "button";
    case Source::SCHEDULE: return "schedule";
    case Source::AUTO_OFF: return "auto-off";
    case Source::TIMER: return "timer";
    case Source::STANDBY: return "standby off";
    case Source::VRECOVERY: return "voltage recovery";
    case Source::CYCLE: return "power cycle";
    case Source::PROTECTION: return "protection";
    case Source::CLOCK_STOP: return "schedule end (clock lost)";
    case Source::NETWORK: return "network guard";
  }
  return "?";
}

// A deliberate request is made by hand (web page, API, SSH, button). Only a deliberate ON clears the manual stop;
// a deliberate OFF sets it. Every other ON is automatic. A trip latch is cleared only by "Reset trip".
inline bool deliberate(Source s) { return s == Source::USER || s == Source::BUTTON; }

enum class Reason : uint8_t {
  OK,
  ALREADY,         // ON while on: nothing to do
  CUTOFF,          // a protection cut-off is active
  WAIT_METER,      // inputs not ready: no fresh meter frames
  TEMP_STALE,      // inputs not ready: no fresh temperature
  TRIP_LATCHED,    // a trip is latched: "Reset trip" first
  BUTTON_LOCK,
  MIN_OFF,         // minimum off time not elapsed
  NOT_ON,          // power cycle or timed OFF requested while off
  BOOT_TIMEOUT,    // the power-on ON waited 60 s for the inputs
  VOLTAGE_RANGE,   // the latest voltage is outside the voltage limits
  MANUAL_STOP,     // switched off by hand: automatic ON blocked until an ON by hand
  TIMED_OFF,       // "Power cycle once" off phase: only its return or an ON by hand
  NOT_OFF,         // timed ON requested while on
  TIMER_BUSY,      // a timer is already running: cancel it first
  NOT_POWER_ON,    // boot after a crash, watchdog, brownout or unknown reset: stays off
  INTERRUPTED,     // power-on state after a timed run or power cycle that a reset interrupted
  RESET_NOT_OFF,   // reset trip: relay is on
  RESET_HOT,       // reset trip: temperature not 10 C below the limit
  NOT_LATCHED,     // reset trip: nothing latched
  SAVE_FAILED,     // the record could not be saved before the close: no close
  NOT_COMMISSIONED,  // per-unit API key or web login not provisioned yet: no ON at all
  BOUNDED_RUN,     // power cycle refused: a timed or scheduled run with an OFF deadline is active
  PENDING,         // timed ON refused: another start is pending
  MAINTENANCE,     // an update is in progress
  NO_END,          // scheduled ON refused: no later OFF of any slot ends the run
  CANCELLED,       // a pending ON cancelled by hand
  KEPT_TIMEOUT,    // the relay kept on through an upload restart: inputs not ready within 30 s
};

inline const char *reason_text(Reason r) {
  switch (r) {
    case Reason::OK: return "accepted";
    case Reason::ALREADY: return "already on";
    case Reason::CUTOFF: return "cut-off active";
    case Reason::WAIT_METER: return "waiting for meter";
    case Reason::TEMP_STALE: return "temperature stale";
    case Reason::TRIP_LATCHED: return "trip latched (press Reset trip)";
    case Reason::BUTTON_LOCK: return "button lock";
    case Reason::MIN_OFF: return "minimum off time";
    case Reason::NOT_ON: return "relay is off";
    case Reason::BOOT_TIMEOUT: return "inputs not ready within 60 s";
    case Reason::VOLTAGE_RANGE: return "voltage outside the limits";
    case Reason::MANUAL_STOP: return "manual stop (switch on by hand)";
    case Reason::TIMED_OFF: return "power cycle off phase";
    case Reason::NOT_OFF: return "relay is on";
    case Reason::TIMER_BUSY: return "timer running";
    case Reason::NOT_POWER_ON: return "restart after a crash or an unknown reset";
    case Reason::INTERRUPTED: return "timed run interrupted by a reset";
    case Reason::RESET_NOT_OFF: return "relay is on";
    case Reason::RESET_HOT: return "temperature not 10 C below the limit";
    case Reason::NOT_LATCHED: return "no trip latched";
    case Reason::SAVE_FAILED: return "record save failed";
    case Reason::NOT_COMMISSIONED: return "commissioning incomplete (provision the unit)";
    case Reason::BOUNDED_RUN: return "timed or scheduled run active";
    case Reason::PENDING: return "another ON is pending";
    case Reason::MAINTENANCE: return "update in progress";
    case Reason::NO_END: return "no schedule OFF ends the run";
    case Reason::CANCELLED: return "pending ON cancelled";
    case Reason::KEPT_TIMEOUT: return "inputs not ready within 30 s after the upload restart";
  }
  return "?";
}

struct Decision {
  bool accepted;
  Reason reason;
};

// Cut-off bits: shown by the five binary sensors.
enum : uint8_t {
  F_OVERLOAD = 1,
  F_OVERHEAT = 2,
  F_OVERVOLT = 4,
  F_UNDERVOLT = 8,
  F_METER = 16,
};
constexpr uint8_t F_VOLTAGE = F_OVERVOLT | F_UNDERVOLT;

inline void fault_names(uint8_t bits, char *buf, size_t n) {
  static const char *const NAMES[5] = {"overload", "overheating", "overvoltage", "undervoltage", "meter fault"};
  size_t len = 0;
  buf[0] = '\0';
  for (int b = 0; b < 5; b++) {
    if (!(bits & (1 << b))) continue;
    int w = snprintf(buf + len, n - len, "%s%s", len ? ", " : "", NAMES[b]);
    if (w < 0 || (size_t) w >= n - len) break;
    len += (size_t) w;
  }
}

// ---------------------------------------------------------------------------------------------------------------
// Input readiness. A meter frame is V, I and W all finite from one poll; the temperature has its own
// timestamp. Deadlines: a meter frame at most 5 s old and a temperature at most 15 s old, for a
// switch-on and, while on, as the meter fault (polls: meter 2 s, temperature 10 s).
constexpr uint64_t FRAME_FRESH_MS = 5000;
constexpr uint64_t TEMP_FRESH_MS = 15000;
constexpr uint64_t METER_FAULT_MS = FRAME_FRESH_MS;
constexpr uint64_t TEMP_FAULT_MS = TEMP_FRESH_MS;
// A meter that repeats the very same complete reading (V, I and W bit for bit) on 30 frames in a row (60 s) is
// frozen: on mains the voltage always moves (resolution about 0.0001 V). Counts as a meter fault. The count starts at
// one on the first frame and restarts after a gap.
constexpr uint32_t FROZEN_FRAMES = 30;
// NTC divider voltage outside this band is a rail (open or shorted sensor, or above the effective range of the
// ESP32-C3 ADC at 12 dB, about 2.5 V): the temperature is not valid. 2.45 V is about 4 C with this divider.
constexpr float NTC_ADC_MIN_V = 0.05f;
constexpr float NTC_ADC_MAX_V = 2.45f;
// A frame gap above this counts as a missed frame.
constexpr uint64_t FRAME_GAP_MS = 3000;
// Frames needed in a row for a switch-on: two complete, distinct, consecutive trusted frames.
constexpr uint32_t CLOSE_FRAMES = 2;

enum class Ready : uint8_t { READY, WAIT_METER, TEMP_STALE };

inline const char *ready_text(Ready r) {
  switch (r) {
    case Ready::READY: return "Ready";
    case Ready::WAIT_METER: return "Waiting for meter";
    case Ready::TEMP_STALE: return "Temperature stale";
  }
  return "?";
}

// The meter's first readings after a restart are not trusted: a frame received in the first 10 s after boot never
// counts for the overload, the voltage cut-offs, the power alert and peak, or the readiness of a switch-on.
constexpr uint64_t METER_TRUST_MS = 10000;
inline bool meter_trusted(uint64_t frame_ms) { return frame_ms >= METER_TRUST_MS; }

struct Inputs {
  uint32_t frames{0};
  float v{NAN}, i{NAN}, w{NAN};
  uint64_t frame_ms{0};  // last valid frame; 0 = none yet (counts from boot)
  float t{NAN};
  uint64_t temp_ms{0};  // last valid temperature; 0 = none yet (counts from boot)
  bool temp_seen{false};
  bool temp_valid{false};  // the latest temperature acquisition was valid (a failed one or an offset edit clears it)
  uint32_t same_v{0};   // frames in a row with a bit-identical V, I and W, counting the first
  uint32_t streak{0};   // trusted frames in a row: no gap > 5 s, not frozen, same calibration
  uint32_t gaps{0};     // frame gaps above FRAME_GAP_MS since boot
  uint32_t bad_temps{0};  // rejected temperature readings since boot

  // Returns false when the frame is not complete; an incomplete frame also breaks the streak.
  bool on_frame(float fv, float fi, float fw, uint64_t now) {
    if (!std::isfinite(fv) || !std::isfinite(fi) || !std::isfinite(fw)) {
      this->streak = 0;
      return false;
    }
    bool gap = false;
    if (this->frames > 0) {
      if (now == this->frame_ms) return true;  // the same poll again: not a distinct frame
      gap = now - this->frame_ms > FRAME_FRESH_MS;
      if (now - this->frame_ms > FRAME_GAP_MS) this->gaps++;
      bool same = fv == this->v && fi == this->i && fw == this->w;
      this->same_v = (same && !gap) ? this->same_v + 1 : 1;
    } else {
      this->same_v = 1;
    }
    this->v = fv;
    this->i = fi;
    this->w = fw;
    this->frame_ms = now;
    if (this->frames < 0xFFFFFFFFu) this->frames++;
    if (!meter_trusted(now) || this->frozen()) {
      this->streak = 0;
    } else {
      this->streak = gap ? 1 : this->streak + (this->streak < 0xFFFFu ? 1 : 0);
    }
    return true;
  }
  // A calibration change: the frames before it no longer count for a switch-on.
  void invalidate_meter() { this->streak = 0; }
  // A temperature offset change: the last reading no longer counts for a switch-on.
  void invalidate_temp() { this->temp_valid = false; }
  // A reading outside -20..150 C, not finite, or from an ADC voltage outside the NTC band is not valid: it does not
  // refresh the timestamp and the temperature no longer counts for a switch-on until a valid one arrives.
  // adc_v NaN: the ADC value is not known (no check).
  bool on_temp(float ft, float adc_v, uint64_t now) {
    bool rail = std::isfinite(adc_v) && (adc_v < NTC_ADC_MIN_V || adc_v > NTC_ADC_MAX_V);
    if (!std::isfinite(ft) || ft < -20.0f || ft > 150.0f || rail) {
      this->bad_temps++;
      this->temp_valid = false;
      return false;
    }
    this->t = ft;
    this->temp_ms = now;
    this->temp_seen = true;
    this->temp_valid = true;
    return true;
  }
  bool on_temp(float ft, uint64_t now) { return this->on_temp(ft, NAN, now); }
  bool frame_fresh(uint64_t now) const { return this->frames > 0 && now - this->frame_ms <= FRAME_FRESH_MS; }
  bool frozen() const { return this->same_v >= FROZEN_FRAMES; }
  // Close readiness: two trusted consecutive frames, the latest at most 5 s old, not frozen; a valid temperature
  // at most 15 s old.
  Ready ready(uint64_t now) const {
    if (this->streak < CLOSE_FRAMES || now - this->frame_ms > FRAME_FRESH_MS || this->frozen()) return Ready::WAIT_METER;
    if (!this->temp_valid || now - this->temp_ms > TEMP_FRESH_MS) return Ready::TEMP_STALE;
    return Ready::READY;
  }
};

// ---------------------------------------------------------------------------------------------------------------
// Limits. Ceilings from the published ratings of the Plug M Gen3 (Shelly KB): 13 A, 3000 W (resistive
// loads), 240 V maximum switching voltage, supply 220-240 V. Voltage band 230 V +-10 % (207-253 V), the tolerance of
// the nominal mains voltage; the 240 V switching rating lies inside it. Temperature: no OEM trip figure is published;
// 95 C is a ceiling, not a verified OEM value. Whatever a saved number says, protection uses the value clamped into
// these ranges (a saved 280 V from an older image never allows a 270 V close).
constexpr float P_LIM_MIN = 100.0f, P_LIM_MAX = 3000.0f;
constexpr float I_LIM_MIN = 0.5f, I_LIM_MAX = 13.0f;
constexpr float T_LIM_MIN = 40.0f, T_LIM_MAX = 95.0f;
constexpr float VH_MIN = 230.0f, VH_MAX = 253.0f;
constexpr float VL_MIN = 180.0f, VL_MAX = 225.0f;
constexpr float RESET_COOL_C = 10.0f;  // "Reset trip" needs the temperature this far below the limit

struct Limits {
  float p_lim, i_lim, t_lim, v_high, v_low;
};

// Clamped into the range; NaN gives the ceiling (the default).
inline float clampf(float x, float lo, float hi, float nan_value) {
  if (std::isnan(x)) return nan_value;
  return x < lo ? lo : (x > hi ? hi : x);
}
inline Limits effective(const Limits &l) {
  return Limits{clampf(l.p_lim, P_LIM_MIN, P_LIM_MAX, P_LIM_MAX), clampf(l.i_lim, I_LIM_MIN, I_LIM_MAX, I_LIM_MAX),
                clampf(l.t_lim, T_LIM_MIN, T_LIM_MAX, T_LIM_MAX), clampf(l.v_high, VH_MIN, VH_MAX, VH_MAX),
                clampf(l.v_low, VL_MIN, VL_MAX, 207.0f)};
}
// The close gate: a switch-on needs the latest fresh voltage strictly inside (low, high).
inline bool volt_in_band(const Inputs &in, const Limits &eff, uint64_t now) {
  return in.frame_fresh(now) && in.v > eff.v_low && in.v < eff.v_high;
}
// Maximum switching voltage of the relay (published rating). A switch-on needs the latest voltage at or below
// it, whatever the voltage trip limit says. No measurement uncertainty is known, so the indicated value is used.
constexpr float V_SWITCH_MAX = 240.0f;
inline bool volt_close_ok(const Inputs &in, const Limits &eff, uint64_t now) {
  return volt_in_band(in, eff, now) && in.v <= V_SWITCH_MAX;
}
// The overload of one sample, shared by the close gate and the running protection: |W| at or above the power limit
// or I at or above the current limit; a value that is not finite counts as no reading. Frame trust stays with the
// callers.
inline bool overload_sample(const Inputs &in, const Limits &e) {
  return (std::isfinite(in.w) && std::fabs(in.w) >= e.p_lim) || (std::isfinite(in.i) && in.i >= e.i_lim);
}
// Cut-off bits that the latest samples show against the current limits, without the hold times of the trips: a
// switch-on is refused on them. Untrusted frames of the first 10 s are not used (no switch-on can happen on
// them anyway). The trips themselves keep their own rules.
inline uint8_t close_faults(const Inputs &in, const Limits &eff) {
  uint8_t b = 0;
  if (in.frames > 0 && meter_trusted(in.frame_ms) && overload_sample(in, eff)) b |= F_OVERLOAD;
  if (in.temp_seen && std::isfinite(in.t) && in.t > eff.t_lim) b |= F_OVERHEAT;
  return b;
}

// Cut-off evaluation, called on every meter frame and on the 1 s tick. Overload: OFF on the first
// trusted frame at or above the power or the current limit; no time curve, no retained heat, no separate 16 A
// ceiling. Over- and undervoltage and overheating must hold for 2 s; a voltage cut-off also needs a second frame
// that still shows it, so that one frame checked again by the tick cannot hold alone. Overload and voltage skip
// frames of the first 10 s after boot. Meter fault: no frame for 5 s, a frozen meter, or no valid temperature for
// 15 s; no boot or wrap blind window. The limits are clamped (effective()).
struct Protection {
  uint64_t over_since{0}, under_since{0}, heat_since{0};
  uint32_t over_frame{0}, under_frame{0};
  uint64_t heat_first{0};  // acquisition time of the first hot reading (a second reading must confirm)
  bool over_c{false}, under_c{false}, heat_c{false};
  uint8_t bits{0};

  static bool held(bool cond, bool &was, uint64_t &since, uint64_t now) {
    if (!cond) {
      was = false;
      return false;
    }
    if (!was) {
      was = true;
      since = now;
    }
    return now - since >= 2000;
  }

  // Voltage: held for 2 s and seen on at least 2 frames.
  static bool held_v(bool cond, bool &was, uint64_t &since, uint32_t &first, const Inputs &in, uint64_t now) {
    bool start = cond && !was;
    bool h = held(cond, was, since, now);
    if (start) first = in.frames;
    return h && in.frames != first;
  }

  static bool overload(const Inputs &in, const Limits &e) { return overload_sample(in, e); }

  uint8_t evaluate(const Inputs &in, const Limits &lim, uint64_t now) {
    Limits l = effective(lim);
    uint8_t b = 0;
    bool trusted = in.frames > 0 && meter_trusted(in.frame_ms);
    if (trusted && overload(in, l)) b |= F_OVERLOAD;
    if (held_v(trusted && in.v > l.v_high, this->over_c, this->over_since, this->over_frame, in, now)) b |= F_OVERVOLT;
    if (held_v(trusted && in.v < l.v_low, this->under_c, this->under_since, this->under_frame, in, now)) {
      b |= F_UNDERVOLT;
    }
    // Temperature: held for 2 s and seen on at least 2 temperature readings (one cached reading is no second
    // observation; the NTC is read every 10 s).
    bool hot = in.temp_seen && in.t > l.t_lim;
    if (hot && !this->heat_c) this->heat_first = in.temp_ms;
    if (held(hot, this->heat_c, this->heat_since, now) && in.temp_ms != this->heat_first) b |= F_OVERHEAT;
    if (now - in.frame_ms > METER_FAULT_MS || now - in.temp_ms > TEMP_FAULT_MS || in.frozen()) b |= F_METER;
    this->bits = b;
    return b;
  }
};

// Number pairs: a written value is accepted only when the pair stays ordered (low < high).
inline bool pair_ok(float low, float high) { return std::isfinite(low) && std::isfinite(high) && low < high; }

// ---------------------------------------------------------------------------------------------------------------
// Relay controller. The saved record holds the wanted state, the trip latch, the counter of commanded closes and
// flag bits in `reserved` (the record keeps its size, so the saved record of the older image still loads). The I/O interface is the only way out: pin() is the single relay writer, save() saves and syncs.
constexpr uint32_t RECORD_VERSION = 1;

// Record.reserved bits.
enum : uint32_t {
  RF_TRIP_RESET = 1,       // the latched trip in trip_bits was reset ("Reset trip"); trip_bits stay for "Last trip"
  RF_MANUAL_STOP = 2,      // switched off by hand: automatic ON blocked until an ON by hand
  RF_TIMED_RUN = 4,        // on with a deadline (auto-off or timed OFF): a reset during it stays off
  RF_RETURN_PENDING = 8,   // off phase of "Power cycle once": a reset during it stays off
};

struct Record {
  uint32_t version;
  uint8_t wanted;
  uint8_t former_hold;  // the removed Service hold: kept for the record size, ignored and never written
  uint8_t trip_bits;
  uint8_t wear_alert_sent;
  float trip_v, trip_i, trip_w, trip_t;
  int64_t trip_epoch;  // 0 = clock not valid at the trip
  uint32_t closes;
  uint32_t reserved;   // RF_* bits
};
// A crash boot: whether the relay was meant to be on at the reset: the saved wanted, or a pending power cycle return
// (its off phase saves wanted 0 with RF_RETURN_PENDING; the ON was due when it ended).
inline bool crash_wanted(const Record &r) { return r.wanted != 0 || (r.reserved & RF_RETURN_PENDING) != 0; }

struct Io {
  virtual void pin(bool on) = 0;
  virtual bool save(const Record &r) = 0;
  // Called after the record of an ON was saved and before the pin write: the live inputs again (a slow save can
  // outlast a sample's age). Anything but OK cancels the close.
  virtual Reason recheck() { return Reason::OK; }
  virtual ~Io() = default;
};

// Live inputs of a decision, taken by the glue from the entities at the time of the request.
struct Ctx {
  uint8_t faults{0};
  Ready ready{Ready::READY};
  bool volt_ok{true};       // latest fresh voltage inside the limits (close gate)
  uint32_t min_off_ms{0};
  bool button_lock{false};
  uint32_t auto_off_ms{0};  // 0 = off
  bool commissioned{true};  // per-unit API key and web login provisioned
};

// The input part of the switch-on gate: commissioned, no active cut-off, trusted fresh meter and temperature, voltage
// inside the limits. Also the recheck after the save of an ON, on inputs read again.
inline Reason ctx_gate(const Ctx &c) {
  if (!c.commissioned) return Reason::NOT_COMMISSIONED;
  if (c.faults) return Reason::CUTOFF;
  if (c.ready == Ready::WAIT_METER) return Reason::WAIT_METER;
  if (c.ready == Ready::TEMP_STALE) return Reason::TEMP_STALE;
  if (!c.volt_ok) return Reason::VOLTAGE_RANGE;
  return Reason::OK;
}

// Inputs at the time of a decision, kept by the glue in Controller::snap.
struct Snap {
  float v, i, w, t;
  int64_t epoch;  // 0 = clock not valid
};

// Which client a user request came from: the web page or the API (one switch, not told apart), the SSH console
// or the LAN landing page. KEPT marks the power-on state entry of a relay held on through an upload restart.
enum class Via : uint8_t { LOCAL = 0, SSH = 1, PAGE = 2, KEPT = 3 };
struct LogEntry {
  uint64_t ms;
  Source src;
  bool on;
  bool accepted;
  Reason reason;
  bool reset;  // a "Reset trip" entry, not a relay request
  Via via;     // in the padding before seq: the entry keeps its size
  uint32_t seq;  // since boot
  Snap at;
};

constexpr uint64_t BOOT_WAIT_MS = 60000;
// A relay kept on through an upload restart: the meter fault cut-off counts from boot (no frame for 5 s or no
// temperature for 15 s trips it); overload, voltage and temperature act once the frames are trusted. Readings that
// are fresh but still not trusted after this long open it. The first NTC reading comes within 5 s and then every
// 10 s, the meter needs 2 fresh frames (every 2 s): 30 s is three temperature periods, half the 60 s boot ON wait.
constexpr uint64_t KEPT_WAIT_MS = 30000;
constexpr uint32_t WEAR_ALERT_CLOSES = 8000;
constexpr uint64_t VREC_NEED_MS = 30000;
constexpr float VREC_MARGIN = 5.0f;
constexpr uint64_t SAVE_RETRY_MS = 10000;  // a record that could not be saved is written again this often

// Why the unit started. POWER_ON: real mains return, the "Power-on state" setting applies.
// SOFTWARE: update, provisioning, SSH or button restart: the state from before the restart comes back when every
// gate passes. CRASH: panic, any watchdog, brownout, power glitch, CPU lockup and every other or unknown reason: off.
enum class BootKind : uint8_t { POWER_ON, SOFTWARE, CRASH };

// Next event of the timer text: the earliest deadline that opens the running relay, else a pending timed ON or
// power cycle return. in_ms: time left, 0 when already due.
enum class NextKind : uint8_t { NONE, TIMER_OFF, AUTO_OFF, SCHEDULE_STOP, TIMER_ON, CYCLE_RETURN };
struct NextEvent {
  NextKind kind;
  uint64_t in_ms;
};

class Controller {
 public:
  Record rec{};
  bool cmd{false};            // commanded output, as last written to the pin
  uint64_t last_off_ms{0};    // time of the last opening; 0 = boot
  bool off_armed{false};      // auto-off (maximum run), fixed at the close
  uint64_t off_at{0};
  bool tmr_active{false};     // one-shot timer: timed ON (from off) or timed OFF (from on)
  bool tmr_on{false};
  uint64_t tmr_at{0};
  bool ret_active{false};     // pending return of "Power cycle once"
  Source ret_src{Source::CYCLE};
  uint64_t ret_at{0};
  bool stop_armed{false};     // monotonic end of a scheduled run
  uint64_t stop_at{0};
  bool vperm{false};          // voltage recovery permission: only after a pure voltage trip
  uint64_t vrec_since{0}, vrec_last{0};
  bool vrec_counting{false};
  bool boot_pending{false};
  uint64_t boot_deadline{0};
  bool kept_pending{false};    // kept on through an upload restart, inputs not ready yet
  uint64_t kept_deadline{0};
  BootKind boot_kind{BootKind::POWER_ON};
  bool boot_interrupted{false};  // the record said a timed run or a power cycle was running at the reset
  bool user_acted{false};     // a deliberate request was accepted in this boot
  uint32_t save_failures{0};
  bool dirty{false};          // the record in RAM is not saved yet: a protective change whose save failed
  uint64_t retry_ms{0};
  LogEntry log[16]{};
  uint8_t log_n{0}, log_head{0};
  uint32_t seq{0};
  uint64_t last_off_req{0};  // time of the last OFF decision (any source), 0 = none (older starts lose)
  Via via{Via::LOCAL};  // client of the request being decided (set by the glue around one request)
  Snap snap{NAN, NAN, NAN, NAN, 0};
  LogEntry last{};
  bool have_last{false};

  // Fresh record: everything off, no trip.
  static Record blank() {
    Record r{};
    r.version = RECORD_VERSION;
    return r;
  }

  bool latched() const { return this->rec.trip_bits != 0 && !(this->rec.reserved & RF_TRIP_RESET); }
  bool manual_stop() const { return (this->rec.reserved & RF_MANUAL_STOP) != 0; }
  // The latched trip is a voltage trip only: the one case the voltage recovery may release.
  bool voltage_only() const { return this->rec.trip_bits != 0 && (this->rec.trip_bits & (uint8_t) ~F_VOLTAGE) == 0; }
  // A storage fault: the last protective change is in RAM only and is being written again.
  bool store_fault() const { return this->dirty; }
  // Any ON waiting to happen: power-on ON, timed ON, power cycle return, voltage recovery.
  bool pending_start() const {
    return this->boot_pending || this->ret_active || (this->tmr_active && this->tmr_on) || this->vperm;
  }
  // A run with an OFF deadline: auto-off, timed OFF or scheduled end.
  bool bounded_run() const { return this->off_armed || this->stop_armed || (this->tmr_active && !this->tmr_on); }

  // The next event for the display, with the conditions of tick(): of the OFF deadlines (auto-off and the scheduled
  // stop only with the relay on, the timed OFF) the earliest one, equal times in the order of tick(); else the
  // timed ON, else the power cycle return. Reads the state only.
  NextEvent next_event(uint64_t now) const {
    NextEvent e{NextKind::NONE, 0};
    uint64_t at = 0;
    auto take = [&](bool on, NextKind k, uint64_t t) {
      if (on && (e.kind == NextKind::NONE || t < at)) {
        e.kind = k;
        at = t;
      }
    };
    take(this->off_armed && this->cmd, NextKind::AUTO_OFF, this->off_at);
    take(this->tmr_active && !this->tmr_on, NextKind::TIMER_OFF, this->tmr_at);
    take(this->stop_armed && this->cmd, NextKind::SCHEDULE_STOP, this->stop_at);
    if (e.kind == NextKind::NONE) take(this->tmr_active && this->tmr_on, NextKind::TIMER_ON, this->tmr_at);
    if (e.kind == NextKind::NONE) take(this->ret_active, NextKind::CYCLE_RETURN, this->ret_at);
    e.in_ms = at > now ? at - now : 0;
    return e;
  }

  void note_(Source src, bool on, bool accepted, Reason reason, uint64_t now, bool reset = false) {
    Via origin = deliberate(src) ? this->via : Via::LOCAL;
    if (src == Source::BOOT && on && accepted && this->kept_pending) origin = Via::KEPT;
    LogEntry e{now, src, on, accepted, reason, reset, origin, ++this->seq, this->snap};
    this->log[this->log_head] = e;
    this->log_head = (uint8_t) ((this->log_head + 1) % 16);
    if (this->log_n < 16) this->log_n++;
    this->last = e;
    this->have_last = true;
  }
  // Saves the record after a protective change (already in effect). A failure keeps the change in RAM, marks the
  // record dirty (visible storage fault) and is retried by tick().
  bool save_(Io &io) {
    if (io.save(this->rec)) {
      this->dirty = false;
      return true;
    }
    this->save_failures++;
    this->dirty = true;
    return false;
  }
  // Saves a permissive change before it takes effect: on failure the old record stays and is saved again.
  bool commit_(const Record &next, Io &io) {
    if (!io.save(next)) {
      this->save_failures++;
      // The write may have reached flash before its read-back failed: the record before it is written again now; when
      // that fails too, the storage fault shows it and tick() retries it. The relay is not touched.
      this->dirty = !io.save(this->rec);
      return false;
    }
    this->rec = next;
    this->dirty = false;
    return true;
  }

  // Why an ON from this source would be refused now (OK = it would be accepted).
  Reason check_on(Source src, uint64_t now, const Ctx &c) const {
    Reason g = ctx_gate(c);
    if (g != Reason::OK) return g;
    if (this->latched() && !(src == Source::VRECOVERY && this->vperm && this->voltage_only())) {
      return Reason::TRIP_LATCHED;
    }
    if (this->manual_stop() && !deliberate(src)) return Reason::MANUAL_STOP;
    if (this->ret_active && !deliberate(src) && src != this->ret_src) return Reason::TIMED_OFF;
    if (src == Source::BUTTON && c.button_lock) return Reason::BUTTON_LOCK;
    if (now - this->last_off_ms < c.min_off_ms) return Reason::MIN_OFF;
    return Reason::OK;
  }

  // Milliseconds until the minimum off time allows an ON (0 = now).
  uint64_t min_off_left(uint64_t now, const Ctx &c) const {
    uint64_t since = now - this->last_off_ms;
    return since >= c.min_off_ms ? 0 : c.min_off_ms - since;
  }

  void cancel_starts_() {
    this->boot_pending = false;
    this->ret_active = false;
    if (this->tmr_active && this->tmr_on) this->tmr_active = false;
    this->vperm = false;
    this->vrec_counting = false;
  }

  // OFF: always accepted. The pin is written first (also when already off), then the record is saved if it changed;
  // a failed save never delays the opening. Cancels every pending ON, the timer, auto-off and the scheduled-run stop.
  // A deliberate OFF sets the manual stop, also when the relay is already off.
  Decision off_(Source src, uint64_t now, const Ctx &c, Io &io, bool extra_dirty, uint32_t add_flags = 0) {
    (void) c;
    bool was = this->cmd;
    io.pin(false);
    this->cmd = false;
    this->kept_pending = false;
    this->last_off_req = now ? now : 1;
    if (was) this->last_off_ms = now;
    this->cancel_starts_();
    this->tmr_active = false;
    this->off_armed = false;
    this->stop_armed = false;
    uint32_t flags = this->rec.reserved & ~(RF_TIMED_RUN | RF_RETURN_PENDING);
    if (deliberate(src)) flags |= RF_MANUAL_STOP;
    flags |= add_flags;
    bool changed = extra_dirty || this->rec.wanted || flags != this->rec.reserved || this->dirty;
    this->rec.reserved = flags;
    this->rec.wanted = 0;
    if (changed) this->save_(io);
    this->note_(src, false, true, Reason::OK, now);
    return {true, Reason::OK};
  }

  // ON: the record (wanted, closes, flags) is saved before the pin write; a failed save means no close and the old
  // record stays. A scheduled run and a run with auto-off save the timed-run flag first. The auto-off
  // deadline is fixed here; later edits apply to the next run. A schedule ON that finds the relay on makes the
  // run a scheduled one: the timed-run flag is saved, so a restart stays off instead of losing the scheduled end. A
  // failed save keeps the relay on (a running load is not interrupted) and the flag in RAM; the retry saves it.
  Decision on_(Source src, uint64_t now, const Ctx &c, Io &io) {
    if (this->cmd) {
      if (src == Source::SCHEDULE && !(this->rec.reserved & RF_TIMED_RUN)) {
        this->rec.reserved |= RF_TIMED_RUN;
        this->save_(io);
      }
      this->note_(src, true, true, Reason::ALREADY, now);
      return {true, Reason::ALREADY};
    }
    Reason r = this->check_on(src, now, c);
    if (r != Reason::OK) {
      if (src == Source::VRECOVERY) this->vperm = false;  // never queued
      this->note_(src, true, false, r, now);
      return {false, r};
    }
    Record next = this->rec;
    next.wanted = 1;
    next.reserved &= ~RF_RETURN_PENDING;
    if (deliberate(src)) next.reserved &= ~RF_MANUAL_STOP;
    if (src == Source::VRECOVERY && this->latched()) next.reserved |= RF_TRIP_RESET;
    if (c.auto_off_ms > 0 || src == Source::SCHEDULE) {
      next.reserved |= RF_TIMED_RUN;
    } else {
      next.reserved &= ~RF_TIMED_RUN;
    }
    next.closes++;
    Record before = this->rec;
    if (!this->commit_(next, io)) {
      if (src == Source::VRECOVERY) this->vperm = false;
      this->note_(src, true, false, Reason::SAVE_FAILED, now);
      return {false, Reason::SAVE_FAILED};
    }
    Reason late = io.recheck();
    if (late != Reason::OK) {
      this->rec = before;
      this->save_(io);
      if (src == Source::VRECOVERY) this->vperm = false;
      this->note_(src, true, false, late, now);
      return {false, late};
    }
    io.pin(true);
    this->cmd = true;
    this->cancel_starts_();
    this->off_armed = c.auto_off_ms > 0;
    this->off_at = now + c.auto_off_ms;
    this->note_(src, true, true, Reason::OK, now);
    return {true, Reason::OK};
  }

  Decision request(bool on, Source src, uint64_t now, const Ctx &c, Io &io) {
    Decision d = on ? this->on_(src, now, c, io) : this->off_(src, now, c, io, false);
    if (d.accepted && deliberate(src)) this->user_acted = true;
    return d;
  }

  // Short button press: toggles; while off with any ON pending (power-on ON, timed ON, power cycle return,
  // voltage recovery) it is a deliberate OFF: cancels them and sets the manual stop (it never advances them).
  Decision button_press(uint64_t now, const Ctx &c, Io &io) {
    bool on = !this->cmd && !this->pending_start();
    return this->request(on, Source::BUTTON, now, c, io);
  }

  // Protection trip: opens at once, then latches the causes and the snapshot. Only an opening of a commanded-ON
  // relay is a trip. A trip of over- or undervoltage only, with recovery enabled, grants the recovery permission;
  // any other cause in the same trip latches until "Reset trip".
  bool trip(uint8_t bits, float v, float i, float w, float t, int64_t epoch, bool recovery_enabled, uint64_t now,
            const Ctx &c, Io &io) {
    (void) c;
    if (!this->cmd || bits == 0) return false;
    io.pin(false);  // first, before any flash write
    // A trip during a bounded run (timed OFF, auto-off, scheduled run) ends that run: no voltage recovery, whose ON
    // would know nothing of the old end.
    const bool bounded = this->bounded_run();
    this->cmd = false;
    this->kept_pending = false;
    this->last_off_ms = now;
    this->last_off_req = now ? now : 1;
    this->cancel_starts_();
    this->tmr_active = false;
    this->off_armed = false;
    this->stop_armed = false;
    this->rec.wanted = 0;
    this->rec.trip_bits = bits;
    this->rec.trip_v = v;
    this->rec.trip_i = i;
    this->rec.trip_w = w;
    this->rec.trip_t = t;
    this->rec.trip_epoch = epoch;
    this->rec.reserved &= ~(RF_TRIP_RESET | RF_TIMED_RUN | RF_RETURN_PENDING);
    this->save_(io);
    this->vperm = this->voltage_only() && recovery_enabled && !bounded;
    this->vrec_counting = false;
    this->note_(Source::PROTECTION, false, true, Reason::OK, now);
    return true;
  }

  // "Reset trip": only with the relay off, ready inputs, the latest voltage inside the limits,
  // no active cut-off and the temperature at least 10 C below the limit; the reset is saved first, a failed save keeps
  // the latch. Leaves the relay off and cancels the pending starts; an ON is a separate request.
  Decision reset_trip(uint64_t now, const Ctx &c, float temp, float t_lim, Io &io) {
    Reason r = Reason::OK;
    float tl = clampf(t_lim, T_LIM_MIN, T_LIM_MAX, T_LIM_MAX);
    if (!this->latched()) {
      r = Reason::NOT_LATCHED;
    } else if (this->cmd) {
      r = Reason::RESET_NOT_OFF;
    } else if (c.faults) {
      r = Reason::CUTOFF;
    } else if (c.ready == Ready::WAIT_METER) {
      r = Reason::WAIT_METER;
    } else if (c.ready == Ready::TEMP_STALE) {
      r = Reason::TEMP_STALE;
    } else if (!c.volt_ok) {
      r = Reason::VOLTAGE_RANGE;
    } else if (!(std::isfinite(temp) && temp <= tl - RESET_COOL_C)) {
      r = Reason::RESET_HOT;
    }
    if (r == Reason::OK) {
      Record next = this->rec;
      // The reset does not resume automatic operation: schedules, timers and the restart rule stay stopped until
      // a deliberate switch-on (manual stop in the same commit).
      next.reserved |= RF_TRIP_RESET | RF_MANUAL_STOP;
      next.wanted = 0;
      if (!this->commit_(next, io)) r = Reason::SAVE_FAILED;
    }
    if (r != Reason::OK) {
      this->note_(Source::USER, false, false, r, now, true);
      return {false, r};
    }
    this->cancel_starts_();
    this->note_(Source::USER, false, true, Reason::OK, now, true);
    return {true, Reason::OK};
  }

  // A cut-off that rises while the relay is open cancels the pending ONs (timed ON, power cycle return, voltage
  // recovery of another cause). The cleared return flag is saved by the next tick. A rising cause other than
  // voltage ends the voltage recovery permission here, because it may clear again before the next tick sees it.
  // rising = 0: the cause bits are not known (host tests of the cancellation only).
  void fault_rise_off(uint8_t rising = 0) {
    if (rising & (uint8_t) ~F_VOLTAGE) {
      this->vperm = false;
      this->vrec_counting = false;
    }
    this->ret_active = false;
    if (this->tmr_active && this->tmr_on) this->tmr_active = false;
    if (this->rec.reserved & RF_RETURN_PENDING) {
      this->rec.reserved &= ~RF_RETURN_PENDING;
      this->dirty = true;
      this->retry_ms = 0;
    }
  }

  // "Power cycle once" (off for N): only from ON, not during a run with an OFF deadline (timer, auto-off, scheduled
  // end: the return would outlive it), and not shorter than the minimum off time. OFF now, ON again after
  // off_ms by monotonic time; any OFF, a trip, "Cancel pending ON" or a reset cancels the return.
  Decision power_cycle(Source src, uint32_t off_ms, uint64_t now, const Ctx &c, Io &io) {
    Reason r = Reason::OK;
    if (!this->cmd) {
      r = Reason::NOT_ON;
    } else if (this->tmr_active) {
      r = Reason::TIMER_BUSY;
    } else if (this->bounded_run()) {
      r = Reason::BOUNDED_RUN;
    } else if (off_ms < c.min_off_ms) {
      r = Reason::MIN_OFF;
    }
    if (r != Reason::OK) {
      this->note_(src, false, false, r, now);
      return {false, r};
    }
    this->off_(src, now, c, io, false, RF_RETURN_PENDING);
    this->ret_active = true;
    this->ret_src = src;
    this->ret_at = now + off_ms;
    return {true, Reason::OK};
  }

  // One-shot timer: a timed ON only from off, a timed OFF only from on; a second one needs a cancel first.
  // A timed ON is refused under a manual stop, a latched trip, another pending ON and (with the live
  // inputs c) a cut-off or an uncommissioned unit; it does not clear the manual stop. Its expiry is a normal ON with
  // every gate checked again. A timed OFF saves the timed-run flag first; a failed save refuses it.
  Decision start_timer(bool on, uint32_t ms, uint64_t now, Io &io, const Ctx *c = nullptr) {
    Reason r = Reason::OK;
    if (this->tmr_active || this->ret_active) {
      r = Reason::TIMER_BUSY;
    } else if (on && this->cmd) {
      r = Reason::NOT_OFF;
    } else if (!on && !this->cmd) {
      r = Reason::NOT_ON;
    } else if (on && c != nullptr && !c->commissioned) {
      r = Reason::NOT_COMMISSIONED;
    } else if (on && this->latched()) {
      r = Reason::TRIP_LATCHED;
    } else if (on && c != nullptr && c->faults) {
      r = Reason::CUTOFF;
    } else if (on && this->manual_stop()) {
      r = Reason::MANUAL_STOP;
    } else if (on && this->pending_start()) {
      r = Reason::PENDING;
    }
    if (r == Reason::OK && !on && !(this->rec.reserved & RF_TIMED_RUN)) {
      Record next = this->rec;
      next.reserved |= RF_TIMED_RUN;
      if (!this->commit_(next, io)) r = Reason::SAVE_FAILED;
    }
    if (r != Reason::OK) {
      this->note_(Source::TIMER, on, false, r, now);
      return {false, r};
    }
    this->tmr_active = true;
    this->tmr_on = on;
    this->tmr_at = now + ms;
    return {true, Reason::OK};
  }
  // Cancels the one-shot timer only (never auto-off). Returns true when one was running. The timed-run flag is
  // cleared only when its save works; saved (when given) is false when that save failed: the timer is cancelled
  // anyway and the flag stays in the record (a reset before the relay goes off keeps it off).
  bool cancel_timer(Io &io, bool *saved = nullptr) {
    if (saved != nullptr) *saved = true;
    if (!this->tmr_active) return false;
    this->tmr_active = false;
    if (!this->tmr_on && !this->off_armed && !this->stop_armed && (this->rec.reserved & RF_TIMED_RUN)) {
      Record next = this->rec;
      next.reserved &= ~RF_TIMED_RUN;
      bool ok = this->commit_(next, io);
      if (saved != nullptr) *saved = ok;
    }
    return true;
  }
  // "Cancel pending ON": timed ON, power cycle return, power-on ON, voltage recovery. The relay stays off and the
  // cancellation by hand is a manual stop, saved.
  bool cancel_pending_on(uint64_t now, Io &io) {
    bool any = this->pending_start();
    this->cancel_starts_();
    uint32_t flags = this->rec.reserved & ~RF_RETURN_PENDING;
    if (any) flags |= RF_MANUAL_STOP;
    if (flags != this->rec.reserved || this->dirty) {
      this->rec.reserved = flags;
      this->save_(io);
    }
    if (any) this->note_(Source::USER, true, false, Reason::CANCELLED, now);
    return any;
  }
  bool cancel_pending_on(Io &io) { return this->cancel_pending_on(this->last.ms, io); }

  // Monotonic end of a scheduled run: armed by the glue when a schedule ON was accepted or found the relay
  // on. A later end never extends an earlier one.
  void arm_stop(uint64_t at) {
    if (!this->stop_armed || at < this->stop_at) this->stop_at = at;
    this->stop_armed = true;
  }

  // Boot. want_on: POWER_ON - the "Power-on state" setting (Last state: the saved wanted);
  // SOFTWARE - the saved wanted from before the restart. CRASH: always off; want_on is replaced by crash_wanted (the
  // saved wanted or a pending power cycle return; the manual stop follows it, not "Power-on state"). A reset during a
  // timed run, a scheduled run or a power cycle off phase stays off (its deadline is lost). The ON is one attempt
  // once the inputs are ready, the voltage is inside the limits and the minimum off time has passed, within 60 s of
  // boot; every gate of a normal ON applies (trip, manual stop, commissioning). It expires at 60 s, also when the
  // minimum off time is longer (never shortened).
  // kept: the pad was held on through a planned upload restart (SOFTWARE only, glue/io.h). The relay never opened:
  // the pin is driven on at once (no close counted; the glue releases the hold after this write) and the meter and
  // the temperature must be ready within KEPT_WAIT_MS, else tick() opens it. A timed or scheduled run still stays
  // off (its deadline is lost), as after any other restart. An uncommissioned unit, a latched trip or a manual stop
  // is not kept either: the pin is driven off (and the glue releases the hold after this write).
  void boot(BootKind kind, bool want_on, uint64_t now, const Ctx &c, Io &io, bool kept = false) {
    this->boot_kind = kind;
    if (kind == BootKind::CRASH) want_on = crash_wanted(this->rec);
    this->boot_interrupted = (this->rec.reserved & (RF_TIMED_RUN | RF_RETURN_PENDING)) != 0;
    if (kept && (!c.commissioned || this->latched() || this->manual_stop())) want_on = false;
    if (kept && want_on && kind == BootKind::SOFTWARE && !this->boot_interrupted) {
      io.pin(true);
      this->cmd = true;
      this->kept_pending = true;
      this->kept_deadline = now + KEPT_WAIT_MS;
      this->note_(Source::BOOT, true, true, Reason::OK, now);
      return;
    }
    if (want_on && kind != BootKind::CRASH && !this->boot_interrupted) {
      this->boot_pending = true;
      this->boot_deadline = now + BOOT_WAIT_MS;
      return;
    }
    // A crash with a saved ON (or in the off phase of a power cycle) stays off until a deliberate ON: the manual stop
    // (saved) also refuses a later scheduled or timed ON, and a later power return of "Last state". A crash while off
    // changes nothing.
    this->off_(Source::BOOT, now, c, io, false, kind == BootKind::CRASH && want_on ? uint32_t(RF_MANUAL_STOP) : 0u);
    if (want_on) {
      this->note_(Source::BOOT, true, false, this->boot_interrupted ? Reason::INTERRUPTED : Reason::NOT_POWER_ON, now);
    }
  }
  // Host tests: true = power-on reset, false = crash (want_on then ignored: the saved wanted applies).
  void boot(bool want_on, bool power_on_reset, uint64_t now, const Ctx &c, Io &io) {
    this->boot(power_on_reset ? BootKind::POWER_ON : BootKind::CRASH, want_on, now, c, io);
  }

  // Voltage recovery gate, called on every valid meter frame: only after a trip of over- or
  // undervoltage alone with the option on, 30 s of consecutive fresh frames inside (low + 5 V, high - 5 V), then one
  // ON through every gate of a normal ON. A gap > 5 s or a frame outside the band restarts the count; the option
  // switched off, another cause or any OFF ends the permission. Returns true when the ON was requested.
  bool recovery_frame(float v, float low, float high, bool enabled, uint64_t now, const Ctx &c, Io &io, Decision &d) {
    if (!this->vperm) return false;
    if (!enabled || !this->voltage_only() || !this->latched() || (c.faults & (uint8_t) ~F_VOLTAGE)) {
      this->vperm = false;
      this->vrec_counting = false;
      return false;
    }
    bool in_band = std::isfinite(v) && v > low + VREC_MARGIN && v < high - VREC_MARGIN;
    if (!in_band) {
      this->vrec_counting = false;
      return false;
    }
    if (!this->vrec_counting || now - this->vrec_last > FRAME_FRESH_MS) {
      this->vrec_counting = true;
      this->vrec_since = now;
    }
    this->vrec_last = now;
    if (now - this->vrec_since < VREC_NEED_MS) return false;
    if (this->check_on(Source::VRECOVERY, now, c) == Reason::MIN_OFF) return false;  // waits, keeps the permission
    d = this->on_(Source::VRECOVERY, now, c, io);
    this->vperm = false;
    this->vrec_counting = false;
    return true;
  }

  // 1 s tick: the deadlines that open (auto-off, timed OFF, scheduled-run stop) first, then the pending ONs (power-on
  // ON, timed ON, power cycle return), then the retry of an unsaved record. Returns true when something was
  // requested. clock_ok is kept for the callers; the scheduled stop has no grace.
  bool tick(uint64_t now, const Ctx &c, Io &io, bool clock_ok = true) {
    (void) clock_ok;
    bool acted = false;
    if (this->vperm && (c.faults & (uint8_t) ~F_VOLTAGE)) {
      this->vperm = false;
      this->vrec_counting = false;
    }
    if (this->off_armed && now >= this->off_at) {
      this->off_armed = false;
      if (this->cmd) {
        this->off_(Source::AUTO_OFF, now, c, io, false);
        acted = true;
      }
    }
    if (this->tmr_active && !this->tmr_on && now >= this->tmr_at) {
      this->tmr_active = false;
      this->off_(Source::TIMER, now, c, io, false);
      acted = true;
    }
    if (this->stop_armed && now >= this->stop_at) {
      this->stop_armed = false;
      if (this->cmd) {
        this->off_(Source::CLOCK_STOP, now, c, io, false);
        acted = true;
      }
    }
    if (this->kept_pending) {
      if (c.ready == Ready::READY) {
        this->kept_pending = false;  // the cut-offs act on trusted inputs again
      } else if (now >= this->kept_deadline) {
        this->off_(Source::BOOT, now, c, io, false);
        this->note_(Source::BOOT, false, true, Reason::KEPT_TIMEOUT, now);
        acted = true;
      }
    }
    if (this->boot_pending) {
      Reason r = this->check_on(Source::BOOT, now, c);
      bool late = now >= this->boot_deadline;
      bool waiting = r == Reason::MIN_OFF || r == Reason::WAIT_METER || r == Reason::TEMP_STALE ||
                     r == Reason::VOLTAGE_RANGE;
      if (r == Reason::OK && !late) {
        this->boot_pending = false;  // one attempt: a failed save does not leave a later retry
        this->on_(Source::BOOT, now, c, io);
        acted = true;
      } else if (late || !waiting) {
        this->boot_pending = false;
        Reason why = (r == Reason::WAIT_METER || r == Reason::TEMP_STALE || r == Reason::OK) ? Reason::BOOT_TIMEOUT : r;
        this->note_(Source::BOOT, true, false, why, now);
        acted = true;
      }
    }
    if (this->tmr_active && this->tmr_on && now >= this->tmr_at) {
      this->tmr_active = false;
      this->on_(Source::TIMER, now, c, io);
      acted = true;
    }
    if (this->ret_active && now >= this->ret_at) {
      this->ret_active = false;
      Decision d = this->on_(this->ret_src, now, c, io);
      if (!d.accepted && (this->rec.reserved & RF_RETURN_PENDING)) {
        this->rec.reserved &= ~RF_RETURN_PENDING;
        this->save_(io);
      }
      acted = true;
    }
    if (this->dirty && now >= this->retry_ms) {
      this->retry_ms = now + SAVE_RETRY_MS;
      this->save_(io);
    }
    return acted;
  }

  // One alert at 8000 commanded closes; true once.
  bool take_wear_alert(Io &io) {
    if (this->rec.closes < WEAR_ALERT_CLOSES || this->rec.wear_alert_sent) return false;
    this->rec.wear_alert_sent = 1;
    this->save_(io);
    return true;
  }

  // Text of a log entry, e.g. "ON by schedule: denied (trip latched)".
  static void entry_text(const LogEntry &e, char *buf, size_t n) {
    const char *who = source_name(e.src);
    if (e.src == Source::BOOT && e.via == Via::KEPT) who = "upload hold";
    if (e.src == Source::USER && e.via == Via::SSH) who = "user (SSH)";
    if (e.src == Source::USER && e.via == Via::PAGE) who = "user (LAN page)";
    if (e.reset) {
      if (e.accepted) {
        snprintf(buf, n, "trip reset by user");
      } else {
        snprintf(buf, n, "trip reset by user: denied (%s)", reason_text(e.reason));
      }
    } else if (e.accepted && e.reason == Reason::OK) {
      snprintf(buf, n, "%s by %s", e.on ? "ON" : "OFF", who);
    } else if (e.accepted) {
      snprintf(buf, n, "%s by %s (%s)", e.on ? "ON" : "OFF", who, reason_text(e.reason));
    } else {
      snprintf(buf, n, "%s by %s: denied (%s)", e.on ? "ON" : "OFF", who, reason_text(e.reason));
    }
  }
};

// Software restart: the state from before the restart is the saved wanted state, confirmed by the
// pin state kept in RTC memory over the restart (pin_was_on). A trip or OFF whose save failed left the pin off, so
// it is never undone by the older saved record.
inline bool sw_restore_wanted(const Record &r, bool pin_was_on) { return r.wanted != 0 && pin_was_on; }
// The relay right after Controller::boot, in words (the "modem cycle interrupted" alert). A pending power-on ON is
// refused by a latched trip or a manual stop, so those come first.
inline const char *boot_relay_text(const Controller &k) {
  if (k.kept_pending) return "on, kept on through the upload restart";
  if (k.cmd) return "on";
  if (k.latched()) return "off, trip latched";
  if (k.manual_stop()) return "off, manual stop set";
  if (k.boot_pending) return "on once the inputs are ready, if the switch-on checks pass";
  return "off";
}
// The pad was held on for this restart (glue/io.h): only after a software reset, never after a crash or power-on.
inline bool kept_through_restart(BootKind kind, bool pin_held) { return kind == BootKind::SOFTWARE && pin_held; }

// Migration of the old globals (relay_last, switch_cycles) into a new record.
inline Record migrate_record(bool relay_last, int switch_cycles) {
  Record r = Controller::blank();
  r.wanted = relay_last ? 1 : 0;
  r.closes = switch_cycles > 0 ? (uint32_t) switch_cycles : 0;
  r.wear_alert_sent = r.closes >= WEAR_ALERT_CLOSES ? 1 : 0;
  return r;
}

// ---------------------------------------------------------------------------------------------------------------
// Standby off: with the relay on and |W| below the threshold for the whole delay. A reading at or above the threshold,
// the relay going off or the feature switched off restarts the delay.
struct Standby {
  bool running{false};
  uint64_t since{0};
  bool frame(bool enabled, bool relay_on, float w, float thr, uint32_t delay_ms, uint64_t now) {
    if (!enabled || !relay_on || !std::isfinite(w) || !(std::fabs(w) < thr)) {
      this->running = false;
      return false;
    }
    if (!this->running) {
      this->running = true;
      this->since = now;
      return false;
    }
    if (now - this->since >= delay_ms) {
      this->running = false;
      return true;
    }
    return false;
  }
};

// Power alert: one alert when |W| goes above the threshold, again only after it fell below 80 % of it.
struct PowerAlert {
  bool latched{false};
  bool frame(float w, float thr) {
    float a = std::fabs(w);
    if (thr > 0.0f && std::isfinite(a) && a > thr) {
      if (!this->latched) {
        this->latched = true;
        return true;
      }
    } else if (thr <= 0.0f || (std::isfinite(a) && a < 0.8f * thr)) {
      this->latched = false;
    }
    return false;
  }
};

// Appliance done alert: a run is |W| above the running power for at least 60 s; once it then stays below the idle
// power for the idle time, one alert. The relay must stay on for the whole run; a frame gap over 10 s or a switch-off
// ends the run without an alert. The run energy is taken from the lifetime pulse counter.
struct DoneDetector {
  int state{0};  // 0 idle, 1 above the running power, 2 running, 3 below the idle power after running
  uint64_t above_ms{0}, idle_ms{0}, last_ms{0};
  uint64_t above_pulses{0}, idle_pulses{0};

  bool frame(bool enabled, bool relay_on, float w, float run_p, float idle_p, uint32_t idle_time_ms, uint64_t pulses,
             uint64_t now, float &minutes, uint64_t &run_pulses) {
    if (!enabled || !relay_on || !std::isfinite(w)) {
      this->state = 0;
      this->last_ms = now;
      return false;
    }
    if (this->state != 0 && now - this->last_ms > 10000) this->state = 0;
    this->last_ms = now;
    float x = std::fabs(w);
    switch (this->state) {
      case 0:
        if (x > run_p) {
          this->state = 1;
          this->above_ms = now;
          this->above_pulses = pulses;
        }
        break;
      case 1:
        if (!(x > run_p)) {
          this->state = 0;
        } else if (now - this->above_ms >= 60000) {
          this->state = 2;
        }
        break;
      case 2:
        if (x < idle_p) {
          this->state = 3;
          this->idle_ms = now;
          this->idle_pulses = pulses;
        }
        break;
      default:
        if (!(x < idle_p)) {
          this->state = 2;
        } else if (now - this->idle_ms >= idle_time_ms) {
          this->state = 0;
          minutes = (float) (this->idle_ms - this->above_ms) / 60000.0f;
          run_pulses = this->idle_pulses >= this->above_pulses ? this->idle_pulses - this->above_pulses : 0;
          return true;
        }
        break;
    }
    return false;
  }
};

// Load while off: relay commanded off for more than 13 s and fresh frames show |W| > 5 or I > 0.05 A for 10 s.
// One alert per off period; no action.
struct LoadWhileOff {
  bool active{false};
  bool counting{false};
  bool alerted{false};
  uint64_t since{0}, last{0};

  // Returns true once when it becomes active.
  bool frame(bool relay_on, uint64_t off_since, float w, float i, uint64_t now) {
    if (relay_on) {
      this->active = this->counting = this->alerted = false;
      return false;
    }
    bool load = (std::isfinite(w) && std::fabs(w) > 5.0f) || (std::isfinite(i) && i > 0.05f);
    if (now - off_since <= 13000 || !load) {
      this->counting = false;
      this->active = false;
      return false;
    }
    if (!this->counting || now - this->last > FRAME_FRESH_MS) {
      this->counting = true;
      this->since = now;
    }
    this->last = now;
    if (now - this->since < 10000) return false;
    this->active = true;
    if (this->alerted) return false;
    this->alerted = true;
    return true;
  }
  void tick(uint64_t now) {
    if (this->counting && now - this->last > FRAME_FRESH_MS) this->counting = this->active = false;
  }
};

// Persistent negative power: the meter is signed; a load cannot feed back, so |W| is used for limits, but a
// reading below -5 W on every frame for 60 s with the relay on points to wiring or calibration. One alert per boot.
struct NegativePower {
  bool counting{false};
  bool alerted{false};
  uint64_t since{0}, last{0};
  bool frame(bool relay_on, float w, uint64_t now) {
    bool neg = relay_on && std::isfinite(w) && w < -5.0f;
    if (!neg || (this->counting && now - this->last > FRAME_FRESH_MS)) {
      this->counting = false;
      if (!neg) return false;
    }
    if (!this->counting) {
      this->counting = true;
      this->since = now;
    }
    this->last = now;
    if (now - this->since < 60000 || this->alerted) return false;
    this->alerted = true;
    return true;
  }
};

// Expected load absent (opt in): after an accepted close and 60 s of start-up grace, fresh frames show |W| below
// the threshold for the whole delay. One alert until the load is back above it; never switches.
struct LoadAbsent {
  bool counting{false};
  bool alerted{false};
  uint64_t since{0}, last{0};
  bool frame(bool enabled, bool relay_on, uint64_t on_since, float w, float thr, uint32_t delay_ms, uint64_t now) {
    if (!enabled || !relay_on || !(thr > 0.0f) || !std::isfinite(w)) {
      this->counting = false;
      if (!relay_on || !enabled) this->alerted = false;
      return false;
    }
    if (std::fabs(w) >= thr) {
      this->counting = false;
      this->alerted = false;
      return false;
    }
    if (now < on_since || now - on_since < 60000) return false;
    if (!this->counting || now - this->last > FRAME_FRESH_MS) {
      this->counting = true;
      this->since = now;
    }
    this->last = now;
    if (now - this->since < delay_ms || this->alerted) return false;
    this->alerted = true;
    return true;
  }
};

// Power quality: sag and surge counters, counted on entry with 2 V hysteresis. The in-progress flags are saved
// with the counters on every change, so an excursion that spans a restart is counted once. Frames of the first 10 s
// after boot are skipped.
constexpr uint32_t VQ_VERSION = 1;
struct VqRecord {
  uint32_t version;
  uint32_t sags, surges;
  uint8_t sag_active, surge_active, pad[2];
};
struct VoltageQuality {
  VqRecord r{VQ_VERSION, 0, 0, 0, 0, {0, 0}};
  // Returns true when the record changed (save it).
  bool frame(float v, float sag, float surge, bool trusted) {
    if (!trusted || !std::isfinite(v)) return false;
    bool ch = false;
    if (!this->r.sag_active && std::isfinite(sag) && v < sag) {
      this->r.sag_active = 1;
      this->r.sags++;
      ch = true;
    } else if (this->r.sag_active && (!std::isfinite(sag) || v > sag + 2.0f)) {
      this->r.sag_active = 0;
      ch = true;
    }
    if (!this->r.surge_active && std::isfinite(surge) && v > surge) {
      this->r.surge_active = 1;
      this->r.surges++;
      ch = true;
    } else if (this->r.surge_active && (!std::isfinite(surge) || v < surge - 2.0f)) {
      this->r.surge_active = 0;
      ch = true;
    }
    return ch;
  }
};
inline VqRecord migrate_vq(int sags, int surges) {
  return VqRecord{VQ_VERSION, sags > 0 ? (uint32_t) sags : 0, surges > 0 ? (uint32_t) surges : 0, 0, 0, {0, 0}};
}

// 1 min voltage window: min, max and the number of trusted samples; an empty window gives NaN (unknown), not
// the previous value.
struct VWindow {
  float mn{NAN}, mx{NAN};
  uint32_t n{0};
  void add(float v) {
    if (!std::isfinite(v)) return;
    if (this->n == 0 || v < this->mn) this->mn = v;
    if (this->n == 0 || v > this->mx) this->mx = v;
    this->n++;
  }
  // Takes the window: min, max (NaN when empty) and the count; starts a new one.
  void take(float &mn, float &mx, uint32_t &n) {
    mn = this->n ? this->mn : NAN;
    mx = this->n ? this->mx : NAN;
    n = this->n;
    *this = VWindow{};
  }
};

// ---------------------------------------------------------------------------------------------------------------
// Energy in meter pulses. The BL0942 driver publishes its 24-bit pulse counter divided by the energy reference;
// pulses = round(kWh since restart x 4754.98). A negative step is a wrap only when the wrapped step fits the elapsed
// time at 4 kW; otherwise (and for an implausibly large step) it is a meter reset: new baseline, nothing subtracted.
constexpr double PULSES_PER_KWH = 4754.98;
constexpr uint32_t COUNTER_MOD = 1u << 24;

inline uint32_t max_pulses(uint64_t dt_ms) {
  return (uint32_t) (4000.0 * (double) dt_ms / 3.6e9 * PULSES_PER_KWH) + 2;
}

struct EnergyCounter {
  bool have{false};
  uint32_t last_raw{0};
  uint64_t last_ms{0};
  uint32_t wraps{0}, resets{0};

  // Returns the pulses to add to the lifetime counter.
  uint32_t feed(float kwh_since_restart, uint64_t now) {
    if (!std::isfinite(kwh_since_restart) || kwh_since_restart < 0.0f) return 0;
    double rawd = std::round((double) kwh_since_restart * PULSES_PER_KWH);
    uint32_t raw = rawd >= (double) COUNTER_MOD ? COUNTER_MOD - 1 : (uint32_t) rawd;
    uint32_t lim = max_pulses(now - (this->have ? this->last_ms : 0));
    uint32_t add = 0;
    if (!this->have) {
      this->have = true;
      if (raw <= lim) {
        add = raw;  // counted since the chip reset at boot
      } else {
        this->resets++;  // the chip was not reset: start a new baseline
      }
    } else if (raw >= this->last_raw) {
      uint32_t d = raw - this->last_raw;
      if (d <= lim) {
        add = d;
      } else {
        this->resets++;
      }
    } else {
      uint32_t wrapped = raw + COUNTER_MOD - this->last_raw;
      if (wrapped <= lim) {
        add = wrapped;
        this->wraps++;
      } else {
        this->resets++;
      }
    }
    this->last_raw = raw;
    this->last_ms = now;
    return add;
  }
};

// Local date keys: day = y * 10000 + m * 100 + d, month = y * 12 + m (the old globals use the same forms).
inline int64_t days_from_civil(int y, int m, int d) {
  y -= m <= 2;
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned) (y - era * 400);
  const unsigned doy = (153 * (unsigned) (m + (m > 2 ? -3 : 9)) + 2) / 5 + (unsigned) d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (int64_t) doe - 719468;
}
inline void civil_from_days(int64_t z, int &y, int &m, int &d) {
  z += 719468;
  const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const unsigned doe = (unsigned) (z - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  d = (int) (doy - (153 * mp + 2) / 5 + 1);
  m = (int) (mp < 10 ? mp + 3 : mp - 9);
  y = (int) ((int64_t) yoe + era * 400 + (m <= 2));
}
inline int32_t day_key(int y, int m, int d) { return y * 10000 + m * 100 + d; }
inline int32_t month_key(int y, int m) { return y * 12 + m; }
inline int64_t key_days(int32_t k) { return days_from_civil(k / 10000, (k / 100) % 100, k % 100); }

constexpr uint32_t CHECKPOINT_VERSION = 1;

// One checkpoint record for energy, cost and runtime (versioned).
struct Checkpoint {
  uint32_t version;
  uint32_t flags;  // bit 0: migrated from the old globals; bits 8-31: save generation, the same in Extra
  uint64_t pulses;  // lifetime
  double cost;      // EUR, lifetime
  int32_t day_key, month_key;  // 0 = not set yet
  uint64_t day_start, month_start;  // lifetime pulses at the start of the period
  double cost_day_start, cost_month_start;
  int64_t yday_pulses, last_month_pulses;  // -1 = unknown
  float peak_w;  // today
  int32_t budget_month;
  uint32_t budget_flags;  // bit 0: 80 % sent, bit 1: 100 % sent (for budget_month)
  uint64_t runtime_s, relay_on_s, load_run_s;
};

// Second checkpoint record for the values added after Checkpoint v1 (own key, so v1 keeps its size): energy counted
// while the clock was not valid (no tariff known, so no cost), time of today's peak power, today's peak
// temperature, time of the last checkpoint.
constexpr uint32_t EXTRA_VERSION = 1;
struct Extra {
  uint32_t version;
  uint32_t flags;  // bits 8-31: save generation of the checkpoint it was saved with; 0 in older records
  uint64_t unpriced;   // lifetime pulses counted without a valid clock
  int64_t peak_epoch;  // time of today's peak power, 0 = unknown
  float peak_t;        // today's peak temperature, NaN = none
  int64_t saved_epoch;  // wall time of the last checkpoint, 0 = unknown
};

struct Accounting {
  Checkpoint c{};
  Extra x{EXTRA_VERSION, 0, 0, 0, NAN, 0};
  bool dirty{false};
  uint64_t unsaved_runtime{0};

  static Checkpoint blank() {
    Checkpoint c{};
    c.version = CHECKPOINT_VERSION;
    c.yday_pulses = -1;
    c.last_month_pulses = -1;
    return c;
  }

  // Pulse delta of one frame at the price of that moment. Without a valid clock (priced false) the tariff is not
  // known: the energy is counted, its cost is not, and it is kept as unpriced energy. NaN or negative price: energy
  // counted, no cost.
  void add(uint32_t d, float price, bool priced = true) {
    if (d == 0) return;
    this->c.pulses += d;
    if (!priced) {  // undated (no valid time): counted in the lifetime total only, never in a day or a month
      this->x.unpriced += d;
      if (this->c.day_key != 0) this->c.day_start += d;
      if (this->c.month_key != 0) this->c.month_start += d;
    } else if (std::isfinite(price) && price >= 0.0f) {
      this->c.cost += (double) d / PULSES_PER_KWH * (double) price;
    }
    this->dirty = true;
  }
  void peak(float w, int64_t epoch = 0) {
    float a = std::fabs(w);
    if (std::isfinite(a) && a > this->c.peak_w) {
      this->c.peak_w = a;
      this->x.peak_epoch = epoch;
    }
  }
  void peak_temp(float t) {
    if (std::isfinite(t) && (std::isnan(this->x.peak_t) || t > this->x.peak_t)) this->x.peak_t = t;
  }
  double kwh_unpriced() const { return (double) this->x.unpriced / PULSES_PER_KWH; }
  // 1 s tick: runtime counters.
  void second(bool relay_on, bool load_running) {
    this->c.runtime_s++;
    if (relay_on) this->c.relay_on_s++;
    if (load_running) this->c.load_run_s++;
    this->unsaved_runtime++;
  }
  // Runtime by elapsed monotonic time, not by tick count: late ticks lose nothing. Over a gap of more than
  // 5 s the relay state is known (only the loop switches it) but the load is not: the gap is not load time.
  void elapsed(uint64_t now, bool relay_on, bool load_running) {
    if (this->tick_ms == 0 || now < this->tick_ms) {
      this->tick_ms = now;
      return;
    }
    uint64_t gap = now - this->tick_ms;
    this->ms_rem += gap;
    this->tick_ms = now;
    bool load = load_running && gap <= 5000;
    while (this->ms_rem >= 1000) {
      this->ms_rem -= 1000;
      this->second(relay_on, load);
    }
  }
  uint64_t tick_ms{0}, ms_rem{0};

  // Period rollover with a valid local date. Returns bit 0 when a new day started, bit 1 for a new month.
  // First use sets the baselines at the current values (a partial period). A date before the stored one
  // (clock stepped back) changes nothing.
  int roll(int y, int m, int d) {
    int32_t dk = day_key(y, m, d), mk = month_key(y, m);
    int r = 0;
    if (this->c.day_key == 0) {
      this->c.day_key = dk;
      this->c.day_start = this->c.pulses;
      this->c.cost_day_start = this->c.cost;
      this->dirty = true;
    } else if (dk > this->c.day_key) {
      bool next = key_days(dk) == key_days(this->c.day_key) + 1;
      this->c.yday_pulses = next ? (int64_t) (this->c.pulses - this->c.day_start) : -1;
      this->c.day_key = dk;
      this->c.day_start = this->c.pulses;
      this->c.cost_day_start = this->c.cost;
      this->c.peak_w = 0.0f;
      this->x.peak_epoch = 0;
      this->x.peak_t = NAN;
      this->dirty = true;
      r |= 1;
    }
    if (this->c.month_key == 0) {
      this->c.month_key = mk;
      this->c.month_start = this->c.pulses;
      this->c.cost_month_start = this->c.cost;
      this->dirty = true;
    } else if (mk > this->c.month_key) {
      bool next = mk == this->c.month_key + 1;
      this->c.last_month_pulses = next ? (int64_t) (this->c.pulses - this->c.month_start) : -1;
      this->c.month_key = mk;
      this->c.month_start = this->c.pulses;
      this->c.cost_month_start = this->c.cost;
      this->dirty = true;
      r |= 2;
    }
    return r;
  }

  double kwh_total() const { return (double) this->c.pulses / PULSES_PER_KWH; }
  double kwh_today() const { return this->c.day_key ? (double) (this->c.pulses - this->c.day_start) / PULSES_PER_KWH : NAN; }
  double kwh_month() const {
    return this->c.month_key ? (double) (this->c.pulses - this->c.month_start) / PULSES_PER_KWH : NAN;
  }
  double cost_today() const { return this->c.day_key ? this->c.cost - this->c.cost_day_start : NAN; }
  double cost_month() const { return this->c.month_key ? this->c.cost - this->c.cost_month_start : NAN; }

  // Monthly budget (EUR, 0 = off): bit 0 when the 80 % alert is due, bit 1 for 100 %; each once per month.
  int budget(float eur) {
    if (!(eur > 0.0f) || this->c.month_key == 0) return 0;
    if (this->c.budget_month != this->c.month_key) {
      this->c.budget_month = this->c.month_key;
      this->c.budget_flags = 0;
      this->dirty = true;
    }
    double m = this->cost_month();
    int r = 0;
    if (m >= 0.8 * eur && !(this->c.budget_flags & 1)) {
      this->c.budget_flags |= 1;
      r |= 1;
    }
    if (m >= eur && !(this->c.budget_flags & 2)) {
      this->c.budget_flags |= 3;
      r |= 2;
    }
    if (r) this->dirty = true;
    return r;
  }

  // Save policy: on the 5 min tick when energy, cost or a period changed, or when 15 min of runtime are unsaved;
  // at a rollover and on shutdown always. Unchanged data is never saved.
  bool want_save() const { return this->dirty || this->unsaved_runtime >= 900; }
  void saved() {
    this->dirty = false;
    this->unsaved_runtime = 0;
  }
};

// Receipt of the last run, RAM only (lost at a restart, never written to flash). It only observes the relay:
// started at the OFF->ON edge (a repeated ON is no edge), settled at ON->OFF with the run's time, energy, cost and
// unpriced energy (counted without a valid clock, so without cost: the cost is partial), what ended it and its
// decision number. Energy and cost are the difference of the last meter readings before the ON and the OFF: the
// pulses after the last frame before the OFF are not in it (one 2 s frame normally, more after missing frames). A run already on at boot (kept on through the upload restart) is partial: its time before the restart
// is not in it.
struct RunReceipt {
  struct Result {
    uint32_t elapsed_s;
    uint64_t pulses, unpriced;
    double cost;  // EUR
    Source end;
    uint32_t decision;
    bool partial;
  };
  bool running{false}, have{false}, start_partial{false};
  uint64_t t0{0}, p0{0}, u0{0};
  double c0{0};
  Result last{};
  void observe(bool on, uint64_t now, const Accounting &a, Source src, uint32_t decision, bool partial = false) {
    if (on && !this->running) {
      this->running = true;
      this->start_partial = partial;
      this->t0 = now;
      this->p0 = a.c.pulses;
      this->u0 = a.x.unpriced;
      this->c0 = a.c.cost;
    } else if (!on && this->running) {
      this->running = false;
      this->have = true;
      this->last = Result{(uint32_t) ((now - this->t0) / 1000), a.c.pulses - this->p0, a.x.unpriced - this->u0,
                          a.c.cost - this->c0, src, decision, this->start_partial};
    }
  }
};

// Readings before a trip, RAM only (lost at a restart, never written to flash): the last 16 meter frames (each once,
// already calibrated), with V, A, signed W, temperature and whether the frame was trusted (no gap, not frozen) and
// the temperature valid and fresh. A trip freezes them after the relay is open (trip_traced: the controller first,
// then only a copy of a few numbers here; no text, allocation or flash before the OFF); a trip for missing meter
// frames (none for longer than METER_FAULT_MS) adds a gap record at the trip time. Frozen, later frames do not change them and a later trip (after a
// voltage recovery) keeps the first; "Reset trip" clears them. Text only on request, from the loop, in a bounded
// buffer (json()).
constexpr uint8_t TR_TRUSTED = 1, TR_TEMP = 2, TR_GAP = 4;
struct TraceRec {
  uint32_t ms;  // monotonic time, low 32 bits
  float v, i, w, t;
  uint8_t flags;  // TR_*
};
struct TripTrace {
  static constexpr int N = 16;
  TraceRec r[N]{};
  uint32_t at_ms{0};  // freeze time
  uint32_t seq{0};    // decision number of the trip
  uint8_t head{0}, n{0}, bits{0};
  bool frozen{false};

  void push_(const TraceRec &x) {
    this->r[this->head] = x;
    this->head = (uint8_t) ((this->head + 1) % N);
    if (this->n < N) this->n++;
  }
  const TraceRec &at_(int k) const { return this->r[(this->head + N - this->n + k) % N]; }  // k = 0 is the oldest
  // Once per accepted frame (the same poll again is not a new frame).
  void sample(uint64_t now, const Inputs &in) {
    if (this->frozen) return;
    uint32_t m = (uint32_t) now;
    if (this->n && this->at_(this->n - 1).ms == m && !(this->at_(this->n - 1).flags & TR_GAP)) return;
    uint8_t f = 0;
    if (in.streak > 0) f |= TR_TRUSTED;
    if (in.temp_valid && in.temp_ms != 0 && now - in.temp_ms <= TEMP_FRESH_MS) f |= TR_TEMP;
    this->push_(TraceRec{m, in.v, in.i, in.w, in.t, f});
  }
  // frame_ms: the last accepted frame (0 = none); the gap record only when frames are missing, not for a meter fault
  // of a stale temperature or a frozen meter.
  void freeze(uint64_t now, uint32_t trip_seq, uint8_t trip_bits, uint64_t frame_ms) {
    if (this->frozen) return;
    if ((trip_bits & F_METER) && (frame_ms == 0 || now - frame_ms > METER_FAULT_MS)) {
      this->push_(TraceRec{(uint32_t) now, NAN, NAN, NAN, NAN, TR_GAP});
    }
    this->at_ms = (uint32_t) now;
    this->seq = trip_seq;
    this->bits = trip_bits;
    this->frozen = true;
  }
  void reset() { *this = TripTrace{}; }
  // JSON into b (at most cap bytes with the terminator); the length, or 0 when it did not fit. dt_ms counts back from
  // the trip (frozen) or from now.
  size_t json(uint64_t now, char *b, size_t cap) const {
    char names[64];
    fault_names(this->bits, names, sizeof(names));
    uint32_t ref = this->frozen ? this->at_ms : (uint32_t) now;
    size_t len = 0;
    auto put = [&](const char *fmt, auto... a) {
      if (len >= cap) return;
      int w = snprintf(b + len, cap - len, fmt, a...);
      len = (w < 0 || (size_t) w >= cap - len) ? cap : len + (size_t) w;
    };
    auto num = [](char *o, size_t m, float x, const char *fmt) {
      if (std::isfinite(x)) {
        snprintf(o, m, fmt, (double) x);
      } else {
        snprintf(o, m, "null");
      }
    };
    if (this->frozen) {
      put("{\"frozen\":true,\"decision\":%u,\"trip\":\"%s\",\"records\":[", (unsigned) this->seq, names);
    } else {
      put("{\"frozen\":false,\"records\":[");
    }
    for (int k = 0; k < this->n; k++) {
      const TraceRec &x = this->at_(k);
      char v[16], i[16], w[16], t[16];
      num(v, sizeof(v), x.v, "%.1f");
      num(i, sizeof(i), x.i, "%.3f");
      num(w, sizeof(w), x.w, "%.1f");
      num(t, sizeof(t), x.t, "%.1f");
      put("%s{\"dt_ms\":%ld,\"v\":%s,\"a\":%s,\"w\":%s,\"t\":%s,\"trusted\":%s,\"temp_ok\":%s,\"gap\":%s}", k ? "," : "",
          (long) (int32_t) (x.ms - ref), v, i, w, t, (x.flags & TR_TRUSTED) ? "true" : "false",
          (x.flags & TR_TEMP) ? "true" : "false", (x.flags & TR_GAP) ? "true" : "false");
    }
    put("]}");
    return len >= cap ? 0 : len;
  }
};
static_assert(sizeof(TripTrace) <= 512, "trip trace: at most 512 B of RAM");
constexpr size_t TRIP_TRACE_JSON_MAX = 2048;
// A protection trip with its readings: the controller opens the relay first, then the readings are frozen with the
// trip's decision number (frame_ms: the last accepted meter frame, for the gap record).
inline bool trip_traced(Controller &c, TripTrace &tr, uint8_t bits, float v, float i, float w, float t, int64_t epoch,
                        bool recovery_enabled, uint64_t now, const Ctx &ctx, Io &io, uint64_t frame_ms) {
  bool tripped = c.trip(bits, v, i, w, t, epoch, recovery_enabled, now, ctx, io);
  if (tripped) tr.freeze(now, c.last.seq, bits, frame_ms);
  return tripped;
}

// "last_run" of /state.json: one fixed object, null before the first completed run of this boot.
inline int receipt_json(const RunReceipt &r, char *b, size_t n) {
  if (!r.have) return snprintf(b, n, "\"last_run\":null,");
  const auto &l = r.last;
  return snprintf(b, n,
                  "\"last_run\":{\"elapsed_s\":%u,\"kwh\":%.3f,\"cost_eur\":%.3f,\"unpriced_kwh\":%.3f,"
                  "\"cost_partial\":%s,\"partial\":%s,\"end\":\"%s\",\"decision\":%u},",
                  (unsigned) l.elapsed_s, (double) l.pulses / PULSES_PER_KWH, l.cost, (double) l.unpriced / PULSES_PER_KWH,
                  l.unpriced ? "true" : "false", l.partial ? "true" : "false", source_name(l.end), (unsigned) l.decision);
}

// "current_run" of /state.json: the run in progress, from the same snapshots at its start as last_run (energy and cost
// up to the newest meter reading; past energy is never priced at the current price), null with no run or after a
// counter step back.
inline int current_run_json(const RunReceipt &r, const Accounting &a, uint64_t now, char *b, size_t n) {
  if (!r.running || now < r.t0 || a.c.pulses < r.p0 || a.x.unpriced < r.u0 || !std::isfinite(a.c.cost - r.c0)) {
    return snprintf(b, n, "\"current_run\":null,");
  }
  uint64_t u = a.x.unpriced - r.u0;
  return snprintf(b, n,
                  "\"current_run\":{\"elapsed_s\":%u,\"kwh\":%.3f,\"cost_eur\":%.3f,\"unpriced_kwh\":%.3f,"
                  "\"cost_partial\":%s,\"partial\":%s},",
                  (unsigned) ((now - r.t0) / 1000), (double) (a.c.pulses - r.p0) / PULSES_PER_KWH, a.c.cost - r.c0,
                  (double) u / PULSES_PER_KWH, u ? "true" : "false", r.start_partial ? "true" : "false");
}

// Old globals of the energy, cost and runtime totals.
struct OldTotals {
  float energy_saved;      // kWh lifetime
  float energy_month_start;
  int energy_month_key;
  double cost_saved;
  double cost_day_start;
  int cost_day_key;
  double cost_month_start;
  int cost_month_key;
  float runtime_saved;     // s
};

// One-time migration. The energy month baseline is kept when its key is set; otherwise the month starts at the
// migrated total (explicit first use, no lifetime total shown as this month). Today starts at migration.
inline Checkpoint migrate_totals(const OldTotals &o) {
  Checkpoint c = Accounting::blank();
  c.flags = 1;
  double e = std::isfinite(o.energy_saved) && o.energy_saved > 0.0f ? (double) o.energy_saved : 0.0;
  c.pulses = (uint64_t) std::llround(e * PULSES_PER_KWH);
  c.cost = std::isfinite(o.cost_saved) && o.cost_saved > 0.0 ? o.cost_saved : 0.0;
  if (o.energy_month_key > 0 && std::isfinite(o.energy_month_start) && o.energy_month_start >= 0.0f &&
      (double) o.energy_month_start <= e) {
    c.month_key = o.energy_month_key;
    c.month_start = (uint64_t) std::llround((double) o.energy_month_start * PULSES_PER_KWH);
    if (o.cost_month_key == o.energy_month_key && std::isfinite(o.cost_month_start) && o.cost_month_start <= c.cost) {
      c.cost_month_start = o.cost_month_start;
    } else {
      c.cost_month_start = c.cost;
    }
  }
  if (o.cost_day_key > 0) {
    // Old daily cost only: today's energy starts at migration, so today's cost does too.
    c.day_key = o.cost_day_key;
    c.day_start = c.pulses;
    c.cost_day_start = c.cost;
  }
  c.runtime_s = std::isfinite(o.runtime_saved) && o.runtime_saved > 0.0f ? (uint64_t) o.runtime_saved : 0;
  return c;
}

// Power quality per frame: apparent power and power factor (empty below 5 VA).
inline float apparent_power(float v, float i) { return std::isfinite(v) && std::isfinite(i) ? v * i : NAN; }
// Signed W / VA of one frame: a negative value shows a reversed sign; empty below 5 VA and for a ratio above
// 1.05, which no real load gives (meter or frame mismatch).
inline float power_factor(float w, float va) {
  if (!std::isfinite(w) || !std::isfinite(va) || va < 5.0f) return NAN;
  float pf = w / va;
  if (std::fabs(pf) > 1.05f) return NAN;
  return pf > 1.0f ? 1.0f : (pf < -1.0f ? -1.0f : pf);
}

// Tariff zone (two-tariff meter): night by date, not by DST. 1 Nov - 31 Mar 22:00-06:00, 1 Apr - 31 Oct
// 23:00-07:00 local time.
inline bool night_tariff(int month, int hour) {
  bool winter = month >= 11 || month <= 3;
  return winter ? (hour >= 22 || hour < 6) : (hour >= 23 || hour < 7);
}

// ---------------------------------------------------------------------------------------------------------------
// A: local history. Hour buckets keyed by the UTC hour (epoch / 3600), day buckets by the local date (days since
// 1970-01-01), month buckets by the local month (year * 12 + month - 1). A bucket the plug did not run through is
// missing (not zero); the first bucket after a boot and a bucket during which the clock went back are partial.
// B_CAL: the calibration or a baseline setting changed during the bucket: a new measurement segment.
enum : uint32_t { B_MISSING = 1, B_PARTIAL = 2, B_CAL = 4 };

struct Bucket {
  uint32_t key;  // 0 = empty
  float kwh;
  float eur;
  uint32_t flags;
};

// Saved form of one closed bucket in its own slot (key % N): the bucket and a check over it.
struct SlotRec {
  Bucket b;
  uint32_t check;
};
inline uint32_t fnv32(const void *p, size_t n, uint32_t h = 2166136261u) {
  const uint8_t *d = static_cast<const uint8_t *>(p);
  for (size_t k = 0; k < n; k++) {
    h ^= d[k];
    h *= 16777619u;
  }
  return h;
}
inline SlotRec seal(const Bucket &b) { return SlotRec{b, fnv32(&b, sizeof(b)) ^ 0x48495354u}; }
inline bool slot_ok(const SlotRec &r, uint32_t slot, uint32_t n) {
  return r.b.key != 0 && r.b.key % n == slot && r.check == (fnv32(&r.b, sizeof(r.b)) ^ 0x48495354u) &&
         std::isfinite(r.b.kwh) && std::isfinite(r.b.eur);
}

template<int N> struct Series {
  Bucket b[N]{};  // oldest first; b[N - 1] is the open bucket
  // The open bucket is summed in double and copied to its float fields on each add (a month of 10 s additions
  // in float drifted by about 2 kWh). The sums restart from the floats when the open bucket changed otherwise.
  uint32_t acc_key{0};
  double acc_kwh{0}, acc_eur{0};

  // Moves the open bucket to `key`. Returns true when the previous open bucket was closed (copied to `closed`).
  // Skipped keys become missing buckets. A key before the open one (clock stepped back) keeps the open bucket and
  // marks it partial.
  bool advance(uint32_t key, Bucket &closed) {
    Bucket &cur = this->b[N - 1];
    if (cur.key == key) return false;
    if (cur.key != 0 && key < cur.key) {
      cur.flags |= B_PARTIAL;
      return false;
    }
    bool had = cur.key != 0;
    closed = cur;
    uint32_t k = had ? key - cur.key : (uint32_t) N;
    if (k < (uint32_t) N) {
      memmove(this->b, this->b + k, (N - k) * sizeof(Bucket));
    } else {
      k = N;
    }
    for (int i = N - (int) k; i < N; i++) {
      uint32_t kk = key - (uint32_t) (N - 1 - i);
      this->b[i] = Bucket{kk > key ? 0u : kk, 0.0f, 0.0f, B_MISSING};
    }
    this->b[N - 1].flags = 0;
    return had;
  }
  // Real data in a bucket that was missing makes it partial, no longer missing.
  void add(double kwh, double eur) {
    Bucket &o = this->b[N - 1];
    if (this->acc_key != o.key || (float) this->acc_kwh != o.kwh || (float) this->acc_eur != o.eur) {
      this->acc_key = o.key;
      this->acc_kwh = o.kwh;
      this->acc_eur = o.eur;
    }
    this->acc_kwh += kwh;
    this->acc_eur += eur;
    o.kwh = (float) this->acc_kwh;
    o.eur = (float) this->acc_eur;
    if (o.flags & B_MISSING) o.flags = (o.flags & ~B_MISSING) | B_PARTIAL;
  }
  // Rebuild from saved slots (any order) and the open bucket of the last checkpoint: the newest key sets the end.
  // A sealed record wins over the open one with the same key.
  // Returns true when the newest bucket is the saved open one (it continues, partial), false when it is a sealed
  // slot (complete, never reopened as partial) or there is none.
  bool rebuild(const Bucket *closed, int n_closed, const Bucket &open) {
    uint32_t newest = open.key;
    for (int k = 0; k < n_closed; k++) newest = closed[k].key > newest ? closed[k].key : newest;
    if (newest == 0) return false;
    for (int i = 0; i < N; i++) {
      uint32_t key = newest - (uint32_t) (N - 1 - i);
      this->b[i] = Bucket{key > newest ? 0u : key, 0.0f, 0.0f, B_MISSING};
      for (int k = 0; k < n_closed; k++) {
        if (closed[k].key == key) this->b[i] = closed[k];
      }
    }
    Bucket &last = this->b[N - 1];
    if (open.key == newest && last.flags == B_MISSING && open.key != 0) {
      last = open;
      return true;
    }
    return false;
  }
  int missing() const {
    int m = 0;
    for (const auto &x : this->b) m += (x.key != 0 && (x.flags & B_MISSING)) ? 1 : 0;
    return m;
  }
};

// 1 h of power in RAM: 360 bins of 10 s, mean signed watts per bin as deciwatts in 16 bits, the number of
// samples and flags. Bins without a sample are missing; a mean beyond the 16-bit range is clipped for the chart and
// flagged (never used for control). Since boot only.
enum : uint8_t { PB_MISSING = 1, PB_CLIPPED = 2 };
struct PowerBin {
  int16_t dw;
  uint8_t n;
  uint8_t flags;
};
struct PowerRing {
  static constexpr int N = 360;
  static constexpr uint64_t BIN_MS = 10000;
  PowerBin bins[N]{};
  int head{0};       // next bin to write
  int count{0};
  uint64_t cur{0};   // index of the open bin (ms / BIN_MS)
  bool open{false};
  double sum{0};
  uint32_t n{0};

  void push_(PowerBin pb) {
    this->bins[this->head] = pb;
    this->head = (this->head + 1) % N;
    if (this->count < N) this->count++;
  }
  void close_() {
    PowerBin pb{0, 0, PB_MISSING};
    if (this->n > 0) {
      double m = this->sum / this->n * 10.0;
      uint8_t f = 0;
      if (m > 32767.0) {
        m = 32767.0;
        f = PB_CLIPPED;
      } else if (m < -32767.0) {
        m = -32767.0;
        f = PB_CLIPPED;
      }
      pb = PowerBin{(int16_t) std::lround(m), (uint8_t) (this->n > 255 ? 255 : this->n), f};
    }
    this->push_(pb);
    this->sum = 0;
    this->n = 0;
  }
  // Moves to the bin of `now`, closing the open bin and adding missing bins for the time without frames.
  void to_(uint64_t now) {
    uint64_t bin = now / BIN_MS;
    if (!this->open) {
      this->open = true;
      this->cur = bin;
      return;
    }
    if (bin <= this->cur) return;
    this->close_();
    uint64_t gap = bin - this->cur - 1;
    if (gap > (uint64_t) N) gap = N;
    for (uint64_t k = 0; k < gap; k++) this->push_(PowerBin{0, 0, PB_MISSING});
    this->cur = bin;
  }
  void frame(float w, uint64_t now) {
    this->to_(now);
    if (!std::isfinite(w)) return;
    this->sum += w;
    this->n++;
  }
  void tick(uint64_t now) { this->to_(now); }
  // Bin k of the closed bins, oldest first (k < count).
  const PowerBin &at(int k) const { return this->bins[(this->head + N - this->count + k) % N]; }
};

// The last 4 sustained load steps (RAM only, since boot; shown in the power history): a power change of at least
// STEP_W from the last accepted plateau (the baseline) in two frames in a row, both on the same side of it. The step
// keeps the time of its first frame and goes to the level of the second, which becomes the baseline; for
// STEP_QUIET_MS after it no new step starts. Watts are rounded and bounded to 16 bits before they are compared. An
// untrusted or non-finite frame, a frame gap above FRAME_GAP_MS, a relay edge and a calibration change re-seed the
// baseline from the next frame, so no step spans them; after a relay edge the first trusted frame does not become the
// baseline. Observation only: no alert, no flash write, no control input.
constexpr int STEP_W = 25;
constexpr uint64_t STEP_QUIET_MS = 10000;
// A meter frame integrates over its poll (2 s), so the first one after a relay edge covers time before the edge and
// can show a partial level, whatever its time after the edge (poll jitter or a gap does not make it whole); the
// first trusted frame after the edge is skipped, the next one seeds. Only a relay edge skips a frame: an untrusted
// frame, a gap or a calibration change does not switch the load at that moment (the gains act on every frame
// published after a change), so the next frame is a whole reading.
struct LoadStep {
  uint64_t ms;  // first frame of the step, ms since boot
  int16_t from_w, to_w;
  uint32_t seq;  // 1, 2, ... since boot
};
inline int16_t step_watts(float w) {
  if (w >= 32767.0f) return 32767;
  if (w <= -32768.0f) return -32768;
  return (int16_t) std::lround(w);
}
struct StepLog {
  static constexpr int N = 4;
  LoadStep ring[N]{};
  uint64_t last_ms{}, candidate_ms{}, quiet_until{};
  uint32_t seq{};
  int16_t baseline{}, first{};
  uint8_t head{}, count{};
  bool ready{}, pending{}, skip{};  // skip: the next trusted frame is the partial one after a relay edge
  // A relay edge or a calibration change at `ms`: a frame from that time or before it no longer counts.
  void reseed(uint64_t ms) {
    this->ready = this->pending = false;
    this->quiet_until = 0;
    if (ms > this->last_ms) this->last_ms = ms;
  }
  // A relay edge at `ms`: a re-seed whose plateau also skips the first trusted frame after it.
  void edge(uint64_t ms) {
    this->reseed(ms);
    this->skip = true;
  }
  // One meter frame; true when it accepts a step. The same poll fed again is not a second frame.
  bool feed(uint64_t ms, float w, bool trusted) {
    if (ms <= this->last_ms) return false;
    bool gap = ms - this->last_ms > FRAME_GAP_MS;
    this->last_ms = ms;
    if (!trusted || !std::isfinite(w)) {
      this->reseed(ms);
      return false;
    }
    int16_t x = step_watts(w);
    if (!this->ready || gap) {
      this->reseed(ms);
      if (this->skip) {
        this->skip = false;
        return false;
      }
      this->baseline = x;
      this->ready = true;
      return false;
    }
    if (ms < this->quiet_until) return false;
    int d = (int) x - (int) this->baseline;
    if (d < STEP_W && d > -STEP_W) {
      this->pending = false;
      return false;
    }
    if (!this->pending || (d > 0) != (this->first > this->baseline)) {
      this->pending = true;  // the first frame beyond, or beyond on the other side: a new candidate
      this->candidate_ms = ms;
      this->first = x;
      return false;
    }
    this->ring[this->head] = LoadStep{this->candidate_ms, this->baseline, x, ++this->seq};
    this->head = (uint8_t) ((this->head + 1) % N);
    if (this->count < N) this->count++;
    this->baseline = x;
    this->pending = false;
    this->quiet_until = ms + STEP_QUIET_MS;
    return true;
  }
  // Step k, oldest first (k < count).
  const LoadStep &at(int k) const { return this->ring[(this->head + N - this->count + k) % N]; }
};

// Energy of the last 3 completed minutes (RAM only, since boot; shown in the power history). Fed with the pulse delta
// of every energy acquisition, the one the accounting adds (after the calibration scale), and the same timestamp;
// each delta goes whole to the UTC minute of its acquisition, so the delta across a minute boundary (normally one
// 2 s frame) is not split: the attribution at the boundary is approximate. Keys are UTC minutes (epoch / 60), so the
// autumn DST fold repeats none. One open minute and up to 3 closed ones; an acquisition in a later minute closes the
// open one, and closed minutes more than 3 before the new open one are dropped. A minute without an acquisition is
// absent, never zero; one with acquisitions and no pulses is 0. Partial: the first minute after a boot or a clear; a
// minute with an undated delta (no valid time: skipped here, like the unpriced energy of the accounting), and the
// next minute when the undated delta was the last one before it opened; a minute with an acquisition gap above
// FRAME_GAP_MS or a forward clock step in it, and when the gap or step crosses minutes, the minute left and the one
// entered. A step back of the clock (the minute goes back, the clock moved more than MINUTE_STEP_S less than the
// monotonic time, or `back`: the clock state of the schedules is "stepped back", which leaves the accounting's delta
// undated) and a calibration change clear the log. The last clear that dropped minutes is kept with its reason and
// exactly the minutes it dropped (the ones with entries: the open one, also for a step back the one before the step,
// and the closed ones up to 3 before it), so a minute of a meter gap, one before the boot or one the clock steps back
// to is not among them. Observation only: no replay into the totals, no flash write.
constexpr int64_t MINUTE_STEP_S = 2;  // tolerance of the 1 s timestamp against the monotonic time
struct Minute {
  int64_t utc_minute;  // epoch / 60
  uint32_t pulses;
  bool partial;
};
// The accounting's pulse to energy conversion (Accounting::kwh_total), in Wh.
inline double minute_wh(uint32_t pulses) { return (double) pulses / PULSES_PER_KWH * 1000.0; }
enum class MinuteClear : uint8_t { NONE, CALIBRATION, CLOCK };
struct MinuteLog {
  static constexpr int N = 3;  // closed minutes kept; ring[head] is the open one
  Minute ring[N + 1]{};
  uint64_t last_ms{};    // last dated acquisition, ms since boot
  int64_t last_epoch{};  // and its timestamp
  int64_t clear_minute{};  // the last clear that dropped minutes: the newest one it dropped (the open one)
  MinuteClear clear_why{};  // and its reason (NONE: none since boot)
  uint8_t clear_mask{};     // the dropped minutes back from clear_minute: bit k is k minutes before (bit 0 always)
  uint8_t head{}, count{};
  bool open{}, undated{};  // undated: a delta without a valid time since the last dated one
  // A clear of an empty log drops nothing and keeps the record of the last one.
  void clear(MinuteClear why) {
    if (this->open) {
      int64_t m = this->ring[this->head].utc_minute;
      uint8_t mask = 1;
      for (int k = 0; k < this->count; k++) {
        int64_t back = m - this->at(k).utc_minute;  // 1 .. N: older closed minutes are dropped when one opens
        if (back >= 1 && back <= N) mask |= (uint8_t) (1u << back);
      }
      this->clear_minute = m;
      this->clear_mask = mask;
      this->clear_why = why;
    }
    this->count = 0;
    this->open = this->undated = false;
  }
  void start_(int64_t m, bool partial) {
    this->ring[this->head] = Minute{m, 0, partial};
    this->open = true;
  }
  void feed(uint64_t ms, int64_t epoch, bool dated, bool back, uint32_t d) {
    if (back) this->clear(MinuteClear::CLOCK);
    if (!dated) {
      if (this->open) this->ring[this->head].partial = true;
      this->undated = true;
      return;
    }
    int64_t m = epoch >= 0 ? epoch / 60 : -((59 - epoch) / 60);
    int64_t de = epoch - this->last_epoch, dm = (int64_t) ((ms - this->last_ms) / 1000);
    Minute &o = this->ring[this->head];
    if (this->open && (m < o.utc_minute || de < dm - MINUTE_STEP_S)) this->clear(MinuteClear::CLOCK);
    if (!this->open) {
      this->start_(m, true);
    } else {
      bool suspect = ms - this->last_ms > FRAME_GAP_MS || de > dm + MINUTE_STEP_S;
      if (suspect) o.partial = true;
      if (m != o.utc_minute) {
        this->head = (uint8_t) ((this->head + 1) % (N + 1));
        if (this->count < N) this->count++;
        while (this->count > 0 && this->at(this->count - 1).utc_minute < m - N) this->count--;
        this->start_(m, suspect || this->undated);
      }
    }
    this->ring[this->head].pulses += d;
    this->undated = false;
    this->last_ms = ms;
    this->last_epoch = epoch;
  }
  // Closed minute k, newest first (k < count).
  const Minute &at(int k) const { return this->ring[(this->head + N - k) % (N + 1)]; }
};

// ---------------------------------------------------------------------------------------------------------------
// Schedules. Local time comes through an injected converter (device: ESPTime, host: libc with TZ set).
struct LocalTime {
  int year, month, day, hour, minute, wday;  // wday 0 = Sunday
};
using ToLocal = bool (*)(int64_t epoch, LocalTime &out, void *ctx);

struct Clock {
  ToLocal fn;
  void *ctx;
  bool local(int64_t e, LocalTime &lt) const { return this->fn(e, lt, this->ctx); }
};

inline int64_t lt_naive(const LocalTime &t) {
  return days_from_civil(t.year, t.month, t.day) * 86400 + t.hour * 3600 + t.minute * 60;
}

// Local date + time to epoch. A repeated time gives its first occurrence. A time in the missing hour gives false,
// or with gap_forward the first valid minute after it.
inline bool resolve_local(const Clock &ck, int y, int m, int d, int hh, int mm, bool gap_forward, int64_t &out) {
  int64_t naive = days_from_civil(y, m, d) * 86400 + hh * 3600 + mm * 60;
  int64_t cand[2];
  for (int k = 0; k < 2; k++) {
    int64_t probe = naive + (k == 0 ? -43200 : 43200);
    LocalTime lt;
    if (!ck.local(probe, lt)) return false;
    cand[k] = naive - (lt_naive(lt) - probe);  // probe is on a whole minute, so is the offset
  }
  bool found = false;
  int64_t best = 0;
  for (int k = 0; k < 2; k++) {
    LocalTime lt;
    if (!ck.local(cand[k], lt)) return false;
    if (lt_naive(lt) == naive && (!found || cand[k] < best)) {
      best = cand[k];
      found = true;
    }
  }
  if (found) {
    out = best;
    return true;
  }
  if (!gap_forward) return false;
  int64_t t = cand[0] < cand[1] ? cand[0] : cand[1];
  for (int s = 0; s < 240; s++, t += 60) {
    LocalTime lt;
    if (!ck.local(t, lt)) return false;
    if (lt_naive(lt) >= naive) {
      out = t;
      return true;
    }
  }
  return false;
}

struct DailySlot {
  bool enabled;
  int on_min, off_min;  // minute of the day
  int days;             // 0 every day, 1 Mon-Fri, 2 Sat-Sun
};

struct Event {
  int64_t epoch;
  uint8_t slot;
  bool on;
};

inline bool day_allowed(int days, int wday) {
  bool weekend = wday == 0 || wday == 6;
  return days == 0 || (days == 1 && !weekend) || (days == 2 && weekend);
}

// Events of a daily slot for the start days today - back .. today + fwd. A slot's ON belongs to its start day (which
// must be a chosen day); its OFF is the next off time after that ON, whatever weekday that is. An ON in the missing
// hour is skipped; an OFF there runs at the first valid minute.
inline int daily_events(const Clock &ck, const DailySlot &s, uint8_t slot, int64_t now, int back, int fwd, Event *out,
                        int max) {
  if (!s.enabled || s.on_min == s.off_min) return 0;
  LocalTime today;
  if (!ck.local(now, today)) return 0;
  int64_t d0 = days_from_civil(today.year, today.month, today.day);
  int n = 0;
  for (int64_t dd = d0 - back; dd <= d0 + fwd; dd++) {
    int wday = (int) (((dd + 4) % 7 + 7) % 7);
    if (!day_allowed(s.days, wday)) continue;
    int y, m, d;
    civil_from_days(dd, y, m, d);
    int64_t e;
    if (n < max && resolve_local(ck, y, m, d, s.on_min / 60, s.on_min % 60, false, e)) out[n++] = {e, slot, true};
    int64_t od = s.off_min > s.on_min ? dd : dd + 1;
    civil_from_days(od, y, m, d);
    if (n < max && resolve_local(ck, y, m, d, s.off_min / 60, s.off_min % 60, true, e)) out[n++] = {e, slot, false};
  }
  return n;
}

enum class ClockState : uint8_t { NOT_SYNCED, SYNCED, STEPPED_BACK };

inline const char *clock_text(ClockState c) {
  switch (c) {
    case ClockState::NOT_SYNCED: return "not synced";
    case ClockState::SYNCED: return "synced";
    case ClockState::STEPPED_BACK: return "stepped back";
  }
  return "?";
}

struct Pick {
  bool any;
  Event ev;
};

// Effective minute of an event: ONs are rounded up and OFFs down to the minute, so a sunset ON at 18:04:59
// runs at 18:05 and a sunrise OFF at 06:59:59 at 06:59. The civil times of the daily slots are whole minutes already.
// Preview and execution use the same minutes; a tie in one minute goes to OFF.
inline int64_t ev_min(const Event &e) { return e.on ? (e.epoch + 59) / 60 : e.epoch / 60; }
inline bool ev_before(const Event &a, const Event &b) {
  int64_t ma = ev_min(a), mb = ev_min(b);
  return ma < mb || (ma == mb && !a.on && b.on);
}

// Of the events after the high-water minute and up to now, the latest; a tie goes to OFF. With off_only, the latest OFF.
inline Pick latest_due(const Event *ev, int n, int64_t hw_min, int64_t now_min, bool off_only = false) {
  Pick p{false, {0, 0, false}};
  for (int k = 0; k < n; k++) {
    int64_t m = ev_min(ev[k]);
    if (m <= hw_min || m > now_min || (off_only && ev[k].on)) continue;
    int64_t pm = ev_min(p.ev);
    if (!p.any || m > pm || (m == pm && !ev[k].on && p.ev.on)) {
      p.any = true;
      p.ev = ev[k];
    }
  }
  return p;
}

// The next event after now; with skip, the next one after the whole minute of skip (the event that wins a minute is
// the only one shown for it).
inline Pick next_event_after(const Event *ev, int n, int64_t now, const Pick *skip) {
  Pick p{false, {0, 0, false}};
  int64_t floor_min = now / 60;
  if (skip != nullptr && skip->any && ev_min(skip->ev) > floor_min) floor_min = ev_min(skip->ev);
  for (int k = 0; k < n; k++) {
    if (ev_min(ev[k]) <= floor_min) continue;
    if (!p.any || ev_before(ev[k], p.ev)) {
      p.any = true;
      p.ev = ev[k];
    }
  }
  return p;
}

inline Pick next_event(const Event *ev, int n, int64_t now) { return next_event_after(ev, n, now, nullptr); }

// One arbiter for all slots. Event identity = (effective minute, direction, slot); one saved high-water minute: only
// events after it and up to now are due. The high-water minute is saved when it consumed an event, at first use and
// when the settings change (so a change acts on nothing at once; the boot gives the set the scheduler had adopted
// from the saved record, so a set applied before the first valid time, also before a restart, is a change then). On
// the first valid time of a boot, on a resume
// after the clock was not valid or stepped back, and after a forward step of more than 5 minutes, missed ONs are
// skipped (no catch-up) and only a missed OFF is carried out.
constexpr int64_t SCHED_JUMP_MIN = 5;
struct Scheduler {
  int64_t hw_min{0};
  bool hw_dirty{false};
  uint32_t cfg{0};
  bool cfg_known{false};
  bool synced{false};
  int64_t last_min{0};
  ClockState clock{ClockState::NOT_SYNCED};
  // The cause of the resume of the last valid step (the log of a SKIPPED): the first valid time of the boot, the clock
  // back after it was not valid or stepped back, or a forward step of more than SCHED_JUMP_MIN.
  enum Resume : uint8_t { NO_RESUME, BOOT, CLOCK_BACK, JUMP };
  Resume resume_cause{NO_RESUME};

  enum Result : uint8_t { NONE, ACT, SKIPPED };

  Result step(const Event *ev, int n, int64_t now, bool valid, uint32_t cfg_hash, bool user_acted, Pick &pick) {
    pick.any = false;
    if (!valid) {
      this->clock = ClockState::NOT_SYNCED;
      return NONE;
    }
    int64_t now_min = now / 60;
    if (this->hw_min > 0 && now_min < this->hw_min) {
      this->clock = ClockState::STEPPED_BACK;
      return NONE;
    }
    this->resume_cause = !this->synced                          ? BOOT
                         : this->clock != ClockState::SYNCED      ? CLOCK_BACK
                         : (this->last_min > 0 && now_min - this->last_min > SCHED_JUMP_MIN) ? JUMP
                                                                  : NO_RESUME;
    bool resume = this->resume_cause != NO_RESUME;
    this->clock = ClockState::SYNCED;
    this->synced = true;
    this->last_min = now_min;
    if (!this->cfg_known) {
      this->cfg_known = true;
      this->cfg = cfg_hash;
    } else if (this->cfg != cfg_hash) {
      this->cfg = cfg_hash;
      this->hw_min = now_min;
      this->hw_dirty = true;
      return NONE;
    }
    if (this->hw_min == 0) {
      this->hw_min = now_min;
      this->hw_dirty = true;
      return NONE;
    }
    pick = latest_due(ev, n, this->hw_min, now_min);
    // On a resume the missed ONs are skipped, so the latest missed OFF of the window still acts.
    if (resume && !user_acted && pick.any && pick.ev.on) {
      Pick stop = latest_due(ev, n, this->hw_min, now_min, true);
      if (stop.any) pick = stop;
    }
    this->hw_min = now_min;
    if (!pick.any) return NONE;
    this->hw_dirty = true;
    if (resume && (pick.ev.on || user_acted)) return SKIPPED;  // a switch by hand in this boot also skips a missed OFF
    return ACT;
  }
};

// The OFF that ends a scheduled run: the earliest OFF event of any slot after the ON's minute. A scheduled ON
// without one is refused. Used to arm the monotonic stop.
inline bool run_end(const Event *ev, int n, const Event &on, int64_t &off_epoch) {
  int64_t on_m = ev_min(on);
  bool found = false;
  int64_t best = 0;
  for (int k = 0; k < n; k++) {
    if (ev[k].on || ev_min(ev[k]) <= on_m) continue;
    if (!found || ev_min(ev[k]) < best) {
      best = ev_min(ev[k]);
      found = true;
    }
  }
  if (found) off_epoch = best * 60;
  return found;
}

// Applied schedule settings: the entities are edited freely, the scheduler uses only the last applied and
// validated set ("Apply schedule"). Saved in its own record.
constexpr uint32_t SCHED_CFG_VERSION = 1;
struct SchedCfg {
  uint32_t version;
  uint8_t en1, days1, en2, days2;
  int16_t on1, off1, on2, off2;  // minute of the day
  uint8_t sunset, sunrise;
  int16_t sun_off;  // minutes
  uint32_t check;
};
inline uint32_t sched_cfg_check(const SchedCfg &c) { return fnv32(&c, offsetof(SchedCfg, check)) ^ 0x53434847u; }
inline bool sched_cfg_loaded_ok(const SchedCfg &c) {
  return c.version == SCHED_CFG_VERSION && c.check == sched_cfg_check(c);
}
// Validation: times inside the day, days 0..2, an enabled slot needs different on and off times, offset +-120.
inline bool sched_cfg_valid(const SchedCfg &c, const char **why) {
  auto bad_min = [](int m) { return m < 0 || m >= 1440; };
  if (bad_min(c.on1) || bad_min(c.off1) || bad_min(c.on2) || bad_min(c.off2) || c.days1 > 2 || c.days2 > 2 ||
      c.sun_off < -120 || c.sun_off > 120) {
    *why = "value out of range";
    return false;
  }
  if (c.en1 && c.on1 == c.off1) {
    *why = "schedule: on time equals off time";
    return false;
  }
  if (c.en2 && c.on2 == c.off2) {
    *why = "schedule 2: on time equals off time";
    return false;
  }
  if (c.sunset && !c.sunrise && !c.en1 && !c.en2) {  // Every scheduled ON needs an OFF that ends the run
    *why = "sunset ON needs an OFF (sunrise OFF or a schedule)";
    return false;
  }
  *why = "";
  return true;
}
inline uint32_t sched_cfg_hash(const SchedCfg &c) { return fnv32(&c, offsetof(SchedCfg, check)); }

constexpr uint32_t SCHED_VERSION = 1;
// cfg: the applied set the scheduler had adopted (its hash | 1); 0 in an older record, which did not say it.
struct SchedRecord {
  uint32_t version;
  uint32_t cfg;
  int64_t hw_min;
};
inline SchedRecord sched_record(const Scheduler &s) { return {SCHED_VERSION, s.cfg | 1u, s.hw_min}; }
// Boot: the scheduler takes the high-water minute and the set it had adopted, so an applied set in flash that differs
// from it (applied before the first valid time and a restart, a record write lost after the apply, a failed save of
// the set) is a change at the first valid time. An older record: the set in flash is adopted and the record rewritten.
inline void sched_restore(Scheduler &s, const SchedRecord &r, uint32_t applied_hash) {
  s.hw_min = r.hw_min;
  s.cfg_known = true;
  if (r.cfg == 0) {
    s.cfg = applied_hash;
    s.hw_dirty = true;
  } else {
    s.cfg = r.cfg == (applied_hash | 1u) ? applied_hash : r.cfg;
  }
}

// Migration: the high-water minute is the latest event the old slot globals had acted on (minute * 2 + direction).
inline int64_t migrate_hw(const int *old_last, int n) {
  int64_t hw = 0;
  for (int k = 0; k < n; k++) {
    if (old_last[k] > 0 && old_last[k] / 2 > hw) hw = old_last[k] / 2;
  }
  return hw;
}

inline uint32_t hash_mix(uint32_t h, int32_t v) {
  h ^= (uint32_t) v;
  h *= 16777619u;
  return h;
}

// Gotify answer: a delivery is confirmed only by a complete JSON object whose top-level "id" is a whole
// number; the answer is read in chunks as it arrives (no copy), at most 4096 bytes. A nested "id", an id that is
// not a number, an object cut short or anything after it does not confirm.
struct JsonIdScan {
  enum Phase : uint8_t { KEY_OR_END, KEY, COLON, VALUE, COMMA };
  uint32_t bytes{0};
  uint16_t depth{0};
  Phase phase{KEY_OR_END};
  bool in_str{false}, esc{false}, in_key{false}, in_tok{false};
  bool done{false}, bad{false};
  char key[3]{};
  uint8_t klen{0};
  bool key_long{false}, is_id{false}, id_ok{false}, id_found{false};
  uint64_t id{0};
  void end_tok_() {
    if (this->in_tok && this->is_id && this->id_ok) this->id_found = true;
    this->in_tok = false;
    this->phase = COMMA;
  }
  void feed(const char *d, size_t n) {
    for (size_t k = 0; k < n && !this->bad; k++) this->ch_(d[k]);
  }
  void ch_(char c) {
    if (++this->bytes > 4096) {
      this->bad = true;
      return;
    }
    bool ws = c == ' ' || c == '\t' || c == '\n' || c == '\r';
    if (this->done) {
      if (!ws) this->bad = true;
      return;
    }
    if (this->in_str) {
      if (this->esc) {
        this->esc = false;
        if (this->in_key) this->key_long = true;
      } else if (c == '\\') {
        this->esc = true;
      } else if (c == '"') {
        this->in_str = false;
        if (this->in_key) {
          this->in_key = false;
          this->phase = COLON;
        } else if (this->depth == 1) {
          this->phase = COMMA;
        }
      } else if (this->in_key) {
        if (this->klen < 2) {
          this->key[this->klen++] = c;
        } else {
          this->key_long = true;
        }
      }
      return;
    }
    if (this->depth == 0) {
      if (ws) return;
      if (c == '{') {
        this->depth = 1;
        this->phase = KEY_OR_END;
      } else {
        this->bad = true;
      }
      return;
    }
    if (this->depth > 1) {
      if (c == '"') {
        this->in_str = true;
      } else if (c == '{' || c == '[') {
        this->depth++;
      } else if (c == '}' || c == ']') {
        if (--this->depth == 1) this->phase = COMMA;
      }
      return;
    }
    if (this->in_tok) {
      bool tokc = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || c == '.' || c == '+' || c == '-' || c == 'E';
      if (tokc) {
        if (this->is_id) {
          if (c >= '0' && c <= '9' && this->id < 0xFFFFFFFFull) {
            this->id = this->id * 10 + (uint64_t) (c - '0');
          } else {
            this->id_ok = false;
          }
        }
        return;
      }
      this->end_tok_();
    }
    if (ws) return;
    switch (this->phase) {
      case KEY_OR_END:
      case KEY:
        if (c == '"') {
          this->in_str = this->in_key = true;
          this->klen = 0;
          this->key_long = false;
        } else if (c == '}' && this->phase == KEY_OR_END) {
          this->depth = 0;
          this->done = true;
        } else {
          this->bad = true;
        }
        break;
      case COLON:
        if (c != ':') {
          this->bad = true;
          break;
        }
        this->is_id = !this->key_long && this->klen == 2 && this->key[0] == 'i' && this->key[1] == 'd';
        this->phase = VALUE;
        break;
      case VALUE:
        if (c == '"') {
          this->in_str = true;
        } else if (c == '{' || c == '[') {
          this->depth = 2;
        } else if ((c >= '0' && c <= '9') || c == '-' || (c >= 'a' && c <= 'z')) {
          this->in_tok = true;
          this->id_ok = c >= '1' && c <= '9';
          this->id = (uint64_t) (c - '0');
        } else {
          this->bad = true;
        }
        break;
      case COMMA:
        if (c == ',') {
          this->phase = KEY;
        } else if (c == '}') {
          this->depth = 0;
          this->done = true;
        } else {
          this->bad = true;
        }
        break;
    }
  }
  bool confirmed() const { return this->done && !this->bad && this->id_found && this->id <= 0xFFFFFFFFull; }
};

// ---------------------------------------------------------------------------------------------------------------
// Alert queue: 8 entries in RAM, one in flight. Retry after 10 s, 60 s and 5 min on a timeout, 408, 429 or 5xx;
// other answers outside 2xx drop the entry. Paused while Wi-Fi is down. An alert with the same title as a queued one
// replaces it in place. When full, the oldest non-trip entry is evicted; trip alerts are evicted last.
struct AlertQueue {
  static constexpr int N = 8;
  struct Item {
    bool used;
    bool trip;
    bool click;
    uint8_t attempts;
    uint32_t seq;
    uint64_t next_ms;
    uint64_t at_ms;  // queued at (age of the oldest entry)
    int64_t epoch;  // event time, 0 = clock not valid
    char title[48];
    char msg[200];
  };
  Item q[N]{};
  int inflight{-1};
  uint32_t seq{0};
  uint32_t dropped{0};
  uint32_t sent{0};       // 2xx answers with a message id: delivery confirmed
  uint32_t uncertain{0};  // 2xx answers without a message id: accepted, delivery not confirmed (not in sent)
  uint32_t evicted{0};    // entries pushed out of a full queue (also in dropped)

  static uint32_t retry_ms(uint8_t attempts) {
    return attempts == 1 ? 10000u : (attempts == 2 ? 60000u : 300000u);
  }
  static bool retryable(int code) { return code < 0 || code == 408 || code == 429 || code >= 500; }

  int count() const {
    int c = 0;
    for (const auto &it : this->q) c += it.used ? 1 : 0;
    return c;
  }
  // Milliseconds since the oldest queued entry was queued (0 = queue empty).
  uint64_t oldest_age(uint64_t now) const {
    uint64_t age = 0;
    for (const auto &it : this->q) {
      if (it.used && now - it.at_ms > age) age = now - it.at_ms;
    }
    return age;
  }

  // A status alert with the title of a queued status alert replaces its text (the newer state wins, the entry keeps
  // its place, attempts and delay). A trip alert is never merged: each trip is its own entry with its own cause and
  // time.
  bool push(const char *title, const char *msg, bool click, bool trip, int64_t epoch, uint64_t now) {
    for (int k = 0; k < N && !trip; k++) {
      Item &it = this->q[k];
      if (it.used && !it.trip && k != this->inflight && strncmp(it.title, title, sizeof(it.title) - 1) == 0) {
        snprintf(it.msg, sizeof(it.msg), "%s", msg);
        it.epoch = epoch;
        it.click = it.click || click;
        return true;
      }
    }
    int slot = -1;
    for (int k = 0; k < N; k++) {
      if (!this->q[k].used) {
        slot = k;
        break;
      }
    }
    if (slot < 0) {
      for (int pass = 0; pass < 2 && slot < 0; pass++) {
        if (pass == 1 && !trip) break;
        uint32_t best = 0xFFFFFFFFu;
        for (int k = 0; k < N; k++) {
          const Item &it = this->q[k];
          if (k == this->inflight || (pass == 0 && it.trip)) continue;
          if (it.seq < best) {
            best = it.seq;
            slot = k;
          }
        }
      }
      if (slot < 0) {
        this->dropped++;
        return false;
      }
      this->dropped++;  // the evicted one
      this->evicted++;
    }
    Item &it = this->q[slot];
    it = Item{};
    it.used = true;
    it.trip = trip;
    it.click = click;
    it.seq = ++this->seq;
    it.next_ms = now;
    it.at_ms = now;
    it.epoch = epoch;
    snprintf(it.title, sizeof(it.title), "%s", title);
    snprintf(it.msg, sizeof(it.msg), "%s", msg);
    return true;
  }

  // The entry to send now (marked in flight), or -1.
  int next(uint64_t now, bool online) {
    if (this->inflight >= 0 || !online) return -1;
    int pick = -1;
    for (int k = 0; k < N; k++) {
      const Item &it = this->q[k];
      if (!it.used || it.next_ms > now) continue;
      if (pick < 0 || it.seq < this->q[pick].seq) pick = k;
    }
    this->inflight = pick;
    return pick;
  }

  // Result of the entry in flight: HTTP status, or -1 for no answer (timeout, connection error). retry_after_s: the
  // server's Retry-After in seconds (0 = none); a longer server delay is respected, up to 1 h. confirmed: a 2xx
  // answer carried the message id.
  void result(int code, uint64_t now, uint32_t retry_after_s = 0, bool confirmed = true) {
    if (this->inflight < 0) return;
    Item &it = this->q[this->inflight];
    this->inflight = -1;
    if (code >= 200 && code < 300) {  // an ambiguous 2xx is not retried (the message may exist)
      it.used = false;
      if (confirmed) {
        this->sent++;
      } else {
        this->uncertain++;
      }
      return;
    }
    if (retryable(code) && it.attempts < 3) {
      it.attempts++;
      uint64_t wait = retry_ms(it.attempts);
      uint64_t ra = (uint64_t) (retry_after_s > 3600 ? 3600 : retry_after_s) * 1000;
      it.next_ms = now + (ra > wait ? ra : wait);
      return;
    }
    it.used = false;
    this->dropped++;
  }
};

// Gotify priority of a queued alert: 8 for a cut-off or fault (the trip entries: overload,
// overheating, overvoltage, undervoltage, meter fault, load detected while off), 7 for a lost saved record ("relay
// record lost", "checkpoint parts differ"), 4 for every other alert. The title is the unit prefix plus the alert name,
// so the name is matched at its end.
inline int alert_priority(const char *title, bool trip) {
  if (trip) return 8;
  static const char *const STORAGE[] = {"relay record lost", "checkpoint parts differ", "calibration rejected"};
  size_t n = strlen(title);
  for (const char *s : STORAGE) {
    size_t m = strlen(s);
    if (n >= m && strcmp(title + n - m, s) == 0) return 7;
  }
  return 4;
}

// ---------------------------------------------------------------------------------------------------------------
// LED renderer: one function decides the LED. Priority: fault > identify > network status > night off > load
// colour.
struct LedIn {
  uint64_t now;
  bool identify;
  bool fault;  // cut-off active or trip latched
  bool relay_on;
  bool ap;     // fallback access point active
  bool lost;   // Wi-Fi not connected
  bool night;
  float w;
  float p_lim;
};

struct LedOut {
  bool on;
  float r, g, b, bri;
  bool same(const LedOut &o) const {
    if (this->on != o.on) return false;
    if (!this->on) return true;
    return std::fabs(this->r - o.r) < 0.02f && std::fabs(this->g - o.g) < 0.02f && std::fabs(this->b - o.b) < 0.02f &&
           std::fabs(this->bri - o.bri) < 0.02f;
  }
};

inline LedOut led_render(const LedIn &in) {
  const LedOut off{false, 0, 0, 0, 0};
  if (in.fault) {  // A fault is never hidden by Identify
    return (in.now % 2000) < 1000 ? LedOut{true, 1.0f, 0.0f, 0.0f, 0.5f} : off;
  }
  if (in.identify) {
    return (in.now % 500) < 250 ? LedOut{true, 1.0f, 0.0f, 1.0f, 1.0f} : off;
  }
  if (!in.relay_on && (in.ap || in.lost)) {
    if ((in.now % 2000) < (in.ap ? 1000u : 500u)) {
      return in.ap ? LedOut{true, 0.0f, 0.0f, 1.0f, 0.5f} : LedOut{true, 1.0f, 0.0f, 0.0f, 0.5f};
    }
    return off;
  }
  if (in.night) return off;
  if (!in.relay_on) return off;
  if (!(in.p_lim > 0.0f) || !std::isfinite(in.w)) return LedOut{true, 1.0f, 1.0f, 1.0f, 0.5f};
  float p = std::fabs(in.w) / in.p_lim;
  if (p > 1.0f) p = 1.0f;
  float r = (p <= 0.5f) ? p / 0.5f : 1.0f;
  float g = (p <= 0.5f) ? 1.0f : 1.0f - (p - 0.5f) / 0.5f;
  return LedOut{true, r, g, 0.0f, 0.5f};
}

// ===============================================================================================================
// One image for every unit, calibration, settings import, appliance health, learned expected load, the
// separate-modem network guard, the landing page nonce, the post-update self-check and the event counters.

// Night mode by minute of the day (time pickers).
inline bool night_window_min(bool enabled, bool valid, int minute, int start, int end) {
  if (!enabled || !valid || start == end) return false;
  return start < end ? (minute >= start && minute < end) : (minute >= start || minute < end);
}

// ---------------------------------------------------------------------------------------------------------------
// Unit identity. The node name is plugmg3-<last 3 MAC bytes in hex>; a unit that already ran an
// earlier image (its saved relay record exists) keeps the name plugmg3 and its fallback SSID. The choice is saved
// once in the unit record, so it never flips.
constexpr uint32_t UNIT_VERSION = 1;
struct UnitRecord {
  uint32_t version;
  uint8_t legacy;
  uint8_t pad[3];
  uint32_t check;
};
inline uint32_t unit_check(const UnitRecord &u) { return fnv32(&u, offsetof(UnitRecord, check)) ^ 0x554e4954u; }
inline bool unit_ok(const UnitRecord &u) { return u.version == UNIT_VERSION && u.check == unit_check(u); }
inline UnitRecord unit_make(bool legacy) {
  UnitRecord u{};
  u.version = UNIT_VERSION;
  u.legacy = legacy ? 1 : 0;
  u.check = unit_check(u);
  return u;
}
// loaded: the unit record loaded and checked; earlier_data: a saved record of an earlier image exists.
inline bool unit_legacy(bool loaded, const UnitRecord &u, bool earlier_data) {
  return loaded && unit_ok(u) ? u.legacy != 0 : earlier_data;
}
inline void unit_suffix(const uint8_t mac[6], char out[7]) { snprintf(out, 7, "%02x%02x%02x", mac[3], mac[4], mac[5]); }
inline void unit_name(bool legacy, const char *suffix, char *out, size_t n) {
  if (legacy) {
    snprintf(out, n, "plugmg3");
  } else {
    snprintf(out, n, "plugmg3-%s", suffix);
  }
}

// Per-unit credentials, set through typed API actions only (no generic setter). nullptr = accepted.
enum class Cred : uint8_t { WEB_USER, WEB_PASS, SSH_USER, SSH_PASS, SSH_KEYS, SSH_HOST_KEY, AP_PASS, GOTIFY_TOKEN };
constexpr size_t CRED_MAX[8] = {31, 63, 31, 63, 1535, 1535, 63, 127};  // Gotify tokens can be longer than 47
inline const char *cred_check(Cred c, const char *v, size_t len) {
  size_t mx = CRED_MAX[(int) c];
  if (len > mx) return "too long";
  for (size_t k = 0; k < len; k++) {
    unsigned char ch = (unsigned char) v[k];
    bool multi = c == Cred::SSH_KEYS || c == Cred::SSH_HOST_KEY;
    if (ch == 0 || (ch < 0x20 && !(multi && (ch == '\n' || ch == '\r'))) || ch == 0x7f) return "control character";
  }
  switch (c) {
    case Cred::WEB_USER:
      if (len < 1) return "empty";
      for (size_t k = 0; k < len; k++) {
        if (strchr("\"',\\: ", v[k]) != nullptr) return "quote, comma, colon, space or backslash";
      }
      return nullptr;
    case Cred::SSH_USER:
      if (len < 1) return "empty";
      for (size_t k = 0; k < len; k++) {
        char ch = v[k];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-')) return "not [a-z0-9_-]";
      }
      return nullptr;
    case Cred::WEB_PASS:
    case Cred::AP_PASS:
      return len < 8 ? "shorter than 8" : nullptr;
    case Cred::SSH_PASS:
      return (len > 0 && len < 8) ? "shorter than 8 (empty turns password login off)" : nullptr;
    case Cred::SSH_KEYS:
      return (len > 0 && strncmp(v, "ssh-", 4) != 0 && strncmp(v, "ecdsa-", 6) != 0) ? "not an OpenSSH public key" : nullptr;
    case Cred::SSH_HOST_KEY:
      return (len > 0 && strncmp(v, "-----BEGIN OPENSSH PRIVATE KEY-----", 35) != 0) ? "not an OpenSSH private key"
                                                                                       : nullptr;
    case Cred::GOTIFY_TOKEN:
      if (len < 1) return "empty";
      for (size_t k = 0; k < len; k++) {
        char ch = v[k];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '.' ||
              ch == '_' || ch == '-'))
          return "not [A-Za-z0-9._-]";
      }
      return nullptr;
  }
  return "unknown";
}
// A unit switches on only when it is commissioned: its own API key and web login exist.
inline bool commissioned(bool api_key, bool web_login) { return api_key && web_login; }

// Credential banks: the eight credentials as one set, so an apply that is cut by a power loss leaves either the old set
// or the new one. Two banks (blobs) and a small selector naming the bank in use; an apply writes the whole new set
// into the other bank, reads it back and switches the selector last; the old bank stays. Before the first apply the
// set is read from the per-key values of earlier images (the legacy keys, never written here).
// Bank: magic, version, count, 2 spare bytes, generation, check (FNV-1a of everything but the check field), then per
// credential its length (2 bytes, little endian; 0xFFFF = not set) and its bytes.
constexpr size_t CRED_COUNT = sizeof(CRED_MAX) / sizeof(CRED_MAX[0]);
constexpr uint32_t CRED_BANK_MAGIC = 0x4b4e4243u;  // "CBNK"
constexpr uint8_t CRED_BANK_VERSION = 1;
constexpr size_t CRED_BANK_HDR = 16;
constexpr size_t cred_bytes_max_() {
  size_t n = 0;
  for (size_t k = 0; k < CRED_COUNT; k++) n += 2 + CRED_MAX[k];
  return n;
}
constexpr size_t CRED_BANK_MAX = CRED_BANK_HDR + cred_bytes_max_();
constexpr uint16_t CRED_ABSENT = 0xFFFF;
struct CredView {
  const char *p[CRED_COUNT]{};
  uint16_t n[CRED_COUNT]{};
  bool has(Cred c) const { return this->p[(int) c] != nullptr; }
  // Copies a set value into out (terminated); false when it is not set, empty or does not fit.
  bool get(Cred c, char *out, size_t cap) const {
    int k = (int) c;
    out[0] = '\0';
    if (this->p[k] == nullptr || this->n[k] == 0 || this->n[k] >= cap) return false;
    memcpy(out, this->p[k], this->n[k]);
    out[this->n[k]] = '\0';
    return true;
  }
};
inline void put_u16_(uint8_t *b, uint16_t v) {
  b[0] = (uint8_t) v;
  b[1] = (uint8_t) (v >> 8);
}
inline void put_u32_(uint8_t *b, uint32_t v) {
  for (int k = 0; k < 4; k++) b[k] = (uint8_t) (v >> (8 * k));
}
inline uint32_t get_u32_(const uint8_t *b) {
  return (uint32_t) b[0] | (uint32_t) b[1] << 8 | (uint32_t) b[2] << 16 | (uint32_t) b[3] << 24;
}
inline uint32_t cred_bank_check(const uint8_t *b, size_t len) {
  return fnv32(b + CRED_BANK_HDR, len - CRED_BANK_HDR, fnv32(b, 12)) ^ 0x43424e4bu;
}
inline void cred_bank_begin(uint8_t *b, uint32_t gen) {
  put_u32_(b, CRED_BANK_MAGIC);
  b[4] = CRED_BANK_VERSION;
  b[5] = (uint8_t) CRED_COUNT;
  b[6] = b[7] = 0;
  put_u32_(b + 8, gen);
}
inline void cred_bank_finish(uint8_t *b, size_t len) { put_u32_(b + 12, cred_bank_check(b, len)); }
// A whole, valid bank of exactly len bytes: the view points into b.
inline bool cred_bank_parse(const uint8_t *b, size_t len, CredView &v, uint32_t &gen) {
  v = CredView{};
  if (len < CRED_BANK_HDR || len > CRED_BANK_MAX || get_u32_(b) != CRED_BANK_MAGIC || b[4] != CRED_BANK_VERSION ||
      b[5] != CRED_COUNT || get_u32_(b + 12) != cred_bank_check(b, len)) {
    return false;
  }
  size_t at = CRED_BANK_HDR;
  for (size_t k = 0; k < CRED_COUNT; k++) {
    if (len - at < 2) return false;
    uint16_t n = (uint16_t) (b[at] | b[at + 1] << 8);
    at += 2;
    if (n == CRED_ABSENT) continue;
    if (n > CRED_MAX[k] || len - at < n) return false;
    v.p[k] = reinterpret_cast<const char *>(b + at);
    v.n[k] = n;
    at += n;
  }
  if (at != len) {
    v = CredView{};
    return false;
  }
  gen = get_u32_(b + 8);
  return true;
}
// Selector: which bank is in use and its generation.
constexpr uint8_t CRED_SEL_VERSION = 1;
struct CredSel {
  uint8_t version;
  uint8_t bank;  // 0 or 1
  uint16_t spare;
  uint32_t gen;
  uint32_t check;
};
inline uint32_t cred_sel_check(const CredSel &s) { return fnv32(&s, offsetof(CredSel, check)) ^ 0x43534c31u; }
inline CredSel cred_sel_make(uint8_t bank, uint32_t gen) {
  CredSel s{CRED_SEL_VERSION, bank, 0, gen, 0};
  s.check = cred_sel_check(s);
  return s;
}
inline bool cred_sel_ok(const CredSel &s) {
  return s.version == CRED_SEL_VERSION && s.bank < 2 && s.spare == 0 && s.check == cred_sel_check(s);
}
// NVS entries a blob of `bytes` can take: index, the 32-byte data entries and one header per chunk, at most one chunk
// per page of the partition (total_entries / 126).
inline uint32_t nvs_blob_entries(uint32_t bytes, uint32_t total_entries) {
  uint32_t data = (bytes + 31) / 32, pages = total_entries / 126;
  if (pages < 1) pages = 1;
  return 1 + data + (data < pages ? (data ? data : 1) : pages);
}
// NVS entries a string of `bytes` (with its terminator) takes: one header and the 32-byte data entries.
inline uint32_t nvs_str_entries(uint32_t bytes) { return 1 + (bytes + 31) / 32; }

// ---------------------------------------------------------------------------------------------------------------
// Runtime calibration. One gain per signal (voltage, current, power; the energy pulses use the power gain)
// and a temperature offset, bounded; the BL0942 references of the YAML stay the nominal values (gain 1). An edit is
// accepted only with the relay off; each change starts a new energy segment (B_CAL) and
// never rescales the totals.
constexpr uint32_t CAL_VERSION = 1;
constexpr float CAL_GAIN_MIN = 0.90f, CAL_GAIN_MAX = 1.10f;
constexpr float CAL_TOFF_MIN = -10.0f, CAL_TOFF_MAX = 10.0f;
struct Cal {
  uint32_t version;
  float gv, gi, gp, toff;
  uint32_t rev;
  uint32_t check;
};
enum class CalField : uint8_t { V, I, P, T };
inline uint32_t cal_check(const Cal &c) { return fnv32(&c, offsetof(Cal, check)) ^ 0x43414c31u; }
inline Cal cal_default(uint32_t rev = 0) {
  Cal c{CAL_VERSION, 1.0f, 1.0f, 1.0f, 0.0f, rev, 0};
  c.check = cal_check(c);
  return c;
}
inline bool cal_in(float v, CalField f) {
  if (!std::isfinite(v)) return false;
  return f == CalField::T ? (v >= CAL_TOFF_MIN && v <= CAL_TOFF_MAX) : (v >= CAL_GAIN_MIN && v <= CAL_GAIN_MAX);
}
inline bool cal_ok(const Cal &c) {
  return c.version == CAL_VERSION && c.check == cal_check(c) && cal_in(c.gv, CalField::V) && cal_in(c.gi, CalField::I) &&
         cal_in(c.gp, CalField::P) && cal_in(c.toff, CalField::T);
}
inline bool cal_edit_allowed(bool relay_on) { return !relay_on; }
// Returns false (nothing changed) when out of range or equal.
inline bool cal_set(Cal &c, CalField f, float v) {
  if (!cal_in(v, f)) return false;
  float *p = f == CalField::V ? &c.gv : f == CalField::I ? &c.gi : f == CalField::P ? &c.gp : &c.toff;
  if (*p == v) return false;
  *p = v;
  c.rev++;
  c.check = cal_check(c);
  return true;
}
// Energy pulses scaled by the power gain; the fraction is carried, so no energy is lost or invented.
struct PulseScale {
  double rem{0};
  uint32_t scale(uint32_t d, float gain) {
    double x = (double) d * (double) gain + this->rem;
    if (x < 0) x = 0;
    double whole = std::floor(x);
    this->rem = x - whole;
    return (uint32_t) whole;
  }
};

// ---------------------------------------------------------------------------------------------------------------
// Settings import checks: typed values, ranges and steps. The allowlist itself is in the glue.
inline bool parse_hhmm(const char *s, int &h, int &m) {
  if (s == nullptr || strlen(s) != 5 || s[2] != ':') return false;
  for (int k : {0, 1, 3, 4}) {
    if (s[k] < '0' || s[k] > '9') return false;
  }
  h = (s[0] - '0') * 10 + (s[1] - '0');
  m = (s[3] - '0') * 10 + (s[4] - '0');
  return h < 24 && m < 60;
}
// Strict JSON check of a settings file before it is parsed: one object at the top, at most 3 levels deep;
// keys are plain strings (no escapes) and unique within their object, at most 64 per object; strings carry no control character and no
// \u0000; numbers, true, false and null as in RFC 8259; nothing but white space after the object. The parser that
// follows accepts more than this (duplicate keys, a NUL inside a string, trailing data).
struct JsonStrict {
  const char *start, *p, *end;
  const char *why{nullptr};
  bool fail_(const char *w) {
    if (this->why == nullptr) this->why = w;
    return false;
  }
  void ws_() {
    while (this->p < this->end && (*this->p == ' ' || *this->p == '\t' || *this->p == '\n' || *this->p == '\r')) this->p++;
  }
  static bool hex_(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
  // A string from the opening quote; key = no escape allowed. Returns the span of the raw content.
  bool str_(bool key, const char *&b, size_t &n) {
    if (this->p >= this->end || *this->p != '"') return this->fail_(key ? "key not a string" : "bad value");
    b = ++this->p;
    while (this->p < this->end && *this->p != '"') {
      unsigned char c = (unsigned char) *this->p;
      if (c < 0x20) return this->fail_("control character in a string");
      if (c == '\\') {
        if (key) return this->fail_("escape in a key");
        if (++this->p >= this->end) return this->fail_("bad escape");
        char e = *this->p;
        if (e == 'u') {
          if (this->end - this->p < 5) return this->fail_("bad escape");
          for (int k = 1; k <= 4; k++) {
            if (!hex_(this->p[k])) return this->fail_("bad escape");
          }
          if (this->p[1] == '0' && this->p[2] == '0' && this->p[3] == '0' && this->p[4] == '0') {
            return this->fail_("NUL in a string");
          }
          this->p += 4;
        } else if (strchr("\"\\/bfnrt", e) == nullptr || e == '\0') {
          return this->fail_("bad escape");
        }
      }
      this->p++;
    }
    if (this->p >= this->end) return this->fail_("unterminated string");
    n = (size_t) (this->p - b);
    this->p++;
    return true;
  }
  bool num_() {
    const char *s = this->p;
    if (this->p < this->end && *this->p == '-') this->p++;
    if (this->p >= this->end) return this->fail_("bad number");
    if (*this->p == '0') {
      this->p++;
    } else if (*this->p >= '1' && *this->p <= '9') {
      while (this->p < this->end && *this->p >= '0' && *this->p <= '9') this->p++;
    } else {
      return this->fail_("bad value");
    }
    if (this->p < this->end && *this->p == '.') {
      this->p++;
      if (this->p >= this->end || *this->p < '0' || *this->p > '9') return this->fail_("bad number");
      while (this->p < this->end && *this->p >= '0' && *this->p <= '9') this->p++;
    }
    if (this->p < this->end && (*this->p == 'e' || *this->p == 'E')) {
      this->p++;
      if (this->p < this->end && (*this->p == '+' || *this->p == '-')) this->p++;
      if (this->p >= this->end || *this->p < '0' || *this->p > '9') return this->fail_("bad number");
      while (this->p < this->end && *this->p >= '0' && *this->p <= '9') this->p++;
    }
    return this->p - s < 32 || this->fail_("number too long");
  }
  bool lit_(const char *w) {
    size_t n = strlen(w);
    if ((size_t) (this->end - this->p) < n || memcmp(this->p, w, n) != 0) return this->fail_("bad value");
    this->p += n;
    return true;
  }
  bool value_(int depth) {
    this->ws_();
    if (this->p >= this->end) return this->fail_("truncated");
    char c = *this->p;
    if (c == '{') return this->obj_(depth + 1);
    if (c == '[') return this->arr_(depth + 1);
    if (c == '"') {
      const char *b;
      size_t n;
      return this->str_(false, b, n);
    }
    if (c == 't') return this->lit_("true");
    if (c == 'f') return this->lit_("false");
    if (c == 'n') return this->lit_("null");
    return this->num_();
  }
  bool arr_(int depth) {
    if (depth > 2) return this->fail_("nested too deep");
    this->p++;
    this->ws_();
    if (this->p < this->end && *this->p == ']') {
      this->p++;
      return true;
    }
    while (true) {
      if (!this->value_(depth)) return false;
      this->ws_();
      if (this->p >= this->end) return this->fail_("truncated");
      if (*this->p == ']') {
        this->p++;
        return true;
      }
      if (*this->p != ',') return this->fail_("expected , or ]");
      this->p++;
    }
  }
  bool obj_(int depth) {
    if (depth > 2) return this->fail_("nested too deep");
    static constexpr int MAXK = 64;  // 192 bytes of stack per level (the settings file has 50 keys)
    uint16_t kb[MAXK];
    uint8_t kn[MAXK];
    int nk = 0;
    this->p++;
    this->ws_();
    if (this->p < this->end && *this->p == '}') {
      this->p++;
      return true;
    }
    while (true) {
      this->ws_();
      const char *b;
      size_t n;
      if (!this->str_(true, b, n)) return false;
      if (n > 255 || b - this->start > 65535) return this->fail_("key too long");
      for (int k = 0; k < nk; k++) {
        if (kn[k] == n && memcmp(this->start + kb[k], b, n) == 0) return this->fail_("duplicate key");
      }
      if (nk == MAXK) return this->fail_("too many keys");
      kb[nk] = (uint16_t) (b - this->start);
      kn[nk++] = (uint8_t) n;
      this->ws_();
      if (this->p >= this->end || *this->p != ':') return this->fail_("expected :");
      this->p++;
      if (!this->value_(depth)) return false;
      this->ws_();
      if (this->p >= this->end) return this->fail_("truncated");
      if (*this->p == '}') {
        this->p++;
        return true;
      }
      if (*this->p != ',') return this->fail_("expected , or }");
      this->p++;
    }
  }
};
// nullptr when the text is strict JSON with one object at the top, else the reason.
inline const char *json_strict(const char *text, size_t len) {
  JsonStrict j{text, text, text + len};
  j.ws_();
  if (j.p >= j.end || *j.p != '{') return "not a JSON object";
  if (!j.obj_(0)) return j.why != nullptr ? j.why : "bad JSON";
  j.ws_();
  if (j.p != j.end) return "data after the object";
  return nullptr;
}

// A value outside [lo, hi] is refused before any rounding; a value off the step grid by more than the float
// Resolution of the numbers involved (2 ulp) is refused (86399.95 for a whole-second step, -0.0000005 for a
// price from 0).
inline const char *number_check(float v, float lo, float hi, float step) {
  if (!std::isfinite(v)) return "not a number";
  if (v < lo || v > hi) return "out of range";
  if (step > 0.0f) {
    double k = std::round(((double) v - (double) lo) / (double) step);
    double mag = std::fmax(std::fmax(std::fabs((double) v), std::fabs((double) lo)), (double) step);
    double tol = mag * 2.4e-7;
    if (std::fabs((double) v - ((double) lo + k * (double) step)) > tol) return "not on the step";
  }
  return nullptr;
}

// ---------------------------------------------------------------------------------------------------------------
// Appliance health: two completed days above the mean of the seven eligible days before them, by the
// percentage and by the absolute floor. Eligible: a closed day with no missing, partial or B_CAL flag, after the
// last baseline change. Silent until 7 + 2 eligible days exist; after an alert, silent until two normal days.
constexpr uint32_t HEALTH_VERSION = 1;
constexpr int HEALTH_BASE_DAYS = 7;
struct HealthState {
  uint32_t version;
  uint32_t last_day;       // last evaluated completed day key
  uint32_t baseline_from;  // first day key of the current baseline (after a settings or calibration change)
  uint8_t alerted;
  uint8_t normal_streak;
  uint8_t pad[2];
  uint32_t check;
};
inline uint32_t health_check(const HealthState &h) { return fnv32(&h, offsetof(HealthState, check)) ^ 0x484c5448u; }
inline HealthState health_blank(uint32_t baseline_from) {
  HealthState h{};
  h.version = HEALTH_VERSION;
  h.baseline_from = baseline_from;
  h.check = health_check(h);
  return h;
}
inline bool health_ok(const HealthState &h) { return h.version == HEALTH_VERSION && h.check == health_check(h); }
inline bool day_eligible(const Bucket &b, uint32_t baseline_from) {
  return b.key != 0 && b.key >= baseline_from && (b.flags & (B_MISSING | B_PARTIAL | B_CAL)) == 0 &&
         std::isfinite(b.kwh);
}
enum class Health : uint8_t { OFF, WAITING, NORMAL, HIGH, ALERT };
inline const char *health_text(Health h) {
  switch (h) {
    case Health::OFF: return "off";
    case Health::WAITING: return "learning (needs 9 complete days)";
    case Health::NORMAL: return "normal";
    case Health::HIGH: return "above baseline";
    case Health::ALERT: return "alert sent";
  }
  return "?";
}
// days: oldest first, days[n - 1] is the open day (today). Evaluates once per newly completed day.
inline Health health_step(HealthState &st, const Bucket *days, int n, bool enabled, float pct, float floor_kwh,
                          float &mean_out, int &base_n) {
  mean_out = NAN;
  base_n = 0;
  if (!enabled) return Health::OFF;
  if (n < 3) return Health::WAITING;
  const Bucket &d1 = days[n - 2], &d2 = days[n - 3];  // yesterday, the day before
  double sum = 0;
  for (int k = n - 4; k >= 0 && base_n < HEALTH_BASE_DAYS; k--) {
    const Bucket &b = days[k];
    if (b.key != 0 && b.key < st.baseline_from) break;
    if (b.flags & B_CAL) break;  // a calibration change ends the comparable baseline
    if (!day_eligible(b, st.baseline_from)) continue;
    sum += b.kwh;
    base_n++;
  }
  bool fresh = d1.key != 0 && d1.key != st.last_day;
  bool e1 = day_eligible(d1, st.baseline_from), e2 = day_eligible(d2, st.baseline_from);
  if (base_n < HEALTH_BASE_DAYS || !e1 || !e2) {
    if (fresh) {
      st.last_day = d1.key;
      if (!e1) st.normal_streak = 0;  // a missing or partial day breaks the recovery streak
      st.check = health_check(st);
    }
    return st.alerted ? Health::ALERT : Health::WAITING;
  }
  float mean = (float) (sum / base_n);
  mean_out = mean;
  auto high = [&](const Bucket &b) {
    return b.kwh > mean * (1.0f + pct / 100.0f) && b.kwh - mean > floor_kwh;
  };
  bool h1 = high(d1), h2 = high(d2);
  Health out = h1 && h2 ? Health::HIGH : Health::NORMAL;
  if (fresh) {
    st.last_day = d1.key;
    if (h1) {
      st.normal_streak = 0;
    } else if (st.normal_streak < 255) {
      st.normal_streak++;
    }
    if (st.alerted && st.normal_streak >= 2) st.alerted = 0;
    if (h1 && h2 && !st.alerted) {
      st.alerted = 1;
      out = Health::ALERT;
    }
    st.check = health_check(st);
  } else if (st.alerted && h1 && h2) {
    out = Health::ALERT;
  }
  return out;
}

// ---------------------------------------------------------------------------------------------------------------
// Expected load absent, learned: the minimum draw of each run that had the load (after the start-up grace and
// at least the delay long) is learned; the last 5 are kept. From 3 learned runs on, the alert threshold is the larger
// of the set threshold and half the median learned minimum; before that the set threshold alone (load_alarm_threshold).
constexpr uint32_t LEARN_VERSION = 1;
constexpr uint32_t LEARN_RUNS = 3;
struct LoadLearn {
  uint32_t version;
  uint32_t n;      // runs learned (total)
  float w[5];      // last 5 run minima, ring by n
  uint32_t check;
};
inline uint32_t learn_check(const LoadLearn &l) { return fnv32(&l, offsetof(LoadLearn, check)) ^ 0x4c524e31u; }
inline LoadLearn learn_blank() {
  LoadLearn l{};
  l.version = LEARN_VERSION;
  for (float &x : l.w) x = NAN;
  l.check = learn_check(l);
  return l;
}
inline bool learn_ok(const LoadLearn &l) { return l.version == LEARN_VERSION && l.check == learn_check(l); }
inline float learn_median(const LoadLearn &l) {
  float v[5];
  int k = 0;
  for (float x : l.w) {
    if (std::isfinite(x)) v[k++] = x;
  }
  if (k == 0) return NAN;
  for (int a = 1; a < k; a++) {
    for (int b = a; b > 0 && v[b - 1] > v[b]; b--) {
      float t = v[b];
      v[b] = v[b - 1];
      v[b - 1] = t;
    }
  }
  return (k % 2) ? v[k / 2] : 0.5f * (v[k / 2 - 1] + v[k / 2]);
}
inline void learn_add(LoadLearn &l, float w) {
  l.w[l.n % 5] = w;
  l.n++;
  l.check = learn_check(l);
}
// NaN = still learning (load_alarm_threshold takes the set threshold then).
inline float learned_threshold(float set_thr, const LoadLearn &l) {
  if (l.n < LEARN_RUNS) return NAN;
  float m = learn_median(l);
  float half = std::isfinite(m) ? 0.5f * m : 0.0f;
  float t = std::isfinite(set_thr) ? set_thr : 0.0f;
  return t > half ? t : half;
}
// The threshold of the alert now: the set one while fewer than 3 runs are learned, then the learned one.
inline float load_alarm_threshold(float set_thr, const LoadLearn &l) {
  return l.n < LEARN_RUNS ? set_thr : learned_threshold(set_thr, l);
}
// Minimum draw of the current run (fresh frames after the grace); learned at the end of a run with the load, and
// every 6 h of a long run (a continuous load whose relay never opens).
constexpr uint64_t LEARN_SEGMENT_MS = 6ull * 3600 * 1000;
// Learning needs the run observed without holes: after the grace no two frames more than 15 s apart, and the
// last frame at most 15 s before the end. One late frame cannot teach a minimum.
constexpr uint64_t RUN_GAP_MS = 15000;
struct RunMin {
  bool active{false};
  bool alerted{false};
  float min_w{NAN};
  uint64_t start{0};
  uint64_t first{0};  // first frame after the grace (0 = none yet)
  uint64_t last{0};   // last frame of the run
  bool broken{false};  // a hole after the grace
  void frame(bool relay_on, uint64_t on_since, float w, uint64_t now) {
    if (!relay_on || now < on_since) return;
    if (!this->active) {
      this->active = true;
      this->alerted = false;
      this->min_w = NAN;
      this->start = on_since;
      this->first = 0;
      this->last = 0;
      this->broken = false;
    }
    bool after = now - this->start >= 60000;
    if (after && this->last != 0 && this->last - this->start >= 60000 && now - this->last > RUN_GAP_MS) {
      this->broken = true;
    }
    this->last = now;
    if (!after || !std::isfinite(w)) return;
    if (this->first == 0) this->first = now;
    float a = std::fabs(w);
    if (!std::isfinite(this->min_w) || a < this->min_w) this->min_w = a;
  }
  // thr: the alert threshold in effect (load_alarm_threshold): a minimum below it is an absent load, also when it
  // ended before the alert fired, and is not learned.
  bool usable_(float thr, uint64_t now) const {
    return !this->alerted && !this->broken && std::isfinite(this->min_w) && this->first != 0 &&
           this->first - this->start <= 60000 + RUN_GAP_MS && now - this->last <= RUN_GAP_MS &&
           this->min_w >= (std::isfinite(thr) ? thr : 0.0f) && this->min_w > 0.5f;
  }
  // During a run: after each 6 h segment its minimum is learned (when not below the alert threshold in effect) and a
  // new segment starts. An expected load alert
  // keeps every segment in which it is active out of learning (the alert itself is not repeated: LoadAbsent arms
  // again only when the load is back).
  bool segment(uint64_t now, float set_thr, LoadLearn &l) {
    if (!this->active || now - this->start < 60000 + LEARN_SEGMENT_MS) return false;
    bool ok = this->usable_(load_alarm_threshold(set_thr, l), now);
    if (ok) learn_add(l, this->min_w);
    this->min_w = NAN;
    this->start = now - 60000;  // the next segment needs no new grace
    this->first = 0;
    this->broken = false;
    this->alerted = false;
    return ok;
  }
  // Relay off: a run of at least grace + delay with the load present the whole time (never below the alert
  // threshold in effect) is learned.
  bool end(uint64_t now, uint32_t delay_ms, float set_thr, LoadLearn &l) {
    if (!this->active) return false;
    this->active = false;
    bool ok = now - this->start >= 60000 + (uint64_t) delay_ms &&
              this->usable_(load_alarm_threshold(set_thr, l), now);
    if (ok) learn_add(l, this->min_w);
    return ok;
  }
  // Learning switched off, a relearn or a calibration change during the run: the run is not learned.
  void drop() { this->broken = true; }
  // A run kept on through the upload restart, from the boot (on_since): it started before the boot, so neither its
  // end nor its first segment is learned (broken until the first segment end; frame() keeps it while active). A
  // later full segment is learned as usual.
  void start_kept(uint64_t on_since) {
    *this = RunMin{};
    this->active = true;
    this->start = on_since;
    this->broken = true;
  }
};

// ---------------------------------------------------------------------------------------------------------------
// Landing page confirm: a single-use nonce bound to the boot, the decision sequence, the relay state and the
// action. It expires after 60 s or on its first use with the matching token.
constexpr uint64_t NONCE_TTL_MS = 60000;
enum class NonceCheck : uint8_t { OK, NONE, EXPIRED, WRONG, CHANGED };
inline const char *nonce_text(NonceCheck c) {
  switch (c) {
    case NonceCheck::OK: return "ok";
    case NonceCheck::NONE: return "no confirmation pending";
    case NonceCheck::EXPIRED: return "confirmation expired";
    case NonceCheck::WRONG: return "wrong confirmation";
    case NonceCheck::CHANGED: return "state changed since the page was loaded";
  }
  return "?";
}
// Content-Type of a settings file: application/json, any letter case, optionally followed by parameters
// ("; charset=utf-8"). A form or a missing type is refused.
inline bool json_media(const char *ct, size_t n) {
  static const char want[] = "application/json";
  const size_t w = sizeof(want) - 1;
  if (ct == nullptr || n < w) return false;
  for (size_t i = 0; i < w; i++) {
    char c = ct[i];
    if (c >= 'A' && c <= 'Z') c = (char) (c - 'A' + 'a');
    if (c != want[i]) return false;
  }
  size_t i = w;
  while (i < n && (ct[i] == ' ' || ct[i] == '\t')) i++;
  return i == n || ct[i] == ';';
}

// A request query of exactly these keys, each once, every value 1..23 letters, digits or "-" (no escapes, no
// empty or repeated key, nothing else). vals[i] gets the value of keys[i].
inline bool query_exact(const char *q, const char *const *keys, int nk, char (*vals)[24]) {
  if (q == nullptr) q = "";
  if (*q == 0) return nk == 0;
  uint32_t seen = 0;
  const char *p = q;
  while (true) {
    const char *amp = strchr(p, '&');
    const char *end = amp != nullptr ? amp : p + strlen(p);
    const char *eq = static_cast<const char *>(memchr(p, '=', (size_t) (end - p)));
    if (eq == nullptr) return false;
    int k = -1;
    for (int i = 0; i < nk; i++) {
      if (strlen(keys[i]) == (size_t) (eq - p) && memcmp(keys[i], p, (size_t) (eq - p)) == 0) k = i;
    }
    if (k < 0 || (seen & (1u << k))) return false;
    seen |= 1u << k;
    size_t vl = (size_t) (end - eq - 1);
    if (vl == 0 || vl > 23) return false;
    for (const char *c = eq + 1; c < end; c++) {
      if (!((*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || *c == '-')) return false;
    }
    memcpy(vals[k], eq + 1, vl);
    vals[k][vl] = 0;
    if (amp == nullptr) break;
    p = amp + 1;
  }
  return seen == (1u << nk) - 1;
}
// Exactly 16 hex digits (the nonce width), parsed without strtoull.
inline bool hex16(const char *s, uint64_t *out) {
  uint64_t v = 0;
  int n = 0;
  for (; s[n] != 0; n++) {
    char c = s[n];
    int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
    if (d < 0 || n >= 16) return false;
    v = (v << 4) | (uint64_t) d;
  }
  if (n != 16) return false;
  *out = v;
  return true;
}

struct NonceBook {
  bool valid{false};
  uint64_t nonce{0};
  uint16_t boot{0};
  uint32_t seq{0};
  bool state_on{false};
  uint64_t issued{0};
  uint64_t issue(uint64_t rnd, uint16_t boot_id, uint32_t decision_seq, bool relay_on, uint64_t now) {
    this->valid = true;
    this->nonce = rnd ? rnd : 1;
    this->boot = boot_id;
    this->seq = decision_seq;
    this->state_on = relay_on;
    this->issued = now;
    return this->nonce;
  }
  // A wrong token leaves the issued one valid (an unrelated or forged request cannot spend it); the matching
  // token is used once, also when the state changed or it expired.
  NonceCheck use(uint64_t n, uint16_t boot_id, uint32_t decision_seq, bool relay_on, uint64_t now) {
    if (!this->valid) return NonceCheck::NONE;
    if (n != this->nonce || boot_id != this->boot) return NonceCheck::WRONG;
    this->valid = false;
    if (now - this->issued > NONCE_TTL_MS) return NonceCheck::EXPIRED;
    if (decision_seq != this->seq || relay_on != this->state_on) return NonceCheck::CHANGED;
    return NonceCheck::OK;
  }
};

// ---------------------------------------------------------------------------------------------------------------
// Network guard. Modes: Off, Shared AP monitor (alerts only), Separate modem. In separate-modem mode a
// cycle of the relay (the modem's power) needs: the LAN control host answering (positive local evidence), the
// modem's own LAN address not answering (independent local indication) and both probes through the modem failing,
// continuously for 10 min and at least 20 rounds, after 5 min of healthy operation; the explicit permission; no
// lockout; a known attempt history (valid clock). One attempt per incident and two per rolling 24 h, then a lockout
// until "Reset network lockout". An outage with a healthy modem is an alert only. The attempt is saved before the
// relay opens; a crash during the off phase leaves it off with the manual stop set (Controller::boot); after any
// other restart the interrupted cycle stops the boot start, so it stays off too. A restart while an attempt is
// recorded as running sends "modem cycle interrupted" with the relay state the boot decided.
enum class NetMode : uint8_t { OFF, SHARED, MODEM };
constexpr uint32_t NET_VERSION = 1;
constexpr uint64_t NET_ARM_MS = 300000, NET_QUALIFY_MS = 600000, NET_REARM_MS = 600000;
constexpr uint32_t NET_QUALIFY_ROUNDS = 20;
constexpr uint64_t NET_ROUND_GAP_MS = 45000;  // rounds start every 30 s
constexpr int64_t NET_WINDOW_S = 86400;
struct NetBudget {
  uint32_t version;
  uint32_t pad0;
  int64_t attempts[2];  // epochs of the last two attempts, 0 = none
  uint8_t lockout;
  uint8_t cycling;      // an attempt was started and its return has not happened yet
  uint8_t incident_used;  // the one attempt of the open incident was made (was pad[0], 0 in older records)
  uint8_t pad[1];
  uint32_t check;
};
inline uint32_t net_check(const NetBudget &b) { return fnv32(&b, offsetof(NetBudget, check)) ^ 0x4e455431u; }
inline NetBudget net_blank() {
  NetBudget b{};
  b.version = NET_VERSION;
  b.check = net_check(b);
  return b;
}
inline bool net_ok(const NetBudget &b) { return b.version == NET_VERSION && b.check == net_check(b); }
inline int net_attempts_24h(const NetBudget &b, int64_t epoch) {
  int n = 0;
  for (int64_t a : b.attempts) n += (a > 0 && epoch - a < NET_WINDOW_S) ? 1 : 0;
  return n;
}
// Canonical dotted IPv4 ("a.b.c.d", 0-255, no leading zeros, nothing else), in lwIP byte order (first octet in the
// lowest byte). ipv4_unicast also refuses 0.x, 127.x, multicast and above.
inline bool ipv4_parse(const char *s, uint32_t &out) {
  if (s == nullptr) return false;
  uint32_t v = 0;
  for (int part = 0; part < 4; part++) {
    if (part > 0) {
      if (*s != '.') return false;
      s++;
    }
    if (*s < '0' || *s > '9') return false;
    if (*s == '0' && s[1] >= '0' && s[1] <= '9') return false;  // leading zero
    unsigned n = 0;
    int digits = 0;
    while (*s >= '0' && *s <= '9') {
      n = n * 10 + (unsigned) (*s - '0');
      if (++digits > 3 || n > 255) return false;
      s++;
    }
    v |= n << (8 * part);
  }
  if (*s != '\0') return false;
  out = v;
  return true;
}
inline bool ipv4_unicast(const char *s, uint32_t &out) {
  uint32_t v;
  if (!ipv4_parse(s, v)) return false;
  uint32_t first = v & 0xFF;
  if (first == 0 || first == 127 || first >= 224) return false;
  out = v;
  return true;
}

struct NetRound {
  bool lan_ok, modem_ok, p1_ok, p2_ok;
};
enum class NetAct : uint8_t { NONE, UPSTREAM_ALERT, MODEM_ALERT, BACK_ALERT, CYCLE, REFUSED, LOCKOUT };
struct NetGuard {
  uint64_t healthy_since{0};
  bool healthy{false};
  bool armed{false};
  bool p1_seen{false}, p2_seen{false};  // each probe answered in this healthy period
  bool incident{false};       // an outage is open
  bool upstream_alerted{false}, modem_alerted{false};
  uint64_t fail_since{0};
  uint32_t fail_rounds{0};
  uint64_t last_round{0};     // start of the previous round; a gap > 45 s breaks every continuity
  uint32_t rounds{0};         // rounds since boot
  const char *state{"waiting"};
  const char *refused{""};
  // Any local uncertainty (unknown probe result, pause, target, permission or clock change, gap): the healthy
  // arming time and the failure qualification start again.
  void disqualify() {
    this->healthy = false;
    this->armed = false;
    this->p1_seen = this->p2_seen = false;
    this->fail_since = 0;
    this->fail_rounds = 0;
  }
  // blocked: why a cycle must not start now ("" = allowed): relay off, maintenance, update, fault, timer, setup.
  NetAct round(const NetRound &r, uint64_t now, int64_t epoch, bool clock_ok, bool permitted, const char *blocked,
               NetBudget &b) {
    this->rounds++;
    bool gap = this->last_round != 0 && now - this->last_round > NET_ROUND_GAP_MS;
    this->last_round = now;
    if (gap) this->disqualify();
    if (!r.lan_ok) {  // no positive local evidence: nothing qualifies
      this->disqualify();
      this->state = "no answer from the LAN control host";
      return NetAct::NONE;
    }
    if (r.p1_ok || r.p2_ok) {
      if (!r.modem_ok) {  // internet works but the modem itself never answered: no arming on it
        NetAct a0 = this->incident ? NetAct::BACK_ALERT : NetAct::NONE;
        this->incident = false;
        this->upstream_alerted = this->modem_alerted = false;
        this->refused = "";  // the next outage alerts its refusal reason again
        this->disqualify();
        this->state = "healthy, modem address not answering (not armed)";
        return a0;
      }
      NetAct a = this->incident ? NetAct::BACK_ALERT : NetAct::NONE;
      this->incident = false;
      this->upstream_alerted = this->modem_alerted = false;
      this->refused = "";  // the next outage alerts its refusal reason again
      this->fail_since = 0;
      this->fail_rounds = 0;
      if (!this->healthy) {  // a new healthy period: probe replies of the previous one are no evidence for it
        this->healthy = true;
        this->healthy_since = now;
        this->p1_seen = this->p2_seen = false;
      }
      this->p1_seen = this->p1_seen || r.p1_ok;
      this->p2_seen = this->p2_seen || r.p2_ok;
      uint64_t need = b.incident_used ? NET_REARM_MS : NET_ARM_MS;
      // Both probes must have worked: a probe that never answered is no evidence of an outage when it fails.
      if (now - this->healthy_since >= need && this->p1_seen && this->p2_seen) {
        this->armed = true;
        if (b.incident_used) {  // the rearm condition: healthy for 10 min after the attempt (saved)
          b.incident_used = 0;
          b.check = net_check(b);
        }
      }
      this->state = this->armed ? "healthy, armed" : "healthy, arming";
      return a;
    }
    this->healthy = false;
    this->incident = true;
    if (r.modem_ok) {  // upstream outage with a healthy modem: alert only
      this->fail_since = 0;
      this->fail_rounds = 0;
      this->state = "upstream outage, modem answers (alert only)";
      if (!this->upstream_alerted) {
        this->upstream_alerted = true;
        return NetAct::UPSTREAM_ALERT;
      }
      return NetAct::NONE;
    }
    NetAct alert_act = this->modem_alerted ? NetAct::NONE : NetAct::MODEM_ALERT;
    this->modem_alerted = true;
    // Failures count only while a cycle could be made: permitted, armed, not blocked (no banked time).
    if (!permitted || !this->armed || (blocked != nullptr && blocked[0] != '\0')) {
      this->fail_since = 0;
      this->fail_rounds = 0;
    } else {
      if (this->fail_since == 0) this->fail_since = now ? now : 1;
      this->fail_rounds++;
    }
    if (permitted && this->armed && (blocked == nullptr || blocked[0] == '\0') &&
        (now - this->fail_since < NET_QUALIFY_MS || this->fail_rounds < NET_QUALIFY_ROUNDS)) {
      this->state = "modem not answering, qualifying";
      return alert_act;
    }
    const char *why = "";
    if (!permitted) {
      why = "no permission (observe only)";
    } else if (b.lockout) {
      why = "lockout";
    } else if (b.incident_used) {
      why = "one attempt per incident";
    } else if (!this->armed) {
      why = "not armed";
    } else if (!clock_ok) {
      why = "attempt history unknown (clock)";
    } else if (b.attempts[0] > epoch + 60 || b.attempts[1] > epoch + 60) {
      why = "attempt history later than the clock";
    } else if (blocked != nullptr && blocked[0] != '\0') {
      why = blocked;
    } else if (net_attempts_24h(b, epoch) >= 2) {
      b.lockout = 1;
      b.check = net_check(b);
      this->state = "lockout: 2 cycles in 24 h";
      return NetAct::LOCKOUT;
    }
    if (why[0] != '\0') {
      bool changed = strcmp(this->refused, why) != 0;
      this->refused = why;
      this->state = "modem not answering, no cycle";
      return changed ? NetAct::REFUSED : alert_act;
    }
    b.attempts[0] = b.attempts[1];
    b.attempts[1] = epoch;
    b.cycling = 1;
    if (net_attempts_24h(b, epoch) >= 2) b.lockout = 1;  // the second attempt in 24 h locks further ones
    b.incident_used = 1;
    b.check = net_check(b);
    this->armed = false;
    this->refused = "";
    this->state = "cycling the modem";
    return NetAct::CYCLE;
  }
  // "Reset network lockout": acknowledges the lockout; attempts younger than 24 h stay counted, so a third attempt in
  // any 24 h is still refused.
  void reset_lockout(NetBudget &b) {
    b.lockout = 0;
    b.check = net_check(b);
  }
};

// ---------------------------------------------------------------------------------------------------------------
// Post-update self-check. After the first boot of a new build: within 5 min the meter and the temperature must
// be ready, Wi-Fi connected and the unit key present, without a restart in between (a restart while the check runs
// fails it). scripts/verify.sh reads the result.
constexpr uint64_t UPD_WINDOW_MS = 300000;
enum class Upd : uint8_t { NONE = 0, RUNNING = 1, PASSED = 2, FAILED = 3 };
struct UpdRecord {
  uint32_t version;
  char build[16];  // build id of the last booted image
  uint8_t state;   // Upd
  uint8_t planned;  // 1: the next restart is a planned one (provisioning applied) and keeps the check running
  uint8_t fresh;    // 1: an update transfer was committed; the next boot checks again even with the same build
  uint8_t used2s;   // window time used before a planned restart, in 2 s steps (was pad, 0 in old records)
  uint32_t check;
};
inline uint32_t upd_check(const UpdRecord &u) { return fnv32(&u, offsetof(UpdRecord, check)) ^ 0x55504431u; }
inline bool upd_ok(const UpdRecord &u) { return u.version == 1 && u.check == upd_check(u); }
// Boot: returns the state to show; sets `rec` for saving (changed = save it).
inline Upd upd_boot(UpdRecord &rec, bool loaded, const char *build, bool &changed) {
  changed = false;
  if (!loaded || !upd_ok(rec)) {
    // No record (first boot after a serial flash) or a damaged one: no known upload to check, so no check runs
    // (state 0). A new unit is not failed for not being commissioned yet; verify.sh needs state 2, so an upload
    // whose record was lost is never taken as passed.
    rec = UpdRecord{};
    rec.version = 1;
    snprintf(rec.build, sizeof(rec.build), "%s", build);
    rec.state = (uint8_t) Upd::NONE;
    rec.check = upd_check(rec);
    changed = true;
    return Upd::NONE;
  }
  if (strncmp(rec.build, build, sizeof(rec.build) - 1) != 0 || rec.fresh) {
    snprintf(rec.build, sizeof(rec.build), "%s", build);
    rec.state = (uint8_t) Upd::RUNNING;
    rec.planned = 0;  // a plan made on another build or before the transfer never carries over
    rec.fresh = 0;
    rec.used2s = 0;
    rec.check = upd_check(rec);
    changed = true;
    return Upd::RUNNING;
  }
  if (rec.state == (uint8_t) Upd::RUNNING && rec.planned) {  // planned restart: the check goes on
    rec.planned = 0;
    rec.check = upd_check(rec);
    changed = true;
    return Upd::RUNNING;
  }
  if (rec.state == (uint8_t) Upd::RUNNING) {  // restarted while the check ran
    rec.state = (uint8_t) Upd::FAILED;
    rec.check = upd_check(rec);
    changed = true;
  }
  return (Upd) rec.state;
}
// Marks the coming restart as planned (only while the check runs) and keeps the window time used so far, so the
// planned restart does not renew the 5 min window. Returns true when the record changed.
inline bool upd_plan(UpdRecord &rec, uint64_t now = 0) {
  if (rec.state != (uint8_t) Upd::RUNNING || rec.planned) return false;
  uint64_t used = rec.used2s + now / 2000;
  rec.used2s = (uint8_t) (used > 255 ? 255 : used);
  rec.planned = 1;
  rec.check = upd_check(rec);
  return true;
}
// Marks a committed update transfer: the next boot runs the check, also for the same build.
inline void upd_transfer(UpdRecord &rec) {
  rec.fresh = 1;
  rec.planned = 0;
  rec.used2s = 0;
  rec.check = upd_check(rec);
}
// Window left in this boot after a planned restart.
inline uint64_t upd_window(const UpdRecord &rec) {
  uint64_t used = (uint64_t) rec.used2s * 2000;
  return used >= UPD_WINDOW_MS ? 0 : UPD_WINDOW_MS - used;
}
// The check passes only inside the window (a first success after it is a failure). meter: a trusted fresh
// frame streak; temp: a valid fresh temperature; unit: commissioned without a storage fault. The relay state does not
// count: switching the load on during the check is no reason to roll the image back.
inline Upd upd_step(Upd cur, uint64_t now, bool meter, bool temp, bool wifi, bool key, const char *&why,
                    bool unit = true, uint64_t window = UPD_WINDOW_MS) {
  if (cur != Upd::RUNNING) return cur;
  if (now > window) {
    why = "not ready within 5 min";
    return Upd::FAILED;
  }
  if (meter && temp && wifi && key && unit) {
    why = "";
    return Upd::PASSED;
  }
  why = !meter ? "no meter readings"
        : !temp ? "no temperature"
        : !wifi ? "no Wi-Fi"
        : !key  ? "no unit key"
                : "not commissioned or a storage fault";
  return now >= window ? Upd::FAILED : Upd::RUNNING;
}

// Event counters for the server: short events that a 30 s scrape can miss.
constexpr uint32_t CNT_VERSION = 1;
struct Counters {
  uint32_t version;
  uint32_t trips;
  uint32_t net_lost;
  uint32_t net_cycles;
  uint32_t check;
};
inline uint32_t cnt_check(const Counters &c) { return fnv32(&c, offsetof(Counters, check)) ^ 0x434e5431u; }
inline Counters cnt_blank() {
  Counters c{CNT_VERSION, 0, 0, 0, 0};
  c.check = cnt_check(c);
  return c;
}
inline bool cnt_ok(const Counters &c) { return c.version == CNT_VERSION && c.check == cnt_check(c); }

// History slot writes pause below this many free NVS entries: the control records keep their room.
constexpr uint32_t NVS_FREE_RESERVE = 32;
constexpr uint32_t SLOT_ENTRIES = 3;  // one history slot: header, index and one 32-byte data entry
// NVS entries a preference blob of `bytes` takes when written: index, header and the 32-byte data entries.
constexpr uint32_t nvs_entries(uint32_t bytes) { return 2 + (bytes + 31) / 32; }
// Checkpoint generation in the flags (bits 8-31).
inline uint32_t cp_gen(uint32_t flags) { return flags >> 8; }
inline uint32_t cp_with_gen(uint32_t flags, uint32_t gen) { return (flags & 0xFFu) | (gen << 8); }

}  // namespace plogic
