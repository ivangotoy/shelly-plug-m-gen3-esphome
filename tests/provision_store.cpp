// Credential banks (work/glue/creds.h with plug_logic.h): apply_unit's write of the staged credentials and the one
// reader used by unit_boot and the safe-mode access point, against a simulated NVS that keeps every write at once
// (like ESP-IDF's NVS) and can lose power before any write, commit, selector update or cleanup step. After every cut
// both readers must see the whole old set or the whole new one, deletes included. Also: a bad selector, an unreadable
// selected bank, a full namespace, a boot from the legacy keys only (no write), the upgrade from legacy keys, and the
// legacy keys left as they were (what an older image in the other slot reads). Built and run by tests/run.sh.
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <new>
#include <string>
#include <vector>

#include "plug_logic.h"

namespace plugext {
template<class... A> void log_sink_(A &&...) {}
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
struct PowerCut {};
struct Item {
  bool blob;
  std::string data;  // strings without their terminator
  bool operator==(const Item &o) const { return blob == o.blob && data == o.data; }
};
std::map<std::string, Item> nvs;
int ops = 0, cut_at = -1, writes = 0;
size_t avail = 1000, total = 1386;
std::string fail_len;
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
  writes++;
  nvs[k] = Item{true, std::string(static_cast<const char *>(v), n)};
  return ESP_OK;
}
int nvs_erase_key(nvs_handle_t, const char *k) {
  step();
  writes++;
  return nvs.erase(k) ? ESP_OK : ESP_ERR_NVS_NOT_FOUND;
}
int get_(const char *k, bool blob, void *out, size_t *n) {
  auto it = nvs.find(k);
  if (it == nvs.end()) return ESP_ERR_NVS_NOT_FOUND;
  if (it->second.blob != blob) return ESP_ERR_NVS_TYPE_MISMATCH;
  if (out == nullptr && fail_len == k) return ESP_FAIL;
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
static bool apply_cut(int cut) {
  ops = 0;
  cut_at = cut;
  bool ok = false;
  try {
    ok = prov_commit_staged_();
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
  printf("bytes bank_max=%zu selector=%zu\n", plogic::CRED_BANK_MAX, sizeof(plogic::CredSel));
  printf("passed %d failed %d\n", passed, failed);
  return failed ? 1 : 0;
}
