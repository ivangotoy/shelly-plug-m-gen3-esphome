// Energy counting, tariff and period roll-over.
// Part of plug_ext.h (namespace plugext), kept in its own file so the host tests compile the same code.
// Only plug_ext.h includes it, with PLUG_GLUE_INSIDE defined; the copy ESPHome includes at file scope is empty.
#ifdef PLUG_GLUE_INSIDE
inline bool month_partial_();  // the open month bucket of the history is partial or missing (plug_ext.h)

// Price of the tariff zone at time t; NaN without a valid time (no tariff known: the energy is unpriced).
inline float price_at_(const ESPTime &t) {
  if (!t.is_valid()) return NAN;
  bool night = id(two_tariff).state && plogic::night_tariff(t.month, t.hour);
  return night ? id(price_night).state : id(price_day).state;
}

inline void period_check_(const ESPTime &t) {
  auto &p = P();
  if (!p.acct_ready || !t.is_valid()) return;
  int r = p.acct.roll(t.year, t.month, t.day_of_month);
  if (r) {
    ESP_LOGI(PX_TAG, "energy: new %s", (r & 2) ? "month" : "day");
    save_checkpoint_();
  }
  float b = id(monthly_budget).state;
  int a = p.acct.budget(b);
  // Both stages crossed at once send both alerts (distinct titles); a month the plug did not fully cover says
  // so, the real cost can be higher (pool 26).
  const char *cov = a ? (month_partial_() ? " The month is only partly covered (no data for part of it): the real "
                                            "cost can be higher." : "") : "";
  for (int st = 1; st <= 2; st++) {
    if (!(a & st)) continue;
    char buf[220];
    snprintf(buf, sizeof(buf), "Cost this month %.2f EUR is at %s of the budget %.2f EUR.%s", p.acct.cost_month(),
             st == 2 ? "100 %" : "80 %", b, cov);
    alert(st == 2 ? "budget 100 %" : "budget 80 %", buf);
  }
}

inline void period_check_() { period_check_(id(ntp_time).now()); }

// One timestamp per acquisition: the validity, the period and the price of the new pulses all come from the
// same reading of the clock. The period of the new pulses is settled first (a new day or month starts before they are added). Without a
// valid time, or with the clock stepped back, they are undated: in the lifetime total and "unpriced" only, never
// priced or dated later. Stepped back is the scheduler's state or, before its next 10 s tick has seen the step, a
// UTC minute behind the one it last processed (the same comparison it makes). The same delta and timestamp, zero
// deltas included, go to the minute energy of the history (a clock stepped back clears it).
inline void on_energy(float kwh) {
  auto &p = P();
  if (!p.acct_ready) return;
  uint64_t ms = now_ms();
  uint32_t d = p.pscale.scale(p.ec.feed(kwh, ms), p.cal.gp);
  auto t = id(ntp_time).now();
  bool back = p.sched.clock == plogic::ClockState::STEPPED_BACK ||
              (t.is_valid() && p.sched.hw_min > 0 && (int64_t) t.timestamp / 60 < p.sched.hw_min);
  bool dated = t.is_valid() && !back;
  if (dated) period_check_(t);
  p.price = dated ? price_at_(t) : NAN;
  p.acct.add(d, p.price, dated);
  if (d && dated && p.sched.clock == plogic::ClockState::SYNCED) hist_ns::collect_(t);
  hist_ns::energy_minute(ms, (int64_t) t.timestamp, dated, back, d);
}
#endif  // PLUG_GLUE_INSIDE
