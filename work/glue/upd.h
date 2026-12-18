// Post-update self-check.
// Part of plug_ext.h (namespace plugext), kept in its own file so the host tests compile the same code.
// Only plug_ext.h includes it, with PLUG_GLUE_INSIDE defined; the copy ESPHome includes at file scope is empty.
#ifdef PLUG_GLUE_INSIDE
// A pass needs a trusted fresh frame streak and a valid fresh temperature (the close readiness), and is
// published only once it is saved; a failed save is tried again on the next tick.
inline void upd_tick_(uint64_t now) {
  auto &p = P();
  const char *why = p.upd_why;
  bool wifi = wifi::global_wifi_component != nullptr && wifi::global_wifi_component->is_connected();
  plogic::Ready r = p.in.ready(now);
  bool unit = unit_commissioned() && !p.ctrl.store_fault();
  plogic::Upd n = plogic::upd_step(p.upd_now, now, r != plogic::Ready::WAIT_METER, r == plogic::Ready::READY, wifi,
                                   api_key_set(), why, unit, plogic::upd_window(p.upd));
  p.upd_why = why;
  if (n == p.upd_now) return;
  plogic::UpdRecord rec = p.upd;
  rec.state = (uint8_t) n;
  rec.check = plogic::upd_check(rec);
  if (!(p.upd_pref.save(&rec) && p.upd_pref.sync())) {
    ESP_LOGE(PX_TAG, "update check record: save failed (tried again)");
    return;
  }
  p.upd = rec;
  p.upd_now = n;
  if (n == plogic::Upd::PASSED) {
    ESP_LOGI(PX_TAG, "update check passed");
  } else if (n == plogic::Upd::FAILED) {
    char buf[96];
    snprintf(buf, sizeof(buf), "Self-check after the update failed: %s", why);
    ESP_LOGE(PX_TAG, "%s", buf);
    alert("update check failed", buf);
  }
}
#endif  // PLUG_GLUE_INSIDE
