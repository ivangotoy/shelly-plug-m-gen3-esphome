// GET /state.json and GET /trip_trace: the JSON formatters and the two bodies made on the main loop.
// Part of plug_ext.h (namespace plugext), kept in its own file so the host tests read the real text: tests/ext_glue.py
// compiles json_num_ and json_off_in_, tests/state_scope.py runs state_json_ with its formatters against host stubs,
// each taken by its signature. trip_trace_json_ is compiled only by the image.
// Only plug_ext.h includes it, with PLUG_GLUE_INSIDE defined; the copy ESPHome includes at file scope is empty.
#ifdef PLUG_GLUE_INSIDE
inline void json_str_(std::string &o, const char *key, const std::string &v) {
  o += '"';
  o += key;
  o += "\":\"";
  for (char c : v) {
    if (c == '"' || c == '\\') {
      o += '\\';
      o += c;
    } else if ((unsigned char) c >= 0x20) {
      o += c;
    }
  }
  o += "\",";
}
inline void json_num_(std::string &o, const char *key, float v, const char *fmt = "%.2f") {
  char b[48];  // the value alone; one that is not finite or does not fit is null
  int n = std::isfinite(v) ? snprintf(b, sizeof(b), fmt, (double) v) : -1;
  o += '"';
  o += key;
  o += "\":";
  o += n > 0 && (size_t) n < sizeof(b) ? b : "null";
  o += ',';
}
inline void json_bool_(std::string &o, const char *key, bool v) {
  o += '"';
  o += key;
  o += v ? "\":true," : "\":false,";
}
// "off_in_ms": milliseconds to the next armed OFF of the running relay (auto-off, timed OFF or scheduled stop, the
// earliest; 0 = due), null when none. Not part of the revision: the countdown alone never invalidates a confirmation.
inline void json_off_in_(std::string &o, const plogic::Controller &c, uint64_t now) {
  const auto ev = c.next_event(now);
  const bool ends_run = c.cmd && (ev.kind == plogic::NextKind::AUTO_OFF || ev.kind == plogic::NextKind::TIMER_OFF ||
                                  ev.kind == plogic::NextKind::SCHEDULE_STOP);
  if (ends_run) {
    char b[40];
    snprintf(b, sizeof(b), "\"off_in_ms\":%" PRIu64 ",", ev.in_ms);
    o += b;
  } else {
    o += "\"off_in_ms\":null,";
  }
}

// One bounded snapshot for the landing page and the update check (main loop). Unknown values are null.
// GET /trip_trace: the readings before the last trip (or the running ones while none is frozen), made on the loop in a
// buffer of at most plogic::TRIP_TRACE_JSON_MAX bytes.
inline int trip_trace_json_(std::string &out) {
  out.assign(plogic::TRIP_TRACE_JSON_MAX, '\0');
  size_t n = P().trace.json(now_ms(), &out[0], out.size());
  if (n == 0) {
    out = "{\"error\":\"trace too long\"}";
    return 500;
  }
  out.resize(n);
  return 200;
}
inline std::string state_json_() {
  auto &p = P();
  uint64_t now = now_ms();
  std::string o;
  o.reserve(1450);  // the longest answer so far plus current_run (about 150 B)
  char b[96];
  o += '{';
  json_str_(o, "unit", U().name);
  snprintf(b, sizeof(b), "\"boot\":\"%04x\",\"rev\":%u,\"uptime_s\":%" PRIu64 ",", (unsigned) p.boot_id,
           (unsigned) snap_rev_(), now / 1000);
  o += b;
  char elf[65];
  elf_hex_(elf, 64);
  json_str_(o, "elf", elf);
  uint8_t mac[6];
  get_mac_address_raw(mac);
  char ms[18];
  snprintf(ms, sizeof(ms), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  json_str_(o, "mac", ms);
  const esp_partition_t *run = esp_ota_get_running_partition();
  json_str_(o, "slot", run != nullptr ? run->label : "");
  snprintf(b, sizeof(b), "\"upd_state\":%d,", (int) p.upd_now);
  o += b;
  json_bool_(o, "relay", p.ctrl.cmd);
  json_bool_(o, "commissioned", unit_commissioned());
  json_bool_(o, "manual_stop", p.ctrl.manual_stop());
  json_bool_(o, "latched", p.ctrl.latched());
  json_bool_(o, "store_fault", p.ctrl.store_fault());
  json_bool_(o, "pending_start", p.ctrl.pending_start());
  json_off_in_(o, p.ctrl, now);
  char rcpt[256];
  plogic::current_run_json(p.receipt, p.acct, now, rcpt, sizeof(rcpt));
  o += rcpt;
  plogic::receipt_json(p.receipt, rcpt, sizeof(rcpt));
  o += rcpt;
  char names[64];
  plogic::fault_names(p.ctrl.rec.trip_bits, names, sizeof(names));
  json_str_(o, "trip", p.ctrl.rec.trip_bits ? names : "");
  plogic::fault_names(p.prot.bits, names, sizeof(names));
  json_str_(o, "cutoff", p.prot.bits ? names : "");
  bool eligible = !p.ctrl.cmd && p.ctrl.check_on(Source::USER, now, ctx()) == Reason::OK;
  json_bool_(o, "eligible", eligible);
  json_str_(o, "block", block_reason_text());
  json_str_(o, "next_on", next_on_text());
  json_str_(o, "last", last_request_text());
  bool fresh = p.in.frame_fresh(now);
  json_num_(o, "power_w", fresh ? p.in.w : NAN, "%.1f");
  json_num_(o, "voltage_v", fresh ? p.in.v : NAN, "%.1f");
  json_num_(o, "current_a", fresh ? p.in.i : NAN, "%.3f");
  json_num_(o, "temp_c", p.in.temp_valid && now - p.in.temp_ms <= plogic::TEMP_FRESH_MS ? p.in.t : NAN, "%.1f");
  json_num_(o, "meter_age_s", p.in.frames ? (float) (now - p.in.frame_ms) / 1000.0f : NAN, "%.1f");
  o += "\"diag\":{";
  snprintf(b, sizeof(b), "\"loop_max_ms\":%u,\"heap_min\":%u,", (unsigned) p.diag.loop_max_ms,
           (unsigned) esp_get_minimum_free_heap_size());
  o += b;
  snprintf(b, sizeof(b), "\"prot_gap_max_ms\":%u,\"save_max_ms\":%u,\"alloc_failures\":%u,",
           (unsigned) p.diag.prot_gap_max_ms, (unsigned) p.diag.save_max_ms, (unsigned) alloc_failures_().load());
  o += b;
  static const char *const tn[5] = {"loop", "ssh", "httpd", "alerts", "ping"};
  o += "\"stack_min\":{";
  for (int t = 0; t < 5; t++) {
    if (p.diag.stack_min[t] == UINT32_MAX) {
      snprintf(b, sizeof(b), "%s\"%s\":null", t ? "," : "", tn[t]);
    } else {
      snprintf(b, sizeof(b), "%s\"%s\":%u", t ? "," : "", tn[t], (unsigned) p.diag.stack_min[t]);
    }
    o += b;
  }
  o += "}}}";
  return o;
}
#endif  // PLUG_GLUE_INSIDE
