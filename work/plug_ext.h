#pragma once
// ESPHome glue for plugm-full.yaml around plug_logic.h: the single relay writer, saved records and their one-time
// migration, meter frames and ticks, entity texts, the alert queue sender, the LED renderer, local history
// (GET /history page, GET /history.json, GET /decisions), the network observer and read-only SSH commands.
// Included from main.cpp after the id declarations, so the YAML ids are used directly; the YAML only calls into
// this file.
#include <atomic>
#include <cinttypes>
#include <cmath>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <vector>
#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"
#include "esphome/core/preferences.h"
#include "esphome/core/time.h"
#ifdef USE_CONTROLLER_REGISTRY
#include "esphome/core/controller_registry.h"
#endif
#include "esphome/components/api/api_server.h"
#include "esphome/components/json/json_util.h"
#include "esphome/components/web_server_base/web_server_base.h"
#include "esphome/components/wifi/wifi_component.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_http_client.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_random.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "driver/gpio.h"
#include "nvs.h"
#include "ping/ping_sock.h"
#include "lwip/ip_addr.h"
#include "plug_logic.h"

#define PLUG_GLUE_INSIDE

using namespace esphome;

namespace plugext {

using plogic::Decision;
using plogic::Reason;
using plogic::Source;

static const char *const PX_TAG = "plugext";
static const char *const TITLE = "Shelly Plug M Gen3: ";

inline uint64_t now_ms() { return millis_64(); }

#include "glue/io.h"

#include "glue/sender.h"

struct Plug {
  plogic::Controller ctrl;
  plogic::Inputs in;
  plogic::Protection prot;
  plogic::Standby standby;
  plogic::PowerAlert palert;
  plogic::DoneDetector done;
  plogic::LoadWhileOff lwo;
  plogic::NegativePower negp;
  plogic::LoadAbsent labs;
  plogic::VoltageQuality vq;
  plogic::VWindow vwin;
  plogic::EnergyCounter ec;
  plogic::Accounting acct;
  plogic::RunReceipt receipt;  // the last run, RAM only
  plogic::TripTrace trace;     // readings before a trip, RAM only (GET /trip_trace)
  plogic::Scheduler sched;
  plogic::SchedCfg sched_cfg{};
  plogic::AlertQueue alerts;
  DevIo io;
  Sender sender;
  ESPPreferenceObject cp_pref, extra_pref, open_pref, sched_pref, sched_cfg_pref, vq_pref;
  bool booted{false};
  bool acct_ready{false};
  bool vq_dirty{false};
  uint32_t cp_failures{0};  // checkpoints in a row not saved
  uint64_t cp_ok_ms{0};     // last checkpoint fully in flash (0 = none in this boot)
  TaskHandle_t loop_task{nullptr};
  std::atomic<int> remote{0};  // relay request from another task (SSH): 1 off, 2 on
  bool pair_import{false};  // a settings import applies pairs checked on their final values
  float fv{NAN}, fi{NAN};
  bool fv_set{false}, fi_set{false};
  float price{NAN};
  uint64_t identify_until{0};
  plogic::LedOut led_last{};
  bool led_have{false};
  std::atomic<bool> ota_active{false};  // Read by the web, SSH and alert tasks, written by the loop
  bool safe_mode{false};       // safe mode started (only the components before it are set up)
  uint64_t enroll_until{0};    // enrollment window of a unit without its key
  bool boot_reported{false};
  bool boot_on_wanted{false};
  plogic::BootKind boot_kind{plogic::BootKind::CRASH};
  uint16_t boot_id{0};
  uint32_t snap_hash{0};     // What the landing page shows; a change makes a new revision
  uint32_t snap_rev{1};
  // Diagnostics since boot (main loop only): longest loop, lowest free heap, lowest free stack per task.
  struct Diag {
    uint32_t loop_max_ms{0};
    uint32_t stack_min[5]{UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX};  // loop, ssh, httpd, alerts, ping
    uint32_t task_list_failures{0};
    uint32_t prot_gap_max_ms{0};  // longest time between two protection checks
    uint32_t save_max_ms{0};      // longest relay record save, sync and read back
    uint64_t prot_last_ms{0};
  } diag;
  uint64_t on_since{0};      // last accepted close (the boot for a relay kept on through the upload restart)
  uint64_t net_grace_until{0};  // modem restart grace after a cycle's return (RAM)
  uint64_t last_sync_ms{0};  // 0 = no time sync in this boot
  int64_t last_sync_epoch{0};
  std::string action_url;
  std::string next_event{"clock not synced"};
  std::string sched_state{"applied"};
  uint8_t prev_faults{0};
  // Calibration, appliance health, learned expected load, counters, post-update
  // check, network guard, landing page confirm.
  plogic::Cal cal = plogic::cal_default();
  plogic::PulseScale pscale;
  plogic::HealthState health = plogic::health_blank(0);
  plogic::Health health_now{plogic::Health::OFF};
  float health_mean{NAN};
  plogic::LoadLearn learn = plogic::learn_blank();
  plogic::RunMin run_min;
  plogic::Counters cnt = plogic::cnt_blank();
  plogic::UpdRecord upd{};
  plogic::Upd upd_now{plogic::Upd::NONE};
  const char *upd_why{""};
  plogic::NonceBook nonce;
  plogic::NetGuard net;
  plogic::NetBudget net_budget = plogic::net_blank();
  ESPPreferenceObject cal_pref, health_pref, learn_pref, cnt_pref, upd_pref, net_pref;
  uint32_t nvs_used{0}, nvs_free{0};
  bool nvs_known{false};
};

inline Plug &P() {
  static Plug p;
  return p;
}

// ---------------------------------------------------------------------------------------------------------------
// One image for every unit. Nothing unit-specific is compiled in. The node name comes from
// the MAC (plugmg3-<last 3 bytes>); a unit that ran an earlier image keeps plugmg3, its friendly name and its
// fallback SSID (decided once, saved in plug_unit_v1). The API key is provisioned at run time (ESPHome
// provisioning window); the web login, SSH login, access point password and Gotify token are set through typed API
// actions (keyed sessions only) into the NVS namespace "plugunit" and act after the restart that ends provisioning.
// Until the unit has its key and its web login, every ON is refused (commissioning incomplete).
static const char *const UNIT_NS = "plugunit";
struct Unit {
  bool legacy{false};
  bool key_at_boot{false};
  bool web_set{false}, ap_set{false}, gotify_set{false};
  bool pending{false};  // a value was provisioned in this boot: it acts after "apply_unit"
  // A staging write or the boot cleanup of staged values failed in this boot: the staged set may be incomplete or
  // left over, so no setter and no apply is taken until a restart (RAM only).
  bool stage_bad{false};
  char suffix[7]{};
  char name[24]{};
  char friendly[40]{};
  char web_user[32]{}, web_pass[64]{};
  char ap_pass[64]{};
  char gotify[128]{};
};
inline Unit &U() {
  static Unit u;
  return u;
}

#include "glue/creds.h"

// The API server loads its key in its own setup (priority 200); before that the saved key decides.
inline bool api_key_set() {
  auto *a = api::global_api_server;
  if (a == nullptr || !a->is_in_loop_state()) return U().key_at_boot;
  return a->get_noise_ctx().has_psk();
}
inline bool unit_commissioned() { return plogic::commissioned(api_key_set(), U().web_set); }

template<typename T> inline bool pref_exists_(uint32_t key) {
  T v{};
  return global_preferences->make_preference<T>(key, true).load(&v);
}

inline void prov_drop_staged_();  // below, with the provisioning setters

// on_boot priority 800, before Wi-Fi, mDNS, the API, the web server and the SSH console start.
inline void unit_boot() {
  auto &u = U();
  uint8_t mac[6];
  get_mac_address_raw(mac);
  plogic::unit_suffix(mac, u.suffix);
  auto pref = global_preferences->make_preference<plogic::UnitRecord>(fnv1_hash("plug_unit_v1"), true);
  plogic::UnitRecord rec{};
  bool loaded = pref.load(&rec) && plogic::unit_ok(rec);
  // Saved data of an earlier image: the relay record, or the old globals relay_last, energy_saved and switch_cycles
  // (a restoring global is saved under 1944399030 ^ the first 8 hex digits of md5(id)).
  bool earlier = !loaded && (pref_exists_<plogic::Record>(fnv1_hash("plug_relay_v1")) ||
                             pref_exists_<bool>(1944399030U ^ 0x9c3a9b89U) ||
                             pref_exists_<float>(1944399030U ^ 0x38a7a85cU) ||
                             pref_exists_<int>(1944399030U ^ 0x6ad24be4U));
  u.legacy = plogic::unit_legacy(loaded, rec, earlier);
  if (!loaded) {
    rec = plogic::unit_make(u.legacy);
    if (!(pref.save(&rec) && global_preferences->sync())) ESP_LOGE(PX_TAG, "unit record: save failed");
  }
  plogic::unit_name(u.legacy, u.suffix, u.name, sizeof(u.name));
  if (u.legacy) {
    snprintf(u.friendly, sizeof(u.friendly), "Shelly Plug M Gen3");
  } else {
    snprintf(u.friendly, sizeof(u.friendly), "Shelly Plug M Gen3 %s", u.suffix);
  }
  App.pre_setup(u.name, strlen(u.name), u.friendly, strlen(u.friendly));
  prov_drop_staged_();
  noise::psk_t psk{};
  u.key_at_boot = api::load_saved_noise_psk(psk);
  psk.fill(0);
  // The credentials through the one reader (glue/creds.h): the selected bank, else the legacy keys. Nothing written.
  CredSrc src = CredSrc::LEGACY;
  const char *note = "";
  uint32_t gen = 0;
  std::unique_ptr<uint8_t[]> buf(new (std::nothrow) uint8_t[plogic::CRED_BANK_MAX + 1]);
  nvs_handle_t h;
  if (!buf) {
    note = "no memory to read the credentials";
  } else if (nvs_open(UNIT_NS, NVS_READONLY, &h) == ESP_OK) {
    plogic::CredView v;
    src = cred_load_(h, buf.get(), v, gen, note);
    nvs_close(h);
    using plogic::Cred;
    u.web_set = v.get(Cred::WEB_USER, u.web_user, sizeof(u.web_user)) &&
                v.get(Cred::WEB_PASS, u.web_pass, sizeof(u.web_pass));
    u.ap_set = v.get(Cred::AP_PASS, u.ap_pass, sizeof(u.ap_pass));
    u.gotify_set = v.get(Cred::GOTIFY_TOKEN, u.gotify, sizeof(u.gotify));
    auto str = [&v](Cred c, std::string &o) {
      int k = (int) c;
      if (v.p[k] == nullptr || v.n[k] == 0) return false;
      o.assign(v.p[k], v.n[k]);
      return true;
    };
    std::string s;
    if (str(Cred::SSH_USER, s)) id(ssh).set_username(s);
    if (str(Cred::SSH_PASS, s)) id(ssh).set_password(s);
    if (str(Cred::SSH_KEYS, s)) id(ssh).set_authorized_keys(s);
    if (str(Cred::SSH_HOST_KEY, s)) id(ssh).set_host_key(s);
    std::fill(s.begin(), s.end(), '\0');
    memset(buf.get(), 0, plogic::CRED_BANK_MAX + 1);
  }
  // No web login yet: a random one nobody knows, so the page stays closed until the unit is provisioned.
  if (!u.web_set) {
    snprintf(u.web_user, sizeof(u.web_user), "unset-%08" PRIx32, esp_random());
    snprintf(u.web_pass, sizeof(u.web_pass), "%08" PRIx32 "%08" PRIx32 "%08" PRIx32, esp_random(), esp_random(),
             esp_random());
  }
  auto *base = web_server_base::global_web_server_base;
  if (base != nullptr) {
    base->set_auth_username(u.web_user);
    base->set_auth_password(u.web_pass);
  }
  auto *w = wifi::global_wifi_component;
  if (w != nullptr) {
    wifi::WiFiAP ap = w->get_ap();
    ap.set_ssid(u.legacy ? "PlugMG3-fallback" : u.name);
    if (u.ap_set) ap.set_password(u.ap_pass);
    w->set_ap(ap);
  }
  ESP_LOGI(PX_TAG, "unit %s (%s): API key %s, web login %s, access point password %s, Gotify token %s", u.name,
           u.legacy ? "kept name of the earlier image" : "name from the MAC", u.key_at_boot ? "set" : "NOT SET",
           u.web_set ? "set" : "NOT SET", u.ap_set ? "set" : "fleet default", u.gotify_set ? "set" : "NOT SET");
  if (note[0]) {
    ESP_LOGW(PX_TAG, "credentials: %s; from %s (generation %u)", note, cred_src_text(src), (unsigned) gen);
  } else {
    ESP_LOGI(PX_TAG, "credentials from %s (generation %u)", cred_src_text(src), (unsigned) gen);
  }
}

// Staging (glue/creds.h): only on a keyed session: with a key active the API accepts no plaintext or zero-key session
// at all. Like the apply, a value is written only with room for it plus NVS_FREE_RESERVE (the control records'
// room); without that room, or without a count, nothing is written and `room` names the reason.
inline bool prov_write_(const char *key, const StringRef &v, const char *&room) {
  std::string s;
  s.reserve(v.size() + 1);
  s += v.size() ? 'v' : 'x';
  s.append(v.c_str(), v.size());
  char sk[16];
  snprintf(sk, sizeof(sk), "s_%s", key);
  nvs_stats_t st;
  if (nvs_get_stats(nullptr, &st) != ESP_OK) {
    room = "NVS room not known";
  } else if (st.available_entries < plogic::NVS_FREE_RESERVE + plogic::nvs_str_entries((uint32_t) s.size() + 1)) {
    room = "not enough NVS room";
  }
  nvs_handle_t h;
  if (room != nullptr || nvs_open(UNIT_NS, NVS_READWRITE, &h) != ESP_OK) {
    std::fill(s.begin(), s.end(), '\0');
    return false;
  }
  bool ok = nvs_set_str(h, sk, s.c_str()) == ESP_OK && nvs_commit(h) == ESP_OK;
  nvs_close(h);
  std::fill(s.begin(), s.end(), '\0');
  return ok;
}
// Boot: staged values of an earlier boot were never applied: dropped. When that cannot be done (no open, an erase
// error other than "not found", no commit) a left-over value could be applied with this boot's: staging is blocked.
inline void prov_drop_staged_() {
  nvs_handle_t h;
  if (nvs_open(UNIT_NS, NVS_READWRITE, &h) != ESP_OK) {
    U().stage_bad = true;
    ESP_LOGE(PX_TAG, "staged values: NVS not opened, provisioning blocked until a restart");
    return;
  }
  bool any = false;
  for (const char *key : PROV_KEYS) {
    char sk[16];
    snprintf(sk, sizeof(sk), "s_%s", key);
    esp_err_t rc = nvs_erase_key(h, sk);
    any = rc == ESP_OK || any;
    if (rc != ESP_OK && rc != ESP_ERR_NVS_NOT_FOUND) U().stage_bad = true;
  }
  if (any && nvs_commit(h) != ESP_OK) U().stage_bad = true;
  // "Dropped" only when every erase and the commit worked.
  if (U().stage_bad) {
    ESP_LOGE(PX_TAG, "staged values not dropped, provisioning blocked until a restart");
  } else if (any) {
    ESP_LOGW(PX_TAG, "provisioned values without apply_unit dropped");
  }
  nvs_close(h);
}
// Every action answers (API action response): success, or the reason without any value.
inline const char *&prov_err_() {
  static const char *e = "";
  return e;
}
inline std::string prov_error() { return prov_err_(); }
inline const char *maint_block_();  // glue/maint.h
inline bool prov_check_(const char *what, std::initializer_list<std::pair<plogic::Cred, const StringRef *>> vals) {
  prov_err_() = "";
  if (!api_key_set()) {
    ESP_LOGW(PX_TAG, "provisioning %s refused: set the API key first", what);
    prov_err_() = "no unit key";
    return false;
  }
  if (U().stage_bad) {
    ESP_LOGW(PX_TAG, "provisioning %s refused: incomplete staging, restart before provisioning", what);
    prov_err_() = "incomplete staging, restart before provisioning";
    return false;
  }
  if (const char *m = maint_block_()) {  // Maintenance (relay off, nothing pending, no storage fault)
    ESP_LOGW(PX_TAG, "provisioning %s refused: %s", what, m);
    prov_err_() = m;
    return false;
  }
  for (const auto &cv : vals) {
    const char *why = plogic::cred_check(cv.first, cv.second->c_str(), cv.second->size());
    if (why != nullptr) {
      ESP_LOGW(PX_TAG, "provisioning %s refused: %s", what, why);
      prov_err_() = why;
      return false;
    }
  }
  return true;
}
// room: the setter wrote nothing (prov_write_ refused for room): a plain refusal, staging stays usable.
inline bool prov_done_(const char *what, bool ok, const char *room) {
  if (ok) {
    U().pending = true;
    ESP_LOGI(PX_TAG, "provisioned %s (acts after apply_unit)", what);
  } else if (room != nullptr) {
    ESP_LOGW(PX_TAG, "provisioning %s refused: %s", what, room);
    prov_err_() = room;
  } else {
    // A login's first value may be staged without its second: nothing staged in this boot is applied.
    U().stage_bad = true;
    ESP_LOGE(PX_TAG, "provisioning %s: NVS write failed", what);
    prov_err_() = "NVS write failed";
  }
  return ok;
}
inline bool prov_web_login(const StringRef &user, const StringRef &pass) {
  if (!prov_check_("web login", {{plogic::Cred::WEB_USER, &user}, {plogic::Cred::WEB_PASS, &pass}})) return false;
  const char *room = nullptr;
  bool ok = prov_write_("web_user", user, room);
  if (ok) {
    ok = prov_write_("web_pass", pass, room);
    room = nullptr;  // the user is staged: a refused password leaves a mixed login
  }
  return prov_done_("web login", ok, room);
}
inline bool prov_ssh_login(const StringRef &user, const StringRef &pass) {
  if (!prov_check_("SSH login", {{plogic::Cred::SSH_USER, &user}, {plogic::Cred::SSH_PASS, &pass}})) return false;
  const char *room = nullptr;
  bool ok = prov_write_("ssh_user", user, room);
  if (ok) {
    ok = prov_write_("ssh_pass", pass, room);
    room = nullptr;  // the user is staged: a refused password leaves a mixed login
  }
  return prov_done_("SSH login", ok, room);
}
inline bool prov_ssh_keys(const StringRef &keys) {
  if (!prov_check_("SSH keys", {{plogic::Cred::SSH_KEYS, &keys}})) return false;
  const char *room = nullptr;
  bool ok = prov_write_("ssh_keys", keys, room);
  return prov_done_("SSH keys", ok, room);
}
inline bool prov_ssh_host_key(const StringRef &key) {
  if (!prov_check_("SSH host key", {{plogic::Cred::SSH_HOST_KEY, &key}})) return false;
  const char *room = nullptr;
  bool ok = prov_write_("ssh_hk", key, room);
  return prov_done_("SSH host key", ok, room);
}
inline bool prov_ap_password(const StringRef &pass) {
  if (!prov_check_("access point password", {{plogic::Cred::AP_PASS, &pass}})) return false;
  const char *room = nullptr;
  bool ok = prov_write_("ap_pass", pass, room);
  return prov_done_("access point password", ok, room);
}
inline bool prov_gotify_token(const StringRef &token) {
  if (!prov_check_("Gotify token", {{plogic::Cred::GOTIFY_TOKEN, &token}})) return false;
  const char *room = nullptr;
  bool ok = prov_write_("gotify", token, room);
  return prov_done_("Gotify token", ok, room);
}

inline bool clock_valid() { return id(ntp_time).now().is_valid(); }
inline int64_t epoch_now() {
  auto t = id(ntp_time).now();
  return t.is_valid() ? (int64_t) t.timestamp : 0;
}

// Inputs copied into every decision log entry.
inline void snap_() {
  auto &p = P();
  p.ctrl.snap = plogic::Snap{p.in.v, p.in.i, p.in.w, p.in.t, epoch_now()};
}

// ---------------------------------------------------------------------------------------------------------------
// Alerts: queued in RAM, sent by the sender task. Each message carries the boot id and its sequence number, so a
// duplicate after a lost acknowledgement can be recognised.
inline void alert(const char *what, const char *msg, bool trip = false, bool click = false) {
  char title[48];
  const std::string &alias = id(plug_alias).state;
  if (!alias.empty()) {
    snprintf(title, sizeof(title), "%s: %s", alias.c_str(), what);
  } else if (U().legacy) {
    snprintf(title, sizeof(title), "%s%s", TITLE, what);
  } else {
    snprintf(title, sizeof(title), "%s: %s", U().name, what);
  }
  if (!P().alerts.push(title, msg, click, trip, epoch_now(), now_ms())) {
    ESP_LOGW(PX_TAG, "alert dropped (queue full): %s", title);
  }
}

inline void alert_pump_(uint64_t now) {
  auto &p = P();
  if (p.sender.task == nullptr) return;
  if (p.sender.state.load() == 2) {
    int code = p.sender.code.load();
    bool confirmed = p.sender.confirmed.load();
    p.sender.state.store(0);
    if (code < 200 || code >= 300) {
      ESP_LOGW(PX_TAG, "alert not delivered: %s", p.sender.why);
    } else if (!confirmed) {
      ESP_LOGW(PX_TAG, "alert answer %d without a message id: delivery not confirmed", code);
    }
    p.alerts.result(code, now, p.sender.retry_after_out.load(), confirmed);
  }
  if (!p.sender.idle()) return;
  bool online = wifi::global_wifi_component != nullptr && wifi::global_wifi_component->is_connected();
  int k = p.alerts.next(now, online);
  if (k < 0) return;
  const auto &it = p.alerts.q[k];
  char msg[280];
  char when[24] = "";
  if (it.epoch > 0) ESPTime::from_epoch_local((time_t) it.epoch).strftime(when, sizeof(when), " at %Y-%m-%d %H:%M");
  snprintf(msg, sizeof(msg), "%s (%s%s, unit %s, boot %04x alert %u)", it.msg, when[0] ? "event" : "time unknown",
           when, U().name, (unsigned) p.boot_id, (unsigned) it.seq);
  const std::string &click = p.action_url;
  bool with_click = it.click && !click.empty();
  auto build = [&](bool with_url) {
    return json::build_json([&](JsonObject root) {
      root["title"] = it.title;
      root["message"] = msg;
      root["priority"] = plogic::alert_priority(it.title, it.trip);
      if (with_url) root["extras"]["client::notification"]["click"]["url"] = click;
    });
  };
  // A message that does not fit is never cut inside the JSON; without the link, then with a shorter text.
  bool fits = p.sender.set_body(build(with_click).c_str());
  if (!fits) fits = p.sender.set_body(build(false).c_str());
  if (!fits) {
    msg[160] = '\0';
    fits = p.sender.set_body(build(false).c_str());
  }
  if (!fits) {
    ESP_LOGE(PX_TAG, "alert too long, not sent: %s", it.title);
    p.alerts.result(413, now, 0, false);
    return;
  }
  p.sender.send();
}

// ---------------------------------------------------------------------------------------------------------------
// After every decision: the public Relay switch shows the commanded state. The switch drops a repeated state, so a
// denied web ON (state unchanged) is sent to the web page and the API again through the controller registry; the
// page then shows OFF at once instead of after a reload.
inline void publish_relay_() {
  bool cmd = P().ctrl.cmd;
  bool same = id(relay).state == cmd;
  id(relay).publish_state(cmd);
#ifdef USE_CONTROLLER_REGISTRY
  if (same) ControllerRegistry::notify_switch_update(&id(relay));
#endif
}

inline void log_last_() {
  auto &p = P();
  if (!p.ctrl.have_last) return;
  char buf[96];
  plogic::Controller::entry_text(p.ctrl.last, buf, sizeof(buf));
  if (p.ctrl.last.accepted) {
    ESP_LOGI(PX_TAG, "relay: %s", buf);
  } else {
    ESP_LOGW(PX_TAG, "relay: %s", buf);
  }
}

inline bool on_loop_task_() {
  auto &p = P();
  return p.loop_task == nullptr || xTaskGetCurrentTaskHandle() == p.loop_task;
}

namespace hist_ns {
inline void step_reseed(bool relay_edge);  // a relay edge or a calibration change: no load step across it (local history below)
}

#include "glue/ctl.h"

inline void identify() { P().identify_until = now_ms() + 15000; }

// SSH relay command, run by the main loop. action: 0 off, 1 on, 2 toggle against the current state. age_ms:
// how long ago the command was given. A start older than the last OFF decision is refused (a newer stop wins).
// Returns whether the request was accepted.
inline bool ssh_relay(int action, uint32_t age_ms) {
  auto &p = P();
  bool on = action == 2 ? !p.ctrl.cmd : action == 1;
  uint64_t now = now_ms();
  if (on && p.ctrl.last_off_req != 0 && now - p.ctrl.last_off_req <= age_ms) return false;
  return request(on, Source::USER, plogic::Via::SSH).accepted;
}

#include "glue/maint.h"

// Short button press: toggle, or cancel a pending power cycle return (plogic::Controller::button_press).
inline void button_press() {
  auto &p = P();
  if (!api_key_set() && !p.ctrl.cmd) {  // On a unit without its key the press opens the enrollment window
    enroll_start();
    identify();
    return;
  }
  snap_();
  p.ctrl.button_press(now_ms(), ctx(), p.io);
  after_();
}

inline void power_cycle() {
  auto &p = P();
  float s = id(cycle_off_time).state;
  uint32_t ms = (std::isnan(s) || s < 1.0f) ? 1000 : (uint32_t) (s * 1000.0f);
  snap_();
  Decision d = p.ctrl.power_cycle(Source::CYCLE, ms, now_ms(), ctx(), p.io);
  if (!d.accepted) ESP_LOGW(PX_TAG, "power cycle refused: %s", plogic::reason_text(d.reason));
  after_();
}

// "Reset trip".
inline void reset_trip() {
  auto &p = P();
  snap_();
  Decision d = p.ctrl.reset_trip(now_ms(), ctx(), p.in.t, id(temp_limit).state, p.io);
  log_last_();
  if (d.accepted) {
    p.trace.reset();  // the readings of that trip go with its latch
    alert("trip reset", "Trip latch reset by user; the relay stays off until switched on");
  }
}

// One-shot timer.
inline void timer_start() {
  auto &p = P();
  float m = id(timer_minutes).state;
  uint32_t ms = (uint32_t) minutes_ms(m);
  bool on = id(timer_action).active_index().value_or(0) == 0;
  snap_();
  plogic::Ctx c = ctx();
  Decision d = ms == 0 ? Decision{false, Reason::NOT_ON} : p.ctrl.start_timer(on, ms, now_ms(), p.io, &c);
  if (d.accepted) {
    ESP_LOGI(PX_TAG, "timer: relay %s in %.0f min", on ? "on" : "off", m);
  } else {
    ESP_LOGW(PX_TAG, "timer refused: %s", ms == 0 ? "no time set" : plogic::reason_text(d.reason));
    log_last_();
  }
}
inline void timer_cancel() {
  bool saved = true;
  if (!P().ctrl.cancel_timer(P().io, &saved)) return;
  if (saved) {
    ESP_LOGI(PX_TAG, "timer cancelled");
  } else {
    ESP_LOGW(PX_TAG, "timer cancelled, timed-run flag not cleared (save failed): a reset before the relay goes off "
                     "keeps it off");
  }
}
inline void cancel_pending_on() {
  if (P().ctrl.cancel_pending_on(now_ms(), P().io)) ESP_LOGI(PX_TAG, "pending ON cancelled; the relay stays off");
}

inline bool fault(uint8_t bit) { return (P().prot.bits & bit) != 0; }

// ---------------------------------------------------------------------------------------------------------------
// Protection: evaluated on every meter frame and on the 1 s tick.
// Failed heap allocations since boot.
inline std::atomic<uint32_t> &alloc_failures_() {
  static std::atomic<uint32_t> n{0};
  return n;
}
inline void alloc_failed_cb_(size_t, uint32_t, const char *) { alloc_failures_().fetch_add(1); }
inline void save_took_(uint32_t ms) {
  auto &d = P().diag;
  if (ms > d.save_max_ms) d.save_max_ms = ms;
}

inline void eval_protection_(uint64_t now) {
  auto &p = P();
  if (p.diag.prot_last_ms != 0 && now - p.diag.prot_last_ms > p.diag.prot_gap_max_ms) {
    p.diag.prot_gap_max_ms = (uint32_t) (now - p.diag.prot_last_ms);
  }
  p.diag.prot_last_ms = now;
  plogic::Limits l = plogic::effective(limits());
  uint8_t prev = p.prev_faults;
  uint8_t b = p.prot.evaluate(p.in, l, now);
  p.prev_faults = b;
  bool tripped = false;
  if (b && p.ctrl.cmd) {
    snap_();
    // The relay opens first, then the readings before the trip are frozen (plogic::trip_traced).
    tripped = plogic::trip_traced(p.ctrl, p.trace, b, p.in.v, p.in.i, p.in.w, p.in.t, epoch_now(),
                                  id(voltage_auto_recovery).state, now, ctx(), p.io, p.in.frame_ms);
    after_();
    if (tripped) {
      p.cnt.trips++;
      p.cnt.check = plogic::cnt_check(p.cnt);
      p.cnt_pref.save(&p.cnt);
    }
  }
  uint8_t rising = b & (uint8_t) ~prev;
  if (!rising) return;
  if (!tripped) p.ctrl.fault_rise_off(rising);
  const char *state = tripped ? "Relay off, trip latched" : "Relay was off";
  char buf[160];
  if (rising & plogic::F_OVERLOAD) {
    ESP_LOGW(PX_TAG, "overload: power %.1f W (limit %.0f W), current %.3f A (limit %.1f A)", p.in.w, l.p_lim, p.in.i,
             l.i_lim);
    snprintf(buf, sizeof(buf), "%s: power %.0f W (limit %.0f W), current %.2f A (limit %.1f A)", state, p.in.w,
             l.p_lim, p.in.i, l.i_lim);
    alert("overload", buf, true, true);
  }
  if (rising & plogic::F_OVERHEAT) {
    ESP_LOGW(PX_TAG, "overtemperature: %.1f C (limit %.0f C)", p.in.t, l.t_lim);
    snprintf(buf, sizeof(buf), "%s: temperature %.1f C (limit %.0f C)", state, p.in.t, l.t_lim);
    alert("overheating", buf, true, true);
  }
  if (rising & plogic::F_OVERVOLT) {
    ESP_LOGW(PX_TAG, "overvoltage: %.1f V (limit %.0f V)", p.in.v, l.v_high);
    snprintf(buf, sizeof(buf), "%s: voltage %.1f V (limit high %.0f V)", state, p.in.v, l.v_high);
    alert("overvoltage", buf, true, true);
  }
  if (rising & plogic::F_UNDERVOLT) {
    ESP_LOGW(PX_TAG, "undervoltage: %.1f V (limit %.0f V)", p.in.v, l.v_low);
    snprintf(buf, sizeof(buf), "%s: voltage %.1f V (limit low %.0f V)", state, p.in.v, l.v_low);
    alert("undervoltage", buf, true, true);
  }
  if (rising & plogic::F_METER) {
    float age = (float) (now - p.in.frame_ms) / 1000.0f;
    float tage = (float) (now - p.in.temp_ms) / 1000.0f;
    ESP_LOGW(PX_TAG, "meter fault: meter frame %.0f s old%s, temperature %.0f s old (%.1f C)", age,
             p.in.frozen() ? " (frozen)" : "", tage, p.in.t);
    snprintf(buf, sizeof(buf), "%s: meter reading %.0f s old%s, temperature %.0f s old (%.1f C)", state, age,
             p.in.frozen() ? " and frozen" : "", tage, p.in.t);
    alert("meter fault", buf, true, true);
  }
}

// ---------------------------------------------------------------------------------------------------------------
// Meter frames. The BL0942 publishes voltage, current, power, energy and frequency in this order on each poll;
// a frame is V, I and W of one poll, all finite.
inline void on_voltage(float x) {
  auto &p = P();
  p.fv = x;
  p.fv_set = true;
  if (!plogic::meter_trusted(now_ms())) return;
  p.vwin.add(x);
  // Sag and surge counters and their in-progress flags: saved together from the fast tick.
  if (p.vq.frame(x, id(sag_threshold).state, id(surge_threshold).state, true)) {
    p.vq_dirty = true;
    if (p.vq.r.sag_active && x < id(sag_threshold).state) {
      ESP_LOGW(PX_TAG, "voltage sag: %.1f V (threshold %.0f V)", x, id(sag_threshold).state);
    }
    if (p.vq.r.surge_active && x > id(surge_threshold).state) {
      ESP_LOGW(PX_TAG, "voltage surge: %.1f V (threshold %.0f V)", x, id(surge_threshold).state);
    }
  }
}
inline void on_current(float x) {
  P().fi = x;
  P().fi_set = true;
}

namespace hist_ns {
inline void power_frame(float w, uint64_t now, bool trusted);
}

inline void period_check_(const ESPTime &t);  // glue/energy.h
inline void on_power(float w) {
  auto &p = P();
  bool complete = p.fv_set && p.fi_set;
  p.fv_set = p.fi_set = false;
  uint64_t now = now_ms();
  // An overdue meter is checked before the frame is taken in, with the relay on or off: a late frame must not erase
  // the gap before it (on: the trip; off: the cancel of the pending ONs and the alert).
  if (now - p.in.frame_ms > plogic::METER_FAULT_MS) eval_protection_(now);
  if (!complete || !p.in.on_frame(p.fv, p.fi, w, now)) return;
  p.trace.sample(now, p.in);  // before the protection check, so a tripping frame is in the trace
  eval_protection_(now);
  plogic::Ctx c = ctx();
  Decision d{};
  plogic::Limits l = plogic::effective(limits());
  snap_();
  if (p.ctrl.recovery_frame(p.in.v, l.v_low, l.v_high, id(voltage_auto_recovery).state, now, c, p.io, d)) {
    after_();
    if (d.accepted) {
      ESP_LOGI(PX_TAG, "voltage in range for 30 s: relay on (auto recovery)");
      alert("voltage recovered", "Relay on: voltage back in range for 30 s");
    }
  }
  float thr = id(standby_threshold).state;
  uint32_t delay = (uint32_t) minutes_ms(id(standby_delay).state);
  if (p.standby.frame(id(standby_off).state, p.ctrl.cmd, w, thr, delay, now)) {
    request(false, Source::STANDBY);
    char buf[120];
    snprintf(buf, sizeof(buf), "Relay off: power below %.1f W for %.0f min", thr, id(standby_delay).state);
    ESP_LOGI(PX_TAG, "standby: %s", buf);
    alert("standby off", buf);
  }
  float at = id(alert_power_threshold).state;
  bool trusted = plogic::meter_trusted(now);
  if (trusted && p.palert.frame(w, at)) {
    char buf[120];
    snprintf(buf, sizeof(buf), "Power %.0f W is above the alert threshold %.0f W", std::fabs(w), at);
    alert("power", buf);
  }
  float mins = 0;
  uint64_t rp = 0;
  if (p.done.frame(id(done_alert).state, p.ctrl.cmd, w, id(done_run_power).state, id(done_idle_power).state,
                   (uint32_t) minutes_ms(id(done_idle_time).state), p.acct.c.pulses, now, mins, rp)) {
    char buf[120];
    double kwh = (double) rp / plogic::PULSES_PER_KWH;
    ESP_LOGI(PX_TAG, "appliance done: %.0f min, %.3f kWh", mins, kwh);
    snprintf(buf, sizeof(buf), "Appliance done: ran %.0f min, used %.3f kWh", mins, kwh);
    alert("appliance done", buf);
  }
  if (p.lwo.frame(p.ctrl.cmd, p.ctrl.last_off_ms, w, p.fi, now)) {
    char buf[160];
    snprintf(buf, sizeof(buf),
             "Relay commanded off, but the meter shows %.1f W, %.3f A for 10 s (load evidence, not proof of a "
             "welded contact)", w, p.fi);
    ESP_LOGW(PX_TAG, "load detected while off: %s", buf);
    alert("load detected while off", buf, true, true);  // priority 8, like a trip
  }
  if (trusted && p.negp.frame(p.ctrl.cmd, w, now)) {
    char buf[120];
    snprintf(buf, sizeof(buf), "Power below -5 W for 60 s with the relay on (%.1f W): check wiring or calibration", w);
    ESP_LOGW(PX_TAG, "%s", buf);
    alert("negative power", buf);
  }
  // The threshold is learned from the runs with the load (larger of the set threshold and half the median run
  // minimum); until 3 runs are learned the set threshold alone counts.
  if (!id(expected_load).state && p.run_min.active) p.run_min.drop();  // switched off mid-run
  if (trusted && id(expected_load).state) {
    p.run_min.frame(p.ctrl.cmd, p.on_since, w, now);
    if (p.run_min.segment(now, id(expected_load_threshold).state, p.learn)) {
      p.learn_pref.save(&p.learn);
      ESP_LOGI(PX_TAG, "expected load: 6 h minimum learned (%u runs)", (unsigned) p.learn.n);
    }
  }
  float lthr = plogic::load_alarm_threshold(id(expected_load_threshold).state, p.learn);
  if (trusted && std::isfinite(lthr) &&
      p.labs.frame(id(expected_load).state, p.ctrl.cmd, p.on_since, w, lthr,
                   (uint32_t) minutes_ms(id(expected_load_delay).state), now)) {
    char buf[160];
    snprintf(buf, sizeof(buf), "Relay on, but the load stays below %.1f W (%s) for %.0f min (%.1f W): unplugged "
             "or not started?", lthr,
             p.learn.n >= plogic::LEARN_RUNS && !(lthr <= id(expected_load_threshold).state) ? "learned" : "set",
             id(expected_load_delay).state, w);
    ESP_LOGW(PX_TAG, "%s", buf);
    alert("expected load absent", buf);
  }
  // Every segment in which the alert is active stays out of learning (RunMin::segment clears the mark at each
  // segment end). A segment or run that ends before the alert fires is learned only when its minimum is not below
  // the alert threshold in effect (RunMin::usable_).
  if (p.labs.alerted) p.run_min.alerted = true;
  if (trusted) {
    // A peak belongs to the day of its clock reading: a new day starts first, or the next rollover clears it.
    auto at_peak = id(ntp_time).now();
    if (at_peak.is_valid() && plogic::day_key(at_peak.year, at_peak.month, at_peak.day_of_month) > p.acct.c.day_key)
      period_check_(at_peak);
    p.acct.peak(w, at_peak.is_valid() ? at_peak.timestamp : 0);
  }
  hist_ns::power_frame(w, now, trusted);
}

namespace hist_ns {
inline bool save_open();
}

// Checkpoint: totals, extra values, open history buckets and the sag/surge record, each saved
// and synced; the saved time and the clean state change only when every part is in flash. A failed part stays dirty
// and is written again at the next checkpoint.
namespace hist_ns {
inline void nvs_tick_();
}
constexpr uint32_t HOPEN_BYTES = 4 + 3 * sizeof(plogic::Bucket);  // sizeof(HistOpen), checked in glue/hist_open.h
inline void save_checkpoint_() {
  auto &p = P();
  if (!p.acct_ready) return;
  // Only with room for every part plus the reserve of the control records (fresh numbers).
  hist_ns::nvs_tick_();
  uint32_t need = plogic::nvs_entries(sizeof(plogic::Checkpoint)) + plogic::nvs_entries(sizeof(plogic::Extra)) +
                  plogic::nvs_entries(HOPEN_BYTES) + (p.vq_dirty ? plogic::nvs_entries(sizeof(plogic::VqRecord)) : 0) +
                  plogic::NVS_FREE_RESERVE;
  if (!p.nvs_known || p.nvs_free < need) {
    p.cp_failures++;
    ESP_LOGW(PX_TAG, "checkpoint skipped: %u free NVS entries, %u needed (%u in a row)", (unsigned) p.nvs_free,
             (unsigned) need, (unsigned) p.cp_failures);
    return;
  }
  // One generation for both records: a boot that finds them different knows they are from different saves. Every
  // attempt takes a new one (24 bits), never one of the two records loaded at boot: parts of two failed attempts
  // never carry the same number.
  static uint32_t attempt = plogic::cp_gen(p.acct.c.flags);
  do {
    attempt = (attempt + 1u) & 0xFFFFFFu;
  } while (attempt == plogic::cp_gen(p.acct.c.flags) || attempt == plogic::cp_gen(p.acct.x.flags));
  const uint32_t gen = attempt;
  plogic::Checkpoint c = p.acct.c;
  c.flags = plogic::cp_with_gen(c.flags, gen);
  plogic::Extra x = p.acct.x;
  x.saved_epoch = epoch_now();
  x.flags = plogic::cp_with_gen(x.flags, gen);
  bool ok = p.cp_pref.save(&c) && p.cp_pref.sync();
  ok = p.extra_pref.save(&x) && p.extra_pref.sync() && ok;
  ok = hist_ns::save_open() && ok;
  if (p.vq_dirty) {
    bool v = p.vq_pref.save(&p.vq.r) && p.vq_pref.sync();
    if (v) p.vq_dirty = false;
    ok = v && ok;
  }
  if (ok) {
    p.acct.c.flags = c.flags;
    p.acct.x.flags = x.flags;
    p.acct.x.saved_epoch = x.saved_epoch;
    p.acct.saved();
    p.cp_failures = 0;
    p.cp_ok_ms = now_ms();
  } else {
    p.cp_failures++;
    ESP_LOGW(PX_TAG, "checkpoint not saved (%u in a row)", (unsigned) p.cp_failures);
  }
}

namespace hist_ns {
inline void collect_(const ESPTime &now);
inline void energy_minute(uint64_t ms, int64_t epoch, bool dated, bool back, uint32_t d);  // minute energy (history below)
}

#include "glue/energy.h"

// NTC: the reading and the ADC voltage behind it (rail check).
inline void on_temperature(float t) {
  auto &p = P();
  uint64_t now = now_ms();
  // The same for an overdue temperature before the reading is taken in.
  if (now - p.in.temp_ms > plogic::TEMP_FAULT_MS) eval_protection_(now);
  if (!p.in.on_temp(t, id(ntc_adc).state, now)) {
    ESP_LOGW(PX_TAG, "temperature %.1f C (NTC %.3f V) rejected", t, id(ntc_adc).state);
    return;
  }
  auto at_peak = id(ntp_time).now();
  if (at_peak.is_valid() && plogic::day_key(at_peak.year, at_peak.month, at_peak.day_of_month) > p.acct.c.day_key)
    period_check_(at_peak);
  p.acct.peak_temp(t);
}

inline void on_time_sync() {
  P().last_sync_ms = now_ms();
  P().last_sync_epoch = epoch_now();
}

// ---------------------------------------------------------------------------------------------------------------
// Network observer: one ping per 30 s to the target (empty = off). The plug and the target share the same
// access point, so a timeout cannot tell a hung router from a lost radio: the observer only reports. After N failed
// pings in a row one alert "network lost", on the first answer after that one alert "network back". It never
// switches the relay. 5 min boot grace; "Watchdog pause" stops it for planned network work.
#include "glue/watchdog.h"

// ---------------------------------------------------------------------------------------------------------------
// Local history. RAM: 1 h of 10 s power bins since boot, 48 hour, 62 day and 24 month buckets (kWh, EUR) with
// missing and partial flags. Each closed bucket is written once into its own slot (key % N) in the NVS namespace
// "plughist1", with a check; the open buckets are saved with the energy checkpoint. Energy counted without a valid
// clock is not put into any bucket (it is kept as unpriced energy). Hour keys are UTC hours, day keys local dates
// (days since 1970-01-01), month keys year * 12 + month - 1.
// The previous image's history (one blob, format version 1, zero-filled gaps) is converted once.
#include "glue/hist_types.h"
static const uint32_t HIST_VERSION = 1;

constexpr uint32_t HOPEN_VERSION = 1;
#include "glue/hist_open.h"
static_assert(sizeof(HistOpen) == HOPEN_BYTES, "checkpoint room estimate");

struct Hist {
  Mutex mu;  // series and ring, between the main loop and the web and SSH tasks
  Mutex fmt_mu;  // one formatter at a time (busy answer otherwise)
  plogic::Series<48> hours;
  plogic::Series<62> days;
  plogic::Series<24> months;
  plogic::PowerRing ring;
  plogic::StepLog steps;  // the last load steps since boot
  plogic::MinuteLog minutes;  // energy of the last completed minutes since boot
  nvs_handle_t nvs{0};
  bool nvs_ok{false};
  bool ready{false};
  bool have_base{false};
  bool boot{true};  // no counted tick since boot: the energy between the last checkpoint and the reset is lost
  bool lost{false};  // energy dropped by ticks without a synced clock since the last counted tick
  uint64_t last_pulses{0};
  uint64_t last_unpriced{0};  // undated pulses (Extra::unpriced) at the last tick
  double last_eur{0.0};
  uint32_t write_fail{0};
  union Copy {
    plogic::Bucket b[62];
    plogic::PowerBin pb[plogic::PowerRing::N];
  };
  Copy copy;  // formatter copy (under fmt_mu)
};

inline Hist &hist() {
  static Hist h;
  return h;
}

inline bool month_partial_() {
  auto &h = hist();
  LockGuard g(h.mu);
  return (h.months.b[23].flags & (plogic::B_PARTIAL | plogic::B_MISSING)) != 0;
}

namespace hist_ns {

inline uint32_t day_key_(const ESPTime &t) { return (uint32_t) plogic::days_from_civil(t.year, t.month, t.day_of_month); }
inline uint32_t month_key_(const ESPTime &t) { return (uint32_t) (t.year * 12 + t.month - 1); }

// NVS entries, every 60 s and before every checkpoint and history slot (the one-time conversion at setup counts
// once before its slots). A failed count leaves them unknown, so no write is taken on an earlier count.
inline void nvs_tick_() {
  auto &p = P();
  p.nvs_known = false;
  nvs_stats_t st;
  if (nvs_get_stats(nullptr, &st) != ESP_OK) return;
  p.nvs_used = (uint32_t) st.used_entries;
  p.nvs_free = (uint32_t) st.available_entries;  // free_entries includes the reserved page
  p.nvs_known = true;
}

#include "glue/hist_slots.h"

template<int N> inline void load_series_(char kind, plogic::Series<N> &s, const plogic::Bucket &open) {
  auto &h = hist();
  plogic::Bucket got[N];
  int n = 0;
  for (uint32_t slot = 0; slot < (uint32_t) N && h.nvs_ok; slot++) {
    char name[8];
    slot_name_(kind, slot, name);
    plogic::SlotRec r{};
    size_t len = sizeof(r);
    if (nvs_get_blob(h.nvs, name, &r, &len) == ESP_OK && len == sizeof(r) && plogic::slot_ok(r, slot, N)) {
      got[n++] = r.b;
    }
  }
  // The open bucket continues after the reboot: the minutes before the last checkpoint are lost, so it is partial.
  // A sealed slot that is the newest stays as it was sealed.
  if (s.rebuild(got, n, open)) s.b[N - 1].flags |= plogic::B_PARTIAL;
}

inline void setup(const HistOpen &open) {
  auto &h = hist();
  h.nvs_ok = nvs_open("plughist1", NVS_READWRITE, &h.nvs) == ESP_OK;
  if (!h.nvs_ok) ESP_LOGE(PX_TAG, "history: NVS namespace not opened, history kept in RAM only");
  nvs_tick_();  // The free entries are known before the conversion writes
  convert_v1_();
  {
    LockGuard g(h.mu);
    load_series_<48>('h', h.hours, open.h);
    load_series_<62>('d', h.days, open.d);
    load_series_<24>('m', h.months, open.m);
  }
  h.ready = true;
}

inline bool save_open() {
  auto &h = hist();
  if (!h.ready) return true;
  HistOpen o;
  {
    LockGuard g(h.mu);
    o = HistOpen{HOPEN_VERSION, h.hours.b[47], h.days.b[61], h.months.b[23]};
  }
  return P().open_pref.save(&o) && P().open_pref.sync();
}

// A complete meter frame: trusted ones into the 10 s bins; every one to the load step log (an untrusted one re-seeds
// it, as do a missing frame, a relay edge and a calibration change).
inline void power_frame(float w, uint64_t now, bool trusted) {
  auto &h = hist();
  LockGuard g(h.mu);
  if (trusted) h.ring.frame(w, now);
  h.steps.feed(now, w, trusted);
}
inline void step_reseed(bool relay_edge) {
  auto &h = hist();
  LockGuard g(h.mu);
  if (relay_edge) {
    h.steps.edge(now_ms());
  } else {
    h.steps.reseed(now_ms());
  }
}
// Every energy acquisition: the accounting's pulse delta and timestamp (glue/energy.h).
inline void energy_minute(uint64_t ms, int64_t epoch, bool dated, bool back, uint32_t d) {
  auto &h = hist();
  LockGuard g(h.mu);
  h.minutes.feed(ms, epoch, dated, back, d);
}
inline void minutes_clear() {
  auto &h = hist();
  LockGuard g(h.mu);
  h.minutes.clear(plogic::MinuteClear::CALIBRATION);
}

// 10 s tick: energy and cost since the last collection into the open buckets; closed buckets to their slots. Also
// called at each dated pulse acquisition with its own clock reading (glue/energy.h), so pulses read before an hour,
// day or month boundary stay in the bucket of their acquisition.
inline void collect_(const ESPTime &now) {
  auto &h = hist();
  auto &p = P();
  if (!h.ready || !p.acct_ready) return;
  uint64_t pulses = p.acct.c.pulses;
  double eur = p.acct.c.cost;
  // Undated pulses since the last tick (no valid clock at their acquisition): in no bucket, also when the clock is
  // synced again at this tick.
  uint64_t missed = h.have_base ? p.acct.x.unpriced - h.last_unpriced : 0;
  h.last_unpriced = p.acct.x.unpriced;
  if (!h.have_base || !now.is_valid() || p.sched.clock != plogic::ClockState::SYNCED) {
    // Not counted: energy since the last tick is in no bucket. Only when pulses came is anything lost; it may belong
    // to the buckets open at the loss (no tick advances them meanwhile), so they are partial. Before the first counted
    // tick of a boot the newest bucket is the rebuilt one (already partial) or a sealed slot (stays as sealed).
    if (h.have_base && pulses != h.last_pulses) {
      h.lost = true;
      if (!h.boot) {
        LockGuard g(h.mu);
        h.hours.b[47].flags |= plogic::B_PARTIAL;
        h.days.b[61].flags |= plogic::B_PARTIAL;
        h.months.b[23].flags |= plogic::B_PARTIAL;
      }
    }
    h.last_pulses = pulses;
    h.last_eur = eur;
    h.have_base = true;
    return;
  }
  uint64_t delta = pulses - h.last_pulses;
  double dk = (double) (delta > missed ? delta - missed : 0) / plogic::PULSES_PER_KWH;
  double de = eur - h.last_eur;
  h.last_pulses = pulses;
  h.last_eur = eur;
  if (!(de > 0.0)) de = 0.0;
  plogic::Bucket ch{}, cd{}, cm{};
  bool bh, bd, bm;
  {
    LockGuard g(h.mu);
    // Undated energy in this interval may belong to the buckets open at the last tick or to the ones this tick
    // opens: both are partial (as for energy dropped by ticks without a synced clock).
    if (missed) {
      h.lost = true;
      if (!h.boot) {
        h.hours.b[47].flags |= plogic::B_PARTIAL;
        h.days.b[61].flags |= plogic::B_PARTIAL;
        h.months.b[23].flags |= plogic::B_PARTIAL;
      }
    }
    bh = h.hours.advance((uint32_t) (now.timestamp / 3600), ch);
    bd = h.days.advance(day_key_(now), cd);
    bm = h.months.advance(month_key_(now), cm);
    // The first counted tick after a boot (the energy before the reset since the last checkpoint is lost) or after
    // ticks without a synced clock that dropped energy (it may belong here): the buckets it goes into are partial.
    if (h.boot || h.lost) {
      h.hours.b[47].flags |= plogic::B_PARTIAL;
      h.days.b[61].flags |= plogic::B_PARTIAL;
      h.months.b[23].flags |= plogic::B_PARTIAL;
      h.boot = h.lost = false;
    }
    h.hours.add(dk, de);
    h.days.add(dk, de);
    h.months.add(dk, de);
  }
  if (bh) write_slot_('h', 48, ch);
  if (bd) write_slot_('d', 62, cd);
  if (bm) write_slot_('m', 24, cm);
}

inline void tick() {
  auto &h = hist();
  {
    LockGuard g(h.mu);
    h.ring.tick(now_ms());
  }
  collect_(id(ntp_time).now());
}

inline int missing() {
  auto &h = hist();
  LockGuard g(h.mu);
  return h.hours.missing() + h.days.missing() + h.months.missing();
}
inline float coverage() {
  auto &h = hist();
  LockGuard g(h.mu);
  int used = 0, miss = 0;
  for (const auto &b : h.hours.b) {
    if (b.key == 0) continue;
    used++;
    miss += (b.flags & plogic::B_MISSING) ? 1 : 0;
  }
  return used ? 100.0f * (float) (used - miss) / (float) used : NAN;
}

template<int N> inline void copy_series_(const plogic::Series<N> &s) {
  auto &h = hist();
  LockGuard g(h.mu);
  memcpy(h.copy.b, s.b, sizeof(s.b));
}

inline void write_buckets_(AsyncResponseStream *st, const char *series, const plogic::Bucket *b, int n) {
  st->printf("{\"series\":\"%s\",\"items\":[", series);
  bool first = true;
  for (int i = 0; i < n; i++) {
    if (b[i].key == 0) continue;
    if (b[i].flags & plogic::B_MISSING) {
      st->printf("%s{\"k\":%u,\"kwh\":null,\"eur\":null,\"f\":%u}", first ? "" : ",", (unsigned) b[i].key,
                 (unsigned) b[i].flags);
    } else {
      st->printf("%s{\"k\":%u,\"kwh\":%.4f,\"eur\":%.4f,\"f\":%u}", first ? "" : ",", (unsigned) b[i].key,
                 (double) b[i].kwh, (double) b[i].eur, (unsigned) b[i].flags);
    }
    first = false;
  }
  st->print("]}");
}

// GET /history.json?series=power|hour|day|month: one series at a time, copied under the lock and formatted after it.
// The power answer also lists the last load steps (oldest first, "ms" since boot like "uptime_ms") and the energy of
// the last completed minutes (newest first, "utc_s" the UTC start of the minute) after "open_utc_s", the open minute
// (null when none) they count back from, and "cleared", the last clear that dropped minutes: "utc_s" the newest minute
// it dropped, "mask" the dropped minutes back from it (bit k: k minutes before, bit 0 always set) and "why"
// "calibration" or "clock" (null when none since boot). The copies are on the stack.
inline void write_json(AsyncResponseStream *st, const std::string &series) {
  auto &h = hist();
  if (series == "power") {
    int count, ns, nm;
    bool open;
    int64_t open_min, clear_min;
    plogic::MinuteClear clear_why;
    unsigned clear_mask;
    plogic::LoadStep steps[plogic::StepLog::N];
    plogic::Minute mins[plogic::MinuteLog::N];
    {
      LockGuard g(h.mu);
      count = h.ring.count;
      for (int k = 0; k < count; k++) h.copy.pb[k] = h.ring.at(k);
      ns = h.steps.count;
      for (int k = 0; k < ns; k++) steps[k] = h.steps.at(k);
      nm = h.minutes.count;
      for (int k = 0; k < nm; k++) mins[k] = h.minutes.at(k);
      open = h.minutes.open;
      open_min = h.minutes.ring[h.minutes.head].utc_minute;
      clear_min = h.minutes.clear_minute;
      clear_why = h.minutes.clear_why;
      clear_mask = h.minutes.clear_mask;
    }
    st->printf("{\"series\":\"power\",\"step_s\":10,\"uptime_ms\":%" PRIu64 ",\"items\":[", now_ms());
    for (int k = 0; k < count; k++) {
      const auto &b = h.copy.pb[k];
      if (b.flags & plogic::PB_MISSING) {
        st->printf("%snull", k ? "," : "");
      } else {
        st->printf("%s[%.1f,%u,%u]", k ? "," : "", (double) b.dw / 10.0, (unsigned) b.n, (unsigned) b.flags);
      }
    }
    st->print("],\"steps\":[");
    for (int k = 0; k < ns; k++) {
      st->printf("%s{\"seq\":%u,\"ms\":%" PRIu64 ",\"from_w\":%d,\"to_w\":%d}", k ? "," : "", (unsigned) steps[k].seq,
                 steps[k].ms, (int) steps[k].from_w, (int) steps[k].to_w);
    }
    if (open) {
      st->printf("],\"open_utc_s\":%" PRId64 ",\"minutes\":[", open_min * 60);
    } else {
      st->print("],\"open_utc_s\":null,\"minutes\":[");
    }
    for (int k = 0; k < nm; k++) {
      st->printf("%s{\"utc_s\":%" PRId64 ",\"wh\":%.3f,\"f\":%u}", k ? "," : "", mins[k].utc_minute * 60,
                 plogic::minute_wh(mins[k].pulses), mins[k].partial ? (unsigned) plogic::B_PARTIAL : 0u);
    }
    if (clear_why == plogic::MinuteClear::NONE) {
      st->print("],\"cleared\":null}");
    } else {
      st->printf("],\"cleared\":{\"utc_s\":%" PRId64 ",\"mask\":%u,\"why\":\"%s\"}}", clear_min * 60, clear_mask,
                 clear_why == plogic::MinuteClear::CALIBRATION ? "calibration" : "clock");
    }
  } else if (series == "day") {
    copy_series_<62>(h.days);
    write_buckets_(st, "day", h.copy.b, 62);
  } else if (series == "month") {
    copy_series_<24>(h.months);
    write_buckets_(st, "month", h.copy.b, 24);
  } else {
    copy_series_<48>(h.hours);
    write_buckets_(st, "hour", h.copy.b, 48);
  }
}

}  // namespace hist_ns

// Decision log (last 16 relay decisions, RAM only): a copy of the entries is taken in the main loop every 10 s and
// formatted by the web or SSH task (GET /decisions, "events").
struct DecisionLog {
  Mutex mu;
  plogic::LogEntry e[16]{};
  uint8_t n{0};
  uint64_t at{0};
  void refresh() {
    auto &c = P().ctrl;
    LockGuard g(this->mu);
    for (int k = 0; k < c.log_n; k++) this->e[k] = c.log[(c.log_head + 16 - c.log_n + k) % 16];
    this->n = c.log_n;
    this->at = now_ms();
  }
  static void line_(const plogic::LogEntry &x, char *b, size_t n) {
    char txt[96], when[24] = "";
    plogic::Controller::entry_text(x, txt, sizeof(txt));
    if (x.at.epoch > 0) ESPTime::from_epoch_local((time_t) x.at.epoch).strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S");
    snprintf(b, n, "#%u %s up %.0f s: %s (%.1f V, %.2f A, %.0f W, %.1f C)", (unsigned) x.seq, when[0] ? when : "-",
             (double) x.ms / 1000.0, txt, x.at.v, x.at.i, x.at.w, x.at.t);
  }
  // The entries are copied under the lock (short), formatted and sent without it. Unknown readings are
  // null, so a real -1 W stays distinguishable.
  void write_json(AsyncResponseStream *s) {
    std::unique_ptr<plogic::LogEntry[]> copy(new (std::nothrow) plogic::LogEntry[16]);  // no static RAM
    if (!copy) {
      s->print("{\"error\":\"no memory\"}");
      return;
    }
    uint8_t n;
    uint64_t at;
    {
      LockGuard g(this->mu);
      n = this->n;
      at = this->at;
      memcpy(copy.get(), this->e, sizeof(this->e));
    }
    s->printf("{\"boot\":\"%04x\",\"uptime_ms\":%" PRIu64 ",\"decisions\":[", (unsigned) P().boot_id, at);
    for (int k = 0; k < n; k++) {
      const auto &x = copy[k];
      char txt[96], v[16], i[16], w[16], t[16];
      plogic::Controller::entry_text(x, txt, sizeof(txt));
      auto num = [](char *b, size_t m, float val, const char *fmt) {
        if (std::isfinite(val)) {
          snprintf(b, m, fmt, (double) val);
        } else {
          snprintf(b, m, "null");
        }
      };
      num(v, sizeof(v), x.at.v, "%.1f");
      num(i, sizeof(i), x.at.i, "%.3f");
      num(w, sizeof(w), x.at.w, "%.1f");
      num(t, sizeof(t), x.at.t, "%.1f");
      s->printf("%s{\"seq\":%u,\"ms\":%" PRIu64 ",\"epoch\":%" PRId64 ",\"text\":\"%s\",\"v\":%s,\"i\":%s,\"w\":%s,"
                "\"t\":%s}",
                k ? "," : "", (unsigned) x.seq, x.ms, x.at.epoch, txt, v, i, w, t);
    }
    s->print("]}");
  }
};

inline DecisionLog &dlog() {
  static DecisionLog l;
  return l;
}

// Alert queue summary for the SSH "alerts" command, made in the main loop every 10 s.
struct AlertView {
  Mutex mu;
  char text[640]{};
  void refresh() {
    auto &q = P().alerts;
    char buf[sizeof(this->text)];
    int len = snprintf(buf, sizeof(buf), "queued %d, sent %u, unconfirmed %u, dropped %u\r\n", q.count(),
                       (unsigned) q.sent, (unsigned) q.uncertain, (unsigned) q.dropped);
    uint64_t now = now_ms();
    for (const auto &it : q.q) {
      if (!it.used || len < 0 || (size_t) len >= sizeof(buf)) continue;
      long wait = it.next_ms > now ? (long) ((it.next_ms - now) / 1000) : 0;
      len += snprintf(buf + len, sizeof(buf) - len, "#%u %s, attempts %u, next in %ld s%s\r\n", (unsigned) it.seq,
                      it.title, (unsigned) it.attempts, wait, it.trip ? ", trip" : "");
    }
    LockGuard g(this->mu);
    memcpy(this->text, buf, sizeof(this->text));
    this->text[sizeof(this->text) - 1] = '\0';
  }
};

inline AlertView &aview() {
  static AlertView a;
  return a;
}

// Read-only SSH commands.
inline void ssh_events(ssh_console::SSHConsole *c) {
  auto &l = dlog();
  plogic::LogEntry e[16];
  uint8_t n;
  {
    LockGuard g(l.mu);
    n = l.n;
    memcpy(e, l.e, sizeof(e));
  }
  char b[200];
  snprintf(b, sizeof(b), "boot %04x, last %u decisions:\r\n", (unsigned) P().boot_id, (unsigned) n);
  c->out(b);
  for (int k = 0; k < n; k++) {
    DecisionLog::line_(e[k], b, sizeof(b) - 2);
    strcat(b, "\r\n");
    c->out(b);
  }
}
inline void ssh_alerts(ssh_console::SSHConsole *c) {
  auto &a = aview();
  char b[sizeof(a.text)];
  {
    LockGuard g(a.mu);
    memcpy(b, a.text, sizeof(b));
  }
  c->out(b);
}
inline void ssh_history(ssh_console::SSHConsole *c) {
  auto &h = hist();
  // Only the 24 hours and 14 days shown are copied (608 bytes of stack, not 1760).
  plogic::Bucket hb[24], db[14];
  {
    LockGuard g(h.mu);
    memcpy(hb, h.hours.b + 24, sizeof(hb));
    memcpy(db, h.days.b + 48, sizeof(db));
  }
  char b[96];
  c->out("hours (UTC hour start, kWh, EUR, flags 1 missing 2 partial):\r\n");
  for (int k = 0; k < 24; k++) {
    if (hb[k].key == 0) continue;
    char when[24];
    ESPTime::from_epoch_utc((time_t) hb[k].key * 3600).strftime(when, sizeof(when), "%Y-%m-%d %H:%M");
    snprintf(b, sizeof(b), "%s %.3f %.3f %u\r\n", when, (double) hb[k].kwh, (double) hb[k].eur, (unsigned) hb[k].flags);
    c->out(b);
  }
  c->out("days (local date, kWh, EUR, flags):\r\n");
  for (int k = 0; k < 14; k++) {
    if (db[k].key == 0) continue;
    int y, m, d;
    plogic::civil_from_days((int64_t) db[k].key, y, m, d);
    snprintf(b, sizeof(b), "%04d-%02d-%02d %.3f %.3f %u\r\n", y, m, d, (double) db[k].kwh, (double) db[k].eur,
             (unsigned) db[k].flags);
    c->out(b);
  }
}

// GET /history (page), /history.json?series=..., /decisions. Same guard as the web page (authentication, origin).
// Busy (503) while an update runs or another history answer is being formatted.
static const char HISTORY_PAGE[] =
    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><meta name=\"viewport\" content=\"width=device-width\">"
    "<title>Shelly Plug M Gen3 history</title></head><body><p><a href=\"/\">Back to the plug</a></p>"
    "<div id=\"plug-history\"></div><script type=\"module\" src=\"/0.js\"></script></body></html>";

class HistoryHandler : public AsyncWebHandler {
 public:
  bool canHandle(AsyncWebServerRequest *request) const override {
    if (request->method() != HTTP_GET) return false;
    char buf[AsyncWebServerRequest::URL_BUF_SIZE];
    auto url = request->url_to(buf);
    return url == "/history" || url == "/history.json" || url == "/decisions";
  }
  void handleRequest(AsyncWebServerRequest *request) override {
    char buf[AsyncWebServerRequest::URL_BUF_SIZE];
    auto url = request->url_to(buf);
    if (url == "/history") {
      request->send(200, "text/html", HISTORY_PAGE);
      return;
    }
    if (url == "/decisions") {
      auto *s = request->beginResponseStream("application/json");
      dlog().write_json(s);
      request->send(s);
      return;
    }
    auto &h = hist();
    if (P().ota_active || !h.fmt_mu.try_lock()) {
      request->send(503, "text/plain", "busy");
      return;
    }
    std::string series = request->arg("series");
    auto *s = request->beginResponseStream("application/json");
    hist_ns::write_json(s, series);
    h.fmt_mu.unlock();
    request->send(s);
  }
};

// ---------------------------------------------------------------------------------------------------------------
// Entity texts
inline std::string inputs_text() { return plogic::ready_text(P().in.ready(now_ms())); }

inline std::string last_request_text() {
  auto &c = P().ctrl;
  if (!c.have_last) return "none";
  char buf[96];
  int k = snprintf(buf, sizeof(buf), "#%u ", (unsigned) c.last.seq);  // The decision id of the SSH/web log
  plogic::Controller::entry_text(c.last, buf + k, sizeof(buf) - k);
  return buf;
}

// What blocks an ON by hand now; with none, what blocks automatic ONs.
// Also the inhibitors that do not refuse an ON by hand: a record not saved (storage fault), a start the restart
// rule did not restore, a run the restart interrupted.
inline std::string block_reason_text() {
  auto &p = P();
  Reason r = p.ctrl.check_on(Source::USER, now_ms(), ctx());
  std::string s;
  if (r != Reason::OK) {
    s = plogic::reason_text(r);
  } else if (p.ctrl.manual_stop()) {
    s = "manual stop: automatic ON blocked until an ON by hand";
  } else if (!p.ctrl.cmd && !p.ctrl.user_acted && p.ctrl.have_last && !p.ctrl.last.accepted &&
             (p.ctrl.last.reason == Reason::NOT_POWER_ON || p.ctrl.last.reason == Reason::INTERRUPTED ||
              p.ctrl.last.reason == Reason::BOOT_TIMEOUT)) {
    s = std::string("restart rule: ") + plogic::reason_text(p.ctrl.last.reason);
  }
  if (p.ctrl.store_fault()) s += s.empty() ? "storage fault: relay record not saved (retrying)" : "; storage fault";
  return s.empty() ? "none" : s;
}

// When an ON by hand would next be accepted.
inline std::string next_on_text() {
  auto &p = P();
  uint64_t now = now_ms();
  plogic::Ctx c = ctx();
  if (p.ctrl.cmd) return "relay is on";
  Reason r = p.ctrl.check_on(Source::USER, now, c);
  char buf[96];
  switch (r) {
    case Reason::OK: return "now";
    case Reason::MIN_OFF:
      snprintf(buf, sizeof(buf), "in %.0f s (minimum off time)", (double) p.ctrl.min_off_left(now, c) / 1000.0);
      return buf;
    case Reason::TRIP_LATCHED: return "after Reset trip";
    case Reason::CUTOFF: return "after the cut-off clears";
    case Reason::WAIT_METER:
    case Reason::TEMP_STALE: return "when the inputs are ready";
    case Reason::VOLTAGE_RANGE: return "when the voltage is inside the limits";
    default: return plogic::reason_text(r);
  }
}

inline std::string last_trip_text() {
  const auto &r = P().ctrl.rec;
  if (!r.trip_bits) return "none";
  char names[64];
  plogic::fault_names(r.trip_bits, names, sizeof(names));
  char when[24] = "time unknown";
  if (r.trip_epoch > 0) ESPTime::from_epoch_local((time_t) r.trip_epoch).strftime(when, sizeof(when), "%Y-%m-%d %H:%M");
  char buf[180];
  snprintf(buf, sizeof(buf), "%s: %.0f W, %.2f A, %.1f V, %.1f C (%s)%s", names, r.trip_w, r.trip_i, r.trip_v, r.trip_t,
           when, P().ctrl.latched() ? ", latched" : ", reset");
  return buf;
}

// The earliest deadline that opens the relay (timer, auto-off, scheduled stop), else a timed ON or a power cycle
// return (Controller::next_event).
inline std::string timer_text() {
  plogic::NextEvent e = P().ctrl.next_event(now_ms());
  double min = (double) e.in_ms / 60000.0;
  char buf[80];
  switch (e.kind) {
    case plogic::NextKind::TIMER_OFF:
      snprintf(buf, sizeof(buf), "relay off in %.1f min", min);
      break;
    case plogic::NextKind::TIMER_ON:
      snprintf(buf, sizeof(buf), "relay on in %.1f min", min);
      break;
    case plogic::NextKind::CYCLE_RETURN:
      snprintf(buf, sizeof(buf), "power cycle: relay on in %.1f min", min);
      break;
    case plogic::NextKind::AUTO_OFF:
      snprintf(buf, sizeof(buf), "auto-off in %.1f min", min);
      break;
    case plogic::NextKind::SCHEDULE_STOP:
      snprintf(buf, sizeof(buf), "schedule: relay off in %.1f min", min);
      break;
    default:
      return "none";
  }
  return buf;
}

inline std::string last_sync_text() {
  auto &p = P();
  if (p.last_sync_ms == 0) return "never in this boot";
  char when[24] = "", buf[64];
  ESPTime::from_epoch_local((time_t) p.last_sync_epoch).strftime(when, sizeof(when), "%Y-%m-%d %H:%M");
  snprintf(buf, sizeof(buf), "%.0f min ago (%s)", (double) (now_ms() - p.last_sync_ms) / 60000.0, when);
  return buf;
}

// Seconds since the last checkpoint fully in flash (since boot when none yet).
inline float checkpoint_age() {
  auto &p = P();
  if (!p.acct_ready) return NAN;
  return (float) ((now_ms() - p.cp_ok_ms) / 1000);
}
inline float alert_oldest_age() { return (float) (P().alerts.oldest_age(now_ms()) / 1000); }
inline std::string checkpoint_text() {
  int64_t e = P().acct.x.saved_epoch;
  if (e <= 0) return "unknown";
  char when[24];
  ESPTime::from_epoch_local((time_t) e).strftime(when, sizeof(when), "%Y-%m-%d %H:%M");
  return when;
}

inline std::string peak_time_text() {
  int64_t e = P().acct.x.peak_epoch;
  if (e <= 0) return "unknown";
  char when[24];
  ESPTime::from_epoch_local((time_t) e).strftime(when, sizeof(when), "%H:%M");
  return when;
}

inline std::string clock_text() { return plogic::clock_text(P().sched.clock); }
inline std::string next_event_text() { return P().next_event; }
inline std::string sched_state_text() { return P().sched_state; }

inline const char *ota_state_text_(const esp_partition_t *part) {
  esp_ota_img_states_t st;
  if (part == nullptr || esp_ota_get_state_partition(part, &st) != ESP_OK) return "state unknown";
  switch (st) {
    case ESP_OTA_IMG_NEW: return "new";
    case ESP_OTA_IMG_PENDING_VERIFY: return "pending verify";
    case ESP_OTA_IMG_VALID: return "valid";
    case ESP_OTA_IMG_INVALID: return "invalid";
    case ESP_OTA_IMG_ABORTED: return "aborted";
    default: return "undefined (rollback off)";
  }
}

// ELF SHA-256 of the running image in hex, from the app description (all 32 bytes). esp_app_get_elf_sha256() gives
// only CONFIG_APP_RETRIEVE_LEN_ELF_SHA (9) digits.
inline void elf_hex_(char *out, size_t digits) {
  const uint8_t *d = esp_app_get_description()->app_elf_sha256;
  static const char hx[] = "0123456789abcdef";
  size_t k = 0;
  for (; k < digits && k < 64; k++) out[k] = hx[(d[k / 2] >> ((k % 2) ? 0 : 4)) & 0xF];
  out[k] = 0;
}

inline std::string build_text() {
  char b[Application::BUILD_TIME_STR_SIZE];
  App.get_build_time_string(b);
  const esp_partition_t *part = esp_ota_get_running_partition();
  char elf[17];
  elf_hex_(elf, 16);
  char buf[120];
  snprintf(buf, sizeof(buf), "%s, %s, %s, elf %s", b, part != nullptr ? part->label : "?", ota_state_text_(part), elf);
  return buf;
}

// Partition table in flash: "label@offset+size" (hex) per entry. scripts/verify.sh compares it after a flash
// with the table the image was built against (work/PlugMG3-stock-2.2.0.csv).
inline std::string partition_text() {
  std::string out;
  esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, nullptr);
  for (; it != nullptr; it = esp_partition_next(it)) {
    const esp_partition_t *q = esp_partition_get(it);
    char buf[64];
    // Also type, subtype and flags (1 encrypted, 2 read-only), so a table with the same offsets but another
    // type differs.
    unsigned flags = (q->encrypted ? 1u : 0u) | (q->readonly ? 2u : 0u);
    snprintf(buf, sizeof(buf), "%s%s@%" PRIx32 "+%" PRIx32 ":%x/%x/%x", out.empty() ? "" : " ", q->label, q->address,
             q->size, (unsigned) q->type, (unsigned) q->subtype, flags);
    out += buf;
  }
  return out;
}

