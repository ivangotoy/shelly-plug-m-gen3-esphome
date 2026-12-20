// Credential banks (work/glue/creds.h with plug_logic.h): apply_unit's write of the staged credentials and the one
// reader used by unit_boot and the safe-mode access point, against a simulated NVS that keeps every write at once
// (like ESP-IDF's NVS) and can lose power before any write, commit, selector update or cleanup step. After every cut
// both readers must see the whole old set or the whole new one, deletes included. Also: a bad selector, an unreadable
// selected bank, an apply refused after a degraded read (unreadable selected bank, bad or unreadable selector, a
// legacy key whose length or value cannot be read), a full namespace, a boot from the legacy keys only (no write), the
// upgrade from legacy keys, the legacy keys left as they were (what an older image in the other slot reads), a failed bank write or bank read-back (not applied, the selector unchanged) and a selector written but not read back
// (unconfirmed, the next boot reads the new set) or reported failed (unconfirmed). The credential repair (cred_repair_)
// from a bad selector, an unreadable selected bank and an unreadable legacy key, cut before every step: the old state
// or the repaired one, an apply then succeeds; nothing written when nothing is wrong or when the selected bank
// reads valid again in the repair's own scan, a selected bank of another generation repaired. Its safety: the bank in use stays
// byte for byte, a failed bank read-back writes no selector (not unconfirmed), a selector not read back is
// unconfirmed, too little room writes nothing, the new generation is above the selector's and every valid bank's
// (also from the legacy keys), and from the legacy keys beside a valid bank A it writes bank B. Built and run by
// tests/run.sh.
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <new>
#include <string>
#include <vector>

#include "plug_logic.h"

namespace plugext {
// Every log format string, one per line (what an apply reported).
std::string logged;
template<class... A> void log_sink_(const char *, const char *fmt, A &&...) { logged += std::string(fmt) + "\n"; }
static const char *const PX_TAG = "t";
#define ESP_LOGI(...) log_sink_(__VA_ARGS__)
#define ESP_LOGW(...) log_sink_(__VA_ARGS__)
#define ESP_LOGE(...) log_sink_(__VA_ARGS__)
using nvs_handle_t = int;
using esp_err_t = int;
enum {
  ESP_OK = 0,
  ESP_FAIL = -1,
  ESP_ERR_NVS_NOT_FOUND = 0x1102,
  ESP_ERR_NVS_TYPE_MISMATCH = 0x1103,
  ESP_ERR_NVS_INVALID_LENGTH = 0x110c,
  NVS_READONLY = 0,
  NVS_READWRITE = 1
};
struct nvs_stats_t {
  size_t used_entries, free_entries, available_entries, total_entries, namespace_count;
};
static const char *const UNIT_NS = "plugunit";

// Simulated NVS of the unit namespace. step() counts every mutating call (set, erase, commit); cut_at = n loses
// power at the n-th one (it does not happen). fail_len: the length read of that key fails (not "not found").
// fail_set: the write of that key fails (nothing written). fail_back: after the write of that key succeeds, every read
// of its value fails (a read-back that cannot confirm the write).
struct PowerCut {};
struct Item {
  bool blob;
  std::string data;  // strings without their terminator
  bool operator==(const Item &o) const { return blob == o.blob && data == o.data; }
};
std::map<std::string, Item> nvs;
int ops = 0, cut_at = -1, writes = 0;
size_t avail = 1000, total = 1386;
std::string fail_len, fail_set, fail_back, back_bad;
void step() {
  if (cut_at >= 0 && ops == cut_at) throw PowerCut{};
  ops++;
}
int nvs_open(const char *ns, int, nvs_handle_t *h) {
  *h = 1;
  return std::string(ns) == UNIT_NS ? ESP_OK : ESP_FAIL;
}
void nvs_close(nvs_handle_t) {}
int nvs_commit(nvs_handle_t) {
  step();
  return ESP_OK;
}
int nvs_set_str(nvs_handle_t, const char *k, const char *v) {
  step();
  writes++;
  nvs[k] = Item{false, v};
  return ESP_OK;
}
int nvs_set_blob(nvs_handle_t, const char *k, const void *v, size_t n) {
  step();
  if (fail_set == k) return ESP_FAIL;
  writes++;
  nvs[k] = Item{true, std::string(static_cast<const char *>(v), n)};
  if (fail_back == k) back_bad = k;
  return ESP_OK;
}
int nvs_erase_key(nvs_handle_t, const char *k) {
  step();
  writes++;
  return nvs.erase(k) ? ESP_OK : ESP_ERR_NVS_NOT_FOUND;
}
std::string fail_once;
int b_errors = 0;  // the next b_errors length reads of cred_b fail
int get_(const char *k, bool blob, void *out, size_t *n) {
  auto it = nvs.find(k);
  if (it == nvs.end()) return ESP_ERR_NVS_NOT_FOUND;
  if (it->second.blob != blob) return ESP_ERR_NVS_TYPE_MISMATCH;
  if (out == nullptr && b_errors > 0 && !strcmp(k, "cred_b")) {
    --b_errors;
    return ESP_FAIL;
  }
  if (out == nullptr && fail_once == k) {
    fail_once.clear();
    return ESP_FAIL;
  }
  if (out == nullptr && fail_len == k) return ESP_FAIL;
  if (out != nullptr && back_bad == k) return ESP_FAIL;
  size_t need = it->second.data.size() + (blob ? 0 : 1);
  if (out != nullptr) {
    if (*n < need) return ESP_ERR_NVS_INVALID_LENGTH;
    memcpy(out, it->second.data.c_str(), need);
  }
  *n = need;
  return ESP_OK;
}
int nvs_get_str(nvs_handle_t, const char *k, char *out, size_t *n) { return get_(k, false, out, n); }
int nvs_get_blob(nvs_handle_t, const char *k, void *out, size_t *n) { return get_(k, true, out, n); }
int nvs_get_stats(const char *, nvs_stats_t *st) {
  *st = nvs_stats_t{total - avail, avail, avail, total, 3};
  return ESP_OK;
}
#define PLUG_GLUE_INSIDE
#include "glue/creds.h"
}  // namespace plugext
using namespace plugext;
using plogic::Cred;

