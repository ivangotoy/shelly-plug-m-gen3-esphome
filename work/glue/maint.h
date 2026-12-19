// Maintenance: applying provisioned values, the update admission and the enrollment window.
// Part of plug_ext.h (namespace plugext), kept in its own file so the host tests compile the same code.
// Only plug_ext.h includes it, with PLUG_GLUE_INSIDE defined; the copy ESPHome includes at file scope is empty.
#ifdef PLUG_GLUE_INSIDE
// Maintenance (provisioning, settings import, calibration, unit key changes) needs the relay off with no start
// pending and no storage fault (a protective change still in RAM only, e.g. a trip, would be lost by the
// restart; the retry saves it, then maintenance is open again).
inline const char *maint_block_() {
  const auto &c = P().ctrl;
  if (c.store_fault()) return "storage fault";
  if (c.cmd) return "the relay is on";
  if (c.pending_start()) return "a start is pending";
  return nullptr;
}
// Uploads: the relay may stay on (it is held on through the restart, glue/io.h); no storage fault
// (as maint_block_) and no start pending.
inline const char *upload_block_() {
  if (P().ctrl.store_fault()) return "storage fault";
  if (P().ctrl.pending_start()) return "a start is pending";
  return nullptr;
}
// Voluntary restarts (the Restart button, also pressed by the 3-6 s button release, and SSH "restart"): refused on a
// storage fault (as maint_block_: the protective change still in RAM only would be lost); the relay may be on (a
// software restart brings it back, if the restart rule allows). Returns the refusal; else restarts, or with now false
// only answers that a restart may go ahead (the SSH console answers first, then asks again with now true).
inline const char *request_restart(bool now = true) {
  if (P().ctrl.store_fault()) {
    ESP_LOGW(PX_TAG, "restart refused: storage fault");
    return "storage fault";
  }
  if (now) App.safe_reboot();
  return nullptr;
}

// "apply_unit" (API action): restart so the provisioned values act. Only with a value provisioned in this boot, the
// unit key, no failed staging write or boot cleanup in this boot and under maintenance; otherwise nothing happens (no
// restart that could look like a completed provisioning).
// apply_unit answers first (API action response), then restarts 1 s later if maintenance still holds.
inline uint64_t &apply_reboot_at_() {
  static uint64_t t = 0;
  return t;
}
// The time of the next try to save the update check record of RAM (upd_restore_try_): after a planned restart was
// cancelled with neither the plan nor the old record saved (apply_unit_tick_), or after the boot's save of the record
// failed (boot() in plug_ext.h); 0 when none is pending.
inline uint64_t &upd_restore_at_() {
  static uint64_t t = 0;
  return t;
}
inline bool apply_unit() {
  prov_err_() = "";
  if (U().stage_bad) {
    ESP_LOGW(PX_TAG, "apply_unit refused: incomplete staging, restart before provisioning");
    prov_err_() = "incomplete staging, restart before provisioning";
    return false;
  }
  if (!U().pending) {
    ESP_LOGW(PX_TAG, "apply_unit refused: nothing provisioned in this boot");
    prov_err_() = "nothing provisioned in this boot";
    return false;
  }
  const char *why = api_key_set() ? maint_block_() : "no unit key";
  if (why != nullptr) {
    ESP_LOGW(PX_TAG, "apply_unit refused: %s", why);
    prov_err_() = why;
    return false;
  }
  if (upd_restore_at_() != 0) {  // checked before the commit: no credentials applied without their restart
    why = "update check record not saved yet, retry later";
    ESP_LOGW(PX_TAG, "apply_unit refused: %s", why);
    prov_err_() = why;
    return false;
  }
  bool unconfirmed = false;
  if (!prov_commit_staged_(&unconfirmed)) {  // The staged values into place as one set (glue/creds.h)
    // No restart either way; the selector written but not read back may already name the new set.
    why = unconfirmed ? "credential change unconfirmed, verify before retry" : "staged values not committed";
    ESP_LOGE(PX_TAG, "apply_unit refused: %s", why);
    prov_err_() = why;
    return false;
  }
  ESP_LOGI(PX_TAG, "apply_unit: restarting in 1 s");
  apply_reboot_at_() = now_ms() + 1000;
  return true;
}
// The record in RAM (the old record put back, or the boot's; it never holds a plan that was not saved): saved and
// synced, else tried again in SAVE_RETRY_MS.
inline void upd_restore_try_(uint64_t now) {
  auto &p = P();
  if (p.upd_pref.save(&p.upd) && p.upd_pref.sync()) {
    if (upd_restore_at_() != 0) ESP_LOGW(PX_TAG, "update check record: saved after retry");
    upd_restore_at_() = 0;
  } else {
    upd_restore_at_() = now + plogic::SAVE_RETRY_MS;
    ESP_LOGE(PX_TAG, "update check record: save failed, retried in 10 s and before a restart");
  }
}
inline void apply_unit_tick_() {
  if (upd_restore_at_() != 0 && now_ms() >= upd_restore_at_()) upd_restore_try_(now_ms());
  uint64_t &t = apply_reboot_at_();
  if (t == 0 || now_ms() < t) return;
  t = 0;
  const char *why = maint_block_();
  if (why != nullptr) {
    ESP_LOGW(PX_TAG, "apply_unit: restart cancelled: %s", why);
    return;
  }
  // The restart is marked planned only now, right before it, so a refused apply or a cancelled restart never
  // leaves the mark for a later unplanned boot. Not saved: the old record is put back and the restart is cancelled.
  // A failed write stays queued in ESPHome's preferences and a later sync writes it (as apply_schedule in plug_ext.h
  // and DevIo::save in glue/io.h), and a sync that answers false may still have written the plan (the write landed
  // and the commit failed): after a failed put-back the plan can be in flash or still queued, and a later unplanned
  // boot would count as planned and keep the used check time. So the put-back stays pending and is tried again from
  // this tick every SAVE_RETRY_MS (as the relay record's retry) until saved and synced; meanwhile apply_unit is
  // refused, so no new plan is made. A restart meanwhile tries it once more first (shutdown() in plug_ext.h, before
  // the final sync).
  auto &p = P();
  plogic::UpdRecord plan = p.upd;
  if (plogic::upd_plan(plan, now_ms())) {
    if (!(p.upd_pref.save(&plan) && p.upd_pref.sync())) {
      upd_restore_try_(now_ms());
      ESP_LOGE(PX_TAG, "apply_unit: credentials applied, restart cancelled: update check record not saved");
      return;
    }
    p.upd = plan;
  }
  App.safe_reboot();
}

