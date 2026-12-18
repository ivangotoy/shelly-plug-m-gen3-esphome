// Unit credentials in NVS: the staged values of the provisioning actions, their apply into a credential bank, and the
// one reader of the set (normal boot and the safe-mode access point).
// Part of plug_ext.h (namespace plugext), kept in its own file so the host tests compile the same code.
// Only plug_ext.h includes it, with PLUG_GLUE_INSIDE defined; the copy ESPHome includes at file scope is empty.
#ifdef PLUG_GLUE_INSIDE
// Typed provisioning (API actions, no generic setter). A setter only stages its value (key "s_<name>", first
// character 'v' + value, or 'x' = remove); "apply_unit" moves the staged values into place and restarts. A restart
// without apply drops the staged values, so the unit never boots with a partial set. PROV_KEYS is in the order of
// plogic::Cred; these names are also the legacy keys: the per-key values of earlier images.
static const char *const PROV_KEYS[] = {"web_user", "web_pass", "ssh_user", "ssh_pass", "ssh_keys", "ssh_hk",
                                        "ap_pass",  "gotify"};
static_assert(sizeof(PROV_KEYS) / sizeof(PROV_KEYS[0]) == plogic::CRED_COUNT, "one PROV_KEYS entry per Cred");
// The set lives in one of two banks (blobs) named by the selector (plogic::CredSel); see plogic::cred_bank_parse.
static const char *const CRED_BANK_KEYS[2] = {"cred_a", "cred_b"};
static const char *const CRED_SEL_KEY = "cred_sel";
enum class CredSrc : uint8_t { LEGACY, BANK_A, BANK_B };
inline const char *cred_src_text(CredSrc s) {
  return s == CredSrc::BANK_A ? "bank A" : s == CredSrc::BANK_B ? "bank B" : "legacy keys";
}