static int passed = 0, failed = 0;
static void check(const char *name, bool ok, const std::string &why = "") {
  printf("%s %s%s%s\n", ok ? "PASS" : "FAIL", name, ok || why.empty() ? "" : ": ", ok ? "" : why.c_str());
  (ok ? passed : failed)++;
}

// What the boot reader sees: every credential, "-" when not set.
using Set = std::vector<std::string>;
static Set boot_view(CredSrc *src = nullptr, const char **note = nullptr) {
  std::unique_ptr<uint8_t[]> buf(new uint8_t[plogic::CRED_BANK_MAX + 1]);
  plogic::CredView v;
  uint32_t gen;
  const char *n;
  CredSrc s = cred_load_(1, buf.get(), v, gen, n);
  if (src) *src = s;
  if (note) *note = n;
  Set out;
  for (size_t k = 0; k < plogic::CRED_COUNT; k++) out.push_back(v.p[k] ? std::string(v.p[k], v.n[k]) : "-");
  return out;
}
static std::string safe_ap() {
  char b[64];
  return cred_value_(Cred::AP_PASS, b, sizeof(b)) ? std::string(b) : "-";
}
static std::string show(const Set &s) {
  std::string o;
  for (auto &x : s) o += x + "|";
  return o;
}

static const Set OLD = {"old-user", "old-pass-123", "-", "old-ssh-pass", "-", "-", "old-ap-pass-1", "-"};
static const Set NEW = {"new-user", "new-pass-456", "-", "-", "-", "-", "new-ap-pass-2", "tok.EN-1"};
static void legacy_store() {
  nvs.clear();
  nvs["web_user"] = Item{false, "old-user"};
  nvs["web_pass"] = Item{false, "old-pass-123"};
  nvs["ssh_pass"] = Item{false, "old-ssh-pass"};
  nvs["ap_pass"] = Item{false, "old-ap-pass-1"};
}
static void stage_new() {
  nvs["s_web_user"] = Item{false, "vnew-user"};
  nvs["s_web_pass"] = Item{false, "vnew-pass-456"};
  nvs["s_ssh_pass"] = Item{false, "x"};
  nvs["s_ap_pass"] = Item{false, "vnew-ap-pass-2"};
  nvs["s_gotify"] = Item{false, "vtok.EN-1"};
}
static std::map<std::string, Item> legacy_keys() {
  std::map<std::string, Item> m;
  for (const char *k : PROV_KEYS) {
    auto it = nvs.find(k);
    if (it != nvs.end()) m[k] = it->second;
  }
  return m;
}
// Applies the staged set with a power cut before mutating step `cut` (-1: none); returns the result, false on a cut.
// unsure: the apply's unconfirmed outcome (selector written, not read back).
static bool unsure = false;
static bool apply_cut(int cut) {
  ops = 0;
  cut_at = cut;
  unsure = false;
  bool ok = false;
  try {
    ok = prov_commit_staged_(&unsure);
  } catch (PowerCut &) {
    ok = false;
  }
  cut_at = -1;
  return ok;
}

