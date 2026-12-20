// Host tests of work/plug_logic.h, plus the seven reproductions against the old logic (tests/old_logic.h).
// Built and run by tests/run.sh with TZ=TST-2TDT,M3.5.0/3,M10.5.0/4 (UTC+2, UTC+3 in summer). One line per test, then "passed N failed M".
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include "plug_logic.h"
#include "old_logic.h"
#include "old_overload.h"

using namespace plogic;

// ---------------------------------------------------------------------------------------------------------------
// Minimal runner
struct TestCase {
  const char *name;
  void (*fn)();
};
static std::vector<TestCase> &cases() {
  static std::vector<TestCase> v;
  return v;
}
static bool g_ok;
static std::string g_msg;
struct Reg {
  Reg(const char *n, void (*f)()) { cases().push_back({n, f}); }
};
#define TEST(name)                       \
  static void name();                    \
  static Reg reg_##name(#name, &name);   \
  static void name()
#define CHECK(...)                                                       \
  do {                                                                   \
    if (!(__VA_ARGS__) && g_ok) {                                               \
      g_ok = false;                                                      \
      char b_[256];                                                      \
      snprintf(b_, sizeof(b_), "line %d: %s", __LINE__, #__VA_ARGS__);          \
      g_msg = b_;                                                        \
    }                                                                    \
  } while (0)

// ---------------------------------------------------------------------------------------------------------------
// Helpers
struct MockIo : Io {
  int pin_on{0}, pin_off{0}, saves{0};
  bool save_ok{true};
  std::string ops;  // S = save, 1 = pin on, 0 = pin off
  Record last{};     // last record given to save(), also a failed one
  Record durable{};  // last record whose save worked
  void pin(bool on) override {
    (on ? pin_on : pin_off)++;
    ops += on ? '1' : '0';
  }
  bool save(const Record &r) override {
    saves++;
    ops += 'S';
    last = r;
    if (save_ok) durable = r;
    return save_ok;
  }
  int writes() const { return pin_on + pin_off; }
  void clear() {
    pin_on = pin_off = saves = 0;
    ops.clear();
  }
};

static bool host_local(int64_t e, LocalTime &o, void *) {
  time_t t = (time_t) e;
  struct tm tm;
  if (localtime_r(&t, &tm) == nullptr) return false;
  o = {tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_wday};
  return true;
}
static const Clock CK{&host_local, nullptr};

// Local wall time to epoch (unambiguous times only).
static int64_t lt(int y, int mo, int d, int h, int mi, int s = 0) {
  struct tm tm{};
  tm.tm_year = y - 1900;
  tm.tm_mon = mo - 1;
  tm.tm_mday = d;
  tm.tm_hour = h;
  tm.tm_min = mi;
  tm.tm_sec = s;
  tm.tm_isdst = -1;
  return (int64_t) mktime(&tm);
}
static void fmt_local(int64_t e, char *b, size_t n) {
  LocalTime x;
  host_local(e, x, nullptr);
  snprintf(b, n, "%04d-%02d-%02d %02d:%02d", x.year, x.month, x.day, x.hour, x.minute);
}

static Ctx ready_ctx() { return Ctx{}; }
// The byte after `wanted` in the saved relay record was the removed Service hold: a record saved by an older image
// may still hold 1 there. The record keeps that layout and the byte is ignored.
static_assert(offsetof(Record, trip_bits) == 6, "the saved relay record layout changed");
static void old_hold_byte(Record &r) { reinterpret_cast<uint8_t *>(&r)[5] = 1; }

// New schedule path: resolver + arbiter + controller, as the glue wires them.
struct SchedSim {
  Controller c;
  MockIo io;
  Scheduler s;
  DailySlot slots[2]{{false, 0, 0, 0}, {false, 0, 0, 0}};
  Ctx ctx = ready_ctx();
  int on_req{0}, off_req{0};
  uint64_t mono{100000};
  Event ev[96];

  uint32_t cfg() const {
    uint32_t h = 2166136261u;
    for (const auto &sl : slots) {
      h = hash_mix(h, sl.enabled);
      h = hash_mix(h, sl.on_min);
      h = hash_mix(h, sl.off_min);
      h = hash_mix(h, sl.days);
    }
    return h;
  }
  void tick(int64_t now) {
    int n = 0;
    for (int k = 0; k < 2; k++) n += daily_events(CK, slots[k], (uint8_t) k, now, 8, 0, ev + n, 96 - n);
    Pick p;
    auto r = s.step(ev, n, now, true, cfg(), c.user_acted, p);
    mono += 10000;
    if (r == Scheduler::ACT) {
      (p.ev.on ? on_req : off_req)++;
      c.request(p.ev.on, Source::SCHEDULE, mono, ctx, io);
    }
  }
  void run(int64_t from, int64_t to, int step) {
    for (int64_t t = from; t <= to; t += step) tick(t);
  }
};

static void old_slot1(oldlogic::SchedEnv &env, int onh, int onm, int offh, int offm, size_t days) {
  env.schedule_enabled.state = true;
  env.sched_on_hour.state = (float) onh;
  env.sched_on_minute.state = (float) onm;
  env.sched_off_hour.state = (float) offh;
  env.sched_off_minute.state = (float) offm;
  env.sched_days.idx = days;
}
static void old_run(oldlogic::SchedEnv &env, int64_t from, int64_t to, int step) {
  for (int64_t t = from; t <= to; t += step) {
    env.ntp_time.t = (time_t) t;
    oldlogic::schedule_tick(env);
  }
}

// ---------------------------------------------------------------------------------------------------------------
// Reproductions (section 1). "old" tests pass when the old code shows the reported failure.

// 08:00 ON, 08:01 OFF
TEST(repro_old_0800_on_0801_off_misses_off) {
  oldlogic::SchedEnv env;
  old_slot1(env, 8, 0, 8, 1, 0);
  old_run(env, lt(2026, 6, 10, 7, 59), lt(2026, 6, 10, 8, 1, 50), 10);
  CHECK(env.relay.on_calls == 1);
  CHECK(env.relay.off_calls == 0);
}
TEST(repro_new_0800_on_0801_off_both_run) {
  SchedSim s;
  s.slots[0] = {true, 8 * 60, 8 * 60 + 1, 0};
  s.run(lt(2026, 6, 10, 7, 59), lt(2026, 6, 10, 8, 1, 50), 10);
  CHECK(s.on_req == 1);
  CHECK(s.off_req == 1);
  CHECK(!s.c.cmd);
}

// Mon-Fri 22:00 ON / 06:00 OFF over a weekend (2026-06-12 is a Friday)
TEST(repro_old_monfri_overnight_on_through_saturday) {
  oldlogic::SchedEnv env;
  old_slot1(env, 22, 0, 6, 0, 1);
  old_run(env, lt(2026, 6, 12, 21, 50), lt(2026, 6, 13, 6, 30), 60);
  CHECK(env.relay.on_calls == 1);
  CHECK(env.relay.state);  // still on Saturday 06:30
}
TEST(repro_new_monfri_overnight_off_saturday_0600) {
  SchedSim s;
  s.slots[0] = {true, 22 * 60, 6 * 60, 1};
  s.run(lt(2026, 6, 12, 21, 50), lt(2026, 6, 13, 5, 59), 60);
  CHECK(s.c.cmd);
  s.run(lt(2026, 6, 13, 6, 0), lt(2026, 6, 15, 7, 0), 60);
  CHECK(!s.c.cmd);
  CHECK(s.on_req == 1);   // no ON on Saturday or Sunday evening
  CHECK(s.off_req == 1);  // and no OFF on Monday 06:00 (Sunday has no ON)
}

// 02:30 ON, manual OFF, next evaluation at 04:00 on both 2026 clock-change dates of the test zone
static int old_dst_case(int mo, int d) {
  oldlogic::SchedEnv env;
  old_slot1(env, 2, 30, 23, 0, 0);
  old_run(env, lt(2026, mo, d, 2, 0), lt(2026, mo, d, 2, 30, 30), 30);
  if (env.relay.on_calls != 1) return -1;
  env.relay.turn_off();  // manual OFF
  int before = env.relay.on_calls;
  env.ntp_time.t = (time_t) lt(2026, mo, d, 4, 0);
  oldlogic::schedule_tick(env);
  return env.relay.on_calls - before;
}
TEST(repro_old_dst_0230_on_replayed_both_dates) {
  CHECK(old_dst_case(3, 29) == 1);
  CHECK(old_dst_case(10, 25) == 1);
}
static int new_dst_case(int mo, int d) {
  SchedSim s;
  s.slots[0] = {true, 2 * 60 + 30, 23 * 60, 0};
  s.run(lt(2026, mo, d, 2, 0), lt(2026, mo, d, 2, 30, 30), 30);
  if (s.on_req != 1) return -1;
  s.c.request(false, Source::USER, s.mono, s.ctx, s.io);
  s.tick(lt(2026, mo, d, 4, 0));
  return s.on_req - 1;
}
TEST(repro_new_dst_0230_on_not_replayed) {
  CHECK(new_dst_case(3, 29) == 0);
  CHECK(new_dst_case(10, 25) == 0);
}

// 20:00 OFF, clock corrected to 19:59
TEST(repro_old_clock_back_replays_on) {
  oldlogic::SchedEnv env;
  old_slot1(env, 8, 0, 20, 0, 0);
  old_run(env, lt(2026, 6, 10, 7, 59), lt(2026, 6, 10, 20, 0, 30), 30);
  CHECK(env.relay.off_calls == 1);
  int on_before = env.relay.on_calls;
  env.ntp_time.t = (time_t) lt(2026, 6, 10, 19, 59);
  oldlogic::schedule_tick(env);
  CHECK(env.relay.on_calls == on_before + 1);
}
TEST(repro_new_clock_back_replays_nothing) {
  SchedSim s;
  s.slots[0] = {true, 8 * 60, 20 * 60, 0};
  s.run(lt(2026, 6, 10, 7, 59), lt(2026, 6, 10, 20, 0, 30), 30);
  CHECK(s.off_req == 1);
  int on_before = s.on_req;
  s.run(lt(2026, 6, 10, 19, 59), lt(2026, 6, 10, 20, 0, 30), 10);
  CHECK(s.on_req == on_before);
  CHECK(!s.c.cmd);
  s.tick(lt(2026, 6, 10, 19, 59, 30));
  CHECK(s.s.clock == ClockState::STEPPED_BACK);
}

// recovery enabled, overvoltage while ON, another OFF while open, one cached 230 V value
TEST(repro_old_recovery_on_after_20s_despite_off) {
  oldlogic::RecoveryEnv env;
  env.voltage_auto_recovery.state = true;
  env.voltage_limit_high.state = 280;
  env.voltage_limit_low.state = 180;
  env.relay.state = true;
  env.voltage.state = 290;
  oldlogic::overvoltage_press(env);
  env.relay.turn_off();       // another OFF while open
  env.voltage.state = 230;    // one cached value, never refreshed
  oldlogic::recovery_tick(env);  // +0 s
  CHECK(!env.relay.state);
  oldlogic::recovery_tick(env);  // +10 s
  CHECK(!env.relay.state);
  oldlogic::recovery_tick(env);  // +20 s
  CHECK(env.relay.state);
  CHECK(env.send_alert.calls == 1);
}
TEST(repro_new_recovery_cancelled_by_off_and_needs_fresh_frames) {
  MockIo io;
  Ctx c = ready_ctx();
  Controller k;
  uint64_t t = 100000;
  k.request(true, Source::USER, t, c, io);
  k.trip(F_OVERVOLT, 290, 1, 200, 40, 0, true, t, c, io);
  CHECK(k.vperm);
  k.request(false, Source::USER, t + 500, c, io);  // redundant OFF cancels the permission
  CHECK(!k.vperm);
  Decision d{};
  bool asked = false;
  for (uint64_t x = t + 2000; x <= t + 60000; x += 2000) asked |= k.recovery_frame(230, 180, 280, true, x, c, io, d);
  CHECK(!asked);
  CHECK(!k.cmd);
  // Without the OFF: one cached value (a single frame) is not 30 s of fresh frames.
  Controller k2;
  MockIo io2;
  k2.request(true, Source::USER, t, c, io2);
  k2.trip(F_OVERVOLT, 290, 1, 200, 40, 0, true, t, c, io2);
  asked = k2.recovery_frame(230, 180, 280, true, t + 2000, c, io2, d);
  for (uint64_t x = t + 3000; x <= t + 23000; x += 1000) asked |= k2.tick(x, c, io2) && k2.cmd;
  CHECK(!asked);
  CHECK(!k2.cmd);
}

// 32-bit uptime just wrapped, last sample 65,656 ms old
TEST(repro_old_meter_fault_blind_after_wrap) {
  oldlogic::MeterEnv env;
  env.now_ms = 1000;  // 1 s after the 32-bit wrap
  env.meter_last_ms = (uint32_t) (env.now_ms - 65656u);
  env.ntc_temperature.state = 30;
  CHECK(oldlogic::meter_fault(env) == false);
}
TEST(repro_new_meter_fault_after_wrap) {
  Inputs in;
  uint64_t now = (1ull << 32) + 1000;
  in.on_frame(230, 0.1f, 20, now - 65656);
  in.on_temp(30, now - 5000);
  Protection p;
  CHECK(p.evaluate(in, Limits{3000, 13, 95, 253, 207}, now) & F_METER);
}

// simulated 24-bit wrap with 100 kWh saved
TEST(repro_old_lifetime_falls_at_wrap) {
  oldlogic::EnergyEnv env;
  env.energy_saved = 100.0f;
  env.energy.state = 3528.346f;
  float before = oldlogic::energy_total(env);
  env.energy.state = 0.0f;
  float after = oldlogic::energy_total(env);
  CHECK(before > 3628.0f);
  CHECK(after < 100.01f);
}
TEST(repro_new_lifetime_continues_over_wrap) {
  OldTotals o{};
  o.energy_saved = 100.0f;
  Accounting a;
  a.c = migrate_totals(o);
  EnergyCounter ec;
  uint64_t t = 10000;
  // Count up to just below the 24-bit wrap with plausible 2 s steps: start from a baseline near the top.
  ec.have = true;
  ec.last_raw = COUNTER_MOD - 5;
  ec.last_ms = t;
  double before = a.kwh_total();
  a.add(ec.feed((float) ((COUNTER_MOD - 1) / PULSES_PER_KWH), t + 2000), 0.15f);
  a.add(ec.feed((float) (3 / PULSES_PER_KWH), t + 4000), 0.15f);  // wrapped: 1 + 3 pulses
  CHECK(ec.wraps == 1);
  CHECK(a.c.pulses - (uint64_t) std::llround(100.0 * PULSES_PER_KWH) == 4 + 4);
  CHECK(a.kwh_total() > before);
}

// ---------------------------------------------------------------------------------------------------------------
// Controller
static Ctx deny_ctx(Reason r) {
  Ctx c = ready_ctx();
  if (r == Reason::CUTOFF) c.faults = F_OVERHEAT;
  if (r == Reason::WAIT_METER) c.ready = Ready::WAIT_METER;
  if (r == Reason::TEMP_STALE) c.ready = Ready::TEMP_STALE;
  if (r == Reason::VOLTAGE_RANGE) c.volt_ok = false;
  if (r == Reason::BUTTON_LOCK) c.button_lock = true;
  if (r == Reason::MIN_OFF) c.min_off_ms = 600000;
  return c;
}

TEST(ctrl_denied_on_writes_pin_zero_times_every_reason) {
  const Reason rs[] = {Reason::CUTOFF,      Reason::WAIT_METER,  Reason::TEMP_STALE, Reason::VOLTAGE_RANGE,
                       Reason::TRIP_LATCHED, Reason::MANUAL_STOP, Reason::TIMED_OFF,  Reason::BUTTON_LOCK,
                       Reason::MIN_OFF};
  for (Reason r : rs) {
    Controller k;
    MockIo io;
    bool automatic = r == Reason::MANUAL_STOP || r == Reason::TIMED_OFF;
    Source src = automatic ? Source::SCHEDULE : Source::BUTTON;
    if (r == Reason::TRIP_LATCHED) k.rec.trip_bits = F_OVERLOAD;
    if (r == Reason::MANUAL_STOP) k.rec.reserved = RF_MANUAL_STOP;
    if (r == Reason::TIMED_OFF) k.ret_active = true;
    Decision d = k.request(true, src, 1000, deny_ctx(r), io);
    CHECK(!d.accepted);
    CHECK(d.reason == r);
    CHECK(io.writes() == 0);
    CHECK(io.saves == 0);
    CHECK(!k.cmd);
  }
  // Power cycle from OFF
  Controller k;
  MockIo io;
  Decision d = k.power_cycle(Source::CYCLE, 10000, 1000, ready_ctx(), io);
  CHECK(!d.accepted && d.reason == Reason::NOT_ON);
  CHECK(io.writes() == 0);
  // Boot ON dropped after 60 s without inputs
  Controller kb;
  MockIo iob;
  Ctx nc = ready_ctx();
  nc.ready = Ready::WAIT_METER;
  kb.boot(true, true, 0, nc, iob);
  for (uint64_t t = 1000; t <= 70000; t += 1000) kb.tick(t, nc, iob);
  CHECK(!kb.boot_pending);
  CHECK(iob.pin_on == 0);
  CHECK(kb.last.reason == Reason::BOOT_TIMEOUT);
}

TEST(ctrl_off_always_writes_pin) {
  Controller k;
  MockIo io;
  k.request(false, Source::SCHEDULE, 1000, ready_ctx(), io);
  CHECK(io.pin_off == 1);
  k.request(false, Source::SCHEDULE, 2000, ready_ctx(), io);
  CHECK(io.pin_off == 2);
  CHECK(io.saves == 0);  // nothing changed: no flash write
}

TEST(ctrl_on_saves_before_pin_off_pins_before_save) {
  Controller k;
  MockIo io;
  k.request(true, Source::USER, 1000, ready_ctx(), io);
  CHECK(io.ops == "S1");
  CHECK(io.last.wanted == 1 && io.last.closes == 1);
  io.clear();
  k.request(false, Source::USER, 2000, ready_ctx(), io);
  CHECK(io.ops == "0S");
  io.clear();
  k.request(true, Source::USER, 3000, ready_ctx(), io);
  io.clear();
  k.trip(F_OVERLOAD, 230, 14, 3300, 40, 1765000000, false, 4000, ready_ctx(), io);
  CHECK(io.ops == "0S");
  CHECK(io.last.trip_bits == F_OVERLOAD && io.last.wanted == 0);
}

TEST(ctrl_closes_count_commanded_closes_only) {
  Controller k;
  MockIo io;
  k.request(true, Source::USER, 1000, ready_ctx(), io);
  k.request(true, Source::USER, 2000, ready_ctx(), io);  // already on
  CHECK(k.rec.closes == 1);
  CHECK(io.pin_on == 1);
  k.request(false, Source::USER, 3000, ready_ctx(), io);
  k.request(true, Source::BUTTON, 4000, ready_ctx(), io);
  CHECK(k.rec.closes == 2);
}

// A latched trip blocks every ON, also by hand, until "Reset trip"; the reset needs the relay off, ready
// inputs, no cut-off and the temperature 10 C below the limit.
TEST(ctrl_latch_blocks_every_on_until_reset_trip) {
  Controller k;
  MockIo io;
  Ctx c = ready_ctx();
  k.request(true, Source::USER, 1000, c, io);
  k.trip(F_OVERHEAT, 230, 1, 200, 99, 0, true, 2000, c, io);
  CHECK(k.rec.trip_bits == F_OVERHEAT && k.latched());
  CHECK(!k.vperm);  // not a voltage trip
  const Source all[] = {Source::USER,  Source::BUTTON, Source::SCHEDULE,  Source::BOOT,
                        Source::TIMER, Source::CYCLE,  Source::VRECOVERY, Source::CLOCK_STOP};
  io.clear();
  for (Source s : all) {
    Decision d = k.request(true, s, 100000, c, io);
    CHECK(!d.accepted && d.reason == Reason::TRIP_LATCHED);
  }
  CHECK(io.writes() == 0);
  CHECK(k.reset_trip(100000, c, 90, 95, io).reason == Reason::RESET_HOT);  // 90 > 95 - 10
  Ctx f = c;
  f.faults = F_OVERHEAT;
  CHECK(k.reset_trip(100000, f, 80, 95, io).reason == Reason::CUTOFF);
  Ctx w = c;
  w.ready = Ready::TEMP_STALE;
  CHECK(k.reset_trip(100000, w, 80, 95, io).reason == Reason::TEMP_STALE);
  CHECK(k.reset_trip(100000, c, NAN, 95, io).reason == Reason::RESET_HOT);
  CHECK(k.reset_trip(100000, c, 85, 200, io).accepted);  // limit clamped to 95: 85 is 10 C below
  CHECK(io.writes() == 0 && !k.cmd);                      // the reset never switches
  CHECK(!k.latched() && k.rec.trip_bits == F_OVERHEAT);   // last trip kept for display
  CHECK(io.last.reserved & RF_TRIP_RESET);
  CHECK(k.last.reset && k.last.accepted);
  CHECK(k.reset_trip(100000, c, 20, 95, io).reason == Reason::NOT_LATCHED);
  // The reset does not resume automatic operation: a schedule or timer start needs a deliberate ON first.
  CHECK(io.last.reserved & RF_MANUAL_STOP);
  CHECK(k.request(true, Source::SCHEDULE, 100000, c, io).reason == Reason::MANUAL_STOP);
  CHECK(k.request(true, Source::BUTTON, 100000, c, io).accepted);
  CHECK(k.reset_trip(100000, c, 20, 95, io).reason == Reason::NOT_LATCHED);
  k.trip(F_OVERLOAD, 230, 14, 3300, 40, 0, false, 110000, c, io);  // a new trip latches again
  CHECK(k.latched() && !(io.last.reserved & RF_TRIP_RESET));
  Controller on;
  MockIo io2;
  on.request(true, Source::USER, 1000, c, io2);
  on.trip(F_OVERLOAD, 230, 14, 3300, 40, 0, false, 2000, c, io2);
  on.request(true, Source::USER, 3000, c, io2);
  on.rec.reserved |= RF_TRIP_RESET;
  on.cmd = true;
  CHECK(on.reset_trip(4000, c, 20, 95, io2).reason == Reason::NOT_LATCHED);
  on.rec.reserved &= ~RF_TRIP_RESET;
  CHECK(on.reset_trip(4000, c, 20, 95, io2).reason == Reason::RESET_NOT_OFF);
  char b[96];
  Controller::entry_text(k.log[(k.log_head + 16 - 2) % 16], b, sizeof(b));
  CHECK(strcmp(b, "trip reset by user: denied (no trip latched)") == 0);
}

TEST(ctrl_latch_survives_reboot_and_blocks_boot_on) {
  Controller k;
  MockIo io;
  k.request(true, Source::USER, 1000, ready_ctx(), io);
  k.trip(F_OVERLOAD, 230, 14, 3300, 40, 0, false, 2000, ready_ctx(), io);
  Controller k2;  // reboot: record loaded
  k2.rec = io.last;
  MockIo io2;
  k2.boot(true, true, 0, ready_ctx(), io2);
  k2.tick(1000, ready_ctx(), io2);
  CHECK(!k2.cmd);
  CHECK(io2.pin_on == 0);
  CHECK(k2.last.reason == Reason::TRIP_LATCHED);
  // A reset survives too.
  k2.reset_trip(2000, ready_ctx(), 30, 95, io2);
  Controller k3;
  k3.rec = io2.last;
  CHECK(!k3.latched());
}

TEST(ctrl_power_on_state_only_after_power_on_reset) {
  Record saved = Controller::blank();
  saved.wanted = 1;
  {  // power-on reset with a saved ON: switches on when ready
    Controller k;
    k.rec = saved;
    MockIo io;
    k.boot(true, true, 0, ready_ctx(), io);
    k.tick(1000, ready_ctx(), io);
    CHECK(k.cmd && io.pin_on == 1);
  }
  {  // any other reset: stays off, the pin is written off, the reason is logged
    Controller k;
    k.rec = saved;
    MockIo io;
    k.boot(true, false, 0, ready_ctx(), io);
    for (uint64_t t = 1000; t < 70000; t += 1000) k.tick(t, ready_ctx(), io);
    CHECK(!k.cmd && io.pin_on == 0 && io.pin_off == 1);
    CHECK(k.rec.wanted == 0 && io.last.wanted == 0);
    CHECK(k.last.src == Source::BOOT && !k.last.accepted && k.last.reason == Reason::NOT_POWER_ON);
  }
  const uint32_t flags[] = {RF_TIMED_RUN, RF_RETURN_PENDING};
  for (uint32_t f : flags) {  // a timed run or a power cycle interrupted by the reset: stays off
    Controller k;
    k.rec = saved;
    k.rec.reserved = f;
    MockIo io;
    k.boot(true, true, 0, ready_ctx(), io);
    for (uint64_t t = 1000; t < 70000; t += 1000) k.tick(t, ready_ctx(), io);
    CHECK(!k.cmd && io.pin_on == 0 && k.boot_interrupted);
    CHECK(k.last.reason == Reason::INTERRUPTED);
    CHECK(!(io.last.reserved & f));  // cleared and saved
  }
  {  // power-on state "On" after a manual stop: the manual stop blocks it too
    Controller k;
    k.rec = Controller::blank();
    k.rec.reserved = RF_MANUAL_STOP;
    MockIo io;
    k.boot(true, true, 0, ready_ctx(), io);
    k.tick(1000, ready_ctx(), io);
    CHECK(!k.cmd && io.pin_on == 0 && k.last.reason == Reason::MANUAL_STOP);
  }
  {  // power return with the voltage outside the limits: waits, then gives up at 60 s
    Controller k;
    k.rec = saved;
    MockIo io;
    Ctx v = ready_ctx();
    v.volt_ok = false;
    k.boot(true, true, 0, v, io);
    for (uint64_t t = 1000; t < 30000; t += 1000) k.tick(t, v, io);
    CHECK(k.boot_pending && !k.cmd);
    k.tick(31000, ready_ctx(), io);
    CHECK(k.cmd);
    Controller k2;
    k2.rec = saved;
    MockIo io2;
    k2.boot(true, true, 0, v, io2);
    for (uint64_t t = 1000; t < 70000; t += 1000) k2.tick(t, v, io2);
    CHECK(!k2.cmd && !k2.boot_pending && k2.last.reason == Reason::VOLTAGE_RANGE);
  }
}

// A relay held on through the planned upload restart is driven on at once, without a
// close, and opens when the meter and the temperature are not ready within 30 s; only a software reset keeps it.
TEST(ctrl_kept_through_upload_restart) {
  Record on = Controller::blank();
  on.wanted = 1;
  on.closes = 7;
  Ctx wait = ready_ctx();
  wait.ready = Ready::TEMP_STALE;
  {  // inputs never ready: on at once, open at 30 s with its reason, nothing before
    Controller k;
    k.rec = on;
    MockIo io;
    k.boot(BootKind::SOFTWARE, true, 0, wait, io, kept_through_restart(BootKind::SOFTWARE, true));
    CHECK(k.cmd && io.ops == "1" && k.kept_pending && k.rec.closes == 7 && !k.pending_start());
    for (uint64_t t = 1000; t < KEPT_WAIT_MS; t += 1000) k.tick(t, wait, io);
    CHECK(k.cmd && io.pin_off == 0);
    k.tick(KEPT_WAIT_MS, wait, io);
    CHECK(!k.cmd && io.pin_off == 1 && !k.kept_pending && k.last.reason == Reason::KEPT_TIMEOUT && k.rec.wanted == 0);
  }
  {  // inputs ready in time: stays on, no later timeout
    Controller k;
    k.rec = on;
    MockIo io;
    k.boot(BootKind::SOFTWARE, true, 0, wait, io, true);
    k.tick(9000, ready_ctx(), io);
    CHECK(k.cmd && !k.kept_pending);
    for (uint64_t t = 10000; t < 120000; t += 1000) k.tick(t, wait, io);
    CHECK(k.cmd && io.pin_off == 0 && io.pin_on == 1);
  }
  {  // a cut-off while waiting opens at once and ends the wait
    Controller k;
    k.rec = on;
    MockIo io;
    k.boot(BootKind::SOFTWARE, true, 0, wait, io, true);
    k.trip(F_OVERLOAD, 230, 18, 4000, 40, 0, false, 2000, wait, io);
    CHECK(!k.cmd && !k.kept_pending && io.pin_off == 1);
  }
  {  // no meter frame after the restart: the meter fault cut-off (counted from boot) trips and latches at 5 s
    Controller k;
    k.rec = on;
    MockIo io;
    Protection p;
    Inputs in;
    Limits lim{3000, 13, 95, 253, 207};
    k.boot(BootKind::SOFTWARE, true, 0, wait, io, true);
    CHECK(!(p.evaluate(in, lim, METER_FAULT_MS) & F_METER) && k.cmd);
    uint8_t b = p.evaluate(in, lim, METER_FAULT_MS + 1);
    CHECK(b & F_METER);
    k.trip(b, NAN, NAN, NAN, NAN, 0, false, METER_FAULT_MS + 1, wait, io);
    CHECK(!k.cmd && k.latched() && !k.kept_pending);
  }
  // only a software reset with the pad held keeps it
  CHECK(kept_through_restart(BootKind::SOFTWARE, true) && !kept_through_restart(BootKind::SOFTWARE, false) &&
        !kept_through_restart(BootKind::CRASH, true) && !kept_through_restart(BootKind::POWER_ON, true));
  {  // crash with the hold flag passed anyway: off at once
    Controller k;
    k.rec = on;
    MockIo io;
    k.boot(BootKind::CRASH, true, 0, ready_ctx(), io, true);
    CHECK(!k.cmd && io.pin_on == 0 && !k.kept_pending);
  }
  {  // a timed or scheduled run is not kept (its deadline is lost), as after any other restart
    Controller k;
    k.rec = on;
    k.rec.reserved = RF_TIMED_RUN;
    MockIo io;
    k.boot(BootKind::SOFTWARE, true, 0, ready_ctx(), io, true);
    CHECK(!k.cmd && io.pin_on == 0 && !k.kept_pending);
  }
}

// A software restart restores the state from before it when every gate passes; a crash restart
// stays off; a failed save never gives permission.
TEST(ctrl_restart_kinds_rule) {
  Record on = Controller::blank();
  on.wanted = 1;
  {  // software restart, relay was on, gates pass: back on once ready
    Controller k;
    k.rec = on;
    MockIo io;
    k.boot(BootKind::SOFTWARE, sw_restore_wanted(on, true), 0, ready_ctx(), io);
    k.tick(12000, ready_ctx(), io);
    CHECK(k.cmd && io.pin_on == 1 && k.last.src == Source::BOOT);
  }
  {  // software restart, but the pin was already off (a trip whose save failed): stays off
    Controller k;
    k.rec = on;
    MockIo io;
    k.boot(BootKind::SOFTWARE, sw_restore_wanted(on, false), 0, ready_ctx(), io);
    for (uint64_t t = 1000; t < 70000; t += 1000) k.tick(t, ready_ctx(), io);
    CHECK(!k.cmd && io.pin_on == 0);
  }
  const uint32_t blockers[] = {RF_MANUAL_STOP, RF_TIMED_RUN, RF_RETURN_PENDING};
  for (uint32_t f : blockers) {  // manual stop, interrupted timed or scheduled run, power cycle off phase
    Controller k;
    k.rec = on;
    k.rec.reserved = f;
    MockIo io;
    k.boot(BootKind::SOFTWARE, sw_restore_wanted(k.rec, true), 0, ready_ctx(), io);
    for (uint64_t t = 1000; t < 70000; t += 1000) k.tick(t, ready_ctx(), io);
    CHECK(!k.cmd && io.pin_on == 0);
  }
  {  // latched trip, uncommissioned unit, gate never passing: stays off. A record an older image saved with Service
     // hold on is restored as usual (the byte is ignored).
    Controller h;
    h.rec = on;
    old_hold_byte(h.rec);
    Controller t;
    t.rec = on;
    t.rec.trip_bits = F_OVERHEAT;
    Controller u;
    u.rec = on;
    Controller g;
    g.rec = on;
    MockIo io1, io2, io3, io4;
    Ctx unc = ready_ctx();
    unc.commissioned = false;
    Ctx hot = ready_ctx();
    hot.faults = F_OVERHEAT;
    h.boot(BootKind::SOFTWARE, true, 0, ready_ctx(), io1);
    t.boot(BootKind::SOFTWARE, true, 0, ready_ctx(), io2);
    u.boot(BootKind::SOFTWARE, true, 0, unc, io3);
    g.boot(BootKind::SOFTWARE, true, 0, hot, io4);
    for (uint64_t ms = 1000; ms < 70000; ms += 1000) {
      h.tick(ms, ready_ctx(), io1);
      t.tick(ms, ready_ctx(), io2);
      u.tick(ms, unc, io3);
      g.tick(ms, hot, io4);
    }
    CHECK(h.cmd && io1.pin_on == 1);
    CHECK(!t.cmd && !u.cmd && !g.cmd);
    CHECK(io2.pin_on + io3.pin_on + io4.pin_on == 0);
    CHECK(t.last.reason == Reason::TRIP_LATCHED);
    CHECK(u.last.reason == Reason::NOT_COMMISSIONED && g.last.reason == Reason::CUTOFF);
  }
  {  // crash restart: off, saved off, logged; a second crash keeps it off (no chatter)
    Controller k;
    k.rec = on;
    MockIo io;
    k.boot(BootKind::CRASH, true, 0, ready_ctx(), io);
    for (uint64_t t = 1000; t < 70000; t += 1000) k.tick(t, ready_ctx(), io);
    CHECK(!k.cmd && io.pin_on == 0 && io.last.wanted == 0 && k.last.reason == Reason::NOT_POWER_ON);
    Controller k2;
    k2.rec = io.last;
    MockIo io2;
    k2.boot(BootKind::SOFTWARE, sw_restore_wanted(k2.rec, true), 0, ready_ctx(), io2);
    for (uint64_t t = 1000; t < 70000; t += 1000) k2.tick(t, ready_ctx(), io2);
    CHECK(!k2.cmd && io2.pin_on == 0);
  }
  {  // the restore save fails: no close, no later retry
    Controller k;
    k.rec = on;
    MockIo io;
    k.boot(BootKind::SOFTWARE, true, 0, ready_ctx(), io);
    io.save_ok = false;
    k.tick(12000, ready_ctx(), io);
    io.save_ok = true;
    for (uint64_t t = 13000; t < 70000; t += 1000) k.tick(t, ready_ctx(), io);
    CHECK(!k.cmd && io.pin_on == 0);
  }
}

// A vetoable change keeps the old state when its save fails; a protective one takes effect, shows a storage
// fault and is saved again by the tick.
TEST(ctrl_failed_saves_never_permit) {
  Ctx c = ready_ctx();
  Controller k;
  MockIo io;
  k.request(true, Source::USER, 1000, c, io);
  io.save_ok = false;
  k.request(false, Source::USER, 2000, c, io);
  CHECK(!k.cmd && io.pin_off == 1 && k.store_fault() && io.durable.wanted == 1);
  k.tick(3000, c, io);
  CHECK(k.store_fault());
  io.save_ok = true;
  k.tick(13000, c, io);
  CHECK(!k.store_fault() && io.durable.wanted == 0 && (io.durable.reserved & RF_MANUAL_STOP));
}

TEST(ctrl_cycle_return_and_cancellation) {
  Ctx c = ready_ctx();
  {  // normal return
    Controller k;
    MockIo io;
    k.request(true, Source::USER, 1000, c, io);
    CHECK(k.power_cycle(Source::CYCLE, 10000, 2000, c, io).accepted);
    CHECK(!k.cmd);
    CHECK(io.last.reserved & RF_RETURN_PENDING);
    CHECK(!(io.last.reserved & RF_MANUAL_STOP));
    k.tick(11000, c, io);
    CHECK(!k.cmd);
    CHECK(!k.request(true, Source::SCHEDULE, 11500, c, io).accepted);  // off phase: no other automatic ON
    CHECK(k.last.reason == Reason::TIMED_OFF);
    k.tick(12000, c, io);
    CHECK(k.cmd);
    CHECK(!(io.last.reserved & RF_RETURN_PENDING));
  }
  {  // an ON by hand during the off phase is accepted and ends the cycle
    Controller k;
    MockIo io;
    k.request(true, Source::USER, 1000, c, io);
    k.power_cycle(Source::CYCLE, 10000, 2000, c, io);
    CHECK(k.request(true, Source::USER, 5000, c, io).accepted);
    CHECK(!k.ret_active);
  }
  {  // newer OFF cancels
    Controller k;
    MockIo io;
    k.request(true, Source::USER, 1000, c, io);
    k.power_cycle(Source::CYCLE, 10000, 2000, c, io);
    k.request(false, Source::USER, 5000, c, io);
    for (uint64_t t = 6000; t < 30000; t += 1000) k.tick(t, c, io);
    CHECK(!k.cmd);
    CHECK(io.pin_on == 1);
  }
  {  // "Cancel pending ON" cancels and clears the saved flag
    Controller k;
    MockIo io;
    k.request(true, Source::USER, 1000, c, io);
    k.power_cycle(Source::CYCLE, 10000, 2000, c, io);
    CHECK(k.cancel_pending_on(io));
    CHECK(!(io.last.reserved & RF_RETURN_PENDING));
    for (uint64_t t = 3000; t < 30000; t += 1000) k.tick(t, c, io);
    CHECK(!k.cmd && io.pin_on == 1);
  }
  {  // a fault during the off phase: the return is refused, no pin write, flag cleared
    Controller k;
    MockIo io;
    k.request(true, Source::USER, 1000, c, io);
    k.power_cycle(Source::CYCLE, 10000, 2000, c, io);
    Ctx f = c;
    f.faults = F_UNDERVOLT;
    io.clear();
    k.tick(12000, f, io);
    CHECK(!k.cmd && io.pin_on == 0);
    CHECK(!k.ret_active);
    CHECK(!(io.last.reserved & RF_RETURN_PENDING));
    k.tick(13000, c, io);
    CHECK(!k.cmd);
  }
  {  // trip latched meanwhile refuses the return
    Controller k;
    MockIo io;
    k.request(true, Source::USER, 1000, c, io);
    k.power_cycle(Source::CYCLE, 10000, 2000, c, io);
    k.rec.trip_bits = F_OVERLOAD;
    k.tick(12000, c, io);
    CHECK(!k.cmd);
  }
  {  // not shorter than the minimum off time
    Controller k;
    MockIo io;
    Ctx m = c;
    m.min_off_ms = 60000;
    k.request(true, Source::USER, 70000, m, io);
    CHECK(k.power_cycle(Source::CYCLE, 10000, 71000, m, io).reason == Reason::MIN_OFF);
    CHECK(k.cmd && io.pin_off == 0);
    CHECK(k.power_cycle(Source::CYCLE, 60000, 72000, m, io).accepted);
  }
  {  // a short press while off with the return pending cancels it and sets the manual stop
    Controller k;
    MockIo io;
    k.request(true, Source::USER, 1000, c, io);
    k.power_cycle(Source::CYCLE, 10000, 2000, c, io);
    CHECK(k.button_press(3000, c, io).accepted);
    CHECK(!k.cmd && !k.ret_active && k.manual_stop() && io.pin_on == 1);
    for (uint64_t t = 4000; t < 30000; t += 1000) k.tick(t, c, io);
    CHECK(!k.cmd);
    CHECK(k.button_press(31000, c, io).accepted && k.cmd);  // a plain toggle otherwise
    CHECK(k.button_press(32000, c, io).accepted && !k.cmd);
  }
  {  // not while the timer runs
    Controller k;
    MockIo io;
    k.request(true, Source::USER, 1000, c, io);
    k.start_timer(false, 60000, 1500, io);
    CHECK(k.power_cycle(Source::CYCLE, 10000, 2000, c, io).reason == Reason::TIMER_BUSY);
    CHECK(k.cmd);
  }
  {  // reboot drops the return: the record says off with the return pending
    Controller k;
    MockIo io;
    k.request(true, Source::USER, 1000, c, io);
    k.power_cycle(Source::CYCLE, 10000, 2000, c, io);
    CHECK(io.last.wanted == 0);
    Controller k2;
    k2.rec = io.last;
    MockIo io2;
    k2.boot(true, true, 0, c, io2);
    for (uint64_t t = 1000; t < 30000; t += 1000) k2.tick(t, c, io2);
    CHECK(!k2.cmd && io2.pin_on == 0);
  }
}

TEST(ctrl_boot_on_waits_for_readiness_and_min_off) {
  Ctx nr = ready_ctx();
  nr.ready = Ready::WAIT_METER;
  Controller k;
  MockIo io;
  k.boot(true, true, 0, nr, io);
  for (uint64_t t = 1000; t <= 5000; t += 1000) k.tick(t, nr, io);
  CHECK(!k.cmd && io.pin_on == 0);
  Ctx ok = ready_ctx();
  k.tick(6000, ok, io);
  CHECK(k.cmd && io.pin_on == 1);
  // An OFF before readiness cancels the boot ON.
  Controller k2;
  MockIo io2;
  k2.boot(true, true, 0, nr, io2);
  k2.tick(1000, nr, io2);
  k2.request(false, Source::USER, 2000, nr, io2);
  k2.tick(3000, ok, io2);
  CHECK(!k2.cmd && io2.pin_on == 0);
  // Minimum off time counts from boot.
  Controller k3;
  MockIo io3;
  Ctx m = ready_ctx();
  m.min_off_ms = 90000;
  k3.boot(true, true, 0, m, io3);
  k3.tick(59000, m, io3);
  CHECK(!k3.cmd && k3.boot_pending);
  // The power-on ON expires at 60 s; a longer minimum off time is never shortened, the ON is dropped.
  k3.tick(60000, m, io3);
  CHECK(!k3.cmd && !k3.boot_pending && k3.last.reason == Reason::MIN_OFF);
  k3.tick(90000, m, io3);
  CHECK(!k3.cmd && io3.pin_on == 0);
  // A record with the old Service hold byte set does not drop it.
  Controller k4;
  MockIo io4;
  old_hold_byte(k4.rec);
  k4.boot(true, true, 0, nr, io4);
  k4.tick(2000, ok, io4);
  CHECK(k4.cmd && io4.pin_on == 1);
}

TEST(ctrl_min_off_time) {
  Controller k;
  MockIo io;
  Ctx c = ready_ctx();
  c.min_off_ms = 30000;
  k.request(true, Source::USER, 40000, c, io);
  k.request(false, Source::USER, 50000, c, io);
  Decision d = k.request(true, Source::USER, 60000, c, io);
  CHECK(!d.accepted && d.reason == Reason::MIN_OFF);
  d = k.request(true, Source::USER, 80000, c, io);
  CHECK(d.accepted);
}

// Cancelling a timed OFF whose flag clear is not saved (the put-back works): the timer is gone all the same (no OFF
// at its deadline), the flag stays in the record and on flash, and the caller learns that the clear was not saved.
TEST(timer_cancel_save_error_is_reported) {
  struct Flaky : MockIo {
    bool fail_next = false;
    bool save(const Record &r) override {
      if (fail_next) {
        fail_next = false;
        saves++;
        last = r;
        return false;
      }
      return MockIo::save(r);
    }
  } io;
  Ctx c = ready_ctx();
  Controller k;
  k.rec = Controller::blank();
  CHECK(k.request(true, Source::USER, 1000, c, io).accepted);
  CHECK(k.start_timer(false, 60000, 2000, io).accepted);
  io.fail_next = true;
  bool saved = true;
  CHECK(k.cancel_timer(io, &saved));
  CHECK(!saved);
  CHECK(!k.tmr_active && !k.store_fault());
  CHECK((k.rec.reserved & RF_TIMED_RUN) && (io.durable.reserved & RF_TIMED_RUN));
  k.tick(62000, c, io);
  CHECK(k.cmd && io.pin_off == 0);
  CHECK(k.start_timer(false, 60000, 63000, io).accepted);
  CHECK(k.cancel_timer(io, &saved) && saved);
  CHECK(!(io.durable.reserved & RF_TIMED_RUN));
}

TEST(ctrl_auto_off_once_per_close_marks_timed_run) {
  Controller k;
  MockIo io;
  Ctx c = ready_ctx();
  c.auto_off_ms = 60000;
  k.request(true, Source::USER, 1000, c, io);
  CHECK(io.last.reserved & RF_TIMED_RUN);  // saved before the pin write
  uint64_t at = k.off_at;
  k.request(true, Source::USER, 20000, c, io);  // repeated ON does not extend
  CHECK(k.off_at == at);
  k.tick(61000, c, io);
  CHECK(!k.cmd);
  CHECK(k.last.src == Source::AUTO_OFF);
  CHECK(!(io.last.reserved & RF_TIMED_RUN));
  CHECK(!k.manual_stop());  // an automatic OFF is not a manual stop
  for (uint64_t t = 62000; t < 200000; t += 1000) k.tick(t, c, io);
  CHECK(!k.cmd);  // no automatic ON afterwards
  k.request(true, Source::USER, 200000, c, io);
  k.trip(F_OVERLOAD, 230, 14, 3300, 40, 0, false, 210000, c, io);
  CHECK(!k.off_armed);
}

// An OFF by hand blocks every automatic ON until an ON by hand (or a timed ON started by hand).
TEST(ctrl_manual_stop) {
  Ctx c = ready_ctx();
  Controller k;
  MockIo io;
  k.request(false, Source::USER, 1000, c, io);  // already off: still a manual stop, saved
  CHECK(k.manual_stop() && (io.last.reserved & RF_MANUAL_STOP));
  const Source autos[] = {Source::SCHEDULE, Source::TIMER, Source::VRECOVERY, Source::CLOCK_STOP};
  for (Source s : autos) CHECK(k.request(true, s, 2000, c, io).reason == Reason::MANUAL_STOP);
  CHECK(k.request(true, Source::BUTTON, 3000, c, io).accepted);
  CHECK(!k.manual_stop() && !(io.last.reserved & RF_MANUAL_STOP));
  k.request(false, Source::SCHEDULE, 4000, c, io);
  k.request(false, Source::STANDBY, 4000, c, io);
  CHECK(!k.manual_stop());
  CHECK(k.request(true, Source::SCHEDULE, 5000, c, io).accepted);
  k.request(false, Source::BUTTON, 6000, c, io);
  CHECK(k.manual_stop());
  // A timed ON is refused under a manual stop and does not clear it; only a deliberate ON does.
  CHECK(k.start_timer(true, 10000, 7000, io).reason == Reason::MANUAL_STOP);
  CHECK(k.manual_stop() && !k.tmr_active);
  k.tick(17000, c, io);
  CHECK(!k.cmd);
}

// B: one-shot timer.
TEST(ctrl_timer_one_shot) {
  Ctx c = ready_ctx();
  {  // timed ON from off
    Controller k;
    MockIo io;
    CHECK(k.start_timer(true, 60000, 1000, io).accepted);
    CHECK(k.start_timer(true, 60000, 2000, io).reason == Reason::TIMER_BUSY);
    k.tick(60000, c, io);
    CHECK(!k.cmd);
    k.tick(61000, c, io);
    CHECK(k.cmd && k.last.src == Source::TIMER && !k.tmr_active);
    CHECK(k.start_timer(true, 1000, 62000, io).reason == Reason::NOT_OFF);
  }
  {  // timed OFF from on, flagged as a timed run; cancel clears the flag
    Controller k;
    MockIo io;
    CHECK(k.start_timer(false, 1000, 500, io).reason == Reason::NOT_ON);
    k.request(true, Source::USER, 1000, c, io);
    CHECK(k.start_timer(false, 60000, 2000, io).accepted);
    CHECK(io.last.reserved & RF_TIMED_RUN);
    CHECK(k.cancel_timer(io));
    CHECK(!(io.last.reserved & RF_TIMED_RUN));
    CHECK(!k.cancel_timer(io));
    k.start_timer(false, 60000, 3000, io);
    k.tick(63000, c, io);
    CHECK(!k.cmd && k.last.src == Source::TIMER && !k.manual_stop());
  }
  {  // an OFF, a cut-off while open, and "Cancel pending ON" cancel a timed ON
    Controller k;
    MockIo io;
    k.start_timer(true, 60000, 1000, io);
    k.request(false, Source::SCHEDULE, 2000, c, io);
    CHECK(!k.tmr_active);
    k.start_timer(true, 60000, 3000, io);
    k.fault_rise_off();
    CHECK(!k.tmr_active);
    k.start_timer(true, 60000, 4000, io);
    CHECK(k.cancel_pending_on(io));
    for (uint64_t t = 5000; t < 100000; t += 1000) k.tick(t, c, io);
    CHECK(!k.cmd && io.pin_on == 0);
  }
  {  // a denied timed ON writes no pin
    Controller k;
    MockIo io;
    k.start_timer(true, 1000, 0, io);
    Ctx f = c;
    f.faults = F_OVERHEAT;
    k.tick(1000, f, io);
    CHECK(!k.cmd && io.pin_on == 0 && k.last.reason == Reason::CUTOFF);
  }
}

// A scheduled run also ends by monotonic time when the clock is lost.
TEST(ctrl_schedule_stop_without_clock) {
  Ctx c = ready_ctx();
  Controller k;
  MockIo io;
  k.request(true, Source::SCHEDULE, 1000, c, io);
  k.arm_stop(3601000);
  k.tick(3600000, c, io, true);
  CHECK(k.cmd);
  k.tick(3601000, c, io, true);  // No grace for a clock that merely looks valid
  CHECK(!k.cmd && k.last.src == Source::CLOCK_STOP);
  Controller k2;
  MockIo io2;
  k2.request(true, Source::SCHEDULE, 1000, c, io2);
  k2.arm_stop(10000);
  k2.tick(70000, c, io2, true);
  CHECK(!k2.cmd);
  Controller k3;
  MockIo io3;
  k3.request(true, Source::SCHEDULE, 1000, c, io3);
  k3.arm_stop(10000);
  k3.request(false, Source::SCHEDULE, 5000, c, io3);
  k3.request(true, Source::USER, 6000, c, io3);
  k3.tick(100000, c, io3, false);
  CHECK(k3.cmd);  // any OFF disarms it
}

// Service hold is gone: a record saved with its byte set blocks nothing (switch-on, timed ON), and the byte is never
// written.
TEST(ctrl_no_service_hold_and_button_lock) {
  Controller k;
  MockIo io;
  Ctx c = ready_ctx();
  old_hold_byte(k.rec);
  CHECK(k.request(true, Source::USER, 1000, c, io).accepted && k.cmd);
  CHECK(k.request(false, Source::SCHEDULE, 2000, c, io).accepted && !k.cmd);
  CHECK(k.start_timer(true, 60000, 3000, io, &c).accepted);
  CHECK(k.cancel_timer(io));
  CHECK(reinterpret_cast<const uint8_t *>(&io.last)[5] == 1);  // carried as it was, never changed
  c.button_lock = true;
  CHECK(k.request(true, Source::BUTTON, 5000, c, io).reason == Reason::BUTTON_LOCK);
  CHECK(k.request(true, Source::USER, 5000, c, io).accepted);
  CHECK(k.request(false, Source::BUTTON, 6000, c, io).accepted);  // OFF always
  CHECK(!k.cmd);
}

TEST(ctrl_wear_alert_once_and_migration) {
  Record r = migrate_record(true, 7999);
  CHECK(r.wanted == 1 && r.closes == 7999 && !r.wear_alert_sent && r.version == RECORD_VERSION);
  CHECK(r.reserved == 0);
  Controller k;
  k.rec = r;
  MockIo io;
  CHECK(!k.take_wear_alert(io));
  k.request(true, Source::USER, 1000, ready_ctx(), io);
  CHECK(k.take_wear_alert(io));
  CHECK(!k.take_wear_alert(io));
  CHECK(io.last.wear_alert_sent == 1);
  CHECK(sizeof(Record) == 40);  // the saved size of the previous image: the record still loads
}

TEST(ctrl_on_with_failed_save_does_not_close) {
  Controller k;
  MockIo io;
  io.save_ok = false;
  Decision d = k.request(true, Source::USER, 1000, ready_ctx(), io);
  CHECK(!d.accepted && d.reason == Reason::SAVE_FAILED);
  CHECK(io.pin_on == 0 && !k.cmd && k.rec.wanted == 0 && k.rec.closes == 0 && k.save_failures == 1);
  io.save_ok = true;
  CHECK(k.request(true, Source::USER, 2000, ready_ctx(), io).accepted && io.pin_on == 1);
}

TEST(ctrl_log_snapshot_and_sequence) {
  Controller k;
  MockIo io;
  k.snap = Snap{231.5f, 1.2f, 270.0f, 33.0f, 1765000000};
  k.request(true, Source::USER, 1000, ready_ctx(), io);
  k.snap.w = 0.0f;
  k.request(false, Source::USER, 2000, ready_ctx(), io);
  const LogEntry &a = k.log[0], &b = k.log[1];
  CHECK(a.seq == 1 && b.seq == 2 && a.at.v == 231.5f && a.at.w == 270.0f && a.at.epoch == 1765000000);
  CHECK(b.at.w == 0.0f);
}

// The decision log tells the SSH console and the LAN page apart from the web page or API; other sources keep
// their own name. The client tag fits in the entry's padding.
// After the save of an ON the inputs are read again (Io::recheck); a fault that came during a slow save cancels
// the close, the pin is never written and the record goes back.
TEST(ctrl_on_recheck_after_save) {
  struct SlowIo : MockIo {
    Reason late{Reason::OK};
    Reason recheck() override { return late; }
  } io;
  Controller k;
  io.late = Reason::CUTOFF;
  Decision d = k.request(true, Source::USER, 1000, ready_ctx(), io);
  CHECK(!d.accepted && d.reason == Reason::CUTOFF && io.pin_on == 0 && !k.cmd && io.durable.wanted == 0);
  io.late = Reason::OK;
  CHECK(k.request(true, Source::USER, 2000, ready_ctx(), io).accepted && io.pin_on == 1);
  Ctx c = ready_ctx();
  CHECK(ctx_gate(c) == Reason::OK);
  c.ready = Ready::TEMP_STALE;
  CHECK(ctx_gate(c) == Reason::TEMP_STALE);
  c = ready_ctx();
  c.volt_ok = false;
  CHECK(ctx_gate(c) == Reason::VOLTAGE_RANGE);
}

// Every OFF decision is time-stamped, so a start asked before it (SSH, age known) can be refused.
TEST(ctrl_off_time_for_older_starts) {
  Controller k;
  MockIo io;
  CHECK(k.last_off_req == 0);
  k.request(false, Source::BUTTON, 5000, ready_ctx(), io);  // also when already off
  CHECK(k.last_off_req == 5000);
  k.request(true, Source::USER, 9000, ready_ctx(), io);
  k.trip(F_OVERLOAD, 230, 14, 3300, 40, 0, false, 12000, ready_ctx(), io);
  CHECK(k.last_off_req == 12000);
}

// Network guard and imported addresses are canonical unicast IPv4.
TEST(ipv4_canonical_unicast) {
  uint32_t v = 0;
  CHECK(ipv4_parse("192.0.2.1", v) && v == (192u | 0u << 8 | 2u << 16 | 1u << 24));
  CHECK(ipv4_unicast("8.8.8.8", v) && ipv4_unicast("10.0.0.255", v));
  const char *bad[] = {"", "1.2.3", "1.2.3.4.5", "01.2.3.4", "1.2.3.256", "1.2.3.4 ", " 1.2.3.4", "1..3.4", "0x1.2.3.4",
                       "1.2.3.1000", "a.b.c.d"};
  for (const char *b : bad) CHECK(!ipv4_parse(b, v));
  const char *nouni[] = {"0.0.0.0", "127.0.0.1", "224.0.0.1", "255.255.255.255", "240.1.1.1"};
  for (const char *b : nouni) CHECK(ipv4_parse(b, v) && !ipv4_unicast(b, v));
}

// A staged string of L bytes with its terminator takes one header entry and one 32-byte data entry per started 32 bytes.
TEST(nvs_string_entries) {
  CHECK(nvs_str_entries(1) == 2 && nvs_str_entries(32) == 2 && nvs_str_entries(33) == 3);
  CHECK(nvs_str_entries(1537) == 50);
}

// Room for a checkpoint is counted in NVS entries; the save generation sits in the flags (old records: 0).
TEST(checkpoint_generation_and_room) {
  CHECK(nvs_entries(32) == 3 && nvs_entries(33) == 4 && nvs_entries(1) == 3);
  CHECK(cp_gen(1u) == 0 && cp_with_gen(1u, 5) == (1u | 5u << 8) && cp_gen(cp_with_gen(1u, 5)) == 5);
  CHECK((cp_with_gen(cp_with_gen(1u, 5), 6) & 0xFFu) == 1u);
  // Records of an older image (same layout: Checkpoint 120 B, Extra 40 B, flags at offset 4): the checkpoint has flags 1
  // (migrated), the extra record 0. Both read as save number 0: no "checkpoint parts differ" on the first boot.
  static_assert(sizeof(Checkpoint) == 120 && sizeof(Extra) == 40, "record layout of the older image");
  uint8_t oc[sizeof(Checkpoint)] = {}, ox[sizeof(Extra)] = {};
  oc[0] = 1;  // version 1
  oc[4] = 1;  // flags: migrated
  ox[0] = 1;  // version 1, flags 0
  Checkpoint c;
  Extra x;
  memcpy(&c, oc, sizeof(c));
  memcpy(&x, ox, sizeof(x));
  CHECK(c.version == CHECKPOINT_VERSION && x.version == EXTRA_VERSION);
  CHECK(cp_gen(c.flags) == cp_gen(x.flags) && (c.flags & 1u));
  CHECK(cp_gen(cp_with_gen(c.flags, cp_gen(c.flags) + 1)) == 1 && (cp_with_gen(c.flags, 1) & 1u));
}

// Runtime follows elapsed time; a stalled loop loses no seconds and a gap is not counted as load time.
TEST(acct_runtime_by_elapsed_time) {
  Accounting a;
  a.c = Accounting::blank();
  a.elapsed(1000, true, true);
  a.elapsed(2000, true, true);
  a.elapsed(2500, true, true);
  a.elapsed(3000, true, true);
  CHECK(a.c.runtime_s == 2 && a.c.relay_on_s == 2 && a.c.load_run_s == 2);
  a.elapsed(13000, true, true);  // 10 s late tick
  CHECK(a.c.runtime_s == 12 && a.c.relay_on_s == 12 && a.c.load_run_s == 2);
}

TEST(ctrl_log_names_the_client) {
  Controller k;
  MockIo io;
  char t[96];
  k.via = Via::SSH;
  k.request(true, Source::USER, 1000, ready_ctx(), io);
  k.via = Via::PAGE;
  k.request(false, Source::USER, 2000, ready_ctx(), io);
  k.via = Via::SSH;
  k.request(false, Source::SCHEDULE, 3000, ready_ctx(), io);
  k.via = Via::LOCAL;
  k.request(true, Source::USER, 4000, ready_ctx(), io);
  Controller::entry_text(k.log[0], t, sizeof t);
  CHECK(strcmp(t, "ON by user (SSH)") == 0);
  Controller::entry_text(k.log[1], t, sizeof t);
  CHECK(strcmp(t, "OFF by user (LAN page)") == 0);
  Controller::entry_text(k.log[2], t, sizeof t);
  CHECK(strncmp(t, "OFF by schedule", 15) == 0);
  Controller::entry_text(k.log[3], t, sizeof t);
  CHECK(strncmp(t, "ON by user", 10) == 0 && !strstr(t, "("));
  CHECK(offsetof(LogEntry, seq) == 16);  // same layout as before the tag
}

// The relay held on through an upload restart is logged as the upload hold, not as the power-on state; a power-on
// boot or a software restart without the hold that closes once the inputs are trusted keeps the power-on text.
TEST(ctrl_log_names_the_upload_hold) {
  Record on = Controller::blank();
  on.wanted = 1;
  on.closes = 7;
  char t[96];
  Controller k;
  k.rec = on;
  MockIo io;
  k.boot(BootKind::SOFTWARE, sw_restore_wanted(on, true), 0, ready_ctx(), io, true);
  Controller::entry_text(k.last, t, sizeof t);
  CHECK(k.cmd && k.kept_pending && k.rec.closes == 7 && io.pin_on == 1);
  CHECK(strcmp(t, "ON by upload hold") == 0);
  Controller p;
  p.rec = on;
  MockIo io2;
  p.boot(BootKind::POWER_ON, true, 0, ready_ctx(), io2);
  for (uint64_t ms = 1000; ms < 70000 && !p.cmd; ms += 1000) p.tick(ms, ready_ctx(), io2);
  Controller::entry_text(p.last, t, sizeof t);
  CHECK(p.cmd && p.rec.closes == 8 && io2.pin_on == 1);
  CHECK(strcmp(t, "ON by power-on state") == 0);
  Controller w;
  w.rec = on;
  MockIo io3;
  w.boot(BootKind::SOFTWARE, sw_restore_wanted(on, true), 0, ready_ctx(), io3);
  CHECK(!w.cmd && !w.kept_pending && w.boot_pending);
  for (uint64_t ms = 1000; ms < 70000 && !w.cmd; ms += 1000) w.tick(ms, ready_ctx(), io3);
  Controller::entry_text(w.last, t, sizeof t);
  CHECK(w.cmd && w.rec.closes == 8 && io3.pin_on == 1);
  CHECK(strcmp(t, "ON by power-on state") == 0);
}

TEST(power_factor_signed_and_plausible) {
  CHECK(std::isnan(power_factor(2, 4)));
  CHECK(power_factor(-115, 230) == -0.5f);
  CHECK(power_factor(230, 230) == 1.0f);
  CHECK(power_factor(240, 230) == 1.0f);  // within 5 %
  CHECK(std::isnan(power_factor(300, 230)));
}

TEST(ctrl_off_with_failed_save_still_opens) {
  Controller k;
  MockIo io;
  k.request(true, Source::USER, 1000, ready_ctx(), io);
  io.save_ok = false;
  io.clear();
  k.request(false, Source::USER, 2000, ready_ctx(), io);
  CHECK(io.ops == "0S" && !k.cmd && k.save_failures == 1);
}

// ---------------------------------------------------------------------------------------------------------------
// Voltage recovery gate
static Controller tripped_v(MockIo &io, bool rec_enabled) {
  Controller k;
  k.request(true, Source::SCHEDULE, 1000, ready_ctx(), io);
  k.trip(F_UNDERVOLT, 170, 1, 200, 40, 0, rec_enabled, 2000, ready_ctx(), io);
  return k;
}

TEST(vrec_needs_30s_of_fresh_in_band_frames) {
  MockIo io;
  Controller k = tripped_v(io, true);
  Decision d{};
  uint64_t t = 10000;
  bool asked = false;
  for (; t < 10000 + 30000; t += 2000) asked |= k.recovery_frame(230, 207, 253, true, t, ready_ctx(), io, d);
  CHECK(!asked && !k.cmd);
  CHECK(k.recovery_frame(230, 207, 253, true, t, ready_ctx(), io, d));
  CHECK(d.accepted && k.cmd);
  CHECK(k.last.src == Source::VRECOVERY);
  CHECK(!k.latched());  // the recovery ON is the reset of its own voltage trip
}

TEST(vrec_waits_for_min_off_time_keeps_permission) {
  MockIo io;
  Controller k = tripped_v(io, true);
  Ctx c = ready_ctx();
  c.min_off_ms = 60000;
  Decision d{};
  bool asked = false;
  uint64_t t = 10000;
  for (; t <= k.last_off_ms + 58000; t += 2000) asked |= k.recovery_frame(230, 207, 253, true, t, c, io, d);
  CHECK(!asked && !k.cmd && k.vperm && io.pin_on == 1);
  for (; t <= k.last_off_ms + 62000 && !asked; t += 2000) asked = k.recovery_frame(230, 207, 253, true, t, c, io, d);
  CHECK(asked && d.accepted && k.cmd && io.pin_on == 2);
  CHECK(k.last.src == Source::VRECOVERY);
}

TEST(ctrl_fault_while_open_cancels_pending_ons) {
  Ctx c = ready_ctx();
  {  // a cut-off during the off phase of a power cycle drops the return
    Controller k;
    MockIo io;
    k.request(true, Source::USER, 1000, c, io);
    k.power_cycle(Source::CYCLE, 10000, 2000, c, io);
    CHECK(!k.trip(F_OVERHEAT, 230, 0, 0, 90, 0, false, 3000, c, io));
    k.fault_rise_off();
    for (uint64_t t = 4000; t < 30000; t += 1000) k.tick(t, c, io);
    CHECK(!k.cmd && io.pin_on == 1);
  }
  {  // a cut-off while a timed ON waits drops it
    Controller k;
    MockIo io;
    k.start_timer(true, 30000, 1000, io);
    k.fault_rise_off();
    for (uint64_t t = 3000; t < 60000; t += 1000) k.tick(t, c, io);
    CHECK(!k.cmd && io.pin_on == 0);
  }
}

TEST(vrec_gap_band_and_cancel_rules) {
  Decision d{};
  {  // gap > 5 s restarts
    MockIo io;
    Controller k = tripped_v(io, true);
    k.recovery_frame(230, 207, 253, true, 10000, ready_ctx(), io, d);
    k.recovery_frame(230, 207, 253, true, 30000, ready_ctx(), io, d);  // 20 s gap
    CHECK(!k.recovery_frame(230, 207, 253, true, 40000, ready_ctx(), io, d));
    bool asked = false;
    for (uint64_t t = 42000; t <= 68000; t += 2000) asked |= k.recovery_frame(230, 207, 253, true, t, ready_ctx(), io, d);
    CHECK(!asked);  // the 10 s gap before 40 s restarted the count there
    CHECK(k.recovery_frame(230, 207, 253, true, 70000, ready_ctx(), io, d));
  }
  {  // a frame in the margin band (limit + 3 V) restarts
    MockIo io;
    Controller k = tripped_v(io, true);
    bool asked = false;
    for (uint64_t t = 10000; t <= 30000; t += 2000) asked |= k.recovery_frame(230, 207, 253, true, t, ready_ctx(), io, d);
    k.recovery_frame(210, 207, 253, true, 32000, ready_ctx(), io, d);
    for (uint64_t t = 34000; t <= 62000; t += 2000) asked |= k.recovery_frame(230, 207, 253, true, t, ready_ctx(), io, d);
    CHECK(!asked);
  }
  {  // recovery switched off cancels
    MockIo io;
    Controller k = tripped_v(io, true);
    k.recovery_frame(230, 207, 253, false, 10000, ready_ctx(), io, d);
    CHECK(!k.vperm);
  }
  {  // another fault cancels
    MockIo io;
    Controller k = tripped_v(io, true);
    Ctx f = ready_ctx();
    f.faults = F_OVERHEAT;
    k.tick(5000, f, io);
    CHECK(!k.vperm);
  }
  {  // no permission when recovery was off at the trip, or the trip was not voltage only
    MockIo io;
    Controller k = tripped_v(io, false);
    CHECK(!k.vperm);
    Controller k2;
    k2.request(true, Source::USER, 1000, ready_ctx(), io);
    k2.trip(F_OVERVOLT | F_OVERLOAD, 290, 14, 3300, 40, 0, true, 2000, ready_ctx(), io);
    CHECK(!k2.vperm);
  }
  {  // a denied ON (other than the minimum off time, which waits) consumes the permission and is not retried
    MockIo io;
    Controller k = tripped_v(io, true);
    Ctx unc = ready_ctx();
    unc.commissioned = false;
    bool asked = false;
    for (uint64_t t = 10000; t <= 40000; t += 2000) asked |= k.recovery_frame(230, 207, 253, true, t, unc, io, d);
    CHECK(asked && !d.accepted && d.reason == Reason::NOT_COMMISSIONED);
    CHECK(!k.vperm && !k.cmd);
  }
}

// ---------------------------------------------------------------------------------------------------------------
// Protection and readiness
static Limits defaults() { return Limits{3000, 13, 95, 253, 207}; }

// Rewritten from overload_curve_timings_unchanged: the time curve is replaced by an
// instant OFF at the configured limits, which stay inside the 13 A / 3000 W rating. This test pins the new rule.
static double trip_seconds(float p, float i, Limits l = defaults()) {
  Inputs in;
  Protection pr;
  in.on_temp(30, 0);
  for (uint64_t t = METER_TRUST_MS; t <= METER_TRUST_MS + 120000; t += 100) {
    if (t % 2000 == 0) in.on_frame(230, i, p, t);
    in.on_temp(30, t);
    if (pr.evaluate(in, l, t) & F_OVERLOAD) return (t - METER_TRUST_MS) / 1000.0;
  }
  return -1;
}

TEST(overload_instant_at_limit_no_curve) {
  CHECK(trip_seconds(2999, 5) < 0);
  CHECK(trip_seconds(3000, 5) == 0.0);
  CHECK(trip_seconds(3150, 5) == 0.0);   // the old curve waited 60 s
  CHECK(trip_seconds(4200, 5) == 0.0);   // the old curve waited 2 s
  CHECK(trip_seconds(-3000, 5) == 0.0);  // |W|: a negative reading counts
  CHECK(trip_seconds(100, 12.99f) < 0);
  CHECK(trip_seconds(100, 13.0f) == 0.0);
  CHECK(trip_seconds(1000, 5, Limits{1000, 13, 95, 253, 207}) == 0.0);
  CHECK(trip_seconds(999, 5, Limits{1000, 13, 95, 253, 207}) < 0);
  CHECK(trip_seconds(3000, 5, Limits{5000, 20, 95, 253, 207}) == 0.0);  // a saved 5000 W is clamped to 3000 W
  CHECK(trip_seconds(100, 13.0f, Limits{5000, 20, 95, 253, 207}) == 0.0);
}

TEST(limits_clamped_into_rated_ranges) {
  Limits e = effective(Limits{5000, 20, 120, 280, 180});
  CHECK(e.p_lim == 3000 && e.i_lim == 13 && e.t_lim == 95 && e.v_high == 253 && e.v_low == 180);
  e = effective(Limits{50, 0.1f, 20, 200, 230});
  CHECK(e.p_lim == 100 && e.i_lim == 0.5f && e.t_lim == 40 && e.v_high == 230 && e.v_low == 225);
  e = effective(Limits{NAN, NAN, NAN, NAN, NAN});
  CHECK(e.p_lim == 3000 && e.i_lim == 13 && e.t_lim == 95 && e.v_high == 253 && e.v_low == 207);
}

// A switch-on needs the latest fresh voltage inside the effective limits.
TEST(voltage_close_gate) {
  Inputs in;
  in.on_frame(250, 0, 0, 10000);
  CHECK(volt_in_band(in, effective(defaults()), 10000));
  in.on_frame(254, 0, 0, 12000);
  CHECK(!volt_in_band(in, effective(defaults()), 12000));
  in.on_frame(260, 0, 0, 14000);
  CHECK(!volt_in_band(in, effective(Limits{3000, 13, 95, 280, 180}), 14000));  // old saved 280 V clamped to 253 V
  in.on_frame(206, 0, 0, 16000);
  CHECK(!volt_in_band(in, effective(defaults()), 16000));
  in.on_frame(230, 0, 0, 18000);
  CHECK(volt_in_band(in, effective(defaults()), 18000));
  CHECK(!volt_in_band(in, effective(defaults()), 18000 + FRAME_FRESH_MS + 1));  // stale
  Inputs none;
  CHECK(!volt_in_band(none, effective(defaults()), 1000));
}

// Boot sample: the glue path of eval_protection_ (trip, cut-off alert per rising bit, fault_rise_off), on_power and
// tick_1s, with Power-on state wanting ON after a power-on reset. Frames every 2 s from 2 s, temperature every 10 s
// from 1 s. From alt_at on, the normal frame values are replaced by the alt values.
struct BootSim {
  Controller k;
  MockIo io;
  Inputs in;
  Protection prot;
  Limits l = defaults();
  uint8_t prev{0};
  int cutoff_alerts{0};
  BootSim() { k.boot(true, true, 0, ctx(0), io); }
  Ctx ctx(uint64_t now) const {
    Ctx c = ready_ctx();
    c.faults = this->prot.bits;
    c.faults = this->prot.bits | close_faults(this->in, effective(this->l));
    c.ready = this->in.ready(now);
    c.volt_ok = volt_close_ok(this->in, effective(this->l), now);
    return c;
  }
  void eval(uint64_t now) {
    uint8_t b = this->prot.evaluate(this->in, this->l, now);
    bool tripped = false;
    if (b && this->k.cmd) tripped = this->k.trip(b, this->in.v, this->in.i, this->in.w, this->in.t, 0, false, now,
                                                 this->ctx(now), this->io);
    uint8_t rising = b & (uint8_t) ~this->prev;
    this->prev = b;
    if (!rising) return;
    if (!tripped) this->k.fault_rise_off(rising);
    this->cutoff_alerts++;
  }
  // bad: the frame published at this time (V, I, W); the others are a normal 230 V, 2 A, 460 W load.
  void run(uint64_t until, uint64_t bad_at, float bv, float bi, float bw, float nv = 230, float ni = 2, float nw = 460,
           uint64_t alt_at = 0, float av = 230, float ai = 2, float aw = 460) {
    for (uint64_t t = 100; t <= until; t += 100) {
      if (t % 10000 == 1000) this->in.on_temp(30, t);
      bool replaced = bad_at && t > bad_at && t < bad_at + 2000;  // the bad frame takes the place of the next one
      if ((t % 2000 == 0 && !replaced) || t == bad_at) {
        bool bad = t == bad_at;
        bool alt = alt_at && t >= alt_at;
        float v = bad ? bv : (alt ? av : nv), i = bad ? bi : (alt ? ai : ni), w = bad ? bw : (alt ? aw : nw);
        this->in.on_frame(v, i, w, t);
        this->eval(t);
      }
      if (t % 1000 == 0) {
        this->eval(t);
        this->k.tick(t, this->ctx(t), this->io);
      }
    }
  }
};

TEST(boot_sample_old_curve_trips_on_one_early_sample) {
  oldovl::OverloadCurve c;
  oldovl::g_millis = 4000;  // one early sample, 4 s after boot: 50 kW, 200 A
  CHECK(c.update(50000, 200, 3000, 13));
}

TEST(boot_sample_new_one_bad_frame_relay_on_no_alert) {
  struct Bad {
    uint64_t at;
    float v, i, w;
  };
  const Bad cases[] = {
      {4000, 230, 200, 50000},  // overload sample before the boot ON
      {8000, 230, 200, 50000},  // overload sample before the first trusted frame
      {9900, 230, 200, 50000},  // last untrusted frame, checked again by the ticks at 10 and 11 s
      {6000, 400, 2, 460},      // overvoltage sample
      {8000, 60, 2, 460},       // undervoltage sample
      {9900, 400, 2, 460},      // overvoltage sample, ticks at 10 and 11 s before the next frame
      {4000, 400, 200, 50000},  // all at once (the close gate waits for the next frame)
      {20000, 400, 2, 460},     // one overvoltage frame after 10 s: held 2 s needs a second frame
  };
  for (const Bad &b : cases) {
    BootSim s;
    s.run(60000, b.at, b.v, b.i, b.w);
    CHECK(s.k.cmd && s.io.pin_on == 1 && s.io.pin_off == 0);
    CHECK(s.k.rec.trip_bits == 0 && s.k.rec.wanted == 1);
    CHECK(s.cutoff_alerts == 0);
  }
}

TEST(boot_sample_real_faults_after_10s_still_trip) {
  {  // A hard overload present from boot: the close gate never closes; the cut-off shows at the first trusted
     // frame
    BootSim s;
    s.run(30000, 0, 0, 0, 0, 230, 20, 4600);
    CHECK(!s.k.cmd && s.io.pin_on == 0 && s.k.rec.trip_bits == 0 && s.cutoff_alerts == 1);
  }
  {  // 3150 W from boot: no close before two trusted frames, then the latest frame refuses it
    BootSim s;
    s.run(9900, 0, 0, 0, 0, 230, 5, 3150);
    CHECK(!s.k.cmd && s.io.pin_on == 0);
    BootSim s2;
    s2.run(60000, 0, 0, 0, 0, 230, 5, 3150);
    CHECK(!s2.k.cmd && s2.io.pin_on == 0 && s2.k.rec.trip_bits == 0);
  }
  {  // overvoltage present from boot: the close gate never closes, the power-on ON gives up at 60 s
    BootSim s;
    s.run(70000, 0, 0, 0, 0, 260, 2, 460);
    CHECK(!s.k.cmd && s.io.pin_on == 0 && s.k.rec.trip_bits == 0);
    CHECK(s.k.last.src == Source::BOOT && !s.k.last.accepted);
    CHECK(s.k.last.reason == Reason::CUTOFF || s.k.last.reason == Reason::VOLTAGE_RANGE);
  }
  {  // overvoltage from 20 s while on: trips 2 s later, on the second frame
    BootSim s;
    s.run(21900, 0, 0, 0, 0, 230, 2, 460, 20000, 260, 2, 460);
    CHECK(s.k.cmd);
    BootSim s2;
    s2.run(22100, 0, 0, 0, 0, 230, 2, 460, 20000, 260, 2, 460);
    CHECK(!s2.k.cmd && (s2.k.rec.trip_bits & F_OVERVOLT));
  }
  {  // a single implausible frame after 10 s: overload instant
    BootSim s;
    s.run(30000, 20000, 230, 200, 50000);
    CHECK(!s.k.cmd && (s.k.rec.trip_bits & F_OVERLOAD) && s.cutoff_alerts == 1);
  }
}

// Rewritten from protection_curve_timings_from_first_trusted_frame: with the curve gone, a load at or above
// the limit from boot trips at the first trusted frame, whatever its size.
TEST(protection_overload_from_first_trusted_frame) {
  auto secs = [](float w) {
    Inputs in;
    Protection p;
    in.on_temp(30, 0);
    for (uint64_t t = 0; t <= 200000; t += 100) {
      in.on_frame(230 + (t % 200 ? 0.1f : 0.0f), 5, w, t);
      in.on_temp(30, t);
      if (p.evaluate(in, defaults(), t) & F_OVERLOAD) return (t - METER_TRUST_MS) / 1000.0;
    }
    return -1.0;
  };
  CHECK(secs(3150) == 0.0);
  CHECK(secs(4200) == 0.0);
  CHECK(secs(4600) == 0.0);
  CHECK(secs(2999) < 0);
}

// The close gate and the running protection see the same overload on one trusted frame: the raw F_OVERLOAD bit of
// close_faults equals Protection::overload, and both equal the expected value, at the limits, one representable value
// below them, with one channel not finite (an infinite reading is no reading, NaN alone cannot show that), and with a
// negative current (only power counts by magnitude). The trip policy around it is tested above.
TEST(overload_close_gate_equals_protection) {
  const Limits l = effective(defaults());
  const float p = l.p_lim, i = l.i_lim;
  const float p_lo = std::nextafter(p, 0.0f), i_lo = std::nextafter(i, 0.0f);
  struct Row {
    float w, i;
    bool over;
  };
  const Row rows[] = {
      {p, 1, true},           {-p, 1, true},          {p_lo, 1, false},      {-p_lo, 1, false},
      {100, i, true},         {100, i_lo, false},     {NAN, 14, true},       {3500, NAN, true},
      {NAN, NAN, false},      {p_lo, i_lo, false},    {INFINITY, 1, false},  {-INFINITY, 1, false},
      {100, INFINITY, false}, {100, -i, false},
  };
  for (const Row &r : rows) {
    Inputs in;
    in.frames = 1;
    in.frame_ms = METER_TRUST_MS + 5000;
    in.v = 230;
    in.w = r.w;
    in.i = r.i;
    bool gate = (close_faults(in, l) & F_OVERLOAD) != 0;
    bool prot = Protection::overload(in, l);
    if (gate != r.over || prot != r.over) {
      CHECK(gate == r.over);
      CHECK(prot == r.over);
      char b[160];
      snprintf(b, sizeof(b), "%s w=%a i=%a gate=%d protection=%d expected=%d", g_msg.c_str(), (double)r.w,
               (double)r.i, gate, prot, r.over);
      g_msg = b;
      return;
    }
  }
}

TEST(readiness_ages) {
  Inputs in;
  CHECK(in.ready(1000) == Ready::WAIT_METER);
  in.on_frame(230, 0, 0, 6000);
  in.on_frame(230.2f, 0, 0, 8000);
  in.on_temp(25, 8000);
  CHECK(in.ready(8000) == Ready::WAIT_METER);  // Frames of the first 10 s never count
  in.on_frame(230, 0, 0, 12000);
  CHECK(in.ready(12000) == Ready::WAIT_METER);  // one trusted frame only
  in.on_frame(230.1f, 0, 0, 14000);
  CHECK(in.ready(14000) == Ready::READY);
  CHECK(in.ready(19000) == Ready::READY);
  CHECK(in.ready(19001) == Ready::WAIT_METER);  // meter deadline 5 s
  in.on_frame(230.3f, 0, 0, 21000);
  CHECK(in.ready(21000) == Ready::WAIT_METER);  // The 7 s gap restarted the streak
  in.on_frame(230, 0, 0, 23000);
  CHECK(in.ready(23000) == Ready::READY);
  CHECK(in.ready(23001) == Ready::TEMP_STALE);  // temperature deadline 15 s (8 s -> 23 s)
  in.on_temp(25, 23001);
  CHECK(in.ready(23001) == Ready::READY);
  CHECK(!in.on_temp(25, 2.6f, 23500));  // A rail invalidates the temperature at once
  CHECK(in.ready(23500) == Ready::TEMP_STALE);
  in.on_temp(25, 24000);
  CHECK(!in.on_frame(NAN, 0, 0, 24000));  // An incomplete frame breaks the streak
  CHECK(in.ready(24000) == Ready::WAIT_METER);
  in.on_frame(230.4f, 0, 0, 25000);
  in.on_frame(230.5f, 0, 0, 26000);
  CHECK(in.ready(26000) == Ready::READY);
  in.invalidate_meter();  // A calibration change
  CHECK(in.ready(26000) == Ready::WAIT_METER);
  in.on_frame(230, 0, 0, 27000);
  in.on_frame(230.1f, 0, 0, 28000);
  in.invalidate_temp();  // A temperature offset change
  CHECK(in.ready(28000) == Ready::TEMP_STALE);
  CHECK(!in.on_frame(NAN, 0, 0, 19000));
  CHECK(!in.on_temp(NAN, 19000));
  CHECK(!in.on_temp(200, 19000));
  CHECK(in.temp_ms == 24000);
  CHECK(in.gaps == 2);  // 8 s -> 12 s, 14 s -> 21 s
}

// An NTC reading from an ADC voltage at a rail is not valid; a meter whose voltage repeats bit for bit is frozen.
TEST(ntc_rails_and_frozen_meter) {
  Inputs in;
  CHECK(!in.on_temp(25, 0.02f, 1000));
  CHECK(!in.on_temp(25, 2.6f, 1000));
  CHECK(in.bad_temps == 2 && !in.temp_seen);
  CHECK(in.on_temp(25, 1.2f, 1000));
  CHECK(in.on_temp(25, NAN, 1000));
  Protection p;
  uint64_t t = 1000;
  for (uint32_t k = 0; k <= FROZEN_FRAMES; k++, t += 2000) {
    in.on_frame(230.0f, 1, 200, t);
    in.on_temp(25, 1.2f, t);
  }
  CHECK(in.frozen());
  CHECK(in.ready(t - 2000) == Ready::WAIT_METER);
  CHECK(p.evaluate(in, defaults(), t - 2000) & F_METER);
  in.on_frame(230.02f, 1, 200, t);
  CHECK(!in.frozen());
  CHECK(!(p.evaluate(in, defaults(), t) & F_METER));
}

TEST(meter_fault_no_blind_window_and_temp_age) {
  Inputs in;
  Protection p;
  CHECK(!(p.evaluate(in, defaults(), 5000) & F_METER));
  CHECK(p.evaluate(in, defaults(), 5001) & F_METER);  // no frame since boot: 5 s
  in.on_frame(230, 0, 0, 40000);
  in.on_temp(25, 40000);
  CHECK(!(p.evaluate(in, defaults(), 41000) & F_METER));
  CHECK(p.evaluate(in, defaults(), 45001) & F_METER);
  for (uint64_t t = 42000; t <= 54000; t += 2000) in.on_frame(230 + t / 100000.0f, 0, 0, t);
  CHECK(!(p.evaluate(in, defaults(), 55000) & F_METER));
  CHECK(p.evaluate(in, defaults(), 55001) & F_METER);  // temperature 15 s old
}

TEST(voltage_and_heat_held_2s) {
  Inputs in;
  Protection p;
  Limits l = defaults();
  in.on_temp(25, 0);
  in.on_frame(260, 0, 0, 11000);
  CHECK(!(p.evaluate(in, l, 11000) & F_OVERVOLT));
  CHECK(!(p.evaluate(in, l, 12000) & F_OVERVOLT));
  CHECK(!(p.evaluate(in, l, 13000) & F_OVERVOLT));  // 2 s, but only one frame: the tick alone does not hold it
  in.on_frame(260, 0, 0, 13000);
  CHECK(p.evaluate(in, l, 13000) & F_OVERVOLT);     // a second frame at 2 s: held
  in.on_frame(230, 0, 0, 13500);
  CHECK(!(p.evaluate(in, l, 13500) & F_OVERVOLT));
  Protection q;  // the second frame alone, before 2 s, does not trip
  in.on_temp(25, 20000);
  in.on_frame(260, 0, 0, 20000);
  q.evaluate(in, l, 20000);
  in.on_frame(260.1f, 0, 0, 21000);
  CHECK(!(q.evaluate(in, l, 21000) & F_OVERVOLT));
  CHECK(q.evaluate(in, l, 22000) & F_OVERVOLT);
  in.on_temp(96, 30000);
  p.evaluate(in, l, 30000);
  CHECK(!(p.evaluate(in, l, 32000) & F_OVERHEAT));  // 2 s on one reading: no second observation
  in.on_temp(96, 40000);
  CHECK(p.evaluate(in, l, 40000) & F_OVERHEAT);     // the next reading still hot: held
  Protection r;  // a saved 280 V limit is clamped: 260 V still cuts off
  in.on_frame(260, 0, 0, 40000);
  r.evaluate(in, Limits{3000, 13, 95, 280, 180}, 40000);
  in.on_frame(260.1f, 0, 0, 42000);
  CHECK(r.evaluate(in, Limits{3000, 13, 95, 280, 180}, 42000) & F_OVERVOLT);
}

TEST(pair_validation) {
  CHECK(pair_ok(180, 280));
  CHECK(!pair_ok(280, 280));
  CHECK(!pair_ok(290, 280));
  CHECK(!pair_ok(NAN, 280));
}

// ---------------------------------------------------------------------------------------------------------------
// Alert queue
TEST(alerts_retry_times_and_drop_rules) {
  AlertQueue q;
  q.push("t1", "m", false, false, 0, 0);
  CHECK(q.next(0, false) == -1);  // paused offline
  int k = q.next(0, true);
  CHECK(k >= 0);
  CHECK(q.next(0, true) == -1);  // one in flight
  q.result(500, 1000);
  CHECK(q.q[k].next_ms == 11000);
  CHECK(q.next(10999, true) == -1);
  CHECK(q.next(11000, true) == k);
  q.result(-1, 12000);
  CHECK(q.q[k].next_ms == 72000);
  q.next(72000, true);
  q.result(429, 73000);
  CHECK(q.q[k].next_ms == 373000);
  q.next(373000, true);
  q.result(408, 374000);
  CHECK(!q.q[k].used && q.dropped == 1);
  q.push("t2", "m", false, false, 0, 0);
  q.next(0, true);
  q.result(404, 0);
  CHECK(q.count() == 0 && q.dropped == 2);
  q.push("t3", "m", false, false, 0, 0);
  q.next(0, true);
  q.result(200, 0);
  CHECK(q.count() == 0 && q.sent == 1 && q.dropped == 2);
}

TEST(alerts_coalesce_and_evict) {
  AlertQueue q;
  q.push("same", "first", false, false, 0, 0);
  q.push("same", "second", false, false, 0, 0);
  CHECK(q.count() == 1);
  int k = q.next(0, true);
  CHECK(strcmp(q.q[k].msg, "second") == 0);
  q.push("same", "third", false, false, 0, 0);  // the first is in flight: a new entry
  CHECK(q.count() == 2);
  q.result(200, 0);
  AlertQueue f;
  char t[16];
  for (int i = 0; i < 8; i++) {
    snprintf(t, sizeof(t), "info%d", i);
    f.push(t, "m", false, i < 2, 0, 0);  // two trip entries, six informational
  }
  CHECK(f.push("info8", "m", false, false, 0, 0));
  CHECK(f.dropped == 1);
  bool has0 = false, has2 = false;
  for (auto &it : f.q) {
    has0 |= it.used && strcmp(it.title, "info0") == 0;
    has2 |= it.used && strcmp(it.title, "info2") == 0;
  }
  CHECK(has0 && !has2);  // trip entry kept, oldest informational evicted
  AlertQueue g;
  for (int i = 0; i < 8; i++) {
    snprintf(t, sizeof(t), "trip%d", i);
    g.push(t, "m", true, true, 0, 0);
  }
  CHECK(!g.push("info", "m", false, false, 0, 0));  // informational dropped when all are trips
  CHECK(g.push("trip8", "m", true, true, 0, 0));    // a trip evicts the oldest trip
  CHECK(g.dropped == 2);
}

TEST(alerts_gotify_priority) {
  CHECK(alert_priority("plugmg3-a1b2c3: overload", true) == 8);
  CHECK(alert_priority("Kitchen: load detected while off", true) == 8);
  CHECK(alert_priority("plugmg3-a1b2c3: relay record lost", false) == 7);
  CHECK(alert_priority("Shelly Plug M Gen3: checkpoint parts differ", false) == 7);
  CHECK(alert_priority("plugmg3-a1b2c3: boot", false) == 4);
  CHECK(alert_priority("plugmg3-a1b2c3: network back", false) == 4);
  CHECK(alert_priority("relay record lost: boot", false) == 4);  // the name is matched at the end only
  CHECK(alert_priority("", false) == 4);
}

// ---------------------------------------------------------------------------------------------------------------
// Energy
TEST(energy_wrap_reset_and_bounds) {
  EnergyCounter ec;
  CHECK(ec.feed(0.001f, 5000) == 5);  // first frame after boot: counted since the chip reset
  uint32_t a = ec.feed(0.002f, 7000);
  CHECK(a == 5);
  CHECK(ec.feed(0.5f, 9000) == 0);  // 2373 pulses in 2 s: implausible, new baseline
  CHECK(ec.resets == 1);
  CHECK(ec.feed(0.0f, 11000) == 0);  // meter reset: nothing subtracted
  CHECK(ec.resets == 2);
  CHECK(ec.feed(0.001f, 13000) == 5);
  EnergyCounter big;
  CHECK(big.feed(100.0f, 5000) == 0);  // chip not reset at boot: baseline
  CHECK(big.resets == 1);
}

TEST(energy_rollover_across_reboot_over_midnight) {
  Accounting a;
  a.c = Accounting::blank();
  a.roll(2026, 1, 31);
  a.add(4755, 0.1f);  // ~1 kWh on 31 Jan
  Checkpoint saved = a.c;  // saved at shutdown before midnight
  Accounting b;
  b.c = saved;
  EnergyCounter ec;
  b.add(ec.feed(0.0f, 4000), 0.1f);
  b.add(ec.feed((float) (10 / PULSES_PER_KWH), 6000), 0.1f);  // before the first sync
  int r = b.roll(2026, 2, 1);
  CHECK(r == 3);
  CHECK(b.c.yday_pulses == 4755 + 10);
  CHECK(b.c.last_month_pulses == 4755 + 10);
  CHECK(b.kwh_today() == 0.0);
  b.add(10, 0.1f);
  CHECK(b.c.pulses - b.c.day_start == 10);
  CHECK(b.roll(2026, 1, 31) == 0);  // clock stepped back: no rollback
  CHECK(b.c.day_key == day_key(2026, 2, 1));
  CHECK(b.roll(2026, 2, 3) == 1);  // a skipped day: yesterday unknown
  CHECK(b.c.yday_pulses == -1);
}

TEST(energy_migration_and_cost_bound) {
  OldTotals o{};
  o.energy_saved = 1234.5f;
  o.energy_month_start = 1200.0f;
  o.energy_month_key = 2026 * 12 + 12;
  o.cost_saved = 150.0;
  o.cost_month_start = 145.0;
  o.cost_month_key = 2026 * 12 + 12;
  o.cost_day_key = 20261216;
  o.runtime_saved = 3600;
  Checkpoint c = migrate_totals(o);
  CHECK(c.flags & 1);
  CHECK(std::llabs((long long) c.pulses - std::llround(1234.5 * PULSES_PER_KWH)) <= 300);  // float input
  CHECK(c.month_key == o.energy_month_key);
  CHECK(c.cost_month_start == 145.0);
  CHECK(c.day_start == c.pulses);
  CHECK(c.runtime_s == 3600);
  OldTotals z{};
  z.energy_saved = 50.0f;
  Checkpoint c2 = migrate_totals(z);
  CHECK(c2.month_key == 0 && c2.yday_pulses == -1);  // first use: month starts at the migrated total
  Accounting a;
  a.c = c2;
  a.roll(2026, 12, 17);
  CHECK(a.kwh_month() == 0.0);
  // Cost comes from the accepted pulses only, so an implausible jump adds no cost.
  EnergyCounter ec;
  a.add(ec.feed(0.0f, 4000), 0.2f);
  double before = a.c.cost;
  a.add(ec.feed(1.0f, 6000), 0.2f);
  CHECK(a.c.cost == before);
  a.add(ec.feed(1.0f + (float) (10 / PULSES_PER_KWH), 8000), 0.2f);
  CHECK(a.c.cost > before);
}

TEST(energy_budget_and_save_policy) {
  Accounting a;
  a.c = Accounting::blank();
  a.roll(2026, 12, 1);
  a.saved();
  CHECK(!a.want_save());
  for (int i = 0; i < 899; i++) a.second(false, false);
  CHECK(!a.want_save());
  a.second(false, false);
  CHECK(a.want_save());
  a.saved();
  a.c.cost += 8.0;
  CHECK(a.budget(10.0f) == 1);
  CHECK(a.budget(10.0f) == 0);
  a.c.cost += 2.0;
  CHECK(a.budget(10.0f) == 2);
  CHECK(a.budget(10.0f) == 0);
  a.roll(2027, 1, 1);
  a.c.cost += 10.0;
  CHECK(a.budget(10.0f) == 3);
  CHECK(a.budget(0.0f) == 0);
}

TEST(done_alert_interrupted_runs) {
  float mins = 0;
  uint64_t rp = 0;
  {  // a full run
    DoneDetector d;
    bool fired = false;
    uint64_t t = 0;
    for (; t <= 120000; t += 2000) fired |= d.frame(true, true, 500, 20, 3, 60000, t, t, mins, rp);
    for (; t <= 300000 && !fired; t += 2000) fired |= d.frame(true, true, 1, 20, 3, 60000, t, t, mins, rp);
    CHECK(fired);
    CHECK(mins > 1.9f && mins < 2.2f);
  }
  {  // relay switched off during the run
    DoneDetector d;
    bool fired = false;
    uint64_t t = 0;
    for (; t <= 120000; t += 2000) fired |= d.frame(true, true, 500, 20, 3, 60000, t, t, mins, rp);
    fired |= d.frame(true, false, 0, 20, 3, 60000, t, t, mins, rp);
    for (t += 2000; t <= 400000; t += 2000) fired |= d.frame(true, false, 0, 20, 3, 60000, t, t, mins, rp);
    CHECK(!fired);
  }
  {  // a frame gap over 10 s ends the run
    DoneDetector d;
    bool fired = false;
    uint64_t t = 0;
    for (; t <= 120000; t += 2000) fired |= d.frame(true, true, 500, 20, 3, 60000, t, t, mins, rp);
    t += 20000;
    for (; t <= 400000; t += 2000) fired |= d.frame(true, true, 1, 20, 3, 60000, t, t, mins, rp);
    CHECK(!fired);
  }
}

TEST(standby_power_alert_load_while_off) {
  Standby s;
  CHECK(!s.frame(true, true, 2, 5, 10000, 0));
  CHECK(!s.frame(true, true, -2, 5, 10000, 8000));
  CHECK(s.frame(true, true, 2, 5, 10000, 10000));
  PowerAlert pa;
  CHECK(pa.frame(1100, 1000));
  CHECK(!pa.frame(1100, 1000));
  CHECK(!pa.frame(850, 1000));
  CHECK(!pa.frame(1100, 1000));
  CHECK(!pa.frame(700, 1000));
  CHECK(pa.frame(-1100, 1000));
  LoadWhileOff l;
  bool fired = false;
  for (uint64_t t = 2000; t <= 12000; t += 2000) fired |= l.frame(false, 0, 50, 0.2f, t);
  CHECK(!fired);  // within 13 s of the OFF
  for (uint64_t t = 14000; t <= 22000; t += 2000) fired |= l.frame(false, 0, 50, 0.2f, t);
  CHECK(!fired);  // counting from 14 s
  CHECK(l.frame(false, 0, 50, 0.2f, 24000));
  CHECK(!l.frame(false, 0, 50, 0.2f, 26000));  // once
  CHECK(l.active);
  l.frame(true, 0, 50, 0.2f, 28000);
  CHECK(!l.active);
}

// ---------------------------------------------------------------------------------------------------------------
// Schedules beyond the reproductions
TEST(sched_dst_spring_on_skipped_off_at_first_valid_minute) {
  int64_t e;
  CHECK(!resolve_local(CK, 2026, 3, 29, 3, 30, false, e));
  CHECK(resolve_local(CK, 2026, 3, 29, 3, 30, true, e));
  char b[32];
  fmt_local(e, b, sizeof(b));
  CHECK(strcmp(b, "2026-03-29 04:00") == 0);
  // Autumn: 03:30 happens twice, the first occurrence counts.
  CHECK(resolve_local(CK, 2026, 10, 25, 3, 30, false, e));
  CHECK(e == lt(2026, 10, 25, 0, 30) + 3 * 3600);  // 00:30 UTC
}

TEST(sched_dst_repeated_hour_fires_once) {
  SchedSim s;
  s.slots[0] = {true, 3 * 60 + 30, 3 * 60 + 45, 0};
  int64_t from = lt(2026, 10, 25, 2, 0);
  s.run(from, from + 4 * 3600, 30);
  CHECK(s.on_req == 1);
  CHECK(s.off_req == 1);
}

TEST(sched_tie_goes_to_off_and_latest_wins) {
  Event ev[3] = {{600, 0, true}, {600, 1, false}, {540, 0, true}};
  Pick p = latest_due(ev, 3, 0, 20);
  CHECK(p.any && !p.ev.on);
  Event e2[2] = {{1200, 0, false}, {1260, 1, true}};
  p = latest_due(e2, 2, 0, 30);
  CHECK(p.any && p.ev.on && p.ev.slot == 1);
}

TEST(sched_catchup_single_latest_or_skipped_after_user) {
  // Down from 07:00 to 21:30: 08:00 ON and 20:00 OFF were missed; only the OFF acts.
  SchedSim s;
  s.slots[0] = {true, 8 * 60, 20 * 60, 0};
  s.tick(lt(2026, 6, 10, 7, 0));
  s.tick(lt(2026, 6, 10, 7, 0, 30));
  SchedSim b;  // reboot: saved high-water minute only
  b.slots[0] = s.slots[0];
  b.s.hw_min = s.s.hw_min;
  b.c.request(true, Source::BOOT, 1000, b.ctx, b.io);
  b.tick(lt(2026, 6, 10, 21, 30));
  CHECK(b.on_req == 0 && b.off_req == 1);
  CHECK(!b.c.cmd);
  // Same, but the user switched in this boot before the first valid time: nothing acts.
  SchedSim u;
  u.slots[0] = s.slots[0];
  u.s.hw_min = s.s.hw_min;
  u.c.request(true, Source::USER, 1000, u.ctx, u.io);
  u.tick(lt(2026, 6, 10, 21, 30));
  CHECK(u.on_req == 0 && u.off_req == 0);
  CHECK(u.c.cmd);
  CHECK(u.s.hw_dirty);
}

TEST(sched_refusal_does_not_override_missed_stop) {
  Controller k;
  MockIo io;
  k.rec = Controller::blank();
  k.rec.wanted = 1;
  Ctx wait;
  wait.ready = Ready::WAIT_METER;
  k.boot(BootKind::POWER_ON, true, 0, wait, io);
  CHECK(k.request(true, Source::USER, 5000, wait, io).reason == Reason::WAIT_METER);
  k.tick(15000, {}, io);
  CHECK(k.cmd);
  Scheduler s;
  s.cfg_known = true;
  s.cfg = 1;
  s.hw_min = 100;
  Event ev[] = {{101 * 60, 0, false}, {106 * 60, 1, true}};
  Pick pk;
  CHECK(s.step(ev, 2, 107 * 60, true, 1, k.user_acted, pk) == Scheduler::ACT && !pk.ev.on);
  k.request(false, Source::USER, 16000, {}, io);
  CHECK(k.user_acted);
}

TEST(sched_resume_applies_missed_off_before_skipped_later_on) {
  // Down over an OFF at minute 101 and an ON at minute 106: the ON is skipped, the earlier OFF still acts.
  Event ev[2] = {{101 * 60, 0, false}, {106 * 60, 1, true}};
  Scheduler s;
  s.hw_min = 100;
  Pick pk;
  CHECK(s.step(ev, 2, 107 * 60, true, 1, false, pk) == Scheduler::ACT);
  CHECK(pk.any && !pk.ev.on && pk.ev.slot == 0);
  CHECK(s.hw_min == 107 && s.hw_dirty);
  CHECK(s.step(ev, 2, 108 * 60, true, 1, false, pk) == Scheduler::NONE);
  // A switch by hand in this boot skips the missed OFF too.
  Scheduler u;
  u.hw_min = 100;
  CHECK(u.step(ev, 2, 107 * 60, true, 1, true, pk) == Scheduler::SKIPPED);
  // Not resuming: the latest event (the ON) is the one that acts.
  Scheduler r;
  r.hw_min = 100;
  r.synced = true;
  r.clock = ClockState::SYNCED;
  r.last_min = 103;
  r.cfg_known = true;
  r.cfg = 1;
  CHECK(r.step(ev, 2, 107 * 60, true, 1, false, pk) == Scheduler::ACT);
  CHECK(pk.any && pk.ev.on && pk.ev.slot == 1);
}

TEST(sched_enabling_or_editing_acts_on_nothing) {
  SchedSim s;
  s.tick(lt(2026, 6, 10, 9, 0));
  s.slots[0] = {true, 8 * 60, 20 * 60, 0};  // enabled at 09:00 with ON at 08:00
  s.run(lt(2026, 6, 10, 9, 0, 10), lt(2026, 6, 10, 9, 5), 10);
  CHECK(s.on_req == 0);
  s.slots[0].on_min = 8 * 60 + 30;  // edited
  s.run(lt(2026, 6, 10, 9, 5, 10), lt(2026, 6, 10, 9, 10), 10);
  CHECK(s.on_req == 0);
  s.run(lt(2026, 6, 10, 19, 59), lt(2026, 6, 10, 20, 1), 10);
  CHECK(s.off_req == 1);
}

TEST(sched_next_event_and_first_use) {
  Event ev[40];
  DailySlot sl{true, 8 * 60, 20 * 60, 1};
  int64_t now = lt(2026, 6, 12, 21, 0);  // Friday evening
  int n = daily_events(CK, sl, 0, now, 0, 8, ev, 40);
  Pick p = next_event(ev, n, now);
  char b[32];
  fmt_local(p.ev.epoch, b, sizeof(b));
  CHECK(p.any && p.ev.on && strcmp(b, "2026-06-15 08:00") == 0);
  Scheduler s;  // hw 0: first use sets the mark, acts on nothing
  Pick pk;
  CHECK(s.step(ev, n, now, true, 1, false, pk) == Scheduler::NONE);
  CHECK(s.hw_min == now / 60 && s.hw_dirty);
  int old_last[4] = {0, 2 * 29000000 + 1, 0, 2 * 28000000};
  CHECK(migrate_hw(old_last, 4) == 29000000);
}

TEST(sched_record_carries_adopted_set) {
  // The record keeps the set the scheduler adopted (hash | 1, never 0) and the high-water minute; the boot restores
  // both. A missed OFF at minute 105, the first valid time at minute 107.
  Event ev[1] = {{105 * 60, 0, false}};
  Pick pk;
  for (uint32_t a : {0x1000u, 0x1001u, 0u}) {  // even, odd and zero hash of the applied set
    Scheduler s;
    s.hw_min = 100;
    s.cfg = a;
    s.cfg_known = true;
    SchedRecord r = sched_record(s);
    CHECK(r.version == SCHED_VERSION && r.cfg != 0 && r.cfg == (a | 1u) && r.hw_min == 100);
    Scheduler same;  // the same set in flash: no change, the missed OFF acts
    sched_restore(same, r, a);
    CHECK(same.cfg_known && same.cfg == a && same.hw_min == 100 && !same.hw_dirty);
    CHECK(same.step(ev, 1, 107 * 60, true, a, false, pk) == Scheduler::ACT && !pk.ev.on);
    Scheduler other;  // another set in flash (applied before a restart, record write lost): a change, nothing acts
    sched_restore(other, r, a + 2);
    CHECK(other.cfg_known && other.cfg != a + 2 && other.hw_min == 100 && !other.hw_dirty);
    CHECK(other.step(ev, 1, 107 * 60, true, a + 2, false, pk) == Scheduler::NONE);
    CHECK(other.hw_min == 107 && other.hw_dirty && sched_record(other).cfg == ((a + 2) | 1u));
  }
  // An older record (cfg 0): the set in flash is adopted, the missed OFF acts, and the record is written again with
  // the adopted set.
  Scheduler o;
  sched_restore(o, SchedRecord{SCHED_VERSION, 0, 100}, 0x2000u);
  CHECK(o.cfg_known && o.cfg == 0x2000u && o.hw_min == 100 && o.hw_dirty);
  CHECK(sched_record(o).cfg == 0x2001u && sched_record(o).hw_min == 100);
  CHECK(o.step(ev, 1, 107 * 60, true, 0x2000u, false, pk) == Scheduler::ACT);
  CHECK(sizeof(SchedRecord) == 16);
}

// ---------------------------------------------------------------------------------------------------------------
// More cases
TEST(alerts_retry_after_and_unconfirmed) {
  AlertQueue q;
  q.push("t", "m", false, false, 0, 0);
  int k = q.next(0, true);
  q.result(429, 1000, 600);  // the server's Retry-After (600 s) is longer than the 10 s step
  CHECK(q.q[k].next_ms == 601000);
  q.next(601000, true);
  q.result(503, 602000, 99999);  // capped at 1 h
  CHECK(q.q[k].next_ms == 602000 + 3600000);
  q.next(602000 + 3600000, true);
  q.result(200, 0, 0, false);  // 2xx without a message id: accepted but not confirmed, counted apart
  CHECK(q.sent == 0 && q.uncertain == 1 && q.count() == 0);
}

TEST(voltage_quality_counts_once_across_reboot) {
  VoltageQuality q;
  CHECK(!q.frame(190, 200, 250, false));  // untrusted frame: skipped
  CHECK(q.frame(195, 200, 250, true));
  CHECK(q.r.sags == 1 && q.r.sag_active);
  CHECK(!q.frame(196, 200, 250, true));
  VqRecord saved = q.r;  // saved on the change; the plug restarts during the sag
  VoltageQuality q2;
  q2.r = saved;
  CHECK(!q2.frame(195, 200, 250, true));
  CHECK(q2.r.sags == 1);  // not counted again
  CHECK(!q2.frame(201, 200, 250, true));  // inside the 2 V hysteresis
  CHECK(q2.frame(203, 200, 250, true) && !q2.r.sag_active);
  CHECK(q2.frame(195, 200, 250, true) && q2.r.sags == 2);
  CHECK(q2.frame(255, 200, 250, true) && q2.r.surges == 1 && q2.r.surge_active);
  VqRecord m = migrate_vq(7, -1);
  CHECK(m.version == VQ_VERSION && m.sags == 7 && m.surges == 0 && !m.sag_active);
}

TEST(voltage_window_empty_is_unknown) {
  VWindow w;
  float mn, mx;
  uint32_t n;
  w.take(mn, mx, n);
  CHECK(std::isnan(mn) && std::isnan(mx) && n == 0);
  w.add(231);
  w.add(NAN);
  w.add(228);
  w.take(mn, mx, n);
  CHECK(mn == 228 && mx == 231 && n == 2);
  w.take(mn, mx, n);
  CHECK(std::isnan(mn) && n == 0);
}

TEST(energy_without_clock_is_unpriced_and_peaks) {
  Accounting a;
  a.c = Accounting::blank();
  a.add(4755, 0.2f, false);
  CHECK(a.c.cost == 0.0 && a.x.unpriced == 4755 && a.kwh_unpriced() > 0.99);
  a.add(4755, 0.2f, true);
  CHECK(a.c.cost > 0.19 && a.x.unpriced == 4755);
  a.roll(2026, 12, 17);
  a.peak(-1200, 1765000000);
  a.peak(900, 1765000100);
  CHECK(a.c.peak_w == 1200 && a.x.peak_epoch == 1765000000);
  a.peak_temp(41);
  a.peak_temp(NAN);
  a.peak_temp(39);
  CHECK(a.x.peak_t == 41);
  a.roll(2026, 12, 18);
  CHECK(a.c.peak_w == 0 && a.x.peak_epoch == 0 && std::isnan(a.x.peak_t));
}

TEST(history_series_missing_partial_and_slots) {
  Series<4> s;
  Bucket closed{};
  CHECK(!s.advance(10, closed));
  s.add(1.0, 0.2);
  CHECK(s.advance(11, closed) && closed.key == 10 && closed.kwh == 1.0f && closed.flags == 0);
  s.add(0.5, 0.1);
  CHECK(s.advance(13, closed) && closed.key == 11);
  CHECK(s.b[0].key == 10 && s.b[1].key == 11 && s.b[2].key == 12 && (s.b[2].flags & B_MISSING));
  CHECK(s.b[3].key == 13 && s.b[3].flags == 0 && s.missing() == 1);
  CHECK(!s.advance(12, closed));  // clock back: the open bucket stays and is partial
  CHECK(s.b[3].key == 13 && (s.b[3].flags & B_PARTIAL));
  CHECK(s.advance(100, closed) && closed.key == 13);  // a long gap: all missing but the open one
  CHECK(s.b[0].key == 97 && s.missing() == 3);
  // Saved slots: one record per bucket in slot key % N, checked on load.
  Bucket b10{10, 1.0f, 0.2f, 0};
  SlotRec r = seal(b10);
  CHECK(slot_ok(r, 10 % 4, 4));
  CHECK(!slot_ok(r, 3, 4));
  SlotRec bad = r;
  bad.b.kwh = 9.0f;
  CHECK(!slot_ok(bad, 2, 4));
  SlotRec empty{};
  CHECK(!slot_ok(empty, 0, 4));
  // Rebuild after a reboot from the closed slots and the open bucket of the checkpoint.
  Bucket cl[2] = {{11, 0.5f, 0.1f, 0}, {10, 1.0f, 0.2f, 0}};
  Bucket open{13, 0.3f, 0.05f, 0};
  Series<4> t;
  CHECK(t.rebuild(cl, 2, open));
  CHECK(t.b[0].key == 10 && t.b[1].key == 11 && t.b[2].key == 12 && (t.b[2].flags & B_MISSING));
  CHECK(t.b[3].key == 13 && t.b[3].kwh == 0.3f);
  // An older open bucket than the newest sealed slot: the sealed slot is the newest and is not the open one.
  Series<4> u;
  Bucket old_open{10, 0.9f, 0.1f, 0};
  CHECK(!u.rebuild(cl, 2, old_open));
  CHECK(u.b[3].key == 11 && u.b[3].kwh == 0.5f && u.b[3].flags == 0);
}

TEST(power_ring_bins_missing_and_clipped) {
  PowerRing r;
  for (uint64_t t = 0; t < 30000; t += 2000) r.frame(100, t);  // bins 0, 1, 2
  r.tick(30000);
  CHECK(r.count == 3);
  CHECK(r.at(0).dw == 1000 && r.at(0).n == 5 && r.at(0).flags == 0);
  r.tick(70000);  // bins 3..6 without frames
  CHECK(r.count == 7 && (r.at(3).flags & PB_MISSING) && (r.at(6).flags & PB_MISSING));
  r.frame(4000, 70000);
  r.frame(-500, 72000);
  r.tick(80000);
  CHECK(r.at(7).dw == 17500 && r.at(7).flags == 0);
  r.frame(4000, 80000);
  r.tick(90000);
  CHECK(r.at(8).dw == 32767 && (r.at(8).flags & PB_CLIPPED));
  for (uint64_t t = 90000; t < 90000 + 400 * 10000ull; t += 10000) r.frame(1, t);
  CHECK(r.count == PowerRing::N);
}

// Load steps: trusted frames every 2 s from 20 s after boot (step_t), the number of steps accepted.
static uint64_t step_t;
static int step_feed(StepLog &s, std::initializer_list<float> ws, bool trusted = true) {
  int n = 0;
  for (float w : ws) {
    n += s.feed(step_t, w, trusted) ? 1 : 0;
    step_t += 2000;
  }
  return n;
}

TEST(load_step_needs_two_frames_beyond) {
  StepLog s;
  step_t = 20000;
  CHECK(step_feed(s, {100, 160, 100}) == 0 && s.count == 0);
  CHECK(step_feed(s, {100, 40, 100, 100}) == 0 && s.count == 0);  // one frame beyond, then back
  CHECK(step_feed(s, {120, 124}) == 0 && s.count == 0);           // 24 W: below the threshold
  // Then 160 and 161: one step from the plateau 100 to the new level, at the time of the first 160 frame.
  uint64_t first = step_t;
  CHECK(step_feed(s, {100, 160, 161}) == 1 && s.count == 1);
  first += 2000;
  CHECK(s.at(0).from_w == 100 && s.at(0).to_w == 161 && s.at(0).ms == first && s.at(0).seq == 1);
  CHECK(step_feed(s, {161, 160, 162}) == 0 && s.count == 1);  // the baseline moved
}

TEST(load_step_drop_and_direction) {
  StepLog s;
  step_t = 20000;
  CHECK(step_feed(s, {100, 100, 40}) == 0);
  uint64_t first = step_t - 2000;
  CHECK(step_feed(s, {39}) == 1 && s.at(0).from_w == 100 && s.at(0).to_w == 39 && s.at(0).ms == first);
  // Beyond in opposite directions does not accept; the second frame is the new candidate with its own time.
  StepLog o;
  step_t = 20000;
  CHECK(step_feed(o, {100, 160}) == 0);
  first = step_t;
  CHECK(step_feed(o, {40, 41}) == 1 && o.count == 1 && o.at(0).from_w == 100 && o.at(0).to_w == 41 &&
        o.at(0).ms == first);
}

TEST(load_step_gap_and_untrusted_reseed) {
  StepLog s;
  step_t = 20000;
  step_feed(s, {100, 100});
  step_t += 2000;  // one frame missing: 4 s between frames
  CHECK(step_feed(s, {160, 160}) == 0 && s.count == 0);
  step_feed(s, {160, 220});
  step_t += 2000;  // the candidate does not survive the gap
  CHECK(step_feed(s, {221, 221}) == 0 && s.count == 0);
  step_feed(s, {221, 280});
  CHECK(step_feed(s, {280}, false) == 0 && step_feed(s, {281, 281}) == 0 && s.count == 0);
  step_feed(s, {281});
  CHECK(step_feed(s, {340}) == 0 && !s.feed(step_t, NAN, true) && (step_t += 2000) && step_feed(s, {341}) == 0 &&
        s.count == 0);
  CHECK(step_feed(s, {400, 400}) == 1 && s.at(0).from_w == 341);  // seeded at 341 after the bad frame
}

TEST(load_step_reseed_on_relay_edge_and_calibration) {
  StepLog s;
  step_t = 20000;
  step_feed(s, {100, 160});
  s.reseed(step_t - 1000);  // a calibration change between the frames
  CHECK(step_feed(s, {161, 161}) == 0 && s.count == 0);
  // A trip on the frame at step_t: the relay edge re-seeds before that frame is fed, which then does not count,
  // and the frames after it seed the new baseline (no step from 3000 W to 0).
  step_feed(s, {3000});
  s.edge(step_t);
  CHECK(step_feed(s, {3000}) == 0);
  CHECK(step_feed(s, {0, 0, 0}) == 0 && s.count == 0);
  // The same poll fed twice is not a second frame.
  CHECK(step_feed(s, {0, 60}) == 0);
  step_t -= 2000;
  CHECK(step_feed(s, {60}) == 0 && s.count == 0);
  uint64_t first = step_t - 2000;
  CHECK(step_feed(s, {61}) == 1 && s.at(0).ms == first && s.at(0).from_w == 0);
}

// The first frame after a relay edge covers part of the time before it (the meter integrates over its poll): it does
// not become the plateau whatever its time after the edge (also 3 s, or later after a gap), and an untrusted frame
// before it does not take its place. The next full frame does; a real step after it is still logged.
TEST(load_step_partial_frame_after_relay_edge) {
  for (uint64_t first : {1000ull, 2000ull, 3000ull, 3500ull}) {
    StepLog s;
    step_t = 20000;
    step_feed(s, {0, 0});
    uint64_t edge = step_t;
    s.edge(edge);
    step_t = edge + first;
    CHECK(step_feed(s, {500, 1000, 1000, 1000}) == 0 && s.count == 0);
    CHECK(step_feed(s, {1500, 1500}) == 1 && s.at(0).from_w == 1000 && s.at(0).to_w == 1500);
  }
  StepLog s;
  step_t = 20000;
  step_feed(s, {0, 0});
  s.edge(step_t);
  step_t += 1000;
  CHECK(step_feed(s, {0}, false) == 0 && step_feed(s, {500, 1000, 1000, 1000}) == 0 && s.count == 0);
}

TEST(load_step_quiet_period) {
  StepLog s;
  step_t = 20000;
  CHECK(step_feed(s, {100, 160, 160}) == 1);  // accepted at 24 s, quiet until 34 s
  CHECK(step_feed(s, {220, 220, 220, 220}) == 0 && s.count == 1);
  CHECK(step_t == 34000 && step_feed(s, {220, 220}) == 1 && s.count == 2);
  CHECK(s.at(1).ms == 34000 && s.at(1).from_w == 160 && s.at(1).to_w == 220 && s.at(1).seq == 2);
}

TEST(load_step_ring_keeps_last_four) {
  StepLog s;
  step_t = 20000;
  step_feed(s, {0});
  int n = 0;
  for (int k = 1; k <= 5; k++) {
    float w = (float) (k * 100);
    n += step_feed(s, {w, w, w, w, w, w, w});
  }
  CHECK(n == 5 && s.count == StepLog::N && s.seq == 5);
  for (int k = 0; k < StepLog::N; k++) {
    CHECK(s.at(k).seq == (uint32_t) (k + 2) && s.at(k).from_w == (k + 1) * 100 && s.at(k).to_w == (k + 2) * 100);
    if (k > 0) CHECK(s.at(k).ms > s.at(k - 1).ms);
  }
  s.reseed(step_t);  // keeps the entries and the numbering
  step_t += 2000;
  CHECK(step_feed(s, {0, 0, 0}) == 0 && step_feed(s, {80, 80}) == 1 && s.at(3).seq == 6 && s.at(0).seq == 3);
}

TEST(load_step_watts_clamped) {
  StepLog s;
  step_t = 20000;
  CHECK(step_feed(s, {0, 40000, 40000}) == 1 && s.at(0).to_w == 32767);
  CHECK(step_feed(s, {45000, 45000, 45000, 45000, 45000, 45000}) == 0);  // the same clamped plateau
  CHECK(step_feed(s, {-40000, -40000}) == 1 && s.at(1).from_w == 32767 && s.at(1).to_w == -32768);
}

// Minute energy: the accounting path of glue/energy.h on the host (meter counter, calibration scale, Accounting with
// the day roll before the add) and the minute log fed with the same delta and the same timestamp. Acquisitions every
// 2 s at odd seconds, 30 per minute.
struct MinuteSim {
  EnergyCounter ec;
  PulseScale ps;
  Accounting acct;
  MinuteLog log;
  double kwh = 0;
  uint64_t ms = 20000;
  int64_t epoch = 0;
  float gain = 1.0f, price = 0.15f;
  bool back = false;  // the scheduler's clock state is "stepped back": the acquisitions are undated
  // Starts so that the first acquisition is at second 1 of UTC minute m.
  explicit MinuteSim(int64_t m) : epoch(m * 60 - 1) {}
  // One acquisition `dt` ms after the last one at `w` watts; the clock moved by `de` s (dt / 1000 by default).
  void acq(float w, bool dated = true, uint64_t dt = 2000, int64_t de = INT64_MIN) {
    this->ms += dt;
    this->epoch += de == INT64_MIN ? (int64_t) (dt / 1000) : de;
    this->kwh += (double) w * (double) dt / 3.6e9;
    uint32_t d = this->ps.scale(this->ec.feed((float) this->kwh, this->ms), this->gain);
    dated = dated && !this->back;
    if (dated) {
      time_t t = (time_t) this->epoch;
      struct tm lt{};
      localtime_r(&t, &lt);
      this->acct.roll(lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday);
    }
    this->acct.add(d, dated ? this->price : NAN, dated);
    this->log.feed(this->ms, this->epoch, dated, this->back, d);
  }
  void minute(float w) {
    for (int k = 0; k < 30; k++) this->acq(w);
  }
  // Dated pulses so far (the undated ones are not in any minute).
  uint64_t dated() const { return this->acct.c.pulses - this->acct.x.unpriced; }
  bool has(int64_t m) const {
    for (int k = 0; k < this->log.count; k++) {
      if (this->log.at(k).utc_minute == m) return true;
    }
    return false;
  }
};

TEST(minute_energy_equals_accounting_across_hour) {
  const int64_t M = 1800000000 / 60 - 3;  // 07:57 UTC; M + 3 is 08:00
  MinuteSim s(M);
  s.gain = 1.05f;  // the calibration scale is in the delta
  s.minute(500);
  uint64_t a0 = s.dated();
  s.minute(1000);
  uint64_t a1 = s.dated();
  s.minute(2000);
  uint64_t a2 = s.dated();
  s.minute(1000);  // 07:59 -> 08:00
  uint64_t a3 = s.dated();
  s.acq(1000);  // closes 08:00
  CHECK(s.log.count == 3);
  CHECK(s.log.at(0).utc_minute == M + 3 && (s.log.at(0).utc_minute * 60) % 3600 == 0 &&
        s.log.at(1).utc_minute == M + 2 && s.log.at(2).utc_minute == M + 1);
  CHECK(s.log.at(0).pulses == a3 - a2 && s.log.at(1).pulses == a2 - a1 && s.log.at(2).pulses == a1 - a0);
  CHECK(s.log.at(0).pulses + s.log.at(1).pulses + s.log.at(2).pulses == a3 - a0);
  CHECK(!s.log.at(0).partial && !s.log.at(1).partial && !s.log.at(2).partial);
  // Wh by the accounting's conversion: 1 kW for a minute x 1.05, within one pulse.
  CHECK(minute_wh(s.log.at(0).pulses) == (double) (a3 - a2) / PULSES_PER_KWH * 1000.0);
  CHECK(std::fabs(minute_wh(s.log.at(0).pulses) - 17.5) <= 2 * 1000.0 / PULSES_PER_KWH);
}

TEST(minute_energy_boot_minute_partial) {
  const int64_t M = 1800000000 / 60;
  MinuteSim s(M);
  s.minute(300);
  CHECK(s.log.count == 0);  // the open minute is not shown
  s.minute(300);
  CHECK(s.log.count == 1 && s.log.at(0).utc_minute == M && s.log.at(0).partial && s.log.at(0).pulses > 0);
  s.acq(300);
  CHECK(s.log.count == 2 && s.log.at(0).utc_minute == M + 1 && !s.log.at(0).partial);
}

TEST(minute_energy_genuine_zero_present) {
  const int64_t M = 1800000000 / 60;
  MinuteSim s(M);
  s.minute(300);
  s.minute(300);
  s.minute(0);
  s.minute(300);
  CHECK(s.log.count == 3 && s.log.at(0).utc_minute == M + 2 && s.log.at(0).pulses == 0 && !s.log.at(0).partial &&
        minute_wh(s.log.at(0).pulses) == 0.0);
}

TEST(minute_energy_missing_minute_absent) {
  const int64_t M = 1800000000 / 60;
  MinuteSim s(M);
  s.minute(300);
  s.minute(300);
  uint64_t a1 = s.dated();
  s.minute(300);  // M + 2, the last acquisition at second 59
  s.acq(300, true, 62000);  // no acquisition in M + 3: the next one is at second 1 of M + 4
  for (int k = 0; k < 29; k++) s.acq(300);
  uint64_t a4 = s.dated();
  s.acq(300);
  // Shown: the three minutes before the open one (M + 5) that had acquisitions; M + 3 is absent, not zero.
  CHECK(s.log.count == 2 && s.log.at(0).utc_minute == M + 4 && s.log.at(1).utc_minute == M + 2 && !s.has(M + 3));
  // Both sides of the gap are partial (the tail of M + 2 and the gap's energy went to M + 4).
  CHECK(s.log.at(0).partial && s.log.at(1).partial);
  CHECK(s.log.at(0).pulses + s.log.at(1).pulses == a4 - a1);
  // A long gap drops the minutes older than three before the new one: no stale entry.
  for (int k = 0; k < 29; k++) s.acq(300);
  s.acq(300, true, 600000);
  CHECK(s.log.count == 0);
  s.acq(300);
  CHECK(s.log.count == 1 && s.log.at(0).utc_minute == M + 15 && s.log.at(0).partial);
}

TEST(minute_energy_local_midnight) {
  const int64_t M = 1799964000 / 60;  // 2027-01-15 00:00 in the test zone (22:00 UTC)
  MinuteSim s(M - 3);
  s.minute(1000);
  uint64_t d0 = s.acct.c.pulses - s.acct.c.day_start;
  s.minute(1000);  // 23:58
  s.minute(2000);  // 23:59
  s.minute(1000);  // 00:00
  uint64_t today = s.acct.c.pulses - s.acct.c.day_start;
  s.acq(1000);
  CHECK(s.log.count == 3 && s.log.at(0).utc_minute == M && s.log.at(0).pulses == today);
  CHECK(s.acct.c.yday_pulses >= 0 && s.log.at(1).pulses + s.log.at(2).pulses == (uint64_t) s.acct.c.yday_pulses - d0);
}

TEST(minute_energy_dst_fall_back_utc_keys) {
  const int64_t M = 1792890000 / 60;  // 2026-10-25 01:00 UTC: 03:59 summer time is followed by 03:00 winter time
  MinuteSim s(M - 3);
  s.minute(500);
  uint64_t a0 = s.dated();
  s.minute(500);
  s.minute(800);
  s.minute(500);
  uint64_t a3 = s.dated();
  s.acq(500);
  time_t t0 = (time_t) (s.log.at(0).utc_minute * 60), t1 = (time_t) (s.log.at(1).utc_minute * 60);
  struct tm l0{}, l1{};
  localtime_r(&t0, &l0);
  localtime_r(&t1, &l1);
  CHECK(l0.tm_hour == 3 && l0.tm_min == 0 && l1.tm_hour == 3 && l1.tm_min == 59);  // the local clock went back
  CHECK(s.log.count == 3 && s.log.at(0).utc_minute == M && s.log.at(1).utc_minute == M - 1 &&
        s.log.at(2).utc_minute == M - 2);
  CHECK(s.log.at(0).pulses + s.log.at(1).pulses + s.log.at(2).pulses == a3 - a0);
}

TEST(minute_energy_clock_step_back_clears) {
  const int64_t M = 1800000000 / 60;
  MinuteSim s(M);
  for (int k = 0; k < 4; k++) s.minute(300);
  s.acq(300);
  CHECK(s.log.count == 3);
  s.acq(300, true, 2000, -120);  // two minutes back: second 1 of M + 2
  CHECK(s.log.count == 0);
  for (int k = 0; k < 29; k++) s.acq(300);  // the rest of M + 2
  s.minute(300);
  CHECK(s.log.count == 1 && s.log.at(0).utc_minute == M + 2 && s.log.at(0).partial);  // the first after the clear
  s.acq(300);
  CHECK(s.log.count == 2 && !s.log.at(0).partial);
  // A step back inside one minute (here 10 s) clears too: that minute would hold more than a minute of energy.
  for (int k = 0; k < 10; k++) s.acq(300);
  s.acq(300, true, 2000, -10);
  CHECK(s.log.count == 0);
}

// The scheduler saw the step back first (its high-water minute is ahead of the clock): the accounting leaves the
// acquisitions undated, and the minutes from before the step are cleared, also when the clock is then set forward.
TEST(minute_energy_scheduler_step_back_clears) {
  const int64_t M = 1800000000 / 60;
  MinuteSim s(M);
  for (int k = 0; k < 4; k++) s.minute(300);
  s.acq(300);
  CHECK(s.log.count == 3);
  s.back = true;
  for (int k = 0; k < 5; k++) s.acq(300);
  CHECK(s.log.count == 0);
  s.back = false;
  for (int k = 0; k < 24; k++) s.acq(300);  // the rest of M + 4
  s.acq(300);
  CHECK(s.log.count == 1 && s.log.at(0).utc_minute == M + 4 && s.log.at(0).partial);
}

TEST(minute_energy_clock_step_forward_partial) {
  const int64_t M = 1800000000 / 60;
  MinuteSim s(M);
  s.minute(300);
  for (int k = 0; k < 10; k++) s.acq(300);  // M + 1 up to second 19
  s.acq(300, true, 2000, 30);  // 30 s forward, still in M + 1
  for (int k = 0; k < 5; k++) s.acq(300);
  s.minute(300);
  CHECK(s.log.count == 2 && s.log.at(0).utc_minute == M + 1 && s.log.at(0).partial);
  s.acq(300);
  CHECK(s.log.count == 3 && s.log.at(0).utc_minute == M + 2 && !s.log.at(0).partial);
  // 150 s forward across minutes: the minute left and the one entered are partial, the skipped ones absent.
  for (int k = 0; k < 29; k++) s.acq(300);
  s.acq(300, true, 2000, 150);  // from second 59 of M + 3 to second 29 of M + 6
  for (int k = 0; k < 15; k++) s.acq(300);
  CHECK(s.log.count == 1 && s.log.at(0).utc_minute == M + 3 && s.log.at(0).partial);
  s.acq(300);
  CHECK(s.log.count == 1 && s.log.at(0).utc_minute == M + 6 && s.log.at(0).partial && !s.has(M + 4) &&
        !s.has(M + 5));
}

TEST(minute_energy_unsynced_skipped) {
  const int64_t M = 1800000000 / 60;
  MinuteSim s(M);
  s.minute(300);
  s.minute(300);  // M + 1 clean
  uint64_t a0 = s.dated();
  for (int k = 0; k < 10; k++) s.acq(300);
  for (int k = 0; k < 5; k++) s.acq(300, false);  // M + 2: 10 s without a valid clock
  for (int k = 0; k < 15; k++) s.acq(300);
  for (int k = 0; k < 25; k++) s.acq(300);
  for (int k = 0; k < 10; k++) s.acq(300, false);  // second 51 of M + 3 to second 9 of M + 4
  for (int k = 0; k < 25; k++) s.acq(300);
  uint64_t a4 = s.dated();
  s.acq(300);
  CHECK(s.acct.x.unpriced > 0);
  CHECK(s.log.count == 3 && s.log.at(0).utc_minute == M + 4 && s.log.at(0).partial && s.log.at(1).partial &&
        s.log.at(2).partial);
  // The undated pulses are in no minute: the minutes sum to the dated accounting difference.
  uint64_t sum = s.log.at(0).pulses + s.log.at(1).pulses + s.log.at(2).pulses;
  CHECK(sum == a4 - a0);
  s.minute(300);
  CHECK(s.log.at(0).utc_minute == M + 5 && !s.log.at(0).partial);
}

// With readings 1 s apart one undated reading leaves no gap above 3 s between the dated ones: the undated mark itself
// makes its minute partial, and the next minute too when the minute changes right after it (with 2 s readings the gap
// rule would mark them as well).
TEST(minute_energy_undated_with_1s_readings) {
  const int64_t M = 1800000000 / 60;
  MinuteSim s(M);
  for (int k = 0; k < 120; k++) s.acq(300, true, 1000);  // M (boot), M + 1
  for (int k = 0; k < 29; k++) s.acq(300, true, 1000);   // M + 2 up to second 28
  s.acq(300, false, 1000);                               // second 29 undated, dated readings around it in M + 2
  for (int k = 0; k < 90; k++) s.acq(300, true, 1000);   // the rest of M + 2, M + 3
  s.acq(300, true, 1000);                                // closes M + 3
  CHECK(s.log.count == 3 && s.log.at(0).utc_minute == M + 3 && !s.log.at(0).partial && s.log.at(1).partial &&
        !s.log.at(2).partial);
  for (int k = 0; k < 58; k++) s.acq(300, true, 1000);  // M + 4 up to second 58
  s.acq(300, false, 1000);                              // second 59 undated: the minute changes after it
  for (int k = 0; k < 60; k++) s.acq(300, true, 1000);  // M + 5
  s.acq(300, true, 1000);                               // closes M + 5
  CHECK(s.log.at(0).utc_minute == M + 5 && s.log.at(0).partial && s.log.at(1).utc_minute == M + 4 &&
        s.log.at(1).partial && s.log.at(2).utc_minute == M + 3);
  for (int k = 0; k < 60; k++) s.acq(300, true, 1000);
  CHECK(s.log.at(0).utc_minute == M + 6 && !s.log.at(0).partial);
}

TEST(minute_energy_not_cost) {
  const int64_t M = 1800000000 / 60;
  MinuteSim a(M), b(M);
  b.price = 0.09226f;
  for (int k = 0; k < 4; k++) {
    a.minute(1500);
    b.minute(1500);
  }
  a.acq(1500);
  b.acq(1500);
  CHECK(a.acct.c.cost != b.acct.c.cost && a.log.count == 3 && b.log.count == 3);
  for (int k = 0; k < 3; k++) {
    CHECK(a.log.at(k).pulses == b.log.at(k).pulses && minute_wh(a.log.at(k).pulses) == minute_wh(b.log.at(k).pulses) &&
          minute_wh(a.log.at(k).pulses) > 0.0);
  }
}

TEST(minute_energy_calibration_clears) {
  const int64_t M = 1800000000 / 60;
  MinuteSim s(M);
  for (int k = 0; k < 3; k++) s.minute(300);
  s.acq(300);
  CHECK(s.log.count == 3);
  s.log.clear(MinuteClear::CALIBRATION);  // a calibration change
  s.gain = 1.08f;
  CHECK(s.log.count == 0);
  for (int k = 0; k < 29; k++) s.acq(300);
  s.acq(300);
  CHECK(s.log.count == 1 && s.log.at(0).utc_minute == M + 3 && s.log.at(0).partial);
}

// The log keeps the reason and the minutes dropped by the last clear that dropped any: none after a boot and for a
// clear of an empty log; the newest dropped minute (the open one at the clear, also for a clock step back) and a mask
// of the minutes with entries back from it (bit k: k minutes before); the acquisitions while the scheduler's clock is
// stepped back record it at the first of them (the later ones find the log empty and keep it); a later clear
// replaces it.
TEST(minute_energy_clear_reason_kept) {
  const int64_t M = 1800000000 / 60;
  MinuteSim s(M);
  CHECK(s.log.clear_why == MinuteClear::NONE);
  s.log.clear(MinuteClear::CALIBRATION);
  CHECK(s.log.clear_why == MinuteClear::NONE);  // nothing dropped
  for (int k = 0; k < 3; k++) s.minute(300);
  s.acq(300);  // second 1 of M + 3, the open minute
  s.log.clear(MinuteClear::CALIBRATION);
  CHECK(s.log.clear_why == MinuteClear::CALIBRATION && s.log.clear_minute == M + 3 && s.log.clear_mask == 0xF);
  s.log.clear(MinuteClear::CLOCK);  // the log is empty: kept
  CHECK(s.log.clear_why == MinuteClear::CALIBRATION && s.log.clear_minute == M + 3 && s.log.clear_mask == 0xF);
  for (int k = 0; k < 29; k++) s.acq(300);
  s.minute(300);
  s.acq(300);                    // second 1 of M + 5
  s.acq(300, true, 2000, -120);  // back to second 1 of M + 3
  CHECK(s.log.count == 0 && s.log.clear_why == MinuteClear::CLOCK && s.log.clear_minute == M + 5 &&
        s.log.clear_mask == 0x7);  // M + 5 open, M + 3 and M + 4 closed
  for (int k = 0; k < 29; k++) s.acq(300);
  s.acq(300);  // second 1 of M + 4
  s.back = true;
  for (int k = 0; k < 5; k++) s.acq(300);
  CHECK(s.log.count == 0 && s.log.clear_why == MinuteClear::CLOCK && s.log.clear_minute == M + 4 &&
        s.log.clear_mask == 0x3);
  s.back = false;
  s.acq(300);
  s.log.clear(MinuteClear::CALIBRATION);
  CHECK(s.log.clear_why == MinuteClear::CALIBRATION && s.log.clear_minute == M + 4 && s.log.clear_mask == 0x1);
}

// The dropped minutes are exactly the ones with entries at the clear: a minute before the boot, minutes of a meter
// gap and the minutes the clock steps back to are not among them.
TEST(minute_energy_clear_drops_exact_minutes) {
  const int64_t M = 1800000000 / 60;
  {  // boot at second 30 of M, a calibration change at second 40: only M dropped, not M - 1 before the boot
    MinuteSim s(M);
    s.acq(300, true, 2000, 31);
    for (int k = 0; k < 5; k++) s.acq(300);
    s.log.clear(MinuteClear::CALIBRATION);
    CHECK(s.log.clear_why == MinuteClear::CALIBRATION && s.log.clear_minute == M && s.log.clear_mask == 0x1);
  }
  {  // entries in M, no frames in M + 1 and M + 2, entries in M + 3, a calibration change in M + 3: M and M + 3
    MinuteSim s(M);
    s.minute(300);
    s.acq(300, true, 122000);  // second 1 of M + 3
    for (int k = 0; k < 10; k++) s.acq(300);
    s.log.clear(MinuteClear::CALIBRATION);
    CHECK(s.log.clear_minute == M + 3 && s.log.clear_mask == 0x9);
  }
  {  // a step back of 1 h from M + 3: the dropped M .. M + 3, nothing an hour earlier
    MinuteSim s(M);
    for (int k = 0; k < 3; k++) s.minute(300);
    s.acq(300);
    s.acq(300, true, 2000, -3600);
    CHECK(s.log.count == 0 && s.log.clear_why == MinuteClear::CLOCK && s.log.clear_minute == M + 3 &&
          s.log.clear_mask == 0xF);
  }
}

TEST(sched_cfg_validation_and_record) {
  SchedCfg c{};
  c.version = SCHED_CFG_VERSION;
  c.en1 = 1;
  c.on1 = 8 * 60;
  c.off1 = 20 * 60;
  c.days1 = 1;
  const char *why = nullptr;
  CHECK(sched_cfg_valid(c, &why));
  c.off1 = c.on1;
  CHECK(!sched_cfg_valid(c, &why) && strcmp(why, "schedule: on time equals off time") == 0);
  c.en1 = 0;
  CHECK(sched_cfg_valid(c, &why));  // a disabled slot may hold anything in range
  c.on2 = 1440;
  CHECK(!sched_cfg_valid(c, &why));
  c.on2 = 0;
  c.sun_off = 121;
  CHECK(!sched_cfg_valid(c, &why));
  c.sun_off = -30;
  uint32_t h = sched_cfg_hash(c);
  c.check = sched_cfg_check(c);
  CHECK(sched_cfg_loaded_ok(c));
  CHECK(sched_cfg_hash(c) == h);  // the check field is not part of the hash
  c.days2 = 2;
  CHECK(!sched_cfg_loaded_ok(c) && sched_cfg_hash(c) != h);
}

TEST(sched_run_end_pairs_slots) {
  Event ev[5] = {{1000, 0, true}, {3000, 1, false}, {5000, 0, false}, {9000, 0, false}, {7000, 3, false}};
  int64_t off = 0;
  // The earliest later OFF of any slot ends the run (an earlier OFF of another slot is not ignored).
  CHECK(run_end(ev, 5, ev[0], off) && off == 3000);
  Event sunset{4000, 2, true};
  CHECK(run_end(ev, 5, sunset, off) && off == 4980);  // 5000 s rounded down to the minute (83 min)
  Event late{9500, 0, true};
  CHECK(!run_end(ev, 5, late, off));
  Event e2[3] = {{600, 0, true}, {1200, 0, false}, {1800, 1, true}};
  Pick a = next_event(e2, 3, 0);
  Pick b = next_event_after(e2, 3, 0, &a);
  CHECK(a.any && a.ev.epoch == 600 && b.any && b.ev.epoch == 1200);
}

TEST(negative_power_and_load_absent) {
  NegativePower np;
  bool fired = false;
  for (uint64_t t = 0; t < 60000; t += 2000) fired |= np.frame(true, -10, t);
  CHECK(!fired);
  CHECK(np.frame(true, -10, 60000));
  CHECK(!np.frame(true, -10, 62000));  // once
  NegativePower g;
  for (uint64_t t = 0; t <= 30000; t += 2000) g.frame(true, -10, t);
  for (uint64_t t = 40000; t <= 90000; t += 2000) fired = g.frame(true, -10, t);  // a 10 s gap restarted it
  CHECK(!fired && !g.alerted);
  CHECK(!NegativePower{}.frame(false, -10, 0));
  LoadAbsent la;
  fired = false;
  for (uint64_t t = 0; t < 90000; t += 2000) fired |= la.frame(true, true, 0, 1, 5, 30000, t);
  CHECK(!fired);  // 60 s grace, then 30 s
  CHECK(la.frame(true, true, 0, 1, 5, 30000, 90000));
  CHECK(!la.frame(true, true, 0, 1, 5, 30000, 92000));
  CHECK(!la.frame(true, true, 0, 50, 5, 30000, 94000) && !la.alerted);  // load back
  CHECK(!la.frame(false, true, 0, 1, 5, 30000, 200000));  // not enabled
}

// ---------------------------------------------------------------------------------------------------------------
// LED renderer
TEST(led_priorities_and_lit_phases) {
  LedIn in{0, true, true, true, true, true, true, 1500, 3000};
  LedOut o = led_render(in);
  CHECK(o.on && o.r == 1.0f && o.g == 0.0f && o.b == 0.0f);  // fault first, also over Identify
  in.fault = false;
  o = led_render(in);
  CHECK(o.on && o.r == 1.0f && o.g == 0.0f && o.b == 1.0f);  // identify
  in.fault = true;
  in.identify = false;
  o = led_render(in);
  CHECK(o.on && o.r == 1.0f && o.g == 0.0f && o.b == 0.0f);  // fault, also at night
  in.now = 1500;
  CHECK(!led_render(in).on);  // slow blink off phase
  in.now = 0;
  in.fault = false;
  in.relay_on = false;
  o = led_render(in);
  CHECK(o.on && o.b == 1.0f);  // fallback AP with the relay off
  in.ap = in.lost = false;
  CHECK(!led_render(in).on);  // night
  in.night = false;
  in.relay_on = true;
  o = led_render(in);
  CHECK(o.on && o.r == 1.0f && o.g == 1.0f && o.b == 0.0f && o.bri == 0.5f);  // 50 % load: yellow
  in.w = NAN;
  o = led_render(in);
  CHECK(o.on && o.b == 1.0f);  // unknown power: white
  CHECK(!o.same(LedOut{true, 1, 1, 0.9f, 0.5f}));
  CHECK(!o.same(LedOut{true, 1, 1, 1, 0.8f}));
  CHECK(LedOut{false, 1, 0, 0, 1}.same(LedOut{false, 0, 1, 0, 0}));
}

// The strict check before the settings parser.
TEST(json_strict_settings_file) {
  auto ok = [](const char *t) { return json_strict(t, strlen(t)) == nullptr; };
  CHECK(ok("{\"format\":\"shelly-plug-settings\",\"version\":1,\"settings\":{\"a\":true,\"b\":-0.5e3,\"c\":\"x\\\"y\"}}"));
  CHECK(ok(" { } \n"));
  CHECK(!ok("{\"a\":1,\"a\":2}"));            // duplicate key
  CHECK(!ok("{a:1}"));                         // unquoted key
  CHECK(!ok("{\"a\":1}{}"));                   // data after the object
  CHECK(!ok("{\"a\":\"x\\u0000y\"}"));         // NUL in a string
  CHECK(!ok("{\"a\\u0061\":1}"));              // escape in a key
  CHECK(!ok("{\"a\":01}"));                    // leading zero
  CHECK(!ok("{\"a\":{\"b\":{\"c\":{\"d\":1}}}}"));  // four levels
  CHECK(!ok("{\"a\":1"));                      // truncated
  CHECK(!ok("[1]"));                           // not an object
  std::string nul("{\"a\":\"x\0\"}", 10);
  CHECK(json_strict(nul.data(), nul.size()) != nullptr);  // raw control character
}

// The message id of a Gotify answer, read in chunks.
TEST(json_top_id_confirms_delivery) {
  auto conf = [](std::initializer_list<const char *> parts) {
    JsonIdScan s;
    for (const char *x : parts) s.feed(x, strlen(x));
    return s.confirmed();
  };
  CHECK(conf({"{\"id\":5,\"message\":\"a {\\\"id\\\":1} b\"}"}));
  CHECK(conf({"{ \"id\" : 12", "34 , \"x\":[1,{\"id\":2}] }\n"}));  // split inside the number
  CHECK(conf({"{\"appid\":3,\"extras\":{\"id\":9},\"id\":7}"}));
  CHECK(!conf({"{\"meta\":{\"id\":5}}"}));   // nested only
  CHECK(!conf({"{\"id\":\"5\"}"}));          // not a number
  CHECK(!conf({"{\"id\":5"}));                // cut short
  CHECK(!conf({"{\"id\":5} x"}));             // data after the object
  CHECK(!conf({"{\"id\":0}"}));               // no message has id 0
  CHECK(!conf({"{\"ids\":5}"}));
  std::string big = "{\"id\":1,\"m\":\"" + std::string(5000, 'a') + "\"}";
  CHECK(!conf({big.c_str()}));                // over 4096 bytes
}

// Undated pulses count in the lifetime total only.
TEST(acct_undated_pulses_not_dated) {
  Accounting a;
  a.roll(2026, 12, 31);
  a.add(10, 0.2f, true);
  a.add(5, NAN, false);
  CHECK(a.c.pulses == 15 && a.x.unpriced == 5);
  CHECK(a.kwh_today() * PULSES_PER_KWH > 9.99 && a.kwh_today() * PULSES_PER_KWH < 10.01);
  a.roll(2027, 1, 1);
  CHECK(a.c.yday_pulses == 10 && a.c.last_month_pulses == 10);
}

TEST(json_media_type) {
  auto m = [](const char *s) { return json_media(s, strlen(s)); };
  CHECK(m("application/json"));
  CHECK(m("Application/JSON"));
  CHECK(m("application/json; charset=utf-8"));
  CHECK(m("application/json ;charset=utf-8"));
  CHECK(!m(""));
  CHECK(!m("application/x-www-form-urlencoded"));
  CHECK(!m("multipart/form-data; boundary=x"));
  CHECK(!m("application/jsonx"));
  CHECK(!m("text/json"));
  CHECK(!json_media(nullptr, 0));
}

TEST(query_exact_keys_once) {
  static const char *const K[] = {"action", "nonce"};
  char v[2][24];
  CHECK(query_exact("action=on&nonce=00000000000000ab", K, 2, v));
  CHECK(strcmp(v[0], "on") == 0 && strcmp(v[1], "00000000000000ab") == 0);
  CHECK(query_exact("nonce=1&action=on", K, 2, v));
  CHECK(!query_exact("action=on", K, 2, v));                         // missing key
  CHECK(!query_exact("action=on&action=off&nonce=1", K, 2, v));      // repeated key
  CHECK(!query_exact("action=on&nonce=1&x=2", K, 2, v));             // unknown key
  CHECK(!query_exact("action=on&nonce=", K, 2, v));                  // empty value
  CHECK(!query_exact("action=o%6E&nonce=1", K, 2, v));               // escapes
  CHECK(!query_exact("action=on&nonce=1&", K, 2, v));                // trailing separator
  CHECK(query_exact("", K, 0, v) && !query_exact("a=1", K, 0, v));
  uint64_t n = 0;
  CHECK(hex16("00000000000000aB", &n) && n == 0xab);
  CHECK(!hex16("0000000000000ab", &n) && !hex16("00000000000000abc", &n) && !hex16("000000000000000x", &n));
  CHECK(!hex16("+000000000000001", &n) && !hex16(" 000000000000001", &n));
}

TEST(alert_queue_oldest_age) {
  AlertQueue a;
  CHECK(a.oldest_age(5000) == 0);
  CHECK(a.push("t1", "m", false, false, 0, 1000));
  CHECK(a.push("t2", "m", false, false, 0, 3000));
  CHECK(a.oldest_age(5000) == 4000);
  CHECK(a.push("t1", "newer text", false, false, 0, 4000));  // merged: keeps its place and age
  CHECK(a.oldest_age(5000) == 4000);
}

// A schedule ON that finds the relay already on (manual run) makes it a scheduled run: the timed-run flag is saved,
// so a restart (kept through an upload or an ordinary one) stays off instead of losing the scheduled end. A failed
// save does not open the relay: the flag stays in RAM (storage fault) and the retry saves it.
TEST(scheduled_existing_run) {
  for (bool held : {false, true}) {
    Controller k; MockIo io; k.rec = Controller::blank();
    CHECK(k.request(true, Source::USER, 20000, {}, io).accepted);
    CHECK(k.request(true, Source::SCHEDULE, 30000, {}, io).accepted);
    k.arm_stop(70000);
    CHECK(io.pin_on == 1 && (io.durable.reserved & RF_TIMED_RUN));
    Controller next; next.rec = io.durable;
    next.boot(BootKind::SOFTWARE, sw_restore_wanted(next.rec, true), 0, {}, io, held);
    CHECK(!next.cmd && !next.boot_pending);
  }
  Controller k; MockIo io; k.rec = Controller::blank();
  CHECK(k.request(true, Source::USER, 20000, {}, io).accepted);
  io.save_ok = false;
  Decision d = k.request(true, Source::SCHEDULE, 30000, {}, io);
  CHECK(d.accepted && d.reason == Reason::ALREADY);
  k.arm_stop(70000);
  CHECK(k.cmd && io.pin_off == 0 && k.stop_armed && k.store_fault() && !(io.durable.reserved & RF_TIMED_RUN));
  io.save_ok = true;
  k.tick(31000, {}, io);
  CHECK(k.cmd && io.pin_off == 0 && !k.store_fault() && (io.durable.reserved & RF_TIMED_RUN));
}

// The timer text shows the earliest deadline that opens the running relay (timed OFF, auto-off, scheduled stop);
// a timed ON and the power cycle return only when no OFF deadline applies. Expired = 0, 64-bit ms.
TEST(next_event_scheduled_stop_alone) {
  Controller k; MockIo io; k.rec = Controller::blank();
  CHECK(k.request(true, Source::SCHEDULE, 10000, {}, io).accepted);
  k.arm_stop(70000);
  NextEvent e = k.next_event(40000);
  CHECK(e.kind == NextKind::SCHEDULE_STOP && e.in_ms == 30000);
}
TEST(next_event_earliest_off_deadline) {
  Ctx c{}; c.auto_off_ms = 120000;
  {
    Controller k; MockIo io; k.rec = Controller::blank();
    CHECK(k.request(true, Source::SCHEDULE, 0, c, io).accepted);
    k.arm_stop(60000);
    NextEvent e = k.next_event(10000);
    CHECK(e.kind == NextKind::SCHEDULE_STOP && e.in_ms == 50000);
  }
  {
    Controller k; MockIo io; k.rec = Controller::blank();
    CHECK(k.request(true, Source::SCHEDULE, 0, c, io).accepted);
    k.arm_stop(300000);
    NextEvent e = k.next_event(10000);
    CHECK(e.kind == NextKind::AUTO_OFF && e.in_ms == 110000);
  }
  {
    Controller k; MockIo io; k.rec = Controller::blank();
    CHECK(k.request(true, Source::SCHEDULE, 0, c, io).accepted);
    k.arm_stop(300000);
    CHECK(k.start_timer(false, 50000, 10000, io).accepted);
    NextEvent e = k.next_event(20000);
    CHECK(e.kind == NextKind::TIMER_OFF && e.in_ms == 40000);
    CHECK(k.cancel_timer(io));
    e = k.next_event(20000);
    CHECK(e.kind == NextKind::AUTO_OFF && e.in_ms == 100000);
  }
  {
    Controller k; MockIo io; k.rec = Controller::blank();
    CHECK(k.request(true, Source::SCHEDULE, 0, c, io).accepted);
    k.arm_stop(30000);
    CHECK(k.start_timer(false, 50000, 10000, io).accepted);
    NextEvent e = k.next_event(20000);
    CHECK(e.kind == NextKind::SCHEDULE_STOP && e.in_ms == 10000);
  }
}
TEST(next_event_expired_zero_and_wide_time) {
  Controller k; MockIo io; k.rec = Controller::blank();
  CHECK(k.request(true, Source::SCHEDULE, 0, {}, io).accepted);
  k.arm_stop(5000);
  NextEvent e = k.next_event(9000);
  CHECK(e.kind == NextKind::SCHEDULE_STOP && e.in_ms == 0);
  uint64_t big = 0x100000000ULL * 3 + 1000;
  Controller w; w.rec = Controller::blank();
  CHECK(w.request(true, Source::SCHEDULE, big, {}, io).accepted);
  w.arm_stop(big + 0x100000000ULL);
  e = w.next_event(big + 1000);
  CHECK(e.kind == NextKind::SCHEDULE_STOP && e.in_ms == 0x100000000ULL - 1000);
}
TEST(next_event_relay_off_and_cancel) {
  Ctx c{}; c.auto_off_ms = 120000;
  Controller k; MockIo io; k.rec = Controller::blank();
  CHECK(k.request(true, Source::SCHEDULE, 0, c, io).accepted);
  k.arm_stop(60000);
  k.cmd = false;  // armed deadlines that tick() skips with the relay off
  CHECK(k.next_event(10000).kind == NextKind::NONE);
  k.cmd = true;
  CHECK(k.request(false, Source::USER, 20000, c, io).accepted);
  CHECK(k.next_event(20000).kind == NextKind::NONE);
  Controller t; t.rec = Controller::blank();
  CHECK(t.start_timer(true, 60000, 0, io).accepted);
  NextEvent e = t.next_event(15000);
  CHECK(e.kind == NextKind::TIMER_ON && e.in_ms == 45000);
  CHECK(t.cancel_timer(io));
  CHECK(t.next_event(15000).kind == NextKind::NONE);
  Ctx m{}; m.min_off_ms = 1000;
  Controller r; r.rec = Controller::blank();
  CHECK(r.request(true, Source::USER, 5000, m, io).accepted);
  CHECK(r.power_cycle(Source::CYCLE, 30000, 10000, m, io).accepted);
  e = r.next_event(20000);
  CHECK(e.kind == NextKind::CYCLE_RETURN && e.in_ms == 20000);
  CHECK(r.cancel_pending_on(20000, io));
  CHECK(r.next_event(20000).kind == NextKind::NONE);
}

// A crash boot with a saved ON stays off until a deliberate ON: a later scheduled ON is refused (manual stop, saved);
// a crash while already off changes nothing, schedules keep working.
TEST(crash) {
  Controller k; MockIo io; k.rec = Controller::blank(); k.rec.wanted = 1;
  k.boot(BootKind::CRASH, true, 0, {}, io);
  CHECK(!k.request(true, Source::SCHEDULE, 60000, {}, io).accepted);
  CHECK(!k.cmd && (io.durable.reserved & RF_MANUAL_STOP));
  CHECK(k.request(true, Source::USER, 61000, {}, io).accepted && !k.manual_stop());
  Controller o; MockIo io2; o.rec = Controller::blank();
  o.boot(BootKind::CRASH, false, 0, {}, io2);
  CHECK(!o.manual_stop() && o.request(true, Source::SCHEDULE, 60000, {}, io2).accepted && o.cmd);
}

// A crash boot follows the saved wanted, whatever "Power-on state" is (the glue passes the policy request): saved ON
// sets the manual stop (a schedule ON is refused, a switch-on by hand clears it); saved off changes nothing.
TEST(crash_manual_stop_follows_saved_not_policy) {
  for (int saved = 0; saved < 2; ++saved) {
    for (int policy = 0; policy < 3; ++policy) {  // 0 Last state, 1 On, 2 Off
      Controller k; MockIo io; k.rec = Controller::blank(); k.rec.wanted = saved;
      k.boot(BootKind::CRASH, policy == 0 ? saved != 0 : policy == 1, 0, {}, io);
      CHECK(!k.cmd && !k.boot_pending && io.pin_on == 0);
      CHECK(k.manual_stop() == (saved != 0));
      CHECK(k.request(true, Source::SCHEDULE, 60000, {}, io).accepted == !saved);
      if (saved) CHECK(k.request(true, Source::USER, 61000, {}, io).accepted && !k.manual_stop() && k.cmd);
    }
  }
}

// A crash in the off phase of "Power cycle once" (saved wanted 0, return pending): the ON was meant at the reset, so
// it is a crash with a saved ON whatever "Power-on state" is: off, manual stop set and saved, the INTERRUPTED note.
// A crash during a timed run (saved ON, timed-run flag) does the same, as before.
TEST(crash_in_power_cycle_off_phase_is_a_crash_with_saved_on) {
  for (int timed = 0; timed < 2; ++timed) {
    for (int policy = 0; policy < 3; ++policy) {  // 0 Last state, 1 On, 2 Off
      Controller k; MockIo io; k.rec = Controller::blank(); Ctx c{}; c.min_off_ms = 1000;
      CHECK(k.request(true, Source::USER, 5000, c, io).accepted);
      if (timed) {
        CHECK(k.start_timer(false, 60000, 6000, io).accepted);
      } else {
        CHECK(k.power_cycle(Source::CYCLE, 30000, 10000, c, io).accepted);
      }
      Controller n; MockIo io2; n.rec = io.durable;
      CHECK(timed ? (n.rec.wanted == 1 && (n.rec.reserved & RF_TIMED_RUN))
                  : (n.rec.wanted == 0 && (n.rec.reserved & RF_RETURN_PENDING)));
      const bool meant_on = crash_wanted(n.rec);
      n.boot(BootKind::CRASH, policy == 0 ? n.rec.wanted != 0 : policy == 1, 0, ready_ctx(), io2);
      for (uint64_t t = 1000; t < 70000; t += 1000) n.tick(t, ready_ctx(), io2);
      CHECK(!n.cmd && io2.pin_on == 0 && n.boot_interrupted);
      CHECK(n.manual_stop() && (io2.durable.reserved & RF_MANUAL_STOP));
      CHECK(!(io2.durable.reserved & (RF_RETURN_PENDING | RF_TIMED_RUN)));
      CHECK(n.last.src == Source::BOOT && n.last.on && !n.last.accepted && n.last.reason == Reason::INTERRUPTED);
      CHECK(!n.request(true, Source::SCHEDULE, 80000, ready_ctx(), io2).accepted);
      CHECK(meant_on);  // the glue's boot report reads the same rule (boot_on_wanted)
    }
  }
}

// The relay right after the boot in words, as Controller::boot decided it (the alert after a restart during a modem
// power cycle names it): the off phase crash, a power return with "On", an upload restart kept on, a crash while off,
// a latched trip.
TEST(boot_relay_text_names_the_boot_decision) {
  Ctx c{}; c.min_off_ms = 1000;
  Controller k; MockIo io; k.rec = Controller::blank();
  CHECK(k.request(true, Source::USER, 5000, c, io).accepted);
  CHECK(k.power_cycle(Source::CYCLE, 30000, 10000, c, io).accepted);
  Controller crash; MockIo io2; crash.rec = io.durable;
  crash.boot(BootKind::CRASH, false, 0, ready_ctx(), io2);
  CHECK(strcmp(boot_relay_text(crash), "off, manual stop set") == 0);
  Controller pon; pon.rec = Controller::blank();
  pon.boot(BootKind::POWER_ON, true, 0, ready_ctx(), io2);
  CHECK(strcmp(boot_relay_text(pon), "on once the inputs are ready, if the switch-on checks pass") == 0);
  Controller kept; kept.rec = Controller::blank(); kept.rec.wanted = 1;
  kept.boot(BootKind::SOFTWARE, true, 0, ready_ctx(), io2, true);
  CHECK(strcmp(boot_relay_text(kept), "on, kept on through the upload restart") == 0);
  Controller off; off.rec = Controller::blank();
  off.boot(BootKind::CRASH, false, 0, ready_ctx(), io2);
  CHECK(strcmp(boot_relay_text(off), "off") == 0);
  Controller trip; trip.rec = Controller::blank(); trip.rec.trip_bits = F_OVERLOAD;
  trip.boot(BootKind::POWER_ON, true, 0, ready_ctx(), io2);
  CHECK(strcmp(boot_relay_text(trip), "off, trip latched") == 0);
  Controller stop; stop.rec = Controller::blank(); stop.rec.reserved = RF_MANUAL_STOP;
  stop.boot(BootKind::POWER_ON, true, 0, ready_ctx(), io2);
  CHECK(strcmp(boot_relay_text(stop), "off, manual stop set") == 0);
}

// A voltage trip during a bounded run (timed OFF, scheduled run, auto-off) stays latched with voltage recovery on and
// the clock unavailable: the trip ends the run. Only an unbounded run recovers (mode 3).
TEST(trip_deadline) {
  for (int mode = 0; mode < 4; ++mode) {
    Controller k; MockIo io; k.rec = Controller::blank(); Ctx c{};
    if (mode == 2) c.auto_off_ms = 60000;
    CHECK(k.request(true, mode == 1 ? Source::SCHEDULE : Source::USER, 20000, c, io).accepted);
    if (mode == 0) CHECK(k.start_timer(false, 60000, 20000, io).accepted);
    if (mode == 1) k.arm_stop(80000);
    CHECK(k.trip(F_UNDERVOLT, 200, 1, 200, 40, 0, true, 70000, c, io));
    Decision d{};
    for (uint64_t t = 72000; t <= 102000; t += 2000) {
      k.tick(t, c, io, false);
      k.recovery_frame(230, 207, 253, true, t, c, io, d);
    }
    CHECK(k.cmd == (mode == 3) && k.latched() == (mode != 3));
  }
}

// The longest healthy checkpoint interval of an idle unit: a rollover save one second after a 5 min check, no new
// energy: the checks see 299, 599 and 899 s unsaved; the save is due at 1199 s (ShellyPlugCheckpointStale > 1200).
TEST(idle_checkpoint_1199) {
  Accounting a; a.saved();
  unsigned due = 0;
  for (unsigned s = 1; s <= 1500 && !due; s++) {
    a.second(true, false);
    if (s % 300 == 299 && a.want_save()) due = s;
  }
  CHECK(due == 1199);
}

// Equal OFF deadlines: the timer text names the first in order (auto-off, timed OFF, scheduled stop).
TEST(equal_deadlines) {
  Controller k; MockIo io; k.rec = Controller::blank();
  Ctx c{}; c.auto_off_ms = 60000;
  CHECK(k.request(true, Source::SCHEDULE, 20000, c, io).accepted);
  CHECK(k.start_timer(false, 60000, 20000, io).accepted);
  k.arm_stop(80000);
  CHECK(k.next_event(60000).kind == NextKind::AUTO_OFF);
  k.off_armed = false;
  CHECK(k.next_event(60000).kind == NextKind::TIMER_OFF);
}

// Receipt of the last run: time, energy, cost, unpriced energy, what ended it and its decision number; RAM
// only, it only observes the relay.
static std::string receipt_text(const RunReceipt &r) {
  char b[256];
  receipt_json(r, b, sizeof(b));
  return b;
}
TEST(receipt_tariff_change) {
  Accounting a; RunReceipt r;
  CHECK(receipt_text(r) == "\"last_run\":null,");
  a.add(1000, 0.3f);
  r.observe(true, 1000, a, Source::USER, 4);
  a.add(100, 0.2f);
  a.add(100, 0.1f);
  r.observe(false, 61000, a, Source::TIMER, 5);
  double want = 100 / PULSES_PER_KWH * 0.2 + 100 / PULSES_PER_KWH * 0.1;
  CHECK(r.have && r.last.elapsed_s == 60 && r.last.pulses == 200 && r.last.unpriced == 0 && r.last.end == Source::TIMER &&
        r.last.decision == 5 && std::fabs(r.last.cost - want) < 1e-9 && !r.last.partial);
  std::string t = receipt_text(r);
  CHECK(t.find("\"elapsed_s\":60,") != std::string::npos && t.find("\"cost_partial\":false") != std::string::npos &&
        t.find("\"end\":\"timer\",\"decision\":5}") != std::string::npos);
}
TEST(receipt_zero_use) {
  Accounting a; RunReceipt r;
  r.observe(true, 1000, a, Source::USER, 1);
  r.observe(false, 3000, a, Source::USER, 2);
  CHECK(r.have && r.last.pulses == 0 && r.last.cost == 0 && r.last.elapsed_s == 2);
  CHECK(receipt_text(r).find("\"kwh\":0.000,\"cost_eur\":0.000,\"unpriced_kwh\":0.000,") != std::string::npos);
}
TEST(receipt_unpriced) {
  Accounting a; RunReceipt r;
  r.observe(true, 1000, a, Source::SCHEDULE, 1);
  a.add(50, NAN, false);
  a.add(10, 0.2f);
  r.observe(false, 5000, a, Source::CLOCK_STOP, 2);
  CHECK(r.last.unpriced == 50 && r.last.pulses == 60 && receipt_text(r).find("\"cost_partial\":true") != std::string::npos);
}
TEST(receipt_repeated_on_no_edge) {
  Accounting a; RunReceipt r;
  r.observe(true, 1000, a, Source::USER, 1);
  a.add(10, 0.2f);
  r.observe(true, 5000, a, Source::SCHEDULE, 2);
  r.observe(false, 11000, a, Source::USER, 3);
  CHECK(r.last.elapsed_s == 10 && r.last.pulses == 10);
  r.observe(false, 12000, a, Source::USER, 4);
  CHECK(r.last.decision == 3);
}
// A pulse of the meter frame after the OFF counts in the accounting only: the settled receipt keeps its energy.
TEST(receipt_pulse_after_off_stays_out) {
  Accounting a; RunReceipt r;
  r.observe(true, 1000, a, Source::USER, 1);
  a.add(10, 0.2f);
  r.observe(false, 5000, a, Source::USER, 2);
  a.add(1, 0.2f);
  r.observe(false, 7000, a, Source::USER, 2);
  CHECK(a.c.pulses == 11 && r.last.pulses == 10 && std::fabs(r.last.cost - 10 / PULSES_PER_KWH * 0.2) < 1e-9);
}
TEST(receipt_trip_ends_run) {
  Controller k; MockIo io; k.rec = Controller::blank(); Accounting a; RunReceipt r;
  CHECK(k.request(true, Source::USER, 20000, {}, io).accepted);
  r.observe(k.cmd, 20000, a, k.last.src, k.last.seq);
  a.add(30, 0.2f);
  CHECK(k.trip(F_OVERLOAD, 230, 14, 3220, 40, 0, false, 50000, {}, io));
  r.observe(k.cmd, 50000, a, k.last.src, k.last.seq);
  CHECK(r.have && r.last.end == Source::PROTECTION && r.last.decision == k.last.seq && r.last.elapsed_s == 30);
}
TEST(receipt_kept_run_partial) {
  Accounting a; RunReceipt r;
  r.observe(true, 0, a, Source::BOOT, 0, true);
  r.observe(false, 9000, a, Source::USER, 1);
  CHECK(r.last.partial && receipt_text(r).find("\"partial\":true") != std::string::npos);
}

#include "test_extra.h"

int main() {
  int passed = 0, failed = 0;
  for (const auto &c : cases()) {
    g_ok = true;
    g_msg.clear();
    c.fn();
    if (g_ok) {
      passed++;
      printf("PASS %s\n", c.name);
    } else {
      failed++;
      printf("FAIL %s: %s\n", c.name, g_msg.c_str());
    }
  }
  printf("passed %d failed %d\n", passed, failed);
  return failed ? 1 : 0;
}