// One bank into buf (plogic::CRED_BANK_MAX bytes); false when it is missing, unreadable or not valid.
inline bool cred_read_bank_(nvs_handle_t h, int bank, uint8_t *buf, plogic::CredView &v, uint32_t &gen) {
  size_t n = 0;
  if (nvs_get_blob(h, CRED_BANK_KEYS[bank], nullptr, &n) != ESP_OK || n > plogic::CRED_BANK_MAX) return false;
  size_t got = n;
  return nvs_get_blob(h, CRED_BANK_KEYS[bank], buf, &got) == ESP_OK && got == n && plogic::cred_bank_parse(buf, n, v, gen);
}
// The legacy keys as a bank in buf (generation 0): a key that is missing, empty, unreadable or too long is not set,
// as earlier images read them.
inline void cred_read_legacy_(nvs_handle_t h, uint8_t *buf, plogic::CredView &v) {
  plogic::cred_bank_begin(buf, 0);
  size_t at = plogic::CRED_BANK_HDR;
  for (size_t k = 0; k < plogic::CRED_COUNT; k++) {
    size_t n = 0;
    bool ok = nvs_get_str(h, PROV_KEYS[k], nullptr, &n) == ESP_OK && n > 1 && n - 1 <= plogic::CRED_MAX[k];
    if (ok) {
      // The string with its terminator lands after the length; the terminator is overwritten by the next length.
      size_t got = n;
      ok = nvs_get_str(h, PROV_KEYS[k], reinterpret_cast<char *>(buf + at + 2), &got) == ESP_OK && got == n &&
           strlen(reinterpret_cast<char *>(buf + at + 2)) == n - 1;
    }
    plogic::put_u16_(buf + at, ok ? (uint16_t) (n - 1) : plogic::CRED_ABSENT);
    at += 2 + (ok ? n - 1 : 0);
  }
  plogic::cred_bank_finish(buf, at);
  uint32_t gen = 0;
  plogic::cred_bank_parse(buf, at, v, gen);
}
// The one reader of the set (unit_boot, safe mode, apply): the bank the selector names. A selector that is not valid
// (check or version) takes the valid bank of the higher generation; a selected bank that is not readable or not the
// selector's generation takes the other bank when it is valid; with no valid bank the legacy keys. Writes nothing.
// note: what was wrong ("" when nothing). buf: plogic::CRED_BANK_MAX + 1 bytes, the view points into it.
inline CredSrc cred_load_(nvs_handle_t h, uint8_t *buf, plogic::CredView &v, uint32_t &gen, const char *&note) {
  note = "";
  gen = 0;
  plogic::CredSel sel{};
  size_t n = sizeof(sel);
  esp_err_t rc = nvs_get_blob(h, CRED_SEL_KEY, &sel, &n);
  if (rc != ESP_ERR_NVS_NOT_FOUND) {
    uint32_t g = 0;
    if (rc == ESP_OK && n == sizeof(sel) && plogic::cred_sel_ok(sel)) {
      if (cred_read_bank_(h, sel.bank, buf, v, g) && g == sel.gen) {
        gen = g;
        return sel.bank ? CredSrc::BANK_B : CredSrc::BANK_A;
      }
      note = "selected credential bank not readable";
      if (cred_read_bank_(h, 1 - sel.bank, buf, v, g)) {
        gen = g;
        return sel.bank ? CredSrc::BANK_A : CredSrc::BANK_B;
      }
    } else {
      note = "credential selector not valid";
      uint32_t ga = 0, gb = 0;
      bool a = cred_read_bank_(h, 0, buf, v, ga);
      bool b = cred_read_bank_(h, 1, buf, v, gb);
      int pick = a && (!b || ga > gb) ? 0 : b ? 1 : -1;
      if (pick >= 0 && cred_read_bank_(h, pick, buf, v, g)) {
        gen = g;
        return pick ? CredSrc::BANK_B : CredSrc::BANK_A;
      }
    }
  }
  cred_read_legacy_(h, buf, v);
  return CredSrc::LEGACY;
}
// One credential through the reader (safe mode: the access point password).
inline bool cred_value_(plogic::Cred c, char *out, size_t cap) {
  out[0] = '\0';
  std::unique_ptr<uint8_t[]> buf(new (std::nothrow) uint8_t[plogic::CRED_BANK_MAX + 1]);
  nvs_handle_t h;
  if (!buf || nvs_open(UNIT_NS, NVS_READONLY, &h) != ESP_OK) return false;
  plogic::CredView v;
  uint32_t gen;
  const char *note;
  CredSrc src = cred_load_(h, buf.get(), v, gen, note);
  nvs_close(h);
  bool ok = v.get(c, out, cap);
  memset(buf.get(), 0, plogic::CRED_BANK_MAX + 1);
  if (note[0]) ESP_LOGW(PX_TAG, "credentials: %s, %s used", note, cred_src_text(src));
  return ok;
}

