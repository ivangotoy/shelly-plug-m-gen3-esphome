// Readings before a trip (plug_logic.h TripTrace, trip_traced): the ring, its freeze after the relay opened, the
// gap record, the reset and the bounded JSON. Built and run by tests/run.sh. One line per test, then
// "passed N failed M".
#include <cstdio>
#include <cstring>
#include <string>

#include "plug_logic.h"

using namespace plogic;

static int passed = 0, failed = 0;
static void check(const char *name, bool ok) {
  printf("%s %s\n", ok ? "PASS" : "FAIL", name);
  (ok ? passed : failed)++;
}

// Records what the trace looked like at the moment the relay pin was written.
struct OrderIo : Io {
  const TripTrace *tr{nullptr};
  int pin_off{0}, saves{0};
  bool save_ok{true}, frozen_at_pin{true};
  void pin(bool on) override {
    if (!on) pin_off++;
    frozen_at_pin = tr != nullptr && tr->frozen;
  }
  bool save(const Record &) override {
    saves++;
    return save_ok;
  }
};

static Inputs frame(float v, float i, float w, float t, uint64_t now, uint32_t streak = 3, bool temp_ok = true) {
  Inputs in;
  in.v = v;
  in.i = i;
  in.w = w;
  in.t = t;
  in.frame_ms = now;
  in.streak = streak;
  in.temp_valid = temp_ok;
  in.temp_ms = now;
  return in;
}
// The last accepted frame for trip_traced: set per case.
static uint64_t LASTF = 0;
static std::string text(const TripTrace &tr, uint64_t now) {
  char b[TRIP_TRACE_JSON_MAX];
  size_t n = tr.json(now, b, sizeof(b));
  return std::string(b, n);
}

