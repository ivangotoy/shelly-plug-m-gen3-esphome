// Network observer (shared AP monitor): one ping per 30 s to "Watchdog target", alerts only.
// Part of plug_ext.h (namespace plugext), kept in its own file so the host tests compile the same code.
// Only plug_ext.h includes it, with PLUG_GLUE_INSIDE defined; the copy ESPHome includes at file scope is empty.
#ifdef PLUG_GLUE_INSIDE
struct Watchdog {
  esp_ping_handle_t ping{nullptr};
  uint32_t ping_addr{0};
  std::atomic<int> result{0};  // set in the ping task: 1 reply, 2 timeout
  bool ping_busy{false};
  uint64_t last_ping{0};
  bool pinged{false};
  int fails{0};
  bool lost{false};
  uint64_t lost_since{0};
  uint64_t last_ok{0};
  std::string status{"disabled"};

  // A callback counts only for the session it belongs to: a late one of a stopped session (new target, network
  // mode changed, target cleared or invalid) is ignored, as in NetPinger.
  std::atomic<esp_ping_handle_t> live{nullptr};
  static void on_reply(esp_ping_handle_t hdl, void *arg) {
    auto *w = static_cast<Watchdog *>(arg);
    if (hdl == w->live.load()) w->result.store(1);
  }
  static void on_timeout(esp_ping_handle_t hdl, void *arg) {
    auto *w = static_cast<Watchdog *>(arg);
    if (hdl == w->live.load()) w->result.store(2);
  }

  void stop_session_() {
    this->live.store(nullptr);
    if (this->ping != nullptr) {
      esp_ping_stop(this->ping);
      esp_ping_delete_session(this->ping);
      this->ping = nullptr;
    }
    this->ping_addr = 0;
    this->ping_busy = false;
    this->result.store(0);
  }
  bool start_session_(const ip4_addr_t &a) {
    esp_ping_config_t cfg{};
    cfg.count = 1;
    cfg.interval_ms = 1000;
    cfg.timeout_ms = 2000;
    cfg.data_size = 32;
    cfg.tos = 0;
    cfg.ttl = 64;
    ip_addr_copy_from_ip4(cfg.target_addr, a);
    cfg.task_stack_size = 3072;
    cfg.task_prio = 2;
    cfg.interface = 0;
    esp_ping_callbacks_t cbs{};
    cbs.cb_args = this;
    cbs.on_ping_success = on_reply;
    cbs.on_ping_timeout = on_timeout;
    cbs.on_ping_end = nullptr;
    if (esp_ping_new_session(&cfg, &cbs, &this->ping) != ESP_OK) {
      this->ping = nullptr;
      return false;
    }
    this->live.store(this->ping);
    this->ping_addr = a.addr;
    return true;
  }
  void reset_() {
    this->fails = 0;
    this->lost = false;
    this->pinged = false;
  }

  void tick() {
    uint64_t now = now_ms();
    size_t mode = id(net_mode).active_index().value_or(1);
    if (mode != 1) {  // Off, or Separate modem (the network guard pings then)
      if (this->ping != nullptr) this->stop_session_();
      this->reset_();
      this->status = mode == 0 ? "off (network mode)" : "separate modem mode: see Network guard";
      return;
    }
    const std::string target = id(wd_target).state;
    if (target.empty()) {
      if (this->ping != nullptr) this->stop_session_();
      this->reset_();
      this->status = "disabled";
      return;
    }
    ip4_addr_t a;
    if (!plogic::ipv4_unicast(target.c_str(), a.addr)) {
      if (this->ping != nullptr) this->stop_session_();
      this->reset_();
      this->status = "invalid target";
      return;
    }
    if (this->ping != nullptr && a.addr != this->ping_addr) {
      this->stop_session_();
      this->reset_();
    }
    if (id(wd_pause).state) {
      // A ping sent before the pause is dropped with its session, so its late answer is not counted after it.
      if (this->ping != nullptr) this->stop_session_();
      this->fails = 0;
      this->status = "paused (maintenance)";
      return;
    }
    if (now < 300000) {
      this->status = "boot grace";
      return;
    }
    int r = this->result.exchange(0);
    float nf = id(wd_fails).state;
    int n = (std::isnan(nf) || nf < 1.0f) ? 1 : (int) nf;
    if (r == 1) {
      this->ping_busy = false;
      if (this->lost) {
        char buf[120];
        snprintf(buf, sizeof(buf), "%s answers again after %.0f min", target.c_str(),
                 (double) (now - this->lost_since) / 60000.0);
        ESP_LOGI(PX_TAG, "network observer: %s", buf);
        alert("network back", buf);
      }
      this->fails = 0;
      this->lost = false;
      this->last_ok = now;
    } else if (r == 2) {
      this->ping_busy = false;
      this->fails++;
      if (this->fails >= n && !this->lost) {
        this->lost = true;
        this->lost_since = now;
        char buf[140];
        snprintf(buf, sizeof(buf), "%s did not answer %d pings in a row (observe only: the relay is not switched)",
                 target.c_str(), n);
        ESP_LOGW(PX_TAG, "network observer: %s", buf);
        alert("network lost", buf);
        auto &c = P().cnt;
        c.net_lost++;
        c.check = plogic::cnt_check(c);
        P().cnt_pref.save(&c);
      }
    }
    if (this->ping_busy && now - this->last_ping > 10000) this->ping_busy = false;  // no callback came
    if (!this->ping_busy && (!this->pinged || now - this->last_ping >= 30000)) {
      if (this->ping == nullptr && !this->start_session_(a)) {
        this->status = "ping error";
        return;
      }
      this->result.store(0);
      esp_ping_start(this->ping);
      this->ping_busy = true;
      this->last_ping = now;
      this->pinged = true;
    }
    char buf[48];
    if (this->lost) {
      snprintf(buf, sizeof(buf), "lost for %.0f min", (double) (now - this->lost_since) / 60000.0);
      this->status = buf;
    } else if (this->fails > 0) {
      snprintf(buf, sizeof(buf), "failing %d/%d", this->fails, n);
      this->status = buf;
    } else {
      this->status = "ok";
    }
  }
};

inline Watchdog &wd() {
  static Watchdog w;
  return w;
}
#endif  // PLUG_GLUE_INSIDE
