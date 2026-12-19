// Close-gate inputs, relay requests, after-decision work and number pairs.
// Part of plug_ext.h (namespace plugext), kept in its own file so the host tests compile the same code.
// Only plug_ext.h includes it, with PLUG_GLUE_INSIDE defined; the copy ESPHome includes at file scope is empty.
#ifdef PLUG_GLUE_INSIDE
inline float minutes_ms(float m) { return (std::isnan(m) || m <= 0.0f) ? 0.0f : m * 60000.0f; }


// The limits as set on the page; plogic::effective() clamps them for every use.
inline plogic::Limits limits() {
  return plogic::Limits{id(power_limit).state, id(current_limit).state, id(temp_limit).state,
                        id(voltage_limit_high).state, id(voltage_limit_low).state};
}

// Live inputs of a decision. The close gate adds the cut-off bits that the latest trusted samples show
// against the current limits (no hold time) and the relay's 240 V switching rating.
inline plogic::Ctx ctx() {
  auto &p = P();
  plogic::Ctx c;
  uint64_t now = now_ms();
  plogic::Limits eff = plogic::effective(limits());
  c.faults = p.prot.bits | plogic::close_faults(p.in, eff);
  c.ready = p.in.ready(now);
  c.volt_ok = plogic::volt_close_ok(p.in, eff, now);
  float mo = id(min_off_time).state;
  c.min_off_ms = (std::isnan(mo) || mo <= 0.0f) ? 0 : (uint32_t) (mo * 1000.0f);
  c.button_lock = id(button_lock).state;
  c.auto_off_ms = (uint32_t) minutes_ms(id(auto_off_after).state);
  c.commissioned = unit_commissioned();
  return c;
}

// After every decision. Each relay edge starts a new run for the run detectors: standby, appliance done and
// load absent begin again, the load step log re-seeds, and a frame from before the edge never counts for the new run. The receipt of the last
// run follows the relay (it only observes; the OFF decision is the last one noted) and gives the previous state of the
// edge: the boot seeds it when the relay was kept on through the upload restart.
inline void after_() {
  auto &p = P();
  const bool was_on = p.receipt.running;
  p.receipt.observe(p.ctrl.cmd, now_ms(), p.acct, p.ctrl.last.src, p.ctrl.last.seq);
  if (p.ctrl.cmd != was_on) {
    p.standby = plogic::Standby{};
    p.done = plogic::DoneDetector{};
    p.labs = plogic::LoadAbsent{};
    hist_ns::step_reseed(true);
  }
  if (p.ctrl.cmd && !was_on) {
    p.on_since = now_ms();
    p.run_min = plogic::RunMin{};
  }
  if (!p.ctrl.cmd && was_on) {  // an OFF cancels a start that another task handed over before it
    int start = 2;
    p.remote.compare_exchange_strong(start, 0);
  }
  if (!p.ctrl.cmd && was_on &&
      p.run_min.end(now_ms(), (uint32_t) minutes_ms(id(expected_load_delay).state),
                    id(expected_load_threshold).state, p.learn)) {
    p.learn_pref.save(&p.learn);
    ESP_LOGI(PX_TAG, "expected load: run minimum %.1f W learned (%u runs)", p.run_min.min_w, (unsigned) p.learn.n);
  }
  publish_relay_();
  log_last_();
  if (p.ctrl.take_wear_alert(p.io)) {
    alert("relay wear", "The relay has made 8000 commanded closes (rated 10000)");
  }
}

// Every relay request comes here with its source. A request from another task (SSH console) is handed to the
// main loop: a stop is always taken and cancels a start still waiting; a start is refused while a stop is
// waiting. The main loop runs it within 100 ms.
inline Decision request(bool on, Source src, plogic::Via via = plogic::Via::LOCAL) {
  auto &p = P();
  if (!on_loop_task_()) {
    if (!on) {
      p.remote.store(1);
      return {true, Reason::OK};
    }
    int idle = 0;
    if (p.remote.compare_exchange_strong(idle, 2)) return {true, Reason::OK};
    return {false, Reason::PENDING};
  }
  snap_();
  p.ctrl.via = via;
  Decision d = p.ctrl.request(on, src, now_ms(), ctx(), p.io);
  p.ctrl.via = plogic::Via::LOCAL;
  after_();
  return d;
}

// Number pairs: a value that would invert the pair is refused before it is shown or saved. The pair numbers
// are not optimistic and save their own value (pair_set); a settings import checks the final values itself.
inline bool check_pair(number::Number *self, float x, bool self_is_low, number::Number *other) {
  if (P().pair_import) return true;  // the import checked the pairs on its final values
  float low = self_is_low ? x : other->state;
  float high = self_is_low ? other->state : x;
  if (plogic::pair_ok(low, high)) return true;
  char a[ENTITY_NAME_BUF_SIZE], b[ENTITY_NAME_BUF_SIZE];
  self->write_name_to(a, sizeof(a));
  other->write_name_to(b, sizeof(b));
  ESP_LOGW(PX_TAG, "%s %.1f refused: must stay %s %s (%.1f)", a, x, self_is_low ? "below" : "above", b, other->state);
  return false;
}
#endif  // PLUG_GLUE_INSIDE
