// Host tests: one image for all units, calibration, settings import checks, appliance health with synthetic
// history, learned expected load, landing page nonce, network guard, post-update self-check, counters, night times.
// Included by test_logic.cpp (uses its TEST/CHECK runner and helpers).

// ---------------------------------------------------------------------------------------------------------------
// Identity
TEST(unit_name_from_mac_and_legacy_kept) {
  uint8_t mac[6] = {0x84, 0xfc, 0xe6, 0x0a, 0xb1, 0x2c};
  char sfx[7], name[32];
  unit_suffix(mac, sfx);
  CHECK(strcmp(sfx, "0ab12c") == 0);
  unit_name(false, sfx, name, sizeof(name));
  CHECK(strcmp(name, "plugmg3-0ab12c") == 0);
  unit_name(true, sfx, name, sizeof(name));
  CHECK(strcmp(name, "plugmg3") == 0);
  UnitRecord none{};
  // First boot of this image: a unit with saved data of an earlier image keeps plugmg3; a new unit does not.
  CHECK(unit_legacy(false, none, true));
  CHECK(!unit_legacy(false, none, false));
  // Once saved, the choice never flips (the earlier data no longer decides).
  UnitRecord legacy = unit_make(true), fresh = unit_make(false);
  CHECK(unit_legacy(true, legacy, false));
  CHECK(!unit_legacy(true, fresh, true));
  // A damaged record falls back to the earlier-data rule.
  legacy.legacy = 0;
  CHECK(unit_legacy(true, legacy, true));
}

TEST(credentials_typed_checks) {
  auto ck = [](Cred c, const char *v) { return cred_check(c, v, strlen(v)); };
  CHECK(ck(Cred::WEB_USER, "admin") == nullptr);
  CHECK(ck(Cred::WEB_USER, "") != nullptr);
  CHECK(ck(Cred::WEB_USER, "a\"b") != nullptr);
  CHECK(ck(Cred::WEB_USER, "a:b") != nullptr);
  CHECK(ck(Cred::WEB_PASS, "short") != nullptr);
  CHECK(ck(Cred::WEB_PASS, "long enough pass") == nullptr);
  CHECK(ck(Cred::WEB_PASS, "bad\nline pass") != nullptr);
  CHECK(ck(Cred::SSH_USER, "admin") == nullptr);
  CHECK(ck(Cred::SSH_USER, "Admin") != nullptr);
  CHECK(ck(Cred::SSH_PASS, "") == nullptr);  // empty: password login off
  CHECK(ck(Cred::SSH_PASS, "1234567") != nullptr);
  CHECK(ck(Cred::SSH_KEYS, "ssh-ed25519 AAAA x\nssh-ed25519 BBBB y\n") == nullptr);
  CHECK(ck(Cred::SSH_KEYS, "AAAA") != nullptr);
  CHECK(ck(Cred::SSH_HOST_KEY, "-----BEGIN OPENSSH PRIVATE KEY-----\nabc\n-----END OPENSSH PRIVATE KEY-----\n") ==
        nullptr);
  CHECK(ck(Cred::SSH_HOST_KEY, "-----BEGIN RSA PRIVATE KEY-----") != nullptr);
  CHECK(ck(Cred::AP_PASS, "1234567") != nullptr);
  CHECK(ck(Cred::GOTIFY_TOKEN, "AbC.d_e-1") == nullptr);
  CHECK(ck(Cred::GOTIFY_TOKEN, "a b") != nullptr);
  std::string big(64, 'a');
  CHECK(cred_check(Cred::WEB_PASS, big.c_str(), big.size()) != nullptr);
  const char nul[] = {'a', 'b', 0, 'c', 'd', 'e', 'f', 'g', 'h'};
  CHECK(cred_check(Cred::WEB_PASS, nul, sizeof(nul)) != nullptr);
}

TEST(uncommissioned_unit_refuses_on) {
  Controller k;
  MockIo io;
  Ctx c = ready_ctx();
  c.commissioned = false;
  Decision d = k.request(true, Source::USER, 1000, c, io);
  CHECK(!d.accepted && d.reason == Reason::NOT_COMMISSIONED);
  CHECK(io.pin_on == 0 && !k.cmd);
  c.commissioned = true;
  CHECK(k.request(true, Source::USER, 2000, c, io).accepted);
  CHECK(io.pin_on == 1 && k.cmd);
  // OFF is never refused.
  c.commissioned = false;
  CHECK(k.request(false, Source::USER, 3000, c, io).accepted);
  CHECK(io.pin_off >= 1 && !k.cmd);
  CHECK(commissioned(true, true) && !commissioned(true, false) && !commissioned(false, true));
}