inline const char *reset_reason_() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "power on";
    case ESP_RST_EXT: return "external pin";
    case ESP_RST_SW: return "software restart";
    case ESP_RST_PANIC: return "crash";
    case ESP_RST_INT_WDT: return "interrupt watchdog";
    case ESP_RST_TASK_WDT: return "task watchdog";
    case ESP_RST_WDT: return "other watchdog";
    case ESP_RST_DEEPSLEEP: return "deep sleep";
    case ESP_RST_BROWNOUT: return "brownout";
    default: return "other";
  }
}

// ---------------------------------------------------------------------------------------------------------------
// Schedule settings: the entities are edited freely; the scheduler uses only the last applied and
// validated set ("Apply schedule"), saved in its own record.
inline plogic::SchedCfg sched_from_entities_() {
  plogic::SchedCfg c{};
  c.version = plogic::SCHED_CFG_VERSION;
  c.en1 = id(schedule_enabled).state;
  c.days1 = (uint8_t) id(sched_days).active_index().value_or(0);
  c.en2 = id(schedule2_enabled).state;
  c.days2 = (uint8_t) id(sched2_days).active_index().value_or(0);
  c.on1 = (int16_t) (id(sched_on_time).hour * 60 + id(sched_on_time).minute);
  c.off1 = (int16_t) (id(sched_off_time).hour * 60 + id(sched_off_time).minute);
  c.on2 = (int16_t) (id(sched2_on_time).hour * 60 + id(sched2_on_time).minute);
  c.off2 = (int16_t) (id(sched2_off_time).hour * 60 + id(sched2_off_time).minute);
  c.sunset = id(sunset_on).state;
  c.sunrise = id(sunrise_off).state;
  float so = id(sun_offset).state;
  c.sun_off = (int16_t) (std::isnan(so) ? 0 : so);
  c.check = plogic::sched_cfg_check(c);
  return c;
}