// Every cut point of one apply, starting from `prepare`: both readers whole-old or whole-new.
static void sweep(const char *name, void (*prepare)(), const Set &before, const Set &after) {
  prepare();
  stage_new();
  apply_cut(-1);
  int steps = ops;
  std::string bad;
  for (int cut = 0; cut <= steps; cut++) {
    prepare();
    stage_new();
    bool ok = apply_cut(cut);
    Set b = boot_view();
    std::string ap = safe_ap();
    bool whole_old = b == before && ap == before[(int) Cred::AP_PASS];
    bool whole_new = b == after && ap == after[(int) Cred::AP_PASS];
    if (!(whole_old || whole_new) || (ok && !whole_new)) {
      bad = "cut " + std::to_string(cut) + " of " + std::to_string(steps) + ": " + show(b) + " ap " + ap;
      break;
    }
  }
  check(name, bad.empty() && steps > 0, bad);
}

static void after_one_apply() {
  legacy_store();
  stage_new();
  apply_cut(-1);
}
static const Set NEWER = {"third-user", "new-pass-456", "-", "-", "-", "-", "third-ap-pass", "tok.EN-1"};
static void stage_third() {
  nvs["s_web_user"] = Item{false, "vthird-user"};
  nvs["s_ap_pass"] = Item{false, "vthird-ap-pass"};
}