// ---------------------------------------------------------------------------------------------------------------
// Calibration
TEST(calibration_bounds_revision_and_reset) {
  Cal c = cal_default();
  CHECK(cal_ok(c));
  CHECK(c.gv == 1.0f && c.gi == 1.0f && c.gp == 1.0f && c.toff == 0.0f);
  CHECK(cal_set(c, CalField::V, 1.02f));
  CHECK(c.rev == 1 && cal_ok(c));
  CHECK(!cal_set(c, CalField::V, 1.02f));  // same value: no change, no revision
  CHECK(!cal_set(c, CalField::I, 1.2f));   // out of range
  CHECK(!cal_set(c, CalField::P, 0.89f));
  CHECK(!cal_set(c, CalField::T, 10.5f));
  CHECK(!cal_set(c, CalField::T, NAN));
  CHECK(cal_set(c, CalField::T, -3.5f));
  CHECK(c.rev == 2 && cal_ok(c));
  Cal bad = c;
  bad.gp = 2.0f;
  CHECK(!cal_ok(bad));  // check value no longer matches
  bad.check = cal_check(bad);
  CHECK(!cal_ok(bad));  // matches but out of range
  Cal r = cal_default(c.rev + 1);
  CHECK(cal_ok(r) && r.rev == 3 && r.gv == 1.0f);
  CHECK(cal_edit_allowed(false));
  CHECK(!cal_edit_allowed(true));
}

TEST(pulse_scale_carries_fraction) {
  PulseScale ps;
  uint32_t sum = 0;
  for (int k = 0; k < 1000; k++) sum += ps.scale(3, 1.05f);
  CHECK(sum == 3150 || sum == 3149);
  PulseScale p2;
  uint32_t s2 = 0;
  for (int k = 0; k < 1000; k++) s2 += p2.scale(1, 0.95f);
  CHECK(s2 >= 949 && s2 <= 950);
  PulseScale p3;
  CHECK(p3.scale(7, 1.0f) == 7);
}

// ---------------------------------------------------------------------------------------------------------------
// Settings import checks
TEST(settings_value_checks) {
  int h = -1, m = -1;
  CHECK(parse_hhmm("07:30", h, m) && h == 7 && m == 30);
  CHECK(parse_hhmm("23:59", h, m));
  CHECK(!parse_hhmm("24:00", h, m));
  CHECK(!parse_hhmm("7:30", h, m));
  CHECK(!parse_hhmm("07:60", h, m));
  CHECK(!parse_hhmm("07-30", h, m));
  CHECK(!parse_hhmm(nullptr, h, m));
  CHECK(number_check(0.25f, 0.0f, 2.0f, 0.01f) == nullptr);
  CHECK(number_check(0.255f, 0.0f, 2.0f, 0.01f) != nullptr);
  CHECK(number_check(3.0f, 0.0f, 2.0f, 0.01f) != nullptr);
  CHECK(number_check(NAN, 0.0f, 2.0f, 0.01f) != nullptr);
  CHECK(number_check(45.0f, 5.0f, 600.0f, 5.0f) == nullptr);
  CHECK(number_check(47.0f, 5.0f, 600.0f, 5.0f) != nullptr);
  // Prices with a 0.00001 step (float steps are not exact).
  CHECK(number_check(0.5f, 0.0f, 1.0f, 0.00001f) == nullptr);
  CHECK(number_check(0.21345f, 0.0f, 1.0f, 0.00001f) == nullptr);
  CHECK(number_check(0.11837f, 0.0f, 1.0f, 0.00001f) == nullptr);
  CHECK(number_check(0.213455f, 0.0f, 1.0f, 0.00001f) != nullptr);
  CHECK(number_check(-30.0f, -120.0f, 120.0f, 1.0f) == nullptr);
  CHECK(number_check(0.2f, 0.05f, 50.0f, 0.05f) == nullptr);
}

// ---------------------------------------------------------------------------------------------------------------
// Appliance health with synthetic day history
static std::vector<Bucket> health_days(int n, float kwh, uint32_t first_key = 1000) {
  std::vector<Bucket> v;
  for (int k = 0; k < n; k++) v.push_back(Bucket{first_key + (uint32_t) k, kwh, 0, 0});
  return v;
}
static Health health_eval(HealthState &st, const std::vector<Bucket> &d, float pct = 30, float floor = 0.2f) {
  float mean;
  int bn;
  return health_step(st, d.data(), (int) d.size(), true, pct, floor, mean, bn);
}