// "repair_credentials" (API action, by hand): the recovery when the credential reader has a note (a selector that is
// not valid, a selected bank that is not readable, a legacy key that cannot be read), which refuses every apply. The
// same guards as apply_unit (the unit key, maintenance, no failed staging write or boot cleanup in this boot); then
// the stored credentials are rewritten from the set the reader verifies now (glue/creds.h cred_repair_). No restart:
// the set in use does not change. With no note it answers "nothing to repair" and writes nothing.
inline bool repair_credentials() {
  prov_err_() = "";
  const char *why = U().stage_bad ? "incomplete staging, restart before provisioning"
                    : api_key_set()  ? maint_block_()
                                     : "no unit key";
  if (why == nullptr) {
    bool unconfirmed = false, nothing = false;
    if (cred_repair_(&unconfirmed, &nothing)) return true;
    why = nothing       ? "nothing to repair"
          : unconfirmed ? "credential change unconfirmed, verify before retry"
                        : "credentials not repaired";
  }
  ESP_LOGW(PX_TAG, "repair_credentials: %s", why);
  prov_err_() = why;
  return false;
}

// Update admission, asked by the OTA gate (components/ota_key_required) on every loop before the native
// upload may take a client; the gate itself requires the unit key in every boot mode. Safe mode: the key alone (the
// relay pin is driven off when safe mode starts). Normal mode: the key, no storage fault and no start pending; the
// relay may be on.
inline const char *ota_block_() {
  auto &p = P();
  if (p.safe_mode) return nullptr;
  if (!p.booted) return "starting";
  if (!api_key_set()) return "no unit key";
  return upload_block_();
}
inline bool ota_admit() {
  static const char *last = "";
  const char *why = ota_block_();
  const char *now = why != nullptr ? why : "";
  if (strcmp(now, last) != 0) {
    if (why != nullptr) {
      ESP_LOGI(PX_TAG, "uploads closed: %s", why);
    } else {
      ESP_LOGW(PX_TAG, "uploads open");
    }
    last = now;
  }
  return why == nullptr;
}

// Upload start, from the native upload after the gate admitted it: the same check once more right
// before the first byte is written. A refusal here can only restart (the upload has already taken the loop). The
// upload blocks the main loop: while it runs, no cut-off is evaluated, also with the relay on.
inline void ota_begin() {
  auto &p = P();
  const char *why = ota_block_();
  if (why != nullptr) {
    ESP_LOGE(PX_TAG, "update refused at start: %s; restarting", why);
    App.reboot();
    return;
  }
  p.ota_active = true;
  if (!p.booted) return;  // safe mode: the LED outputs are not set up
  id(led_red).set_level(0.0f);
  id(led_green).set_level(0.5f);
  id(led_blue).set_level(0.5f);
  ESP_LOGW(PX_TAG, "update started: relay %s", p.ctrl.cmd ? "on" : "off");
}
inline void ota_end(bool ok) {
  auto &p = P();
  p.ota_active = false;
  p.led_have = false;  // the renderer sets the LED again
  if (!ok) ESP_LOGW(PX_TAG, "update failed or aborted");
  // A committed transfer runs the check at the next boot, also for the same build (a retry never keeps an
  // older pass). Safe mode has no record loaded: the new image starts its check from its own boot.
  if (ok && p.booted) {
    plogic::upd_transfer(p.upd);
    if (!(p.upd_pref.save(&p.upd) && p.upd_pref.sync())) ESP_LOGE(PX_TAG, "update check record: save failed");
    // ESPHome restarts right after this (safe_reboot, no loop in between): a relay that is on is held on through it.
    if (pin_hold_for_restart(p.ctrl.cmd)) ESP_LOGW(PX_TAG, "relay held on through the restart");
  }
}