int main() {
  {
    TripTrace tr;
    for (int k = 0; k < 20; k++) tr.sample(100000 + 2000 * k, frame(230.0f + k, 1, 100, 30, 100000 + 2000 * k));
    check("trace_wrap", tr.n == 16 && tr.at_(0).v == 234.0f && tr.at_(15).v == 249.0f);
  }
  {
    TripTrace tr;
    Inputs in = frame(230, 1, 100, 30, 50000);
    tr.sample(50000, in);
    tr.sample(50000, in);  // the same poll again
    in.temp_ms = 50000 - TEMP_FRESH_MS - 1;
    in.streak = 0;
    tr.sample(52000, in);
    check("trace_stale_frame", tr.n == 2 && (tr.at_(0).flags == (TR_TRUSTED | TR_TEMP)) && tr.at_(1).flags == 0);
  }
  {
    TripTrace tr;
    tr.sample(60000, frame(229.5f, 0.054f, -12.5f, 31.0f, 60000));
    std::string j = text(tr, 61000);
    check("trace_negative_power", j.find("\"w\":-12.5") != std::string::npos &&
                                      j.find("\"dt_ms\":-1000") != std::string::npos &&
                                      j.find("\"frozen\":false") != std::string::npos);
  }
  {
    Controller c;
    TripTrace tr;
    OrderIo io;
    io.tr = &tr;
    c.cmd = true;
    for (int k = 0; k < 5; k++) tr.sample(70000 + 2000 * k, frame(230, 15.5f, 3500.0f + k, 40, 70000 + 2000 * k));
    bool tripped = trip_traced(c, tr, F_OVERLOAD, 230, 15.5f, 3504, 40, 0, false, 79000, Ctx{}, io, LASTF);
    check("trace_pin_opens_before_freeze", tripped && io.pin_off == 1 && !io.frozen_at_pin && tr.frozen &&
                                               tr.seq == c.last.seq && tr.bits == F_OVERLOAD);
    std::string before = text(tr, 90000);
    tr.sample(81000, frame(231, 0, 0, 39, 81000));
    c.cmd = true;
    trip_traced(c, tr, F_OVERHEAT, 231, 0, 0, 90, 0, false, 83000, Ctx{}, io, LASTF);
    check("trace_frozen_kept", tr.n == 5 && text(tr, 99000) == before &&
                                   before.find("\"trip\":\"overload\"") != std::string::npos &&
                                   before.find("\"dt_ms\":-9000") != std::string::npos);
    tr.reset();
    tr.sample(85000, frame(230, 0, 0, 35, 85000));
    check("trace_reset", !tr.frozen && tr.n == 1 && tr.seq == 0 && tr.bits == 0);
  }
  {
    Controller c;
    TripTrace tr;
    OrderIo io;
    io.tr = &tr;
    io.save_ok = false;
    c.cmd = true;
    tr.sample(100000, frame(255, 1, 200, 30, 100000));
    bool tripped = trip_traced(c, tr, F_OVERVOLT, 255, 1, 200, 30, 0, false, 101000, Ctx{}, io, LASTF);
    check("trace_failed_save", tripped && io.saves == 1 && io.pin_off == 1 && !c.cmd && c.store_fault() &&
                                   tr.frozen && tr.n == 1);
  }
  {
    Controller c;
    TripTrace tr;
    OrderIo io;
    io.tr = &tr;
    c.cmd = true;
    tr.sample(110000, frame(230, 1, 200, 30, 110000));
    LASTF = 110000;
    trip_traced(c, tr, F_METER, NAN, NAN, NAN, 30, 0, false, 116000, Ctx{}, io, LASTF);
    std::string j = text(tr, 120000);
    check("trace_gap_record", tr.n == 2 && (tr.at_(1).flags & TR_GAP) &&
                                  j.find("{\"dt_ms\":0,\"v\":null,\"a\":null,\"w\":null,\"t\":null,\"trusted\":false,"
                                         "\"temp_ok\":false,\"gap\":true}") != std::string::npos &&
                                  j.find("\"dt_ms\":-6000") != std::string::npos);
  }
  {
    Controller c;
    TripTrace tr;
    OrderIo io;
    io.tr = &tr;
    tr.sample(1000, frame(230, 1, 200, 30, 1000));
    check("trace_no_trip_relay_off", !trip_traced(c, tr, F_OVERLOAD, 230, 1, 200, 30, 0, false, 2000, Ctx{}, io, LASTF) &&
                                         !tr.frozen && io.pin_off == 0);
  }
  {
    TripTrace tr;
    for (int k = 0; k < 16; k++) {
      tr.sample(4000000000ULL + 1000 * k, frame(-99999.9f, -99999.999f, -99999.9f, -99999.9f, 4000000000ULL));
    }
    tr.freeze(4000000000ULL + 999999, 4294967295u, 0x1f, 0);
    char b[TRIP_TRACE_JSON_MAX];
    size_t n = tr.json(0, b, sizeof(b));
    char small[64];
    check("trace_json_bounded", n > 0 && n < sizeof(b) && strlen(b) == n && b[n - 1] == '}' &&
                                    tr.json(0, small, sizeof(small)) == 0);
  }
  {
    // A meter fault with frames still arriving (stale temperature or a frozen meter): no gap record.
    Controller c;
    TripTrace tr;
    OrderIo io;
    io.tr = &tr;
    c.cmd = true;
    tr.sample(130000, frame(230, 1, 200, 30, 130000));
    tr.sample(132000, frame(230, 1, 200, 30, 132000));
    LASTF = 132000;
    trip_traced(c, tr, F_METER, 230, 1, 200, 30, 0, false, 132000, Ctx{}, io, LASTF);
    check("trace_meter_fault_with_frames_no_gap", tr.frozen && tr.n == 2 && !(tr.at_(1).flags & TR_GAP));
  }
  check("trace_ram_budget", sizeof(TripTrace) <= 512);
  printf("bytes trace=%zu record=%zu\n", sizeof(TripTrace), sizeof(TraceRec));
  printf("passed %d failed %d\n", passed, failed);
  return failed ? 1 : 0;
}