TEST(health_silent_until_enough_days) {
  HealthState st = health_blank(0);
  for (int n = 1; n <= 9; n++) {
    auto d = health_days(n, 2.0f);
    d[n - 1].kwh = 0.1f;  // open day
    if (n >= 3) d[n - 2].kwh = d[n - 3].kwh = 9.0f;  // the last two completed days far above
    CHECK(health_eval(st, d) == Health::WAITING);
  }
  // 10 buckets: 7 baseline + 2 candidates + today -> the alert fires once.
  auto d = health_days(10, 2.0f);
  d[8].kwh = d[7].kwh = 4.0f;
  HealthState st2 = health_blank(0);
  CHECK(health_eval(st2, d) == Health::ALERT);
  CHECK(st2.alerted == 1 && health_ok(st2));
  CHECK(health_eval(st2, d) == Health::ALERT);  // same day again: no new alert, still shown
  HealthState off = health_blank(0);
  float mean;
  int bn;
  CHECK(health_step(off, d.data(), 10, false, 30, 0.2f, mean, bn) == Health::OFF);
}

TEST(health_needs_both_days_and_floor) {
  auto d = health_days(10, 2.0f);
  d[8].kwh = 4.0f;  // only yesterday high
  HealthState st = health_blank(0);
  CHECK(health_eval(st, d) == Health::NORMAL);
  // Both above by percent but under the absolute floor (small load).
  auto s = health_days(10, 0.1f);
  s[8].kwh = s[7].kwh = 0.2f;
  HealthState st2 = health_blank(0);
  CHECK(health_eval(st2, s) == Health::NORMAL);
  float mean;
  int bn;
  health_blank(0);
  HealthState st3 = health_blank(0);
  health_step(st3, s.data(), 10, true, 30, 0.2f, mean, bn);
  CHECK(bn == 7 && std::fabs(mean - 0.1f) < 1e-5f);
}

TEST(health_skips_flagged_days_and_baseline_change) {
  // 12 days; two baseline days flagged missing/partial: still 7 eligible days (needs the older ones).
  auto d = health_days(12, 2.0f);
  d[5].flags = B_MISSING;
  d[6].flags = B_PARTIAL;
  d[5].kwh = 50.0f;  // a flagged day does not enter the mean
  d[10].kwh = d[9].kwh = 4.0f;
  HealthState st = health_blank(0);
  float mean;
  int bn;
  CHECK(health_step(st, d.data(), 12, true, 30, 0.2f, mean, bn) == Health::ALERT);
  CHECK(bn == 7 && std::fabs(mean - 2.0f) < 1e-5f);
  // A calibration change (B_CAL) ends the baseline: days before it are not compared.
  auto c = health_days(12, 2.0f);
  c[3].flags = B_CAL;
  c[10].kwh = c[9].kwh = 4.0f;
  HealthState st2 = health_blank(0);
  CHECK(health_step(st2, c.data(), 12, true, 30, 0.2f, mean, bn) == Health::WAITING);
  CHECK(bn == 5);
  // A settings change moves baseline_from: older days do not count.
  HealthState st3 = health_blank(1004);
  CHECK(health_eval(st3, health_days(12, 2.0f)) == Health::WAITING);
  // A flagged candidate day is not judged.
  auto f = health_days(10, 2.0f);
  f[8].kwh = f[7].kwh = 4.0f;
  f[8].flags = B_PARTIAL;
  HealthState st4 = health_blank(0);
  CHECK(health_eval(st4, f) == Health::WAITING);
}

TEST(health_rearms_after_two_normal_days) {
  // Rolling 20-day history, evaluated day by day as days close.
  std::vector<Bucket> all = health_days(40, 2.0f);
  for (int k = 12; k <= 13; k++) all[k].kwh = 4.0f;   // first incident
  for (int k = 14; k <= 15; k++) all[k].kwh = 4.0f;   // still high: no repeat
  all[16].kwh = 2.0f;                                   // one normal day
  for (int k = 17; k <= 18; k++) all[k].kwh = 4.0f;   // high again too soon: silent
  for (int k = 19; k <= 20; k++) all[k].kwh = 2.0f;   // two normal days: rearm
  HealthState st = health_blank(0);
  int alerts = 0;
  std::vector<int> at;
  for (int today = 10; today < 40; today++) {
    if (today == 30) {
      all[28].kwh = 4.0f;
      all[29].kwh = 4.0f;
    }
    int lo = today - 19 < 0 ? 0 : today - 19;
    std::vector<Bucket> win(all.begin() + lo, all.begin() + today + 1);
    bool was = st.alerted;
    Health h = health_eval(st, win);
    if (h == Health::ALERT && !was) {
      alerts++;
      at.push_back(today);
    }
  }
  // Alerts: when days 12,13 closed (today 14) and when days 28,29 closed (today 30, after rearm).
  CHECK(alerts == 2);
  CHECK(at.size() == 2 && at[0] == 14 && at[1] == 30);
}

