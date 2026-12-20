// Network guard: pings, budget and the separate-modem cycle.
// Part of plug_ext.h (namespace plugext), kept in its own file so the host tests compile the same code.
// Only plug_ext.h includes it, with PLUG_GLUE_INSIDE defined; the copy ESPHome includes at file scope is empty.
#ifdef PLUG_GLUE_INSIDE
struct NetPinger {
  esp_ping_handle_t ping{nullptr};
  std::atomic<int> result{0};
  uint32_t addr[4]{};
  bool ok[4]{};
  int idx{-1};
  bool running{false};
  bool lost{false};  // a ping session could not be created or started: the round has an unknown result
  uint64_t started{0}, last_round{0};
  // A callback counts only for the session it belongs to (a late one of a deleted session is ignored).
  std::atomic<esp_ping_handle_t> live{nullptr};
  static void on_reply(esp_ping_handle_t h, void *arg) {
    auto *n = static_cast<NetPinger *>(arg);
    if (h == n->live.load()) n->result.store(1);
  }
  static void on_timeout(esp_ping_handle_t h, void *arg) {
    auto *n = static_cast<NetPinger *>(arg);
    if (h == n->live.load()) n->result.store(2);
  }
  void drop_() {
    this->live.store(nullptr);
    if (this->ping != nullptr) {
      esp_ping_stop(this->ping);
      esp_ping_delete_session(this->ping);
      this->ping = nullptr;
    }
  }
  void stop() {
    this->drop_();
    this->running = false;
    this->idx = -1;
  }
  bool start_one_(uint64_t now) {
    esp_ping_config_t cfg{};
    cfg.count = 1;
    cfg.interval_ms = 1000;
    cfg.timeout_ms = 2000;
    cfg.data_size = 32;
    cfg.tos = 0;
    cfg.ttl = 64;
    cfg.task_stack_size = 3072;
    cfg.task_prio = 2;
    cfg.interface = 0;
    ip4_addr_t a;
    a.addr = this->addr[this->idx];
    ip_addr_copy_from_ip4(cfg.target_addr, a);
    esp_ping_callbacks_t cbs{};
    cbs.cb_args = this;
    cbs.on_ping_success = on_reply;
    cbs.on_ping_timeout = on_timeout;
    this->result.store(0);
    if (esp_ping_new_session(&cfg, &cbs, &this->ping) != ESP_OK) {
      this->ping = nullptr;
      return false;
    }
    this->live.store(this->ping);
    if (esp_ping_start(this->ping) != ESP_OK) {
      this->drop_();
      return false;
    }
    this->started = now;
    return true;
  }
  void begin(uint64_t now) {
    this->running = true;
    this->idx = 0;
    this->last_round = now;
    this->lost = false;
    for (bool &b : this->ok) b = false;
    if (!this->start_one_(now)) this->fail_();
  }
  void fail_() {
    this->lost = true;
    this->stop();
  }
  // True once the round is complete with a reply or a timeout for every target. A local failure (no session, no
  // start) ends the round without a result: lost is set and it never counts.
  bool step(uint64_t now) {
    if (!this->running) return false;
    if (this->idx < 4) {
      int r = this->result.load();
      if (r == 0 && now - this->started < 4000) return false;
      if (r == 0) {  // no callback: the result is unknown, not a timeout
        this->fail_();
        return false;
      }
      this->ok[this->idx] = r == 1;
      this->drop_();
      this->idx++;
      if (this->idx < 4 && !this->start_one_(now)) {
        this->fail_();
        return false;
      }
      if (this->idx < 4) return false;
    }
    this->running = false;
    return true;
  }
};
inline NetPinger &npinger() {
  static NetPinger n;
  return n;
}
inline std::string &net_status_() {
  static std::string s{"off"};
  return s;
}
inline std::string net_text() { return net_status_(); }