// The credential repair with a power cut before mutating step `cut` (-1: none); false on a cut.
static bool repair_cut(int cut, bool *nothing = nullptr) {
  ops = 0;
  cut_at = cut;
  unsure = false;
  bool ok = false;
  try {
    ok = cred_repair_(&unsure, nothing);
  } catch (PowerCut &) {
    ok = false;
  }
  cut_at = -1;
  return ok;
}
// Stores whose reader has a note (each refuses every apply): a selector that fails its check (bank B selected,
// generation 2, the reader takes it as the higher one; bank A holds NEW, generation 1), a selected bank B that is
// damaged (the reader takes bank A), and a legacy key that cannot be read with no bank.
static void repair_bad_selector() {
  fail_len = "";
  after_one_apply();
  stage_third();
  apply_cut(-1);
  nvs["cred_sel"].data[4] ^= 1;
}
static void repair_bad_selected_bank() {
  fail_len = "";
  after_one_apply();
  stage_third();
  apply_cut(-1);
  nvs["cred_b"].data[20] ^= 0x40;
}
static void repair_bad_legacy_key() {
  legacy_store();
  fail_len = "ap_pass";
}
// Every cut point of one repair from `prepare`: either the old state (the reader's note, the set `before`, an apply
// still refused) or the repaired one (no note, the set `after`). The uncut repair ends repaired, and an apply then
// succeeds.
static void repair_sweep(const char *name, void (*prepare)(), const Set &before, const Set &after) {
  const int AP = (int) Cred::AP_PASS;
  std::string bad;
  prepare();
  bool ok = repair_cut(-1);
  int steps = ops;
  CredSrc src;
  const char *note;
  Set b = boot_view(&src, &note);
  if (!ok || note[0] || b != after || safe_ap() != after[AP] || steps == 0) {
    bad = "uncut: ok " + std::to_string(ok) + " note '" + note + "' " + show(b);
  } else {
    nvs["s_gotify"] = Item{false, "vtok.EN-9"};
    Set next = after;
    next[(int) Cred::GOTIFY_TOKEN] = "tok.EN-9";
    if (!apply_cut(-1) || boot_view() != next) bad = "apply after the repair: " + show(boot_view());
  }
  for (int cut = 0; cut <= steps && bad.empty(); cut++) {
    prepare();
    repair_cut(cut);
    b = boot_view(&src, &note);
    std::string ap = safe_ap();
    bool old = note[0] && b == before && ap == before[AP];
    bool fixed = !note[0] && b == after && ap == after[AP];
    if (old) {
      nvs["s_gotify"] = Item{false, "vtok.EN-9"};
      auto staged = nvs;
      if (apply_cut(-1) || nvs != staged) old = false;
    }
    if (!(old || fixed)) bad = "cut " + std::to_string(cut) + " of " + std::to_string(steps) + ": note '" + note + "' " + show(b);
  }
  check(name, bad.empty(), bad);
}
// The generation of the stored selector, and of a stored bank (0xffffffff when it does not parse).
static uint32_t sel_gen() {
  plogic::CredSel s{};
  memcpy(&s, nvs["cred_sel"].data.data(), sizeof(s));
  return s.gen;
}
static uint32_t bank_gen(const char *k) {
  std::string d = nvs[k].data;
  std::vector<uint8_t> b(d.begin(), d.end());
  b.resize(plogic::CRED_BANK_MAX + 1);
  plogic::CredView v;
  uint32_t g = 0;
  return plogic::cred_bank_parse(b.data(), d.size(), v, g) ? g : 0xffffffff;
}
// Three applies: bank A generation 1, bank B generation 2, bank A generation 3 (selected, generation 3).
static void three_applies() {
  after_one_apply();
  stage_third();
  apply_cut(-1);
  nvs["s_web_user"] = Item{false, "vfourth-user"};
  apply_cut(-1);
}