// ---------------------------------------------------------------------------------------------------------------
// Learned expected load with synthetic runs
TEST(load_learning_silent_until_three_runs) {
  LoadLearn l = learn_blank();
  CHECK(learn_ok(l));
  CHECK(std::isnan(learned_threshold(5.0f, l)));
  RunMin rm;
  uint64_t t = 1000;
  auto run = [&](float w, uint64_t len_ms) {
    rm.frame(true, t, w, t);
    for (uint64_t k = 1000; k <= len_ms; k += 1000) rm.frame(true, t, w + (k % 7000 == 0 ? 3.0f : 0.0f), t + k);
    bool ok = rm.end(t + len_ms, 120000, 5.0f, l);
    t += len_ms + 10000;
    return ok;
  };
  CHECK(run(40.0f, 600000));
  CHECK(std::isnan(learned_threshold(5.0f, l)));
  CHECK(!run(40.0f, 90000));  // shorter than grace + delay: not learned
  CHECK(run(44.0f, 600000));
  CHECK(run(42.0f, 600000));
  CHECK(l.n == 3 && learn_ok(l));
  CHECK(std::fabs(learn_median(l) - 42.0f) < 1e-4f);
  CHECK(std::fabs(learned_threshold(5.0f, l) - 21.0f) < 1e-4f);
  CHECK(std::fabs(learned_threshold(30.0f, l) - 30.0f) < 1e-4f);  // set threshold is the floor
  // A run with the load absent (alert raised) is not learned.
  rm.frame(true, t, 1.0f, t);
  rm.alerted = true;
  CHECK(!rm.end(t + 600000, 120000, 5.0f, l));
  // Only the last 5 runs count.
  for (int k = 0; k < 5; k++) learn_add(l, 100.0f);
  CHECK(std::fabs(learn_median(l) - 100.0f) < 1e-4f);
  // Relearn.
  l = learn_blank();
  CHECK(l.n == 0 && std::isnan(learned_threshold(5.0f, l)));
}

TEST(load_learning_continuous_load_by_segments) {
  // A load whose relay never opens: one sample per 6 h segment, so the alert arms after 18 h.
  LoadLearn l = learn_blank();
  RunMin rm;
  int learned = 0;
  for (uint64_t t = 0; t <= 19ull * 3600 * 1000; t += 10000) {
    rm.frame(true, 0, 80.0f + (float) ((t / 10000) % 5), t);
    learned += rm.segment(t, 5.0f, l) ? 1 : 0;
  }
  CHECK(learned == 3 && l.n == 3);
  CHECK(std::fabs(learned_threshold(5.0f, l) - 40.0f) < 1e-4f);
  // An alert during the run stops the learning of that run.
  RunMin a;
  LoadLearn l2 = learn_blank();
  a.frame(true, 0, 80.0f, 70000);
  a.alerted = true;
  CHECK(!a.segment(7ull * 3600 * 1000, 5.0f, l2) && l2.n == 0);
}

TEST(load_learning_ignores_startup_grace) {
  LoadLearn l = learn_blank();
  RunMin rm;
  rm.frame(true, 0, 0.0f, 0);       // inrush / start: 0 W inside the 60 s grace
  rm.frame(true, 0, 2.0f, 30000);
  for (uint64_t k = 61000; k < 400000; k += 1000) rm.frame(true, 0, 60.0f, k);
  CHECK(rm.end(400000, 120000, 5.0f, l));
  CHECK(l.n == 1 && std::fabs(l.w[0] - 60.0f) < 1e-4f);
}

// ---------------------------------------------------------------------------------------------------------------
// Landing page confirm
TEST(nonce_single_use_bound_and_expiring) {
  NonceBook nb;
  CHECK(nb.use(1, 1, 1, false, 0) == NonceCheck::NONE);
  uint64_t n = nb.issue(0x1234567890abcdefull, 7, 42, false, 1000);
  CHECK(nb.use(n, 7, 42, false, 2000) == NonceCheck::OK);
  CHECK(nb.use(n, 7, 42, false, 2001) == NonceCheck::NONE);  // single use
  n = nb.issue(99, 7, 42, false, 1000);
  CHECK(nb.use(n + 1, 7, 42, false, 1001) == NonceCheck::WRONG);
  CHECK(nb.use(n, 7, 42, false, 1002) == NonceCheck::OK);  // A wrong token does not spend the issued one
  n = nb.issue(99, 7, 42, false, 1000);
  CHECK(nb.use(n, 8, 42, false, 1001) == NonceCheck::WRONG);  // other boot
  n = nb.issue(99, 7, 42, false, 1000);
  CHECK(nb.use(n, 7, 42, false, 1000 + NONCE_TTL_MS + 1) == NonceCheck::EXPIRED);
  n = nb.issue(99, 7, 42, false, 1000);
  CHECK(nb.use(n, 7, 43, false, 1001) == NonceCheck::CHANGED);  // a decision happened since
  n = nb.issue(99, 7, 42, false, 1000);
  CHECK(nb.use(n, 7, 42, true, 1001) == NonceCheck::CHANGED);  // relay state changed
  CHECK(nb.issue(0, 1, 1, false, 0) != 0);
}