inline void sched_state_update_() {
  auto &p = P();
  plogic::SchedCfg e = sched_from_entities_();
  const char *why = "";
  if (plogic::sched_cfg_hash(e) == plogic::sched_cfg_hash(p.sched_cfg)) {
    p.sched_state = "applied";
  } else if (!plogic::sched_cfg_valid(e, &why)) {
    p.sched_state = std::string("changes not valid: ") + why;
  } else {
    p.sched_state = "changes not applied (press Apply schedule)";
  }
}

inline void apply_schedule() {
  auto &p = P();
  plogic::SchedCfg e = sched_from_entities_();
  const char *why = "";
  if (!plogic::sched_cfg_valid(e, &why)) {
    ESP_LOGW(PX_TAG, "schedule not applied: %s", why);
    p.sched_state = std::string("not applied: ") + why;
    return;
  }
  // Saved first; the running schedule changes only once the new one is in flash. A failed write stays queued
  // (ESPHome's preferences) and a later sync would write it: the applied one is queued again in its place. When
  // that cannot be written either, which one is in flash is not known.
  if (!(p.sched_cfg_pref.save(&e) && p.sched_cfg_pref.sync())) {
    ESP_LOGW(PX_TAG, "schedule not applied: save failed");
    const bool restored = p.sched_cfg_pref.save(&p.sched_cfg) && p.sched_cfg_pref.sync();
    p.sched_state = restored ? "not applied: save failed" : "save failed: verify schedule after restart";
    return;
  }
  p.sched_cfg = e;
  ESP_LOGI(PX_TAG, "schedule applied");
  sched_state_update_();
}