// apply_unit: the staged values merged into the set in use and written as a whole into the other bank, read back,
// then the selector switched (the point where the new set takes effect); the old bank and the legacy keys stay as
// they are. Every staged value is read and checked first (only "not found" means not staged): a read error, an
// invalid value, too little NVS room (the bank, the selector and NVS_FREE_RESERVE free entries), or a failed write or
// read-back writes no selector and answers false: the set in use does not change (the staged values stay for another
// apply; the next boot drops them). One buffer for both the set in use and the new one, cleared before it is freed.
inline bool prov_commit_staged_() {
  constexpr size_t B = plogic::CRED_BANK_MAX + 1;  // + 1: the terminator of the last staged string
  nvs_handle_t h;
  if (nvs_open(UNIT_NS, NVS_READWRITE, &h) != ESP_OK) return false;
  std::unique_ptr<uint8_t[]> mem(new (std::nothrow) uint8_t[2 * B]);
  if (!mem) {
    nvs_close(h);
    ESP_LOGW(PX_TAG, "apply_unit: no memory for the credential set");
    return false;
  }
  uint8_t *cur = mem.get(), *out = cur + B;
  plogic::CredView v;
  uint32_t gen = 0;
  const char *note = "";
  CredSrc src = cred_load_(h, cur, v, gen, note);
  plogic::cred_bank_begin(out, gen + 1);
  size_t at = plogic::CRED_BANK_HDR;
  bool ok = true, staged = false;
  for (size_t i = 0; ok && i < plogic::CRED_COUNT; ++i) {
    char sk[16];
    snprintf(sk, sizeof(sk), "s_%s", PROV_KEYS[i]);
    size_t n = 0;
    esp_err_t rc = nvs_get_str(h, sk, nullptr, &n);
    if (rc == ESP_ERR_NVS_NOT_FOUND) {
      bool has = v.p[i] != nullptr;
      plogic::put_u16_(out + at, has ? v.n[i] : plogic::CRED_ABSENT);
      if (has) memcpy(out + at + 2, v.p[i], v.n[i]);
      at += 2 + (has ? v.n[i] : 0);
      continue;
    }
    if (rc != ESP_OK || n < 2 || n > plogic::CRED_MAX[i] + 2) {
      ok = false;
      break;
    }
    // The staged string lands one byte after the length field start: its marker on the length's second byte, its
    // value where the value goes, its terminator on the next length field (or the spare byte at the end).
    char *s = reinterpret_cast<char *>(out + at + 1);
    size_t got = n;
    if (nvs_get_str(h, sk, s, &got) != ESP_OK || got != n ||
        !((s[0] == 'x' && n == 2) ||
          (s[0] == 'v' && n > 2 && plogic::cred_check(static_cast<plogic::Cred>(i), s + 1, n - 2) == nullptr))) {
      ok = false;
      break;
    }
    staged = true;
    bool set = s[0] == 'v';
    plogic::put_u16_(out + at, set ? (uint16_t) (n - 2) : plogic::CRED_ABSENT);
    at += 2 + (set ? n - 2 : 0);
  }
  int target = src == CredSrc::BANK_A ? 1 : 0;
  if (ok && staged) {
    plogic::cred_bank_finish(out, at);
    plogic::CredSel sel = plogic::cred_sel_make((uint8_t) target, gen + 1);
    nvs_stats_t st;
    uint32_t need = 0, avail = 0;
    if (nvs_get_stats(nullptr, &st) != ESP_OK) {
      ok = false;
    } else {
      need = plogic::nvs_blob_entries((uint32_t) at, (uint32_t) st.total_entries) +
             plogic::nvs_blob_entries(sizeof(sel), (uint32_t) st.total_entries) + plogic::NVS_FREE_RESERVE;
      avail = (uint32_t) st.available_entries;
      ok = avail >= need;
    }
    if (!ok) {
      ESP_LOGW(PX_TAG, "apply_unit: not applied: %u free NVS entries, %u needed for the credentials", (unsigned) avail,
               (unsigned) need);
    } else {
      size_t back = at;
      ok = nvs_set_blob(h, CRED_BANK_KEYS[target], out, at) == ESP_OK && nvs_commit(h) == ESP_OK &&
           nvs_get_blob(h, CRED_BANK_KEYS[target], cur, &back) == ESP_OK && back == at && memcmp(cur, out, at) == 0;
      if (ok) {
        plogic::CredSel chk{};
        size_t sn = sizeof(chk);
        ok = nvs_set_blob(h, CRED_SEL_KEY, &sel, sizeof(sel)) == ESP_OK && nvs_commit(h) == ESP_OK &&
             nvs_get_blob(h, CRED_SEL_KEY, &chk, &sn) == ESP_OK && sn == sizeof(chk) &&
             memcmp(&chk, &sel, sizeof(sel)) == 0;
      }
      if (!ok) ESP_LOGW(PX_TAG, "apply_unit: not applied: credential bank write failed");
    }
  }
  memset(mem.get(), 0, 2 * B);
  if (ok) {
    // Cleanup only: the set already took effect; a staged key left over is dropped at the next boot.
    for (const char *key : PROV_KEYS) {
      char sk[16];
      snprintf(sk, sizeof(sk), "s_%s", key);
      nvs_erase_key(h, sk);
    }
    nvs_commit(h);
    if (staged) ESP_LOGI(PX_TAG, "credentials applied to %s", target ? "bank B" : "bank A");
  }
  nvs_close(h);
  return ok;
}
#endif  // PLUG_GLUE_INSIDE