// ---------------------------------------------------------------------------------------------------------------
// Network guard
static NetRound round_ok() { return NetRound{true, true, true, true}; }
static NetRound round_modem_down() { return NetRound{true, false, false, false}; }
static NetRound round_upstream_down() { return NetRound{true, true, false, false}; }
static const int64_t NET_EPOCH = 1800000000;

TEST(netguard_cycles_once_after_qualifying) {
  NetGuard g;
  NetBudget b = net_blank();
  uint64_t t = 0;
  int64_t e = NET_EPOCH;
  int cycles = 0, modem_alerts = 0;
  auto round = [&](const NetRound &r) {
    NetAct a = g.round(r, t, e, true, true, "", b);
    t += 30000;
    e += 30;
    if (a == NetAct::CYCLE) cycles++;
    if (a == NetAct::MODEM_ALERT) modem_alerts++;
    return a;
  };
  for (int k = 0; k < 11; k++) round(round_ok());  // 5.5 min healthy: armed
  CHECK(g.armed);
  // 10 min of failed rounds = 20 rounds at 30 s, qualifies on the 21st (>= 600 s and >= 20 rounds).
  for (int k = 0; k < 20; k++) round(round_modem_down());
  CHECK(cycles == 0 && modem_alerts == 1);
  CHECK(round(round_modem_down()) == NetAct::CYCLE);
  CHECK(b.cycling == 1 && net_attempts_24h(b, e) == 1 && net_ok(b));
  // Still down after the cycle: one attempt per incident.
  for (int k = 0; k < 60; k++) round(round_modem_down());
  CHECK(cycles == 1);
  CHECK(strcmp(g.refused, "one attempt per incident") == 0);
}

TEST(netguard_upstream_outage_alerts_only) {
  NetGuard g;
  NetBudget b = net_blank();
  uint64_t t = 0;
  for (int k = 0; k < 11; k++, t += 30000) g.round(round_ok(), t, NET_EPOCH, true, true, "", b);
  int ups = 0, cycles = 0;
  for (int k = 0; k < 200; k++, t += 30000) {
    NetAct a = g.round(round_upstream_down(), t, NET_EPOCH, true, true, "", b);
    ups += a == NetAct::UPSTREAM_ALERT;
    cycles += a == NetAct::CYCLE;
  }
  CHECK(ups == 1 && cycles == 0);
  CHECK(g.round(round_ok(), t, NET_EPOCH, true, true, "", b) == NetAct::BACK_ALERT);
  // No LAN evidence: nothing qualifies.
  NetGuard g2;
  for (int k = 0; k < 11; k++, t += 30000) g2.round(round_ok(), t, NET_EPOCH, true, true, "", b);
  for (int k = 0; k < 200; k++, t += 30000) {
    CHECK(g2.round(NetRound{false, false, false, false}, t, NET_EPOCH, true, true, "", b) == NetAct::NONE);
  }
}