// ---------------------------------------------------------------------------------------------------------------
// Calibration, health, learning, counters, network guard and update check glue

inline void cnt_save_() {
  auto &p = P();
  p.cnt.check = plogic::cnt_check(p.cnt);
  p.cnt_pref.save(&p.cnt);
}

// Runtime calibration: gains on voltage, current and power (and the energy pulses), an offset on the
// temperature. Edited only under maintenance (relay off, nothing pending, no storage fault); a refused edit springs
// back. Each change marks the open history buckets B_CAL (a new energy segment; the totals are never rescaled).
inline void cal_publish_() {
  auto &c = P().cal;
  id(cal_voltage_gain).publish_state(c.gv);
  id(cal_current_gain).publish_state(c.gi);
  id(cal_power_gain).publish_state(c.gp);
  id(cal_temp_offset).publish_state(c.toff);
}
// The new calibration is saved first; only then it acts, the frames and the temperature from before it no
// longer count for a switch-on, and a run being learned is not learned. A failed save changes nothing.
inline void cal_store_(const plogic::Cal &c, const char *what) {
  auto &p = P();
  plogic::Cal next = c;
  if (!(p.cal_pref.save(&next) && p.cal_pref.sync())) {
    p.cal_pref.save(&p.cal);  // the old record back in the queue
    ESP_LOGW(PX_TAG, "calibration not %s: save failed", what);
    cal_publish_();
    return;
  }
  bool temp = next.toff != p.cal.toff;
  p.cal = next;
  p.in.invalidate_meter();
  if (temp) p.in.invalidate_temp();
  p.run_min.drop();
  hist_ns::step_reseed(false);
  hist_ns::minutes_clear();
  auto &h = hist();
  if (h.ready) {
    {
      LockGuard g(h.mu);
      h.hours.b[47].flags |= plogic::B_CAL;
      h.days.b[61].flags |= plogic::B_CAL;
      h.months.b[23].flags |= plogic::B_CAL;
    }
    hist_ns::save_open();
  }
  ESP_LOGI(PX_TAG, "calibration %s: voltage x%.4f, current x%.4f, power x%.4f, temperature %+.1f C (revision %u)",
           what, c.gv, c.gi, c.gp, c.toff, (unsigned) c.rev);
  cal_publish_();
}
inline bool cal_allowed_() {
  const char *why = maint_block_();  // relay off, no start pending, no storage fault
  if (why == nullptr) return true;
  ESP_LOGW(PX_TAG, "calibration not changed: %s", why);
  return false;
}
inline void cal_edit(plogic::CalField f, float v) {
  auto &p = P();
  plogic::Cal c = p.cal;
  if (!cal_allowed_() || !plogic::cal_set(c, f, v)) {
    cal_publish_();
    return;
  }
  cal_store_(c, "changed");
}
inline void cal_reset() {
  if (!cal_allowed_()) return;
  cal_store_(plogic::cal_default(P().cal.rev + 1), "reset to the defaults");
}