int main() {
  sweep("prov_cut_every_step_from_legacy", legacy_store, OLD, NEW);
  {
    // A second apply goes into the other bank, the first stays as the fallback.
    after_one_apply();
    std::string bad;
    stage_third();
    apply_cut(-1);
    int steps = ops;
    for (int cut = 0; cut <= steps && bad.empty(); cut++) {
      after_one_apply();
      stage_third();
      apply_cut(cut);
      Set b = boot_view();
      std::string ap = safe_ap();
      if (!((b == NEW && ap == NEW[6]) || (b == NEWER && ap == NEWER[6]))) bad = "cut " + std::to_string(cut) + ": " + show(b);
    }
    after_one_apply();
    stage_third();
    bool ok = apply_cut(-1);
    CredSrc src;
    Set b = boot_view(&src);
    check("prov_cut_every_step_bank_to_bank", bad.empty() && ok && b == NEWER && src == CredSrc::BANK_B &&
                                                  nvs.count("cred_a") && nvs.count("cred_b"), bad);
  }
  {
    legacy_store();
    auto before = nvs;
    writes = 0;
    CredSrc src;
    const char *note;
    Set b = boot_view(&src, &note);
    std::string ap = safe_ap();
    check("prov_legacy_only_boot_no_write", writes == 0 && nvs == before && b == OLD && src == CredSrc::LEGACY &&
                                                note[0] == 0 && ap == "old-ap-pass-1");
  }
  {
    legacy_store();
    auto legacy = legacy_keys();
    stage_new();
    bool ok = apply_cut(-1);
    CredSrc src;
    Set b = boot_view(&src);
    bool staged_gone = true;
    for (const char *k : PROV_KEYS) staged_gone = staged_gone && !nvs.count(std::string("s_") + k);
    check("prov_upgrade_from_legacy", ok && b == NEW && src == CredSrc::BANK_A && safe_ap() == "new-ap-pass-2" &&
                                          staged_gone);
    check("prov_legacy_keys_untouched", legacy_keys() == legacy);
  }
  {
    after_one_apply();
    stage_third();
    apply_cut(-1);  // bank B selected (generation 2), bank A holds NEW (generation 1)
    nvs["cred_sel"].data[4] ^= 1;  // generation changed: check fails
    CredSrc src;
    const char *note;
    Set b = boot_view(&src, &note);
    bool newest = b == NEWER && src == CredSrc::BANK_B && strcmp(note, "credential selector not valid") == 0;
    nvs["cred_sel"].data[0] = 2;  // another version
    Set b2 = boot_view(&src, &note);
    check("prov_bad_selector", newest && b2 == NEWER && strcmp(note, "credential selector not valid") == 0 &&
                                   safe_ap() == "third-ap-pass");
  }
  {
    after_one_apply();
    stage_third();
    apply_cut(-1);
    nvs["cred_b"].data[20] ^= 0x40;  // selected bank damaged: the other bank
    CredSrc src;
    const char *note;
    Set b = boot_view(&src, &note);
    bool other = b == NEW && src == CredSrc::BANK_A && strcmp(note, "selected credential bank not readable") == 0;
    nvs["cred_a"].data.resize(10);  // both banks bad: the legacy keys
    Set b2 = boot_view(&src, &note);
    check("prov_selected_bank_unreadable", other && b2 == OLD && src == CredSrc::LEGACY && safe_ap() == "old-ap-pass-1");
  }
  {
    legacy_store();
    stage_new();
    auto before = nvs;
    // The least room an apply takes, then one entry less: refused, nothing written.
    size_t need_room = 0;
    for (avail = 0; avail < 200; avail++) {
      nvs = before;
      if (apply_cut(-1)) break;
    }
    need_room = avail;
    nvs = before;
    avail = need_room - 1;
    bool refused = !apply_cut(-1) && nvs == before && boot_view() == OLD;
    avail = 1000;
    check("prov_full_namespace_refused", refused && need_room > plogic::NVS_FREE_RESERVE,
          "room needed " + std::to_string(need_room));
  }
  {
    // The checks of the staged values (read error, invalid value) write nothing.
    legacy_store();
    nvs["s_web_user"] = Item{false, "vnext"};
    nvs["s_web_pass"] = Item{false, "vsecret-pass"};
    fail_len = "s_web_pass";
    auto before = nvs;
    check("staged_read_error", !apply_cut(-1) && nvs == before);
    fail_len = "";
    nvs["s_web_pass"] = Item{false, "vshort"};
    before = nvs;
    check("staged_invalid", !apply_cut(-1) && nvs == before);
    legacy_store();
    nvs["s_web_user"] = Item{false, "vnext"};
    nvs["s_ssh_pass"] = Item{false, "x"};
    nvs["s_gotify"] = Item{false, "x"};
    Set b0 = OLD;
    b0[0] = "next";
    b0[3] = "-";
    check("staged_valid", apply_cut(-1) && boot_view() == b0 && !nvs.count("s_web_user"));
  }
  {
    // A degraded read of the set in use writes nothing: bank B selected (generation 2) but its length read fails, so
    // the reader falls back to bank A (generation 1); an apply from it would write generation 2 into B again.
    after_one_apply();
    stage_third();
    apply_cut(-1);
    nvs["s_gotify"] = Item{false, "x"};
    auto before = nvs;
    fail_len = "cred_b";
    bool refused = !apply_cut(-1) && nvs == before;
    fail_len = "";
    CredSrc src;
    Set b = boot_view(&src);
    check("prov_unreadable_selected_bank_refuses_apply", refused && b == NEWER && src == CredSrc::BANK_B,
          show(b));
  }
  {
    // A legacy key that cannot be read (not "not found") is not taken as absent by an apply.
    legacy_store();
    nvs["s_web_user"] = Item{false, "vnext"};
    auto before = nvs;
    fail_len = "ap_pass";
    bool refused = !apply_cut(-1) && nvs == before;
    fail_len = "";
    CredSrc src;
    Set b = boot_view(&src);
    check("prov_unreadable_legacy_key_refuses_apply", refused && b == OLD && src == CredSrc::LEGACY, show(b));
  }
  {
    // A legacy key whose length reads but whose value read fails is not taken as absent by an apply either.
    legacy_store();
    nvs["s_web_user"] = Item{false, "vnext"};
    auto before = nvs;
    back_bad = "ap_pass";
    bool refused = !apply_cut(-1) && nvs == before;
    back_bad = "";
    CredSrc src;
    Set b = boot_view(&src);
    check("prov_legacy_value_read_error_refuses_apply", refused && b == OLD && src == CredSrc::LEGACY, show(b));
  }
  {
    // A selector that fails its check, or cannot be read, is a degraded read too: the apply writes nothing.
    std::string bad;
    for (int how = 0; how < 2; how++) {
      after_one_apply();
      stage_third();
      apply_cut(-1);  // bank B selected (generation 2), bank A holds NEW (generation 1)
      nvs["s_gotify"] = Item{false, "x"};
      if (how == 0) nvs["cred_sel"].data[4] ^= 1;
      auto before = nvs;
      logged.clear();
      if (how == 1) back_bad = "cred_sel";
      bool refused = !apply_cut(-1) && nvs == before && logged.find("not applied") != std::string::npos;
      back_bad = "";
      if (!refused) bad += "case " + std::to_string(how) + ": " + logged;
    }
    check("prov_bad_or_unreadable_selector_refuses_apply", bad.empty(), bad);
  }
  {
    // Largest set: every credential at its maximum length fits the bank and reads back whole.
    nvs.clear();
    std::string vals[plogic::CRED_COUNT];
    const char *prefix[plogic::CRED_COUNT] = {"u", "p", "s", "p", "ssh-", "-----BEGIN OPENSSH PRIVATE KEY-----", "p", "t"};
    for (size_t k = 0; k < plogic::CRED_COUNT; k++) {
      vals[k] = prefix[k];
      vals[k].resize(plogic::CRED_MAX[k], k == 2 || k == 7 ? 'a' : 'x');
      nvs[std::string("s_") + PROV_KEYS[k]] = Item{false, "v" + vals[k]};
    }
    bool ok = apply_cut(-1);
    Set b = boot_view();
    bool same = true;
    for (size_t k = 0; k < plogic::CRED_COUNT; k++) same = same && b[k] == vals[k];
    check("prov_largest_set", ok && same && nvs["cred_a"].data.size() == plogic::CRED_BANK_MAX);
  }
  {
    // A failed write of the new bank is before the selector: not applied, the set in use stays.
    legacy_store();
    stage_new();
    logged.clear();
    fail_set = "cred_a";
    bool ok = apply_cut(-1);
    fail_set = "";
    bool said = logged.find("not applied") != std::string::npos && logged.find("unconfirmed") == std::string::npos;
    check("prov_bank_write_failure_not_applied", !ok && !unsure && said && boot_view() == OLD && !nvs.count("cred_sel"), logged);
  }
  {
    // The selector is written and committed but its read-back fails: the new set may already be in use, so the apply
    // answers false (no restart) as unconfirmed, never as "not applied"; the next clean boot reads the new set whole.
    legacy_store();
    stage_new();
    logged.clear();
    fail_back = "cred_sel";
    bool ok = apply_cut(-1);
    fail_back = back_bad = "";
    bool said = logged.find("unconfirmed") != std::string::npos && logged.find("not applied") == std::string::npos;
    CredSrc src;
    Set b = boot_view(&src);
    check("prov_selector_readback_failure_unconfirmed", !ok && unsure && said && b == NEW && src == CredSrc::BANK_A &&
                                                            safe_ap() == "new-ap-pass-2", logged + show(b));
  }
  {
    // A selector write that reports an error is unconfirmed as well: NVS does not promise that nothing was written.
    legacy_store();
    stage_new();
    logged.clear();
    fail_set = "cred_sel";
    bool ok = apply_cut(-1);
    fail_set = "";
    bool said = logged.find("unconfirmed") != std::string::npos && logged.find("not applied") == std::string::npos;
    check("prov_selector_write_error_unconfirmed", !ok && unsure && said, logged);
  }
  {
    // A failed read-back of the new bank is before the selector too: not applied (not unconfirmed), the selector and
    // the set in use stay. Bank B selected, the apply writes bank A.
    after_one_apply();
    stage_third();
    apply_cut(-1);
    nvs["s_web_user"] = Item{false, "vfourth-user"};
    auto sel = nvs["cred_sel"];
    logged.clear();
    fail_back = "cred_a";
    bool ok = apply_cut(-1);
    fail_back = back_bad = "";
    bool said = logged.find("not applied") != std::string::npos && logged.find("unconfirmed") == std::string::npos;
    CredSrc src;
    Set b = boot_view(&src);
    check("prov_bank_readback_failure_not_applied", !ok && !unsure && said && nvs["cred_sel"] == sel && b == NEWER &&
                                                        src == CredSrc::BANK_B, logged + show(b));
  }
  {
    // Repair with nothing wrong: no write, answered as nothing to repair.
    after_one_apply();
    auto before = nvs;
    writes = 0;
    bool nothing = false;
    bool ok = repair_cut(-1, &nothing);
    check("repair_nothing_to_repair_writes_nothing", !ok && nothing && writes == 0 && nvs == before);
  }
  {
    after_one_apply();
    stage_third();
    bool staged = apply_cut(-1);
    auto before = nvs;
    fail_once = "cred_b";
    writes = 0;
    bool refused = !repair_cut(-1);
    check("repair_transient_selected_bank", staged && refused && fail_once.empty() && !writes &&
          nvs == before && boot_view() == NEWER);
  }
  {
    // The selected bank B fails both reads of the reader (it takes bank A) and reads valid again in the repair's own
    // scan, with the selector's generation: nothing is written, bank B stays in use.
    after_one_apply();
    stage_third();
    bool staged = apply_cut(-1);
    auto before = nvs;
    writes = 0;
    b_errors = 2;
    bool nothing = false;
    bool ok = repair_cut(-1, &nothing);
    check("repair_selected_bank_readable_again_writes_nothing", staged && !ok && !nothing && !b_errors && !writes &&
          nvs == before && boot_view() == NEWER,
          "ok " + std::to_string(ok) + " writes " + std::to_string(writes) + " left " + std::to_string(b_errors) +
              " " + show(boot_view()));
    b_errors = 0;
  }
  {
    // A valid selector naming bank B with a generation bank B does not have: the reader takes bank A, the repair
    // rewrites it into bank B above the selector's generation.
    after_one_apply();
    stage_third();
    apply_cut(-1);  // bank A NEW generation 1, bank B NEWER generation 2, selector B generation 2
    plogic::CredSel s = plogic::cred_sel_make(1, 3);
    nvs["cred_sel"] = Item{true, std::string(reinterpret_cast<const char *>(&s), sizeof(s))};
    bool ok = repair_cut(-1);
    const char *note;
    Set b = boot_view(nullptr, &note);
    check("repair_selected_bank_generation_mismatch", ok && !note[0] && b == NEW && sel_gen() == 4 &&
          bank_gen("cred_b") == 4, "ok " + std::to_string(ok) + " note '" + note + "' " + show(b));
  }
  repair_sweep("repair_bad_selector", repair_bad_selector, NEWER, NEWER);
  repair_sweep("repair_unreadable_selected_bank", repair_bad_selected_bank, NEW, NEW);
  {
    Set old_no_ap = OLD;
    old_no_ap[(int) Cred::AP_PASS] = "-";
    repair_sweep("repair_unreadable_legacy_key", repair_bad_legacy_key, old_no_ap, old_no_ap);
    fail_len = "";
  }
  {
    // The repair never writes the bank in use: a bad selector, bank B (generation 2) in use, bank A is rewritten and
    // bank B stays byte for byte.
    repair_bad_selector();
    CredSrc src;
    boot_view(&src);
    auto in_use = nvs["cred_b"];
    bool ok = repair_cut(-1);
    check("repair_bank_in_use_untouched", ok && src == CredSrc::BANK_B && nvs["cred_b"] == in_use);
  }
  {
    // The repair's selector written but not read back: false and unconfirmed (as apply_unit).
    repair_bad_selector();
    fail_back = "cred_sel";
    bool ok = repair_cut(-1);
    fail_back = back_bad = "";
    check("repair_selector_readback_failure_unconfirmed", !ok && unsure);
  }
  {
    // The repaired bank not read back: false, not unconfirmed, no selector written.
    repair_bad_selector();
    auto sel = nvs["cred_sel"];
    fail_back = "cred_a";
    bool ok = repair_cut(-1);
    fail_back = back_bad = "";
    check("repair_bank_readback_failure_not_applied", !ok && !unsure && nvs["cred_sel"] == sel);
  }
  {
    // Too little NVS room: refused, nothing written.
    repair_bad_selector();
    avail = 3;
    writes = 0;
    bool ok = repair_cut(-1);
    avail = 1000;
    check("repair_full_namespace_writes_nothing", !ok && writes == 0, "writes " + std::to_string(writes));
  }
  {
    // The new generation is above the selector's, not only above the bank in use: selector A generation 3, bank A
    // damaged, bank B generation 2 in use.
    three_applies();
    uint32_t g0 = sel_gen();
    nvs["cred_a"].data[20] ^= 0x40;
    bool ok = repair_cut(-1);
    const char *note;
    Set b = boot_view(nullptr, &note);
    check("repair_generation_above_selector", ok && !note[0] && b == NEWER && g0 == 3 && sel_gen() > g0 &&
                                                  bank_gen("cred_a") == sel_gen(),
          "selector before " + std::to_string(g0) + " after " + std::to_string(sel_gen()));
  }
  {
    // A selected bank A that is damaged with no bank B: the legacy keys are in use (generation 0); repaired into bank
    // A with a generation above the selector's.
    after_one_apply();
    uint32_t g0 = sel_gen();
    nvs["cred_a"].data[20] ^= 0x40;
    CredSrc src;
    const char *note;
    bool legacy = boot_view(&src, &note) == OLD && src == CredSrc::LEGACY && note[0];
    bool ok = repair_cut(-1);
    Set b = boot_view(&src, &note);
    check("repair_legacy_generation_above_selector", legacy && ok && !note[0] && b == OLD && src == CredSrc::BANK_A &&
                                                         sel_gen() > g0, show(b));
  }
  {
    // No selector (an apply cut before it), bank A valid (generation 1), a legacy key that cannot be read: the legacy
    // keys are in use; repaired into bank B (the bank that is not valid) with a generation above bank A's.
    legacy_store();
    stage_new();
    apply_cut(-1);
    nvs.erase("cred_sel");
    fail_len = "ap_pass";
    CredSrc src;
    const char *note;
    boot_view(&src, &note);
    bool legacy = src == CredSrc::LEGACY && note[0];
    bool ok = repair_cut(-1);
    fail_len = "";
    boot_view(&src, &note);
    check("repair_legacy_beside_valid_bank", legacy && ok && !note[0] && src == CredSrc::BANK_B &&
                                                 sel_gen() > bank_gen("cred_a"),
          "selector " + std::to_string(sel_gen()) + " bank A " + std::to_string(bank_gen("cred_a")));
  }
  printf("bytes bank_max=%zu selector=%zu\n", plogic::CRED_BANK_MAX, sizeof(plogic::CredSel));
  printf("passed %d failed %d\n", passed, failed);
  return failed ? 1 : 0;
}