// sync: saved, synced and read back (the record before a power cycle); a save the flash did not take fails.
inline bool net_budget_save_(bool sync) {
  auto &p = P();
  bool ok = p.net_pref.save(&p.net_budget);
  if (sync) {
    plogic::NetBudget back{};
    ok = p.net_pref.sync() && ok && p.net_pref.load(&back) && plogic::net_ok(back) &&
         memcmp(&back, &p.net_budget, sizeof back) == 0;
  }
  if (!ok) ESP_LOGE(PX_TAG, "network guard record: save failed");
  return ok;
}
inline const char *net_blocked_() {
  auto &p = P();
  if (!p.ctrl.cmd) return "relay off";
  if (p.ctrl.latched()) return "trip latched";
  if (p.ctrl.tmr_active) return "timer running";
  if (p.ctrl.ret_active) return "power cycle running";
  if (p.ctrl.bounded_run()) return "timed or scheduled run active";
  if (p.ctrl.store_fault()) return "storage fault";
  if (p.ota_active) return "update running";
  // The return must pass the minimum off time, else the modem would stay off.
  float mo = id(min_off_time).state, so = id(modem_off_time).state;
  float cyc = (std::isnan(so) || so < 10.0f) ? 30.0f : so;
  if (!std::isnan(mo) && mo > cyc) return "minimum off time longer than the modem off time";
  return "";
}
// A change of the mode, a target, the pause or the permission: the qualification starts again; a change of the
// mode or a target also takes the cycle permission away (set it again after checking the new values).
inline void net_config_changed_(bool clear_permit) {
  auto &p = P();
  if (!p.booted) return;  // the values restored at boot are no change
  npinger().stop();
  p.net.disqualify();
  if (clear_permit && id(net_permit).state) {
    id(net_permit).turn_off();
    ESP_LOGW(PX_TAG, "network guard settings changed: cycle permission off");
  }
}
// The cycle phase ends when its return happened or was cancelled (not when the probes answer); a done return
// starts the 3 min modem restart grace.
inline void net_cycle_end_(uint64_t now) {
  auto &p = P();
  if (!p.net_budget.cycling || p.ctrl.ret_active) return;
  p.net_budget.cycling = 0;
  p.net_budget.check = plogic::net_check(p.net_budget);
  net_budget_save_(false);
  p.net_grace_until = p.ctrl.cmd ? now + 180000 : 0;
}
inline void net_tick_(uint64_t now) {
  auto &p = P();
  auto &np = npinger();
  net_cycle_end_(now);
  size_t mode = id(net_mode).active_index().value_or(1);
  if (mode != 2) {
    np.stop();
    p.net = plogic::NetGuard{};
    net_status_() = mode == 0 ? "off" : "shared AP monitor: see Watchdog status";
    return;
  }
  if (id(wd_pause).state) {
    np.stop();
    net_status_() = "paused (maintenance)";
    return;
  }
  if (now < 300000) {
    net_status_() = "boot grace";
    return;
  }
  // The modem restarts after a cycle: no rounds while the return is pending and for 3 min after it.
  if (p.ctrl.ret_active || (p.net_grace_until != 0 && now < p.net_grace_until)) {
    np.stop();
    net_status_() = "modem restarting";
    return;
  }
  if (!np.running) {
    if (np.last_round != 0 && now - np.last_round < 30000) return;
    const std::string *t[4] = {&id(wd_target).state, &id(net_modem).state, &id(net_probe1).state,
                               &id(net_probe2).state};
    for (int k = 0; k < 4; k++) {
      uint32_t a;
      if (!plogic::ipv4_unicast(t[k]->c_str(), a)) {
        net_status_() = "set Watchdog target (LAN control host), Modem address, Probe 1 and Probe 2 (four different "
                        "unicast IPv4 addresses)";
        np.last_round = now;
        return;
      }
      for (int j = 0; j < k; j++) {
        if (np.addr[j] == a) {
          net_status_() = "the four network guard addresses must be different";
          np.last_round = now;
          return;
        }
      }
      np.addr[k] = a;
    }
    np.begin(now);
    if (np.running) return;  // a first session that could not start goes to the failure path below
  }
  if (!np.step(now)) {
    if (np.lost) {
      np.lost = false;
      p.net.disqualify();
      net_status_() = "ping could not start: round not counted";
    }
    return;
  }
  plogic::NetRound r{np.ok[0], np.ok[1], np.ok[2], np.ok[3]};
  bool clock_ok = clock_valid() && p.sched.clock == plogic::ClockState::SYNCED;
  int64_t epoch = epoch_now();
  uint8_t used_before = p.net_budget.incident_used;
  bool modem_seen = p.net.modem_alerted;
  plogic::NetAct a = p.net.round(r, now, epoch, clock_ok, id(net_permit).state, net_blocked_(), p.net_budget);
  if (used_before && !p.net_budget.incident_used) net_budget_save_(false);  // rearmed
  char buf[200];
  switch (a) {
    case plogic::NetAct::UPSTREAM_ALERT:
      alert("internet down", "The probes through the modem fail, the modem answers: alert only, no power cycle");
      p.cnt.net_lost++;
      cnt_save_();
      break;
    case plogic::NetAct::MODEM_ALERT:
      alert("modem not answering", "The modem and the probes do not answer, the LAN control host does");
      p.cnt.net_lost++;
      cnt_save_();
      break;
    case plogic::NetAct::BACK_ALERT:
      alert("network back", "The probes through the modem answer again");
      break;
    case plogic::NetAct::REFUSED:
      // A refusal in the first failed round replaces the "modem not answering" alert: the incident is counted here.
      if (!modem_seen && p.net.modem_alerted) {
        p.cnt.net_lost++;
        cnt_save_();
      }
      snprintf(buf, sizeof(buf), "Modem not answering, no power cycle: %s", p.net.refused);
      alert("modem cycle refused", buf);
      break;
    case plogic::NetAct::LOCKOUT:
      net_budget_save_(true);
      alert("network guard lockout", "Two modem power cycles in 24 h did not help: no more cycles until \"Reset "
                                     "network lockout\"");
      break;
    case plogic::NetAct::CYCLE: {
      // The attempt is saved, synced and read back before the relay opens; without that, no cycle (the attempt
      // still counts in RAM).
      if (!net_budget_save_(true)) {
        p.net_budget.cycling = 0;
        p.net_budget.check = plogic::net_check(p.net_budget);
        alert("modem cycle refused", "Modem not answering for 10 min, no power cycle: the attempt could not be saved");
        break;
      }
      float s = id(modem_off_time).state;
      uint32_t ms = (std::isnan(s) || s < 10.0f) ? 30000 : (uint32_t) (s * 1000.0f);
      snap_();
      Decision d = p.ctrl.power_cycle(Source::NETWORK, ms, now, ctx(), p.io);
      after_();
      if (d.accepted) {
        p.cnt.net_cycles++;
        cnt_save_();
        snprintf(buf, sizeof(buf), "Modem not answering for 10 min: relay off for %.0f s and on again (attempt %d of 2 "
                 "in 24 h)", (double) ms / 1000.0, plogic::net_attempts_24h(p.net_budget, epoch));
        alert("modem power cycle", buf);
      } else {
        p.net_budget.cycling = 0;
        p.net_budget.check = plogic::net_check(p.net_budget);
        net_budget_save_(false);
        snprintf(buf, sizeof(buf), "Modem power cycle refused: %s", plogic::reason_text(d.reason));
        alert("modem cycle refused", buf);
      }
      break;
    }
    default:
      break;
  }
  if (p.net_budget.lockout) {
    net_status_() = "lockout (Reset network lockout)";
  } else {
    snprintf(buf, sizeof(buf), "%s; LAN %s, modem %s, probes %s/%s; %s; round %u; attempts %d of 2 in 24 h%s%s",
             p.net.state, r.lan_ok ? "ok" : "fail", r.modem_ok ? "ok" : "fail", r.p1_ok ? "ok" : "fail",
             r.p2_ok ? "ok" : "fail", p.net.armed ? "armed" : "not armed", (unsigned) p.net.rounds,
             plogic::net_attempts_24h(p.net_budget, epoch), p.net.refused[0] ? "; last refusal: " : "",
             p.net.refused);
    net_status_() = buf;
  }
}
#endif  // PLUG_GLUE_INSIDE