inline uint32_t day_key_now_();
// Appliance health from the day series; learned expected load. "Relearn appliance" starts both again.
inline void health_tick_() {
  auto &p = P();
  auto &h = hist();
  if (!h.ready) return;
  if (p.health.baseline_from == 0xFFFFFFFFu && day_key_now_() != 0) {  // a relearn without a date (saved)
    p.health = plogic::health_blank(day_key_now_() + 1);
    p.health_pref.save(&p.health);
  }
  plogic::HealthState before = p.health;
  float mean, d60, d59;
  int bn;
  {
    LockGuard g(h.mu);  // evaluated on the day series itself (short, pure): no second copy of 62 days in RAM
    p.health_now = plogic::health_step(p.health, h.days.b, 62, id(health_alert).state, id(health_pct).state,
                                       id(health_floor).state, mean, bn);
    d60 = h.days.b[60].kwh;
    d59 = h.days.b[59].kwh;
  }
  p.health_mean = mean;
  if (memcmp(&before, &p.health, sizeof(before)) != 0) p.health_pref.save(&p.health);
  if (p.health.alerted && !before.alerted) {
    char buf[200];
    snprintf(buf, sizeof(buf), "Energy of the last two days %.2f and %.2f kWh, mean of the 7 days before %.2f kWh "
             "(more than %.0f %% and %.2f kWh above): check the appliance", (double) d60, (double) d59,
             (double) mean, id(health_pct).state, id(health_floor).state);
    ESP_LOGW(PX_TAG, "appliance health: %s", buf);
    alert("appliance health", buf);
  }
}
inline uint32_t day_key_now_() {
  auto t = id(ntp_time).now();
  return t.is_valid() ? (uint32_t) plogic::days_from_civil(t.year, t.month, t.day_of_month) : 0;
}
// Without a valid date the new baseline starts on the first day after the time is known (no older day can
// count); a run in progress is not learned.
inline void relearn_appliance() {
  auto &p = P();
  uint32_t dk = day_key_now_();
  p.health = plogic::health_blank(dk != 0 ? dk : 0xFFFFFFFFu);
  p.health_pref.save(&p.health);
  p.learn = plogic::learn_blank();
  p.learn_pref.save(&p.learn);
  p.run_min.drop();
  ESP_LOGI(PX_TAG, "appliance: baseline and learned load cleared%s", dk == 0 ? " (baseline starts after the time is known)" : "");
}
inline std::string health_text() {
  auto &p = P();
  char buf[96];
  if (std::isfinite(p.health_mean)) {
    snprintf(buf, sizeof(buf), "%s (7-day mean %.2f kWh)", plogic::health_text(p.health_now), (double) p.health_mean);
  } else {
    snprintf(buf, sizeof(buf), "%s", plogic::health_text(p.health_now));
  }
  return buf;
}
inline float learned_load() { return P().learn.n >= plogic::LEARN_RUNS ? plogic::learn_median(P().learn) : NAN; }

