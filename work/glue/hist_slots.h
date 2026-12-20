// History slots: names, guarded writes and the one-time conversion of the previous format.
// Part of plug_ext.h (namespace plugext), kept in its own file so the host tests compile the same code.
// Only plug_ext.h includes it, with PLUG_GLUE_INSIDE defined; the copy ESPHome includes at file scope is empty.
#ifdef PLUG_GLUE_INSIDE
inline void slot_name_(char kind, uint32_t slot, char *b) { snprintf(b, 8, "%c%02u", kind, (unsigned) slot); }

inline bool write_slot_(char kind, uint32_t n, const plogic::Bucket &bk, bool recount = true) {
  auto &h = hist();
  if (!h.nvs_ok || bk.key == 0) return false;
  // The conversion (recount false) leaves a sealed slot of the same or a newer bucket intact: a run repeated after an
  // incomplete one must not overwrite what the live history wrote since. A read error other than not found: not
  // written, so the conversion stays incomplete and is tried again at the next boot.
  if (!recount) {
    char prior[8];
    slot_name_(kind, bk.key % n, prior);
    plogic::SlotRec r{};
    size_t len = sizeof(r);
    auto rc = nvs_get_blob(h.nvs, prior, &r, &len);
    if (rc != ESP_OK && rc != ESP_ERR_NVS_NOT_FOUND) return false;
    if (rc == ESP_OK && len == sizeof(r) && plogic::slot_ok(r, bk.key % n, n) && r.b.key >= bk.key)
      return true;
  }
  // The control records keep their room. The whole slot (header, index and data entry) must fit above the
  // reserve; with the free count not known, the slot is not written. Counted now: other writers (credentials,
  // preferences) may have used entries since the last count. recount false (the conversion at setup, counted just
  // before it): the count lowered by each slot written is used, no NVS scan per slot.
  if (recount) nvs_tick_();
  if (!P().nvs_known || P().nvs_free < plogic::NVS_FREE_RESERVE + plogic::SLOT_ENTRIES) {
    h.write_fail++;
    ESP_LOGW(PX_TAG, "history: slot not written, NVS free entries %s %u", P().nvs_known ? "only" : "unknown",
             (unsigned) P().nvs_free);
    return false;
  }
  char name[8];
  slot_name_(kind, bk.key % n, name);
  plogic::SlotRec r = plogic::seal(bk);
  bool ok = nvs_set_blob(h.nvs, name, &r, sizeof(r)) == ESP_OK && nvs_commit(h.nvs) == ESP_OK;
  if (!ok) {
    h.write_fail++;
    ESP_LOGW(PX_TAG, "history: slot %s not written", name);
    // A failed write may have used entries. Without a count before the next slot (recount false), the count is not
    // known any more: no further slot is written on it.
    if (!recount) P().nvs_known = false;
  } else {
    P().nvs_free -= plogic::SLOT_ENTRIES;  // until the next count
  }
  return ok;
}

inline void convert_v1_() {
  auto &h = hist();
  uint8_t done = 0;
  // Only when the marker is not found: a read error is not taken as "not converted".
  if (!h.nvs_ok || nvs_get_u8(h.nvs, "conv", &done) != ESP_ERR_NVS_NOT_FOUND) return;
  if (!P().nvs_known) return;  // tried again at the next boot; known: counted just before (setup), not again per slot
  auto pref = global_preferences->make_preference<HistData>(fnv1_hash("plug_history"), true);
  static HistData old;
  int nh = 0, nd = 0, want = 0;
  if (pref.load(&old) && old.version == HIST_VERSION) {
    for (const auto &b : old.hours) {
      if (b.t == 0) continue;
      want++;
      uint32_t f = (b.kwh == 0.0f && b.eur == 0.0f) ? plogic::B_MISSING : plogic::B_PARTIAL;
      nh += write_slot_('h', 48, plogic::Bucket{b.t / 3600, b.kwh, b.eur, f}, false) ? 1 : 0;
    }
    for (const auto &b : old.days) {
      if (b.t == 0) continue;
      want++;
      ESPTime lt = ESPTime::from_epoch_local((time_t) b.t + 43200);  // noon of that local day
      uint32_t f = (b.kwh == 0.0f && b.eur == 0.0f) ? plogic::B_MISSING : plogic::B_PARTIAL;
      nd += write_slot_('d', 62, plogic::Bucket{day_key_(lt), b.kwh, b.eur, f}, false) ? 1 : 0;
    }
  }
  // The marker only after every slot is written; otherwise the conversion runs again at the next boot (the
  // conversion leaves equal or newer sealed slots intact).
  if (nh + nd != want) {
    ESP_LOGW(PX_TAG, "history: conversion incomplete (%d of %d slots), tried again at the next boot", nh + nd, want);
    return;
  }
  if (!(nvs_set_u8(h.nvs, "conv", 1) == ESP_OK && nvs_commit(h.nvs) == ESP_OK)) {
    ESP_LOGW(PX_TAG, "history: conversion marker not saved, tried again at the next boot");
    return;
  }
  ESP_LOGI(PX_TAG, "history: previous format converted (%d hours, %d days)", nh, nd);
}
#endif  // PLUG_GLUE_INSIDE