TEST(netguard_refusals_and_lockout) {
  auto qualify = [](NetGuard &g, NetBudget &b, uint64_t &t, int64_t &e, bool clock, bool perm, const char *blk) {
    NetAct last = NetAct::NONE;
    for (int k = 0; k < 11; k++, t += 30000, e += 30) g.round(round_ok(), t, e, clock, perm, blk, b);
    for (int k = 0; k < 25; k++, t += 30000, e += 30) {
      NetAct a = g.round(round_modem_down(), t, e, clock, perm, blk, b);
      if (a == NetAct::CYCLE || a == NetAct::LOCKOUT) return a;
      if (a != NetAct::NONE) last = a;
    }
    return last;
  };
  uint64_t t = 0;
  int64_t e = NET_EPOCH;
  {
    NetGuard g;
    NetBudget b = net_blank();
    CHECK(qualify(g, b, t, e, true, false, "") == NetAct::REFUSED);
    CHECK(strcmp(g.refused, "no permission (observe only)") == 0);
  }
  {
    NetGuard g;
    NetBudget b = net_blank();
    CHECK(qualify(g, b, t, e, false, true, "") == NetAct::REFUSED);
    CHECK(strcmp(g.refused, "attempt history unknown (clock)") == 0);
  }
  {
    NetGuard g;
    NetBudget b = net_blank();
    CHECK(qualify(g, b, t, e, true, true, "trip latched") == NetAct::REFUSED);
    CHECK(strcmp(g.refused, "trip latched") == 0);
  }
  // Two cycles in 24 h: the second locks further attempts; the lockout survives (saved budget).
  NetGuard g;
  NetBudget b = net_blank();
  CHECK(qualify(g, b, t, e, true, true, "") == NetAct::CYCLE);
  CHECK(b.lockout == 0);
  for (int k = 0; k < 21; k++, t += 30000, e += 30) g.round(round_ok(), t, e, true, true, "", b);  // rearm 10 min
  CHECK(qualify(g, b, t, e, true, true, "") == NetAct::CYCLE);
  CHECK(b.lockout == 1 && net_ok(b));
  for (int k = 0; k < 21; k++, t += 30000, e += 30) g.round(round_ok(), t, e, true, true, "", b);
  CHECK(qualify(g, b, t, e, true, true, "") == NetAct::REFUSED);
  NetGuard after_boot;
  CHECK(qualify(after_boot, b, t, e, true, true, "") == NetAct::REFUSED);
  CHECK(strcmp(after_boot.refused, "lockout") == 0);
  // The reset acknowledges the lockout but keeps the rolling window: a third attempt in 24 h is still refused.
  after_boot.reset_lockout(b);
  CHECK(b.lockout == 0 && net_ok(b) && net_attempts_24h(b, e) == 2);
  CHECK(qualify(after_boot, b, t, e, true, true, "") == NetAct::LOCKOUT);
  // After 24 h the window frees: a new attempt is allowed.
  NetBudget w = net_blank();
  w.attempts[0] = NET_EPOCH;
  w.attempts[1] = NET_EPOCH + 100;
  w.check = net_check(w);
  CHECK(net_attempts_24h(w, NET_EPOCH + 86401) == 1);
  CHECK(net_attempts_24h(w, NET_EPOCH + 86500) == 0);
}

// The one attempt of an incident is in the saved record (old pad byte, 0 in older records), so a restart does
// not shorten the 10 min rearm; attempt times later than the clock refuse a cycle.
TEST(netguard_incident_saved_across_restart) {
  // An older record: same layout, the byte that is now incident_used was pad[0] = 0.
  NetBudget old{};
  old.version = NET_VERSION;
  old.attempts[1] = NET_EPOCH - 90000;
  old.check = net_check(old);
  unsigned char raw[sizeof(NetBudget)];
  memcpy(raw, &old, sizeof raw);
  NetBudget b;
  memcpy(&b, raw, sizeof b);
  CHECK(sizeof(NetBudget) == 32 && net_ok(b) && b.incident_used == 0 && b.lockout == 0);
  auto rounds = [](NetGuard &g, NetBudget &bb, uint64_t &t, int64_t &e, int n, bool ok) {
    NetAct last = NetAct::NONE;
    for (int k = 0; k < n; k++, t += 30000, e += 30) {
      NetAct a = g.round(ok ? round_ok() : round_modem_down(), t, e, true, true, "", bb);
      if (a == NetAct::CYCLE || a == NetAct::LOCKOUT) return a;
      if (a != NetAct::NONE) last = a;
    }
    return last;
  };
  uint64_t t = 0;
  int64_t e = NET_EPOCH;
  NetGuard g;
  rounds(g, b, t, e, 11, true);
  CHECK(rounds(g, b, t, e, 25, false) == NetAct::CYCLE);
  CHECK(b.incident_used == 1 && net_ok(b));
  // Restart: a new guard on the saved record. 5 min healthy arms a fresh guard, the saved attempt needs 10 min.
  NetGuard g3;
  uint64_t t3 = 0;
  rounds(g3, b, t3, e, 11, true);
  CHECK(!g3.armed && b.incident_used == 1);
  rounds(g3, b, t3, e, 11, true);
  CHECK(g3.armed && b.incident_used == 0 && net_ok(b));
  // Attempt history later than the clock: no cycle.
  NetBudget f = net_blank();
  f.attempts[1] = NET_EPOCH + 86400 * 30;
  f.check = net_check(f);
  NetGuard g4;
  uint64_t t4 = 0;
  int64_t e4 = NET_EPOCH;
  rounds(g4, f, t4, e4, 11, true);
  CHECK(rounds(g4, f, t4, e4, 25, false) == NetAct::REFUSED);
  CHECK(strcmp(g4.refused, "attempt history later than the clock") == 0);
}