// Network guard: separate-modem mode. One round per 30 s: the LAN control host ("Watchdog target"), the modem's
// LAN address and two probes through the modem, pinged one after the other (one ICMP echo each, 2 s timeout).
#include "glue/net.h"

inline void net_reset_lockout() {
  auto &p = P();
  p.net.reset_lockout(p.net_budget);
  if (net_budget_save_(true))
    ESP_LOGI(PX_TAG, "network guard: lockout cleared, attempt history retained");
}

// Post-update self-check: after the first boot of a new build, within 5 min: meter readings, temperature,
// Wi-Fi and the unit key, without a restart in between. Read by scripts/verify.sh ("Update check").
#include "glue/upd.h"

inline std::string upd_text() {
  auto &p = P();
  switch (p.upd_now) {
    case plogic::Upd::RUNNING: return std::string("running: waiting for ") + (p.upd_why[0] ? p.upd_why : "inputs");
    case plogic::Upd::PASSED: return "passed";
    case plogic::Upd::FAILED: return std::string("failed: ") + (p.upd_why[0] ? p.upd_why : "restart during the check");
    default: return "none";
  }
}



// ---------------------------------------------------------------------------------------------------------------
// Settings export and import and the landing page confirm. The web task hands each request to the
// main loop as one job and waits for its answer: entity values are read and written in the main loop only.
// GET /settings.json, POST /settings?apply=0|1 (JSON body), GET /nonce?action=on|off, POST /confirm?nonce=&action=.
// Importable: a typed allowlist. Not importable: relay state, credentials, calibration, safety limits (power,
// current, temperature, voltage limits, minimum off time, voltage auto recovery), counters, timers, latches,
// identity (alias), the network cycle permission. Import applies only with the relay off, all values
// at once; the schedules act after "Apply schedule" as usual.
#include "glue/settings_types.h"

inline const SDef *sdefs_(int &n) {
  static const SDef d[] = {
      {"button_lock", SK::SW, static_cast<switch_::Switch *>(&id(button_lock))},
      {"button_restart_lock", SK::SW, static_cast<switch_::Switch *>(&id(button_restart_lock))},
      {"schedule_enabled", SK::SW, static_cast<switch_::Switch *>(&id(schedule_enabled))},
      {"schedule2_enabled", SK::SW, static_cast<switch_::Switch *>(&id(schedule2_enabled))},
      {"sunset_on", SK::SW, static_cast<switch_::Switch *>(&id(sunset_on))},
      {"sunrise_off", SK::SW, static_cast<switch_::Switch *>(&id(sunrise_off))},
      {"night_mode", SK::SW, static_cast<switch_::Switch *>(&id(night_mode))},
      {"standby_off", SK::SW, static_cast<switch_::Switch *>(&id(standby_off))},
      {"done_alert", SK::SW, static_cast<switch_::Switch *>(&id(done_alert))},
      {"two_tariff", SK::SW, static_cast<switch_::Switch *>(&id(two_tariff))},
      {"expected_load", SK::SW, static_cast<switch_::Switch *>(&id(expected_load))},
      {"wd_pause", SK::SW, static_cast<switch_::Switch *>(&id(wd_pause))},
      {"health_alert", SK::SW, static_cast<switch_::Switch *>(&id(health_alert))},
      {"cycle_off_time", SK::NUM, static_cast<number::Number *>(&id(cycle_off_time))},
      {"alert_power_threshold", SK::NUM, static_cast<number::Number *>(&id(alert_power_threshold))},
      {"sun_offset", SK::NUM, static_cast<number::Number *>(&id(sun_offset))},
      {"standby_threshold", SK::NUM, static_cast<number::Number *>(&id(standby_threshold))},
      {"standby_delay", SK::NUM, static_cast<number::Number *>(&id(standby_delay))},
      {"done_run_power", SK::NUM, static_cast<number::Number *>(&id(done_run_power))},
      {"done_idle_power", SK::NUM, static_cast<number::Number *>(&id(done_idle_power))},
      {"done_idle_time", SK::NUM, static_cast<number::Number *>(&id(done_idle_time))},
      {"price_day", SK::NUM, static_cast<number::Number *>(&id(price_day))},
      {"price_night", SK::NUM, static_cast<number::Number *>(&id(price_night))},
      {"monthly_budget", SK::NUM, static_cast<number::Number *>(&id(monthly_budget))},
      {"sag_threshold", SK::NUM, static_cast<number::Number *>(&id(sag_threshold))},
      {"surge_threshold", SK::NUM, static_cast<number::Number *>(&id(surge_threshold))},
      {"auto_off_after", SK::NUM, static_cast<number::Number *>(&id(auto_off_after))},
      {"timer_minutes", SK::NUM, static_cast<number::Number *>(&id(timer_minutes))},
      {"expected_load_threshold", SK::NUM, static_cast<number::Number *>(&id(expected_load_threshold))},
      {"expected_load_delay", SK::NUM, static_cast<number::Number *>(&id(expected_load_delay))},
      {"wd_fails", SK::NUM, static_cast<number::Number *>(&id(wd_fails))},
      {"health_pct", SK::NUM, static_cast<number::Number *>(&id(health_pct))},
      {"health_floor", SK::NUM, static_cast<number::Number *>(&id(health_floor))},
      {"modem_off_time", SK::NUM, static_cast<number::Number *>(&id(modem_off_time))},
      {"power_on_state", SK::SEL, static_cast<select::Select *>(&id(power_on_state))},
      {"sched_days", SK::SEL, static_cast<select::Select *>(&id(sched_days))},
      {"sched2_days", SK::SEL, static_cast<select::Select *>(&id(sched2_days))},
      {"timer_action", SK::SEL, static_cast<select::Select *>(&id(timer_action))},
      {"net_mode", SK::SEL, static_cast<select::Select *>(&id(net_mode))},
      {"sched_on_time", SK::TIME, static_cast<datetime::TimeEntity *>(&id(sched_on_time))},
      {"sched_off_time", SK::TIME, static_cast<datetime::TimeEntity *>(&id(sched_off_time))},
      {"sched2_on_time", SK::TIME, static_cast<datetime::TimeEntity *>(&id(sched2_on_time))},
      {"sched2_off_time", SK::TIME, static_cast<datetime::TimeEntity *>(&id(sched2_off_time))},
      {"night_start", SK::TIME, static_cast<datetime::TimeEntity *>(&id(night_start))},
      {"night_end", SK::TIME, static_cast<datetime::TimeEntity *>(&id(night_end))},
      {"wd_target", SK::TEXT, static_cast<text::Text *>(&id(wd_target))},
      {"net_modem", SK::TEXT, static_cast<text::Text *>(&id(net_modem))},
      {"net_probe1", SK::TEXT, static_cast<text::Text *>(&id(net_probe1))},
      {"net_probe2", SK::TEXT, static_cast<text::Text *>(&id(net_probe2))},
  };
  n = (int) (sizeof(d) / sizeof(d[0]));
  return d;
}
#include "glue/settings.h"

inline std::string settings_export_() {
  int n;
  const SDef *d = sdefs_(n);
  auto out = json::build_json([&](JsonObject root) {
    root["format"] = "shelly-plug-settings";
    root["version"] = 1;
    root["unit"] = U().name;
    JsonObject s = root["settings"].to<JsonObject>();
    for (int k = 0; k < n; k++) {
      SVal v;
      sdef_current_(d[k], v);
      switch (d[k].kind) {
        case SK::SW: s[d[k].key] = v.b; break;
        case SK::NUM:
          if (std::isfinite(v.f)) s[d[k].key] = v.f;
          break;
        default: s[d[k].key] = sval_text_(d[k], v); break;
      }
    }
  });
  return std::string(out.c_str());
}


// Lowest free stack of the loop, SSH, web server, alert and ping tasks since boot (bytes), from one copy of the
// task list every 30 s (a task that ends between two copies is not touched). The copy holds pointers to the names in
// the task records, so the names are compared and the minima kept while the scheduler is suspended: once it runs again
// a task can be deleted and its record reused. The longest loop comes from the debug component's "Loop time".
inline void diag_tick_() {
  auto &d = P().diag;
  float lt = id(loop_time).state;
  if (std::isfinite(lt) && lt > d.loop_max_ms) d.loop_max_ms = (uint32_t) lt;
  static const char *const names[5] = {"loopTask", "ssh_console", "httpd", "alerts", "ping"};
  constexpr UBaseType_t MAX_TASKS = 24;
  TaskStatus_t *st = new (std::nothrow) TaskStatus_t[MAX_TASKS];
  if (st == nullptr) {
    d.task_list_failures++;
    return;
  }
  // Counted while suspended: no task is created between the count and the copy. More tasks than the table: a failure.
  vTaskSuspendAll();
  UBaseType_t n = uxTaskGetNumberOfTasks() <= MAX_TASKS ? uxTaskGetSystemState(st, MAX_TASKS, nullptr) : 0;
  for (UBaseType_t k = 0; k < n; k++) {
    for (int t = 0; t < 5; t++) {
      if (strncmp(st[k].pcTaskName, names[t], configMAX_TASK_NAME_LEN) == 0 &&
          st[k].usStackHighWaterMark < d.stack_min[t]) {
        d.stack_min[t] = st[k].usStackHighWaterMark;
      }
    }
  }
  xTaskResumeAll();
  if (n == 0) d.task_list_failures++;
  delete[] st;
}
inline float diag_stack_min() {
  uint32_t m = UINT32_MAX;
  for (uint32_t v : P().diag.stack_min) m = v < m ? v : m;
  return m == UINT32_MAX ? NAN : (float) m;
}

// Revision of what the landing page shows and acts on (relay, latches, cut-offs, manual stop, pending
// starts, timer and deadlines, storage fault, decisions, limits, the configured minimum OFF time and the run
// settings). Any change gives a new revision; a confirmation issued for an older one is refused.
inline uint32_t snap_rev_() {
  auto &p = P();
  struct K {
    uint8_t b[12];
    uint32_t seq;
    plogic::Limits lim;
    float ao, tm, pos, mo;
  } k;
  memset(&k, 0, sizeof(k));
  k.b[0] = p.ctrl.cmd;
  k.b[1] = p.ctrl.latched();
  k.b[2] = p.ctrl.rec.trip_bits;
  k.b[3] = p.prot.bits;
  k.b[5] = p.ctrl.manual_stop();
  k.b[6] = p.ctrl.pending_start();
  k.b[7] = p.ctrl.tmr_active;
  k.b[8] = p.ctrl.off_armed;
  k.b[9] = p.ctrl.store_fault();
  k.b[10] = unit_commissioned();
  k.b[11] = p.ota_active;
  k.seq = p.ctrl.seq;
  k.lim = plogic::effective(limits());
  k.ao = id(auto_off_after).state;
  k.mo = id(min_off_time).state;
  k.tm = id(timer_minutes).state;
  k.pos = (float) id(power_on_state).active_index().value_or(0);
  uint32_t h = 2166136261u;
  const uint8_t *b = reinterpret_cast<const uint8_t *>(&k);
  for (size_t i = 0; i < sizeof(k); i++) h = (h ^ b[i]) * 16777619u;
  if (h != p.snap_hash) {
    p.snap_hash = h;
    p.snap_rev++;
  }
  return p.snap_rev;
}

#include "glue/state_json.h"

// The confirmation is issued for the revision the page shows, only while an ON by hand would be accepted.
inline int nonce_issue_(uint32_t rev, std::string &out) {
  auto &p = P();
  uint32_t cur = snap_rev_();
  char b[160];
  if (rev != cur) {
    snprintf(b, sizeof(b), "{\"ok\":false,\"error\":\"changed\",\"rev\":%u}", (unsigned) cur);
    out = b;
    return 409;
  }
  Reason r = p.ctrl.cmd ? Reason::ALREADY : p.ctrl.check_on(Source::USER, now_ms(), ctx());
  if (r != Reason::OK) {
    snprintf(b, sizeof(b), "{\"ok\":false,\"error\":\"not eligible\",\"reason\":\"%s\",\"rev\":%u}",
             plogic::reason_text(r), (unsigned) cur);
    out = b;
    return 409;
  }
  uint64_t rnd = ((uint64_t) esp_random() << 32) | esp_random();
  uint64_t n = p.nonce.issue(rnd, p.boot_id, cur, p.ctrl.cmd, now_ms());
  snprintf(b, sizeof(b), "{\"ok\":true,\"nonce\":\"%016" PRIx64 "\",\"action\":\"on\",\"rev\":%u,"
           "\"boot\":\"%04x\",\"ttl_s\":60}", n, (unsigned) cur, (unsigned) p.boot_id);
  out = b;
  return 200;
}
// Every gate is checked again by the controller; the answer carries the decision id and the new revision.
inline int nonce_confirm_(uint64_t n, std::string &out) {
  auto &p = P();
  plogic::NonceCheck r = p.nonce.use(n, p.boot_id, snap_rev_(), p.ctrl.cmd, now_ms());
  char b[200];
  if (r != plogic::NonceCheck::OK) {
    snprintf(b, sizeof(b), "{\"ok\":false,\"error\":\"%s\",\"rev\":%u}", plogic::nonce_text(r), (unsigned) p.snap_rev);
    out = b;
    return 409;
  }
  Decision d = request(true, Source::USER, plogic::Via::PAGE);
  snprintf(b, sizeof(b), "{\"ok\":%s,\"decision\":%u,\"relay\":%s,\"reason\":\"%s\",\"rev\":%u}",
           d.accepted ? "true" : "false", (unsigned) p.ctrl.last.seq, p.ctrl.cmd ? "true" : "false",
           plogic::reason_text(d.reason), (unsigned) snap_rev_());
  out = b;
  return d.accepted ? 200 : 409;
}