// Safe mode never runs unit_boot (on_boot comes after safe mode's return in setup()), so the fallback access point
// would keep the fleet password of the YAML, and anyone with that password could change the stored network through
// the portal. The unit's own access point password (saved by set_ap_password) is applied here instead; the access
// point of a unit with stored Wi-Fi starts only later, after its connection fails.
inline void safe_mode_unit_ap_() {
  char pass[64];
  bool have = cred_value_(plogic::Cred::AP_PASS, pass, sizeof(pass));  // the same reader as unit_boot (glue/creds.h)
  auto *w = wifi::global_wifi_component;
  if (have && w != nullptr) {
    wifi::WiFiAP ap = w->get_ap();
    ap.set_password(pass);
    w->set_ap(ap);
  }
  memset(pass, 0, sizeof(pass));
  ESP_LOGW(PX_TAG, "safe mode: access point password %s", have ? "of the unit" : "fleet default (none provisioned)");
}

// Safe mode: the relay output component is not set up, so the pin is driven off directly. No
// later pin write comes in safe mode: a hold release that failed is tried once more here.
inline void safe_mode_entered() {
  P().safe_mode = true;
  pin_direct_ = true;
  pin_write(false);
  if (pin_held_) pin_write(false);
  safe_mode_unit_ap_();
  if (pin_held_) {
    ESP_LOGE(PX_TAG, "safe mode: hold release failed, relay level unknown");
  } else {
    ESP_LOGW(PX_TAG, "safe mode: relay commanded off; uploads only with the unit key");
  }
}

// Enrollment: a unit without its key keeps the native API closed. A short button press while the
// relay is off opens it for 5 minutes for the first key; the key, a restart or the expiry close it.
constexpr uint64_t ENROLL_MS = 300000;
inline bool enroll_open() { return P().enroll_until != 0 && now_ms() < P().enroll_until; }
inline void enroll_start() {
  P().enroll_until = now_ms() + ENROLL_MS;
  ESP_LOGW(PX_TAG, "enrollment open for 5 min: the API accepts the first unit key");
}
inline bool api_admit() {
  if (api_key_set()) {
    P().enroll_until = 0;
    return true;
  }
  return enroll_open();
}

// ESPHome's own key action (set or clear the unit key over a keyed session) has no hook. The plug watches the
// active key once a second: a change is kept only under maintenance (relay off, nothing pending, no storage fault)
// or as the first key of a unit without one (its API is open only in the enrollment window); any other change is
// undone at once (the earlier key saved and made active again, all sessions dropped) and alerted.
inline void key_guard_tick_() {
  auto *a = api::global_api_server;
  if (a == nullptr) return;
  static noise::psk_t approved{};
  static bool have = false, init = false;
  // ESPHome activates a saved key 100 ms later (api_server.cpp update_noise_psk_): while a restore is pending the
  // foreign key is still active and must not be written back again. At most 3 restores per foreign key.
  static bool pending = false;
  static uint64_t pending_since = 0;
  static uint8_t tries = 0;
  noise::psk_t cur{};
  bool has = a->get_noise_ctx().has_psk();
  if (has) a->get_noise_ctx().load_psk(cur);
  bool same = has == have && (!has || cur == approved);
  if (!init) {
    approved = cur;
    have = has;
    init = true;
  } else if (same) {
    pending = false;
    tries = 0;
  } else if (pending && now_ms() - pending_since < 2000) {
    // the restore is not active yet
  } else if (!have || maint_block_() == nullptr) {
    approved = cur;
    have = has;
    pending = false;
    tries = 0;
    ESP_LOGW(PX_TAG, "unit key %s", has ? "set" : "cleared");
  } else if (tries < 3) {
    tries++;
    bool back = a->save_noise_psk(approved, true);
    pending = back;
    pending_since = now_ms();
    ESP_LOGE(PX_TAG, "unit key change outside maintenance: %s", back ? "undone" : "COULD NOT BE UNDONE");
    if (tries == 1 || !back) {
      alert("unit key change refused", back ? "The unit key was changed or cleared with the relay on or a start "
                                              "pending: the earlier key is active again"
                                            : "The unit key was changed or cleared with the relay on or a start "
                                              "pending, and the earlier key could not be saved again");
    }
  } else if (tries == 3) {
    tries++;
    pending = false;
    ESP_LOGE(PX_TAG, "unit key change outside maintenance could not be undone");
    alert("unit key change refused", "The unit key was changed with the relay on or a start pending, and the "
                                     "earlier key did not become active again after 3 tries");
  }
  cur.fill(0);
}
#endif  // PLUG_GLUE_INSIDE