// A probe that never answered is no evidence; the guard arms only when both probes worked.
TEST(netguard_arms_only_after_both_probes) {
  NetGuard g;
  NetBudget b = net_blank();
  uint64_t t = 0;
  int64_t e = NET_EPOCH;
  for (int k = 0; k < 30; k++, t += 30000, e += 30) g.round(NetRound{true, true, true, false}, t, e, true, true, "", b);
  CHECK(!g.armed);
  NetAct last = NetAct::NONE;
  for (int k = 0; k < 25; k++, t += 30000, e += 30) {
    NetAct a = g.round(round_modem_down(), t, e, true, true, "", b);
    CHECK(a != NetAct::CYCLE);
    if (a != NetAct::NONE) last = a;
  }
  CHECK(last == NetAct::REFUSED && strcmp(g.refused, "not armed") == 0);
  g.round(round_ok(), t, e, true, true, "", b);
  t += 30000;
  for (int k = 0; k < 11; k++, t += 30000, e += 30) g.round(round_ok(), t, e, true, true, "", b);
  CHECK(g.armed);
}

// A probe reply from before an outage is no evidence for the next healthy period: both probes must answer in it.
TEST(netguard_probe_replies_do_not_carry_into_next_healthy_period) {
  NetGuard g;
  NetBudget b = net_blank();
  int64_t e = NET_EPOCH;
  g.round(NetRound{true, true, false, true}, 1, e, true, true, "", b);  // only probe 2 answers
  e += 30;
  CHECK(g.round(round_upstream_down(), 30001, e, true, true, "", b) == NetAct::UPSTREAM_ALERT);
  uint64_t t = 60001;
  for (; t <= 60001 + NET_ARM_MS; t += 30000) {  // only probe 1, past the arming time of the new period
    e += 30;
    g.round(NetRound{true, true, true, false}, t, e, true, true, "", b);
    CHECK(!g.armed);
  }
  e += 30;
  g.round(round_ok(), t, e, true, true, "", b);  // both probes in the same period, long enough
  CHECK(g.armed);
}

// An armed guard has seen both probes; after its cycle the outage ends and the rearm period starts without those
// replies: one probe alone does not rearm it, both probes in the new period do.
TEST(netguard_rearm_after_cycle_needs_both_probes_again) {
  NetGuard g;
  NetBudget b = net_blank();
  uint64_t t = 1;
  int64_t e = NET_EPOCH;
  for (int k = 0; k < 11; k++, t += 30000, e += 30) g.round(round_ok(), t, e, true, true, "", b);
  CHECK(g.armed && g.p1_seen && g.p2_seen);
  NetAct last = NetAct::NONE;
  for (int k = 0; k < 21 && last != NetAct::CYCLE; k++, t += 30000, e += 30) {
    last = g.round(round_modem_down(), t, e, true, true, "", b);
  }
  CHECK(last == NetAct::CYCLE && !g.armed && b.incident_used == 1);
  uint64_t start = t;
  for (; t <= start + NET_REARM_MS + 30000; t += 30000, e += 30) {  // only probe 1, past the rearm time
    g.round(NetRound{true, true, true, false}, t, e, true, true, "", b);
    CHECK(!g.armed && b.incident_used == 1);
  }
  g.round(round_ok(), t, e, true, true, "", b);
  CHECK(g.armed && b.incident_used == 0 && net_ok(b));
}

TEST(netguard_cycle_uses_controller_power_cycle) {
  Controller k;
  MockIo io;
  CHECK(k.request(true, Source::USER, 1000, ready_ctx(), io).accepted);
  io.clear();
  Decision d = k.power_cycle(Source::NETWORK, 30000, 2000, ready_ctx(), io);
  CHECK(d.accepted && io.pin_off == 1 && !k.cmd && k.ret_active);
  CHECK(strcmp(source_name(Source::NETWORK), "network guard") == 0);
  // The return closes the relay again after the off time (the modem gets its power back).
  for (uint64_t t = 3000; t <= 33000; t += 1000) k.tick(t, ready_ctx(), io, true);
  CHECK(k.cmd && !k.ret_active && io.pin_on == 1);
  // An OFF during the off phase cancels the return.
  Controller k2;
  MockIo io2;
  CHECK(k2.request(true, Source::USER, 1000, ready_ctx(), io2).accepted);
  CHECK(k2.power_cycle(Source::NETWORK, 30000, 2000, ready_ctx(), io2).accepted);
  k2.request(false, Source::USER, 5000, ready_ctx(), io2);
  for (uint64_t t = 6000; t <= 40000; t += 1000) k2.tick(t, ready_ctx(), io2, true);
  CHECK(!k2.cmd && !k2.ret_active);
}