struct WebJob {
  Mutex busy;
  SemaphoreHandle_t done{nullptr};
  std::atomic<int> state{0};  // 0 idle, 1 queued, 2 running, 3 done
  int kind{0};                // 1 export, 2 check import, 3 apply import, 4 nonce, 5 confirm, 6 state, 7 trip trace
  uint64_t arg{0};            // nonce (5), revision (4) or check digest + 1 (3, 0 = none)
  std::string in, out;
  std::string from;           // import: the source unit the owner confirmed (from=), "" = this unit
  int code{500};
};
inline WebJob &wjob() {
  static WebJob j;
  return j;
}
// Main loop side.
inline void web_job_run_() {
  auto &j = wjob();
  int exp = 1;
  if (!j.state.compare_exchange_strong(exp, 2)) return;
  switch (j.kind) {
    case 1:
      j.out = settings_export_();
      j.code = 200;
      break;
    case 2:
    case 3: j.code = settings_import_(j.in, j.kind == 3, j.out, j.from, j.arg); break;
    case 4: j.code = nonce_issue_((uint32_t) j.arg, j.out); break;
    case 5: j.code = nonce_confirm_(j.arg, j.out); break;
    case 6:
      j.out = state_json_();
      j.code = 200;
      break;
    case 7: j.code = trip_trace_json_(j.out); break;
    default: j.code = 500;
  }
  j.in.clear();
  j.in.shrink_to_fit();
  j.state.store(3);
  xSemaphoreGive(j.done);
}
// Web task side: hand over one job and wait for it (busy answer while another one runs or an update runs).
inline void web_job_(AsyncWebServerRequest *req, int kind, std::string &&in, uint64_t arg = 0,
                     const char *from = "") {
  auto &j = wjob();
  if (P().ota_active || j.done == nullptr || !j.busy.try_lock()) {
    req->send(503, "text/plain", "busy");
    return;
  }
  j.kind = kind;
  j.in = std::move(in);
  j.arg = arg;
  j.from = from;
  j.out.clear();
  xSemaphoreTake(j.done, 0);
  j.state.store(1);
  if (xSemaphoreTake(j.done, pdMS_TO_TICKS(5000)) != pdTRUE) {
    int exp = 1;
    if (j.state.compare_exchange_strong(exp, 0)) {
      j.busy.unlock();
      req->send(503, "text/plain", "busy");
      return;
    }
    xSemaphoreTake(j.done, portMAX_DELAY);
  }
  std::string out = std::move(j.out);
  int code = j.code;
  j.state.store(0);
  j.busy.unlock();
  req->send(code, "application/json", out.c_str());
}

inline const char *req_query_(AsyncWebServerRequest *req) {
  httpd_req_t *r = *req;
  const char *q = strchr(r->uri, '?');
  return q != nullptr ? q + 1 : "";
}
#include "glue/web.h"


// ---------------------------------------------------------------------------------------------------------------
// Boot (on_boot priority 600, after the globals and the entities restored their saved values): records, one-time
// migration, power-on state.

// A saved limit outside the new range is written back clamped, so the page shows what protection uses.
inline void clamp_number_(number::Number *n, float lo, float hi, float dflt) {
  float v = n->state;
  float c = std::isnan(v) ? dflt : (v < lo ? lo : (v > hi ? hi : v));
  if (c == v) return;
  char name[ENTITY_NAME_BUF_SIZE];
  n->write_name_to(name, sizeof(name));
  ESP_LOGW(PX_TAG, "%s: saved %.2f is outside %.1f-%.1f, set to %.2f", name, v, lo, hi, c);
  n->make_call().set_value(c).perform();
}

// The six numbers of the three pairs (voltage limits, done powers, sag/surge) are not optimistic and keep
// their value under the same key the template number used (make_entity_preference), saved only after the check.
struct PairPref {
  number::Number *n;
  ESPPreferenceObject pref;
};
inline PairPref *pair_pref_(number::Number *n) {
  static PairPref list[6];
  static int count = 0;
  for (int k = 0; k < count; k++) {
    if (list[k].n == n) return &list[k];
  }
  if (count == 6) return nullptr;
  list[count] = PairPref{n, n->make_entity_preference<float>()};
  return &list[count++];
}
inline void pair_set(number::Number *self, float x, bool self_is_low, number::Number *other) {
  if (!check_pair(self, x, self_is_low, other)) {
    self->publish_state(self->state);  // the page shows the kept value again
    return;
  }
  self->publish_state(x);
  PairPref *pp = pair_pref_(self);
  if (pp == nullptr || !pp->pref.save(&x)) ESP_LOGW(PX_TAG, "pair value not saved");
}
inline void pair_restore_(number::Number *n) {
  PairPref *pp = pair_pref_(n);
  float v;
  if (pp != nullptr && pp->pref.load(&v) && std::isfinite(v)) n->publish_state(v);
}

inline void boot() {
  auto &p = P();
  p.loop_task = xTaskGetCurrentTaskHandle();
  p.boot_id = (uint16_t) (esp_random() & 0xFFFF);
  // A real power return applies "Power-on state"; an update or software restart restores the
  // state from before it (the saved wanted state and the pin state kept in RTC memory), through every gate of an ON;
  // a crash and every other or unknown reset stays OFF.
  esp_reset_reason_t rr = esp_reset_reason();
  p.boot_kind = rr == ESP_RST_POWERON ? plogic::BootKind::POWER_ON
              : rr == ESP_RST_SW      ? plogic::BootKind::SOFTWARE
                                      : plogic::BootKind::CRASH;
  bool pin_was_on = rtc_pin_was_on();
  bool pin_was_held = rtc_pin_was_held();
  rtc_pin_state_ = RTC_PIN_MAGIC;  // the pin is open after any reset that did not hold it
  p.io.pref = global_preferences->make_preference<plogic::Record>(fnv1_hash("plug_relay_v1"), true);
  p.io.ready = true;
  plogic::Record r{};
  if (p.io.pref.load(&r) && r.version == plogic::RECORD_VERSION) {
    p.ctrl.rec = r;
    p.io.durable = r;
  } else {
    // A missing or unreadable record never gives permission to close: the closes count comes from the old
    // globals, the wanted state stays OFF (an old ON is not known to be current). A failed save shows as storage
    // fault and is written again from the tick.
    // Recovery required: manual stop, so no schedule, timer or restart rule starts the load before the owner
    // switches on by hand. NVS checks each record with its own CRC32, so "unreadable" covers a damaged one.
    p.ctrl.rec = plogic::migrate_record(false, id(switch_cycles));
    p.ctrl.rec.reserved |= plogic::RF_MANUAL_STOP;
    if (!p.io.save(p.ctrl.rec)) p.ctrl.dirty = true;
    alert("relay record lost", "The saved relay state was missing or unreadable: the relay stays off and automatic "
                               "starts wait for a switch-on by hand");
    ESP_LOGW(PX_TAG, "relay record missing or unreadable: new record, relay off, %u closes",
             (unsigned) p.ctrl.rec.closes);
  }
  p.cp_pref = global_preferences->make_preference<plogic::Checkpoint>(fnv1_hash("plug_ckpt_v1"), true);
  plogic::Checkpoint c{};
  if (p.cp_pref.load(&c) && c.version == plogic::CHECKPOINT_VERSION) {
    p.acct.c = c;
  } else {
    plogic::OldTotals o{id(energy_saved), id(energy_month_start), id(energy_month_key), id(cost_saved),
                        id(cost_day_start), id(cost_day_key), id(cost_month_start), id(cost_month_key),
                        id(runtime_saved)};
    p.acct.c = plogic::migrate_totals(o);
    p.cp_pref.save(&p.acct.c);
    ESP_LOGI(PX_TAG, "energy totals migrated: %.3f kWh, %.3f EUR", p.acct.kwh_total(), p.acct.c.cost);
  }
  p.extra_pref = global_preferences->make_preference<plogic::Extra>(fnv1_hash("plug_extra_v1"), true);
  plogic::Extra x{};
  if (p.extra_pref.load(&x) && x.version == plogic::EXTRA_VERSION) p.acct.x = x;
  bool cp_mixed = plogic::cp_gen(p.acct.c.flags) != plogic::cp_gen(p.acct.x.flags);
  p.open_pref = global_preferences->make_preference<HistOpen>(fnv1_hash("plug_hopen_v1"), true);
  HistOpen ho{};
  if (!(p.open_pref.load(&ho) && ho.version == HOPEN_VERSION)) ho = HistOpen{HOPEN_VERSION, {}, {}, {}};
  if (cp_mixed) {  // The parts are from different saves: the open periods are marked partial
    ho.h.flags |= plogic::B_PARTIAL;
    ho.d.flags |= plogic::B_PARTIAL;
    ho.m.flags |= plogic::B_PARTIAL;
    alert("checkpoint parts differ", "The energy checkpoint and its extra values are from different saves: today's "
                                     "and this month's history are marked partial");
  }
  hist_ns::setup(ho);
  p.acct_ready = true;
  hist_ns::collect_(id(ntp_time).now());  // the base of the history collection, before any pulse
  // Sag and surge counters with their in-progress flags; migrated once from the old globals.
  p.vq_pref = global_preferences->make_preference<plogic::VqRecord>(fnv1_hash("plug_vq_v1"), true);
  plogic::VqRecord vr{};
  if (p.vq_pref.load(&vr) && vr.version == plogic::VQ_VERSION) {
    p.vq.r = vr;
  } else {
    p.vq.r = plogic::migrate_vq(id(volt_sags), id(volt_surges));
    p.vq_dirty = true;
  }
  p.sched_pref = global_preferences->make_preference<plogic::SchedRecord>(fnv1_hash("plug_sched_v1"), true);
  plogic::SchedRecord s{};
  if (!(p.sched_pref.load(&s) && s.version == plogic::SCHED_VERSION)) {
    int old_last[4] = {id(sched_last_event), id(sched2_last_event), id(sunset_last_event), id(sunrise_last_event)};
    s = plogic::SchedRecord{plogic::SCHED_VERSION, 0, plogic::migrate_hw(old_last, 4)};
  }
  // Applied schedule settings. First boot of this image: the four time entities take the times of the old hour and
  // minute numbers, and the current settings become the applied set (the schedule keeps running as before).
  p.sched_cfg_pref = global_preferences->make_preference<plogic::SchedCfg>(fnv1_hash("plug_schedcfg_v1"), true);
  plogic::SchedCfg sc{};
  if (p.sched_cfg_pref.load(&sc) && plogic::sched_cfg_loaded_ok(sc)) {
    p.sched_cfg = sc;
  } else {
    auto set_t = [](datetime::TimeEntity *t, float h, float m) {
      int hh = std::isnan(h) ? 0 : (int) h, mm = std::isnan(m) ? 0 : (int) m;
      t->make_call().set_time((uint8_t) hh, (uint8_t) mm, 0).perform();
    };
    set_t(&id(sched_on_time), id(sched_on_hour).state, id(sched_on_minute).state);
    set_t(&id(sched_off_time), id(sched_off_hour).state, id(sched_off_minute).state);
    set_t(&id(sched2_on_time), id(sched2_on_hour).state, id(sched2_on_minute).state);
    set_t(&id(sched2_off_time), id(sched2_off_hour).state, id(sched2_off_minute).state);
    p.sched_cfg = sched_from_entities_();
    const char *why = "";
    if (!plogic::sched_cfg_valid(p.sched_cfg, &why)) {
      ESP_LOGW(PX_TAG, "old schedule settings not valid (%s): schedules off until applied", why);
      p.sched_cfg.en1 = p.sched_cfg.en2 = 0;
      p.sched_cfg.check = plogic::sched_cfg_check(p.sched_cfg);
    }
    p.sched_cfg_pref.save(&p.sched_cfg);
    ESP_LOGI(PX_TAG, "schedule times migrated to the time entities");
  }
  // The scheduler takes the set it had adopted from the record (the set in flash only from an older or migrated
  // record): a set applied before the first valid time, also before a restart, is a change at that time (acts on
  // nothing at once), not adopted as the boot's own.
  plogic::sched_restore(p.sched, s, plogic::sched_cfg_hash(p.sched_cfg));
  sched_state_update_();
  // Night times: the two time entities take the old start and end hours once.
  auto night_pref = global_preferences->make_preference<uint32_t>(fnv1_hash("plug_night_v1"), true);
  uint32_t night_done = 0;
  if (!night_pref.load(&night_done) || night_done != 1) {
    auto hr = [](float h) { return (uint8_t) ((std::isnan(h) || h < 0.0f || h > 23.0f) ? 0 : (int) h); };
    id(night_start).make_call().set_time(hr(id(night_start_hour).state), 0, 0).perform();
    id(night_end).make_call().set_time(hr(id(night_end_hour).state), 0, 0).perform();
    night_done = 1;
    night_pref.save(&night_done);
    ESP_LOGI(PX_TAG, "night hours migrated to the night time entities");
  }
  // Records: calibration, appliance health, learned load, counters, network guard, update check.
  p.cal_pref = global_preferences->make_preference<plogic::Cal>(fnv1_hash("plug_cal_v1"), true);
  plogic::Cal cal{};
  bool cal_loaded = p.cal_pref.load(&cal);
  bool cal_valid = cal_loaded && plogic::cal_ok(cal);
  p.cal = cal_valid ? cal : plogic::cal_default();
  // A record that loads but is damaged or out of range is told once (a failed load stays silent: a new unit has none).
  if (cal_loaded && !cal_valid) {
    ESP_LOGW(PX_TAG, "calibration rejected at boot: defaults in use");
    alert("calibration rejected", "The saved calibration is damaged or out of range: gains 1 and temperature offset 0 "
                                  "are in use until it is set again");
  }
  p.health_pref = global_preferences->make_preference<plogic::HealthState>(fnv1_hash("plug_health_v1"), true);
  plogic::HealthState hs{};
  if (p.health_pref.load(&hs) && plogic::health_ok(hs)) p.health = hs;
  p.learn_pref = global_preferences->make_preference<plogic::LoadLearn>(fnv1_hash("plug_n9_v1"), true);
  plogic::LoadLearn ll{};
  if (p.learn_pref.load(&ll) && plogic::learn_ok(ll)) p.learn = ll;
  p.cnt_pref = global_preferences->make_preference<plogic::Counters>(fnv1_hash("plug_cnt_v1"), true);
  plogic::Counters cn{};
  if (p.cnt_pref.load(&cn) && plogic::cnt_ok(cn)) p.cnt = cn;
  p.net_pref = global_preferences->make_preference<plogic::NetBudget>(fnv1_hash("plug_net_v1"), true);
  plogic::NetBudget nb{};
  if (p.net_pref.load(&nb) && plogic::net_ok(nb)) {
    p.net_budget = nb;
  } else {
    // No trustworthy attempt history (missing or damaged record): no modem cycle until "Reset network lockout".
    p.net_budget = plogic::net_blank();
    p.net_budget.lockout = 1;
    p.net_budget.check = plogic::net_check(p.net_budget);
    p.net_pref.save(&p.net_budget);
  }
  // The flag is saved before the modem power cycle starts and cleared after its return (net_cycle_end_): the cycle
  // may not have started or may have ended. The alert waits for pin_boot below, which decides the relay.
  const bool cycle_recorded = p.net_budget.cycling != 0;
  if (cycle_recorded) {
    p.net_budget.cycling = 0;
    p.net_budget.check = plogic::net_check(p.net_budget);
    p.net_pref.save(&p.net_budget);
  }
  p.upd_pref = global_preferences->make_preference<plogic::UpdRecord>(fnv1_hash("plug_upd_v1"), true);
  char elf[17];
  elf_hex_(elf, 16);
  bool upd_changed = false;
  bool upd_loaded = p.upd_pref.load(&p.upd);
  p.upd_now = plogic::upd_boot(p.upd, upd_loaded, elf, upd_changed);
  // The boot's change saved and synced; a failed save is tried again (upd_restore_try_, glue/maint.h) until
  // saved, else the mark of a planned restart stays in flash and a crash before the next saved change boots as planned.
  if (upd_changed) upd_restore_try_(now_ms());
  if (p.upd_now == plogic::Upd::FAILED && upd_changed) p.upd_why = "restart during the check";
  // The saved pair values (same keys as before this image).
  for (number::Number *n : {&id(voltage_limit_high), &id(voltage_limit_low), &id(done_run_power),
                            &id(done_idle_power), &id(sag_threshold), &id(surge_threshold)}) {
    pair_restore_(n);
  }
  // Limits into the new ranges.
  clamp_number_(&id(power_limit), plogic::P_LIM_MIN, plogic::P_LIM_MAX, plogic::P_LIM_MAX);
  clamp_number_(&id(current_limit), plogic::I_LIM_MIN, plogic::I_LIM_MAX, plogic::I_LIM_MAX);
  clamp_number_(&id(temp_limit), plogic::T_LIM_MIN, plogic::T_LIM_MAX, plogic::T_LIM_MAX);
  clamp_number_(&id(voltage_limit_high), plogic::VH_MIN, plogic::VH_MAX, plogic::VH_MAX);
  clamp_number_(&id(voltage_limit_low), plogic::VL_MIN, plogic::VL_MAX, 207.0f);
  auto ai = id(power_on_state).active_index();
  size_t mode = ai.has_value() ? *ai : 2;  // 0 Last state, 1 On at every power return, 2 Off
  bool on = p.boot_kind == plogic::BootKind::SOFTWARE ? plogic::sw_restore_wanted(p.ctrl.rec, pin_was_on)
                                                      : (mode == 0 ? p.ctrl.rec.wanted != 0 : mode == 1);
  // A crash follows the saved wanted or a pending power cycle return, not the policy (Controller::boot, the same
  // crash_wanted); read before the boot writes it off.
  p.boot_on_wanted = p.boot_kind == plogic::BootKind::CRASH ? plogic::crash_wanted(p.ctrl.rec) : on;
  snap_();
  pin_boot(p.ctrl, p.boot_kind, on, now_ms(), ctx(), p.io, pin_was_held);
  if (p.ctrl.cmd) {  // kept on through the upload restart: a partial run (its start was before the boot)
    p.receipt.observe(true, now_ms(), p.acct, plogic::Source::BOOT, 0, true);
    p.on_since = now_ms();  // the 60 s start-up grace of the load alerts counts from the boot
    p.run_min.start_kept(p.on_since);
  }
  if (cycle_recorded) {
    char buf[200];
    snprintf(buf, sizeof(buf), "A restart came while a modem power cycle was recorded as running (it may not have "
             "started or may have ended). Relay after the boot: %s", plogic::boot_relay_text(p.ctrl));
    alert("modem cycle interrupted", buf);
  }
  publish_relay_();
  p.booted = true;
  ESP_LOGI(PX_TAG, "relay after the restart: %s%s (reset: %s, %s)",
           p.ctrl.cmd || p.ctrl.boot_pending ? "on" : "off",
           p.ctrl.kept_pending   ? ", kept on through the upload restart"
           : p.ctrl.boot_pending ? " once the inputs are ready"
                                 : "",
           reset_reason_(),
           p.boot_kind == plogic::BootKind::POWER_ON ? "Power-on state"
           : p.boot_kind == plogic::BootKind::SOFTWARE ? "state before the restart" : "stays off");
}