// ---------------------------------------------------------------------------------------------------------------
// Post-update self-check
// NVS migration: an update check record written by an older image (pad[2] where `fresh` and `pad` are now, build id of 8
// hex digits from esp_app_get_elf_sha256) still decodes; the new image's 16-digit build id starts a new check.
TEST(update_record_from_older_image) {
  struct OldUpd {
    uint32_t version;
    char build[16];
    uint8_t state;
    uint8_t planned;
    uint8_t pad[2];
    uint32_t check;
  } old{};
  static_assert(sizeof(OldUpd) == sizeof(UpdRecord), "same size");
  old.version = 1;
  snprintf(old.build, sizeof old.build, "%s", "4aca784a");
  old.state = (uint8_t) Upd::PASSED;
  old.check = fnv32(&old, offsetof(OldUpd, check)) ^ 0x55504431u;
  UpdRecord r;
  memcpy(&r, &old, sizeof r);
  CHECK(upd_ok(r) && r.fresh == 0 && r.planned == 0);
  bool changed = false;
  CHECK(upd_boot(r, true, "4aca784af0e1d2c3", changed) == Upd::RUNNING && changed);
  CHECK(strcmp(r.build, "4aca784af0e1d2c") == 0 && upd_ok(r));
}

TEST(update_selfcheck) {
  UpdRecord r{};
  bool ch;
  // No record (a serial flash): no check; a committed upload starts one (rewritten: before, a missing record started a
  // check that a new unit could only fail).
  CHECK(upd_boot(r, false, "abc123", ch) == Upd::NONE && ch && upd_ok(r));
  CHECK(upd_boot(r, true, "abc123", ch) == Upd::NONE && !ch);
  upd_transfer(r);
  CHECK(upd_boot(r, true, "abc123", ch) == Upd::RUNNING && ch && upd_ok(r));
  const char *why = "";
  CHECK(upd_step(Upd::RUNNING, 10000, true, true, false, true, why) == Upd::RUNNING);
  CHECK(strcmp(why, "no Wi-Fi") == 0);
  CHECK(upd_step(Upd::RUNNING, 20000, true, true, true, true, why) == Upd::PASSED);
  CHECK(upd_step(Upd::RUNNING, UPD_WINDOW_MS, false, true, true, true, why) == Upd::FAILED);
  CHECK(strcmp(why, "no meter readings") == 0);
  // A planned restart (provisioning applied) keeps it running, once.
  CHECK(upd_plan(r) && r.planned == 1 && upd_ok(r));
  CHECK(!upd_plan(r));
  CHECK(upd_boot(r, true, "abc123", ch) == Upd::RUNNING && ch && r.planned == 0 && upd_ok(r));
  // A restart while the check runs fails it.
  CHECK(upd_boot(r, true, "abc123", ch) == Upd::FAILED && ch);
  CHECK(!upd_plan(r));
  // Same build, finished check: kept, no save.
  r.state = (uint8_t) Upd::PASSED;
  r.check = upd_check(r);
  CHECK(upd_boot(r, true, "abc123", ch) == Upd::PASSED && !ch);
  // New build: runs again.
  CHECK(upd_boot(r, true, "def456", ch) == Upd::RUNNING && ch && strcmp(r.build, "def456") == 0);
  CHECK(upd_step(Upd::PASSED, 0, false, false, false, false, why) == Upd::PASSED);
}

TEST(counters_and_night_minutes) {
  Counters c = cnt_blank();
  CHECK(cnt_ok(c));
  c.trips++;
  CHECK(!cnt_ok(c));
  c.check = cnt_check(c);
  CHECK(cnt_ok(c) && c.trips == 1);
  // 22:30 to 06:15
  CHECK(night_window_min(true, true, 22 * 60 + 30, 1350, 375));
  CHECK(!night_window_min(true, true, 22 * 60 + 29, 1350, 375));
  CHECK(night_window_min(true, true, 6 * 60 + 14, 1350, 375));
  CHECK(!night_window_min(true, true, 6 * 60 + 15, 1350, 375));
  CHECK(night_window_min(true, true, 13 * 60, 12 * 60, 14 * 60));
  CHECK(!night_window_min(true, true, 13 * 60, 600, 600));
  CHECK(!night_window_min(false, true, 23 * 60, 1350, 375));
  CHECK(!night_window_min(true, false, 23 * 60, 1350, 375));
}