// on_boot priority 249 (after Wi-Fi, before the API server at 200): GET /history, /history.json and /decisions, settings export and
// import, landing page confirm, alert sender (with the unit's Gotify token), SSH read commands.
inline void setup(const char *gotify_url, const char *gotify_ca, const char *action_url) {
  // Failed heap allocations counted (integer update only, no log, no allocation in the callback).
  heap_caps_register_failed_alloc_callback(&alloc_failed_cb_);
  wjob().done = xSemaphoreCreateBinary();
  auto *base = web_server_base::global_web_server_base;
  if (base != nullptr) {
    base->init();
    base->add_handler(new HistoryHandler());
    base->add_handler(new SettingsHandler());
  }
  // The alert link names this unit (a fixed, non-secret path on the landing page server): gotify_action_url
  // + "u/<unit>/". No credential is ever in the link.
  if (action_url != nullptr && action_url[0] != 0) {
    std::string a = action_url;
    if (a.back() != '/') a += '/';
    P().action_url = a + "u/" + U().name + "/";
  }
  if (U().gotify_set) {
    P().sender.start(gotify_url, U().gotify, gotify_ca);
  } else {
    ESP_LOGW(PX_TAG, "no Gotify token provisioned: alerts are not sent");
  }
  id(ssh).set_restart_request(&request_restart);
  id(ssh).add_read_command("events", "Last 16 relay decisions with inputs", &ssh_events);
  id(ssh).add_read_command("alerts", "Alert queue: counters and queued alerts", &ssh_alerts);
  id(ssh).add_read_command("history", "Energy of the last 24 hours and 14 days", &ssh_history);
  id(fw_build).update();
  id(part_layout).update();
  id(unit_id).update();
  cal_publish_();
}

// on_shutdown: ESPHome runs it in every software restart (App.safe_reboot and App.reboot: a restart by hand, an upload,
// Apply_unit), before the restart. a pending put-back of the update check record (glue/maint.h) is tried first,
// so the final sync writes the old record, not a plan still queued (also when the put-back's own sync fails).
inline void shutdown() {
  if (upd_restore_at_() != 0) upd_restore_try_(now_ms());
  save_checkpoint_();
  global_preferences->sync();
}

// ---------------------------------------------------------------------------------------------------------------
// Ticks
inline void boot_report_() {
  auto &p = P();
  if (p.boot_reported || p.ctrl.boot_pending || wifi::global_wifi_component == nullptr ||
      !wifi::global_wifi_component->is_connected())
    return;
  p.boot_reported = true;
  const char *relay = "off";
  for (int k = 0; k < p.ctrl.log_n; k++) {
    const auto &e = p.ctrl.log[(p.ctrl.log_head + 16 - p.ctrl.log_n + k) % 16];
    if (e.src == Source::BOOT) relay = e.on ? (e.accepted ? "on" : plogic::reason_text(e.reason)) : "off";
  }
  if (p.boot_on_wanted && strcmp(relay, "off") == 0) relay = "on cancelled by a newer request";
  char buf[240];
  snprintf(buf, sizeof(buf), "Reset reason: %s. Build: %s. Relay after boot: %s.%s Last checkpoint: %s",
           reset_reason_(), build_text().c_str(), relay,
           p.ctrl.boot_interrupted ? " A timed run or power cycle was interrupted." : "", checkpoint_text().c_str());
  alert("boot", buf);
}

inline void tick_1s() {
  auto &p = P();
  if (!p.booted) return;
  uint64_t now = now_ms();
  eval_protection_(now);
  snap_();
  if (p.ctrl.tick(now, ctx(), p.io, p.sched.clock == plogic::ClockState::SYNCED)) after_();
  p.lwo.tick(now);
  bool load = p.ctrl.cmd && p.in.frame_fresh(now) && std::fabs(p.in.w) > id(done_run_power).state;
  p.acct.elapsed(now, p.ctrl.cmd, load);
  wd().tick();
  net_tick_(now);
  upd_tick_(now);
  boot_report_();
  alert_pump_(now);
}

// 100 ms: web jobs, requests from another task, LED.
inline void tick_fast() {
  auto &p = P();
  if (!p.booted || p.ota_active) return;
  apply_unit_tick_();
  key_guard_tick_();
  web_job_run_();
  int r = p.remote.exchange(0);
  if (r) request(r == 2, Source::USER);
  uint64_t now = now_ms();
  auto t = id(ntp_time).now();
  plogic::LedIn li;
  li.now = now;
  li.identify = now < p.identify_until;
  li.fault = p.prot.bits != 0 || p.ctrl.latched() || p.ctrl.store_fault();
  li.relay_on = p.ctrl.cmd;
  li.ap = wifi::global_wifi_component->is_ap_active();
  li.lost = !wifi::global_wifi_component->is_connected();
  li.night = plogic::night_window_min(id(night_mode).state, t.is_valid(), t.hour * 60 + t.minute,
                                      id(night_start).hour * 60 + id(night_start).minute,
                                      id(night_end).hour * 60 + id(night_end).minute);
  li.w = p.in.frame_fresh(now) ? p.in.w : NAN;
  li.p_lim = plogic::effective(limits()).p_lim;
  plogic::LedOut o = plogic::led_render(li);
  if (p.led_have && o.same(p.led_last)) return;
  p.led_have = true;
  p.led_last = o;
  auto call = id(led).make_call();
  call.set_state(o.on);
  if (o.on) {
    call.set_rgb(o.r, o.g, o.b);
    call.set_brightness(o.bri);
  }
  call.set_transition_length(0);
  call.set_save(false);
  call.perform();
}

inline bool esp_local_(int64_t e, plogic::LocalTime &o, void *) {
  ESPTime t = ESPTime::from_epoch_local((time_t) e);
  o = {t.year, t.month, t.day_of_month, t.hour, t.minute, t.day_of_week - 1};
  return true;
}

// Schedules from the applied settings: schedule 1 and 2 (on and off time, days), sunset on and sunrise off (plus
// the sun offset), one arbiter. An accepted scheduled ON arms a monotonic stop at the end of its run.
inline void schedule_tick() {
  auto &p = P();
  if (!p.booted) return;
  static plogic::Event ev[96];
  static const char *const SLOT[4] = {"schedule", "schedule 2", "sunset", "sunrise"};
  const plogic::SchedCfg &sc = p.sched_cfg;
  auto now = id(ntp_time).now();
  int n = 0;
  if (now.is_valid()) {
    const plogic::Clock ck{&esp_local_, nullptr};
    int64_t t = (int64_t) now.timestamp;
    plogic::DailySlot s1{sc.en1 != 0, sc.on1, sc.off1, sc.days1};
    plogic::DailySlot s2{sc.en2 != 0, sc.on2, sc.off2, sc.days2};
    n += plogic::daily_events(ck, s1, 0, t, 8, 8, ev + n, 96 - n);
    n += plogic::daily_events(ck, s2, 1, t, 8, 8, ev + n, 96 - n);
    int off_min = sc.sun_off;
    for (int s = 2; s < 4; s++) {
      if (!(s == 2 ? sc.sunset : sc.sunrise)) continue;
      bool rising = s == 3;
      time_t t0 = now.timestamp - (time_t) off_min * 60 - 2 * 86400;
      for (int k = 0; k < 6 && n < 96; k++) {
        ESPTime from = ESPTime::from_epoch_utc(t0);
        optional<ESPTime> e = rising ? id(sun_calc).sunrise(from, -0.83333) : id(sun_calc).sunset(from, -0.83333);
        if (!e.has_value()) break;
        int64_t at = (int64_t) e->timestamp + (int64_t) off_min * 60;
        ev[n++] = {at, (uint8_t) s, !rising};
        if (at > t + 2 * 86400) break;
        t0 = e->timestamp + 60;
      }
    }
  }
  plogic::Pick pick;
  int64_t ts = now.is_valid() ? (int64_t) now.timestamp : 0;
  // Schedules act only on a time synced in this boot (a time kept over a restart is not enough).
  bool synced = now.is_valid() && p.last_sync_ms != 0;
  auto r = p.sched.step(ev, n, ts, synced, plogic::sched_cfg_hash(sc), p.ctrl.user_acted, pick);
  if (p.sched.hw_dirty) {
    plogic::SchedRecord rec = plogic::sched_record(p.sched);
    if (p.sched_pref.save(&rec)) p.sched.hw_dirty = false;
  }
  if (r == plogic::Scheduler::ACT) {
    ESP_LOGI(PX_TAG, "schedule: relay %s (%s)", pick.ev.on ? "on" : "off", SLOT[pick.ev.slot]);
    // A scheduled ON needs its end first (the earliest later OFF of any slot); the stop deadline is armed also
    // when the relay was already on (the earlier deadline wins).
    int64_t off_epoch = 0;
    bool end = !pick.ev.on || (plogic::run_end(ev, n, pick.ev, off_epoch) && off_epoch > ts);
    if (!end) {
      p.ctrl.note_(Source::SCHEDULE, true, false, Reason::NO_END, now_ms());
      log_last_();
    } else {
      Decision d = request(pick.ev.on, Source::SCHEDULE);
      if (pick.ev.on && d.accepted && p.ctrl.cmd) p.ctrl.arm_stop(now_ms() + (uint64_t) (off_epoch - ts) * 1000);
    }
  } else if (r == plogic::Scheduler::SKIPPED) {
    // A missed ON is never caught up after a resume (its cause named); a missed OFF is skipped only after a switch by
    // hand in this boot.
    const char *slot = SLOT[pick.ev.slot];
    if (!pick.ev.on) {
      ESP_LOGI(PX_TAG, "schedule: missed off (%s) not applied: the relay was switched by hand in this boot", slot);
    } else if (p.sched.resume_cause == plogic::Scheduler::BOOT) {
      ESP_LOGI(PX_TAG, "schedule: missed on (%s) skipped after the boot: no catch-up", slot);
    } else if (p.sched.resume_cause == plogic::Scheduler::CLOCK_BACK) {
      ESP_LOGI(PX_TAG, "schedule: missed on (%s) skipped after the clock came back: no catch-up", slot);
    } else {
      ESP_LOGI(PX_TAG, "schedule: missed on (%s) skipped after a clock jump: no catch-up", slot);
    }
  }
  // The text: only on a time synced in this boot (as the schedules), each event at the minute it acts (ev_min).
  if (!synced) {
    p.next_event = "clock not synced";
  } else if (p.sched.clock == plogic::ClockState::STEPPED_BACK) {
    p.next_event = "clock stepped back: schedules wait";
  } else {
    plogic::Pick a = plogic::next_event(ev, n, ts);
    if (!a.any) {
      p.next_event = "none";
    } else {
      plogic::Pick b = plogic::next_event_after(ev, n, ts, &a);
      char w1[24], w2[24], buf[120];
      ESPTime::from_epoch_local((time_t) (plogic::ev_min(a.ev) * 60)).strftime(w1, sizeof(w1), "%a %Y-%m-%d %H:%M");
      int len = snprintf(buf, sizeof(buf), "%s %s (%s)", a.ev.on ? "ON" : "OFF", w1, SLOT[a.ev.slot]);
      if (b.any) {
        ESPTime::from_epoch_local((time_t) (plogic::ev_min(b.ev) * 60)).strftime(w2, sizeof(w2), "%a %H:%M");
        snprintf(buf + len, sizeof(buf) - len, "; then %s %s (%s)", b.ev.on ? "ON" : "OFF", w2, SLOT[b.ev.slot]);
      }
      p.next_event = buf;
    }
  }
}

// 10 s: schedules, history, period rollover (also without meter frames), decision log and alert copies.
inline void tick_10s() {
  if (!P().booted) return;
  schedule_tick();
  sched_state_update_();
  period_check_();
  hist_ns::tick();
  health_tick_();
  dlog().refresh();
  aview().refresh();
  static uint8_t n = 0;
  if (n++ % 6 == 0) hist_ns::nvs_tick_();
  if (n % 3 == 1) diag_tick_();
}

// 5 min: checkpoint when changed (see plogic::Accounting::want_save) or when the voltage quality record changed.
inline void tick_5min() {
  if (P().acct.want_save() || P().vq_dirty) save_checkpoint_();
}

// Sensor values
inline float kwh_total() { return P().acct_ready ? (float) P().acct.kwh_total() : NAN; }
inline float kwh_today() { return (float) P().acct.kwh_today(); }
inline float kwh_month() { return (float) P().acct.kwh_month(); }
inline float kwh_yesterday() {
  int64_t v = P().acct.c.yday_pulses;
  return v < 0 ? NAN : (float) ((double) v / plogic::PULSES_PER_KWH);
}
inline float kwh_last_month() {
  int64_t v = P().acct.c.last_month_pulses;
  return v < 0 ? NAN : (float) ((double) v / plogic::PULSES_PER_KWH);
}
inline float kwh_unpriced() { return P().acct_ready ? (float) P().acct.kwh_unpriced() : NAN; }
inline float eur_total() { return P().acct_ready ? (float) P().acct.c.cost : NAN; }
inline float eur_today() { return (float) P().acct.cost_today(); }
inline float eur_month() { return (float) P().acct.cost_month(); }
inline float apparent() {
  auto &in = P().in;
  return in.frame_fresh(now_ms()) ? plogic::apparent_power(in.v, in.i) : NAN;
}
inline float pf() {
  auto &in = P().in;
  return in.frame_fresh(now_ms()) ? plogic::power_factor(in.w, plogic::apparent_power(in.v, in.i)) : NAN;
}
inline float meter_age() {
  auto &in = P().in;
  return in.frames ? (float) (now_ms() - in.frame_ms) / 1000.0f : NAN;
}
inline float temp_age() {
  auto &in = P().in;
  return in.temp_seen ? (float) (now_ms() - in.temp_ms) / 1000.0f : NAN;
}
// 1 min voltage window: min, max and the sample count of one window, taken together by the count sensor.
struct VWin {
  float mn{NAN}, mx{NAN};
  uint32_t n{0};
};
inline VWin &vwin_last() {
  static VWin w;
  return w;
}
inline float vwin_take() {
  auto &w = vwin_last();
  P().vwin.take(w.mn, w.mx, w.n);
  return (float) w.n;
}

}  // namespace plugext

#undef PLUG_GLUE_INSIDE
