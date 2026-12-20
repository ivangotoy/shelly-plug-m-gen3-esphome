#include "ssh_console.h"

#include <new>

#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

#include "esp_console.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "nvs.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <libssh/callbacks.h>
#include <libssh/libssh.h>
#include <libssh/server.h>

// Defined only in the sntrup761.c that sntrup761.cmake generates: the link fails when libssh's own sntrup761.c
// (constant-size arrays, about 54 KB of stack) was compiled instead; sntrup761.cmake stops the build unless it
// replaced exactly one shipped source.
extern "C" const int plug_sntrup761_len_arrays;

namespace esphome {
namespace ssh_console {

static const char *const TAG = "ssh_console";

static const uint16_t SSH_PORT = 22;
// Measured 18356 B used on the plug in a sntrup761 session with mid-session rekeys (host estimate was 33380 B:
// 12204 B base peak + 21176 B for sntrup761_enc with len-sized arrays); 24576 keeps about 6 KB spare (6220 B). Remeasure with `tasks` after any libssh
// or console change. Heap cost vs the old 14336 B: +10240 B.
static const size_t SSH_TASK_STACK_SIZE = 24576;
// Same priority as ESPHome's loopTask: the task only ever blocks on sockets, so it never starves the main loop.
static const UBaseType_t SSH_TASK_PRIORITY = 1;
static const uint32_t AUTH_TIMEOUT_MS = 30000;
static const uint32_t AUTH_POLL_MS = 100;
static const uint32_t READ_TIMEOUT_MS = 200;
static const size_t MAX_LINE_LEN = 256;
// A session with no input byte for 10 min ends (a client gone without closing holds the only console otherwise).
static const uint32_t IDLE_EXIT_MS = 600000;

const SSHConsole::ConsoleCommand SSHConsole::COMMANDS_[] = {
    {"help", "List the console commands", &SSHConsole::cmd_help},
    {"status", "Relay state, voltage, current, power, NTC voltage, uptime, free heap, status texts", &SSHConsole::cmd_status},
    {"relay", "relay on|off|toggle", &SSHConsole::cmd_relay},
    {"led", "led on|off|toggle", &SSHConsole::cmd_led},
    {"heap", "Free and minimum free heap", &SSHConsole::cmd_heap},
    {"tasks", "FreeRTOS task list", &SSHConsole::cmd_tasks},
    {"restart", "Restart the device", &SSHConsole::cmd_restart},
};

void SSHConsole::setup() {
  // Read here, not only in dump_config: a log level that drops that line must not drop the link to the generated
  // sntrup761.c, and a wrong value means the patched source is not the one the build checked.
  if (plug_sntrup761_len_arrays != 1) {
    this->mark_failed();
    return;
  }
  this->prompt_ = std::string(App.get_name()) + "> ";

  esp_console_config_t console_config = ESP_CONSOLE_CONFIG_DEFAULT();
  console_config.max_cmdline_args = 4;
  console_config.max_cmdline_length = MAX_LINE_LEN;
  esp_err_t err = esp_console_init(&console_config);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "esp_console_init failed: %s", esp_err_to_name(err));
    return;
  }
  for (const auto &command : COMMANDS_) {
    esp_console_cmd_t console_cmd{};
    console_cmd.command = command.name;
    console_cmd.help = command.help;
    console_cmd.func_w_context = command.func;
    console_cmd.context = this;
    err = esp_console_cmd_register(&console_cmd);
    if (err != ESP_OK) {
      ESP_LOGE(TAG, "registering '%s' failed: %s", command.name, esp_err_to_name(err));
    }
  }
  this->console_ready_ = true;
  for (size_t i = 0; i < this->read_n_; i++) {
    this->register_read_(this->read_cmds_[i]);
  }

  this->server_cb_.userdata = this;
  this->server_cb_.auth_none_function = &SSHConsole::auth_none_cb;
  this->server_cb_.auth_password_function = &SSHConsole::auth_password_cb;
  this->server_cb_.auth_pubkey_function = &SSHConsole::auth_pubkey_cb;
  this->server_cb_.channel_open_request_session_function = &SSHConsole::channel_open_cb;
  ssh_callbacks_init(&this->server_cb_);

  this->channel_cb_.userdata = this;
  this->channel_cb_.channel_pty_request_function = &SSHConsole::pty_request_cb;
  this->channel_cb_.channel_shell_request_function = &SSHConsole::shell_request_cb;
  ssh_callbacks_init(&this->channel_cb_);

  if (xTaskCreate(&SSHConsole::task_entry_, "ssh_console", SSH_TASK_STACK_SIZE, this, SSH_TASK_PRIORITY, nullptr) !=
      pdPASS) {
    ESP_LOGE(TAG, "could not create the SSH task");
  }
}

void SSHConsole::loop() {
  // Restart: the answer first ("restarting" or the refusal), the restart 300 ms later, asked again then (a storage
  // fault that came in between still refuses it, logged). A relay request reserved or posted to the loop (an OFF, or
  // a toggle, which is posted as a start and can switch off) is refused or done first: the restart waits for the next
  // loop, so the restart cannot keep the relay state the request ends.
  auto waiting = [](const std::atomic<Phase> &ph) {
    Phase p = ph.load();
    return p == Phase::PHASE_RESERVING || p == Phase::PHASE_POSTED || p == Phase::PHASE_LEFT;
  };
  if (this->restart_due_ && millis() - this->restart_at_ >= 300 && !waiting(this->relay_stop_.phase) &&
      !waiting(this->relay_start_.phase)) {
    this->restart_due_ = false;
    if (this->restart_request_(true) != nullptr) this->restart_pending_.store(false);  // refused: not scheduled now
  }
  // Console commands, in the main loop, each answered through its own request only; a console that gave up
  // waiting is never waited for.
  if (this->claim_(this->restart_phase_)) {
    const char *why = this->restart_due_       ? ALREADY_SCHEDULED
                      : this->restart_request_ ? this->restart_request_(false)
                                               : "not available";
    this->restart_why_.store(why);
    if (why == nullptr) {
      this->restart_due_ = true;
      this->restart_pending_.store(true);
      this->restart_at_ = millis();
    }
    this->answered_(this->restart_phase_);
  }
  // A stop first; a start is never posted while a stop is with the loop (cmd_relay refuses it).
  bool ok = false;
  bool stop = this->claim_(this->relay_stop_.phase);
  bool start = !stop && this->claim_(this->relay_start_.phase);
  if (stop) {
    ok = this->relay_request_ && this->relay_request_(0, 0);
  } else if (start) {
    // The age lets the controller refuse a start older than the last OFF (a stop always wins).
    ok = this->relay_request_ && this->relay_request_(this->relay_start_.cmd.load() == 2 ? 2 : 1,
                                                      millis() - this->relay_start_ms_.load());
  }
  bool led = this->claim_(this->led_req_.phase);
  if (led) {
    uint8_t l = this->led_req_.cmd.load();
    bool on = l == 3 ? !this->led_->remote_values.is_on() : l == 2;
    this->led_->make_call().set_state(on).perform();
  }
  if (stop || start || led) {
    this->status_ms_ = 0;  // a new snapshot now
    this->snapshot_();
  }
  if (stop || start) {
    Request &r = stop ? this->relay_stop_ : this->relay_start_;
    r.ok.store(ok);
    r.on.store(this->relay_on_.load());
    this->answered_(r.phase);
  }
  if (led) {
    this->led_req_.ok.store(true);
    this->led_req_.on.store(this->led_on_.load());
    this->answered_(this->led_req_.phase);
  }
  if (millis() - this->status_ms_ >= 1000) this->snapshot_();
}

// The status in one text, built in the main loop (entity states belong to it). A line that does not fit is left
// out whole.
void SSHConsole::snapshot_() {
  this->status_ms_ = millis();
  this->relay_on_.store(this->relay_->state);
  this->led_on_.store(this->led_->remote_values.is_on());
  char buf[sizeof(this->status_buf_)];
  size_t len = 0;
  auto add = [&](const char *fmt, auto... args) {
    int n = snprintf(buf + len, sizeof(buf) - len, fmt, args...);
    if (n < 0 || static_cast<size_t>(n) >= sizeof(buf) - len) {
      buf[len] = '\0';
      return false;
    }
    len += static_cast<size_t>(n);
    return true;
  };
  buf[0] = '\0';
  add("relay:     %s\r\n", this->relay_->state ? "on" : "off");
  add("voltage:   %.1f V\r\n", this->voltage_->state);
  add("current:   %.3f A\r\n", this->current_->state);
  add("power:     %.1f W\r\n", this->power_->state);
  add("temp:      %.1f C\r\n", this->ntc_->state);
  add("uptime:    %llu s\r\n", static_cast<unsigned long long>(millis_64() / 1000));
  add("free heap: %u bytes\r\n", static_cast<unsigned>(esp_get_free_heap_size()));
#ifdef USE_TEXT_SENSOR
  for (auto *text : this->status_texts_) {
    char name[ENTITY_NAME_BUF_SIZE];
    text->write_name_to(name, sizeof(name));
    if (!add("%s: %s\r\n", name, text->get_state().c_str())) break;
  }
#endif
  LockGuard guard(this->status_mu_);
  memcpy(this->status_buf_, buf, len + 1);
}

// Main loop: takes a posted request (POSTED to CLAIMED) or one the console left (LEFT to DETACHED).
bool SSHConsole::claim_(std::atomic<Phase> &phase) {
  Phase p = phase.load();
  return (p == Phase::PHASE_POSTED && phase.compare_exchange_strong(p, Phase::PHASE_CLAIMED)) ||
         (p == Phase::PHASE_LEFT && phase.compare_exchange_strong(p, Phase::PHASE_DETACHED));
}

// Main loop, the answer stored: the console reads it (CLAIMED to ANSWERED); a detached request is freed.
void SSHConsole::answered_(std::atomic<Phase> &phase) {
  Phase claimed = Phase::PHASE_CLAIMED;
  if (!phase.compare_exchange_strong(claimed, Phase::PHASE_ANSWERED)) phase.store(Phase::PHASE_IDLE);
}

// Console: waits up to 2 s for the loop's answer to the posted request. ANSWERED: the caller reads the answer and
// frees the request (IDLE). Not taken: withdrawn (withdraw, never done later) or left to be done (LEFT). Taken but not
// answered: left to the loop, outcome unknown. Every turn of the wait ends in the task delay.
SSHConsole::Wait SSHConsole::await_(std::atomic<Phase> &phase, bool withdraw) {
  uint32_t start = millis();
  while (phase.load() != Phase::PHASE_ANSWERED) {
    if (millis() - start > 2000) {
      Phase posted = Phase::PHASE_POSTED;
      if (phase.compare_exchange_strong(posted, withdraw ? Phase::PHASE_IDLE : Phase::PHASE_LEFT)) {
        return withdraw ? Wait::WAIT_WITHDRAWN : Wait::WAIT_LEFT;
      }
      Phase claimed = Phase::PHASE_CLAIMED;
      if (phase.compare_exchange_strong(claimed, Phase::PHASE_DETACHED)) return Wait::WAIT_UNKNOWN;
      // answered just now: read after the delay
    }
    vTaskDelay(pdMS_TO_TICKS(20));
  }
  return Wait::WAIT_ANSWERED;
}

void SSHConsole::dump_config() {
  ESP_LOGCONFIG(TAG, "SSH console:");
  ESP_LOGCONFIG(TAG, "  Port: %u", SSH_PORT);
  ESP_LOGCONFIG(TAG, "  Username: %s", this->username_.empty() ? "(none: no login)" : this->username_.c_str());
  ESP_LOGCONFIG(TAG, "  Password login: %s", this->password_.empty() ? "off" : "on");
  ESP_LOGCONFIG(TAG, "  Task stack: %u bytes, priority %u", static_cast<unsigned>(SSH_TASK_STACK_SIZE),
                static_cast<unsigned>(SSH_TASK_PRIORITY));
  ESP_LOGCONFIG(TAG, "  Key exchange: sntrup761 (len-sized arrays %d)", plug_sntrup761_len_arrays);
}

void SSHConsole::task_entry_(void *arg) {
  static_cast<SSHConsole *>(arg)->run_();
  vTaskDelete(nullptr);
}

// Listen, then serve one session at a time. Returns only when libssh cannot start; the component then stays off.
void SSHConsole::run_() {
  if (ssh_init() != SSH_OK) {
    ESP_LOGE(TAG, "libssh init failed");
    return;
  }

  ssh_bind bind = ssh_bind_new();
  if (bind == nullptr) {
    ESP_LOGE(TAG, "ssh_bind_new failed");
    return;
  }

  if (this->host_key_.empty() && !this->load_or_make_host_key_()) {
    ESP_LOGE(TAG, "no host key");
    ssh_bind_free(bind);
    return;
  }

  char port[8];
  snprintf(port, sizeof(port), "%u", SSH_PORT);
  if (ssh_bind_options_set(bind, SSH_BIND_OPTIONS_BINDADDR, "0.0.0.0") != SSH_OK ||
      ssh_bind_options_set(bind, SSH_BIND_OPTIONS_BINDPORT_STR, port) != SSH_OK ||
      ssh_bind_options_set(bind, SSH_BIND_OPTIONS_IMPORT_KEY_STR, this->host_key_.c_str()) != SSH_OK) {
    ESP_LOGE(TAG, "bind options failed: %s", ssh_get_error(bind));
    ssh_bind_free(bind);
    return;
  }

  if (ssh_bind_listen(bind) != SSH_OK) {
    ESP_LOGE(TAG, "listen on port %u failed: %s", SSH_PORT, ssh_get_error(bind));
    ssh_bind_free(bind);
    return;
  }
  ESP_LOGI(TAG, "listening on 0.0.0.0:%u", static_cast<unsigned>(SSH_PORT));

  while (true) {
    ssh_session session = ssh_new();
    if (session == nullptr) {
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }
    if (ssh_bind_accept(bind, session) != SSH_OK) {
      ESP_LOGW(TAG, "accept failed: %s", ssh_get_error(bind));
      ssh_free(session);
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }
    this->handle_session_(session);
    ssh_disconnect(session);
    ssh_free(session);
  }
}

void SSHConsole::handle_session_(ssh_session session) {
  this->authenticated_ = false;
  this->channel_ = nullptr;

  // A client that stops reading ends a blocked write after 30 s (libssh blocking calls use this timeout).
  long timeout_s = 30;
  ssh_options_set(session, SSH_OPTIONS_TIMEOUT, &timeout_s);
  ssh_set_server_callbacks(session, &this->server_cb_);
  if (ssh_handle_key_exchange(session) == SSH_ERROR) {
    ESP_LOGW(TAG, "key exchange failed: %s", ssh_get_error(session));
    return;
  }
  ssh_set_auth_methods(session, SSH_AUTH_METHOD_PASSWORD | SSH_AUTH_METHOD_PUBLICKEY);

  ssh_event event = ssh_event_new();
  if (event == nullptr) {
    return;
  }
  if (ssh_event_add_session(event, session) != SSH_OK) {
    ssh_event_free(event);
    return;
  }

  uint32_t started = millis();  // The real elapsed time, also when a poll returns early
  while (!this->authenticated_ || this->channel_ == nullptr) {
    if (ssh_event_dopoll(event, AUTH_POLL_MS) == SSH_ERROR) {
      break;
    }
    if (millis() - started >= AUTH_TIMEOUT_MS) {
      ESP_LOGW(TAG, "no shell within %u ms", static_cast<unsigned>(AUTH_TIMEOUT_MS));
      break;
    }
  }

  if (this->authenticated_ && this->channel_ != nullptr) {
    this->console_loop_(this->channel_);
  }
  if (this->channel_ != nullptr) {
    ssh_channel_free(this->channel_);
    this->channel_ = nullptr;
  }
  ssh_event_free(event);
}

// Interactive line console: echo what the client types, run the line through esp_console.
void SSHConsole::console_loop_(ssh_channel channel) {
  char line[MAX_LINE_LEN];
  size_t len = 0;
  bool last_was_cr = false;

  this->write_("\r\nESPHome SSH console\r\n");
  this->write_(this->prompt_.c_str());

  uint32_t last_byte = millis();  // prompts and empty reads are no input
  while (millis() - last_byte < IDLE_EXIT_MS) {
    char c;
    int n = ssh_channel_read_timeout(channel, &c, 1, 0, READ_TIMEOUT_MS);
    if (n == SSH_ERROR) {
      break;
    }
    if (n <= 0) {
      // SSH_AGAIN: the timeout ran out with no data (libssh returns it in non-blocking sessions too);
      // 0: nothing to read. Only a real byte (n == 1) is handled, never the previous one.
      if (n == 0 && (!ssh_channel_is_open(channel) || ssh_channel_is_eof(channel))) {
        break;
      }
      continue;
    }

    last_byte = millis();
    if (c == '\r' || c == '\n') {
      if (c == '\n' && last_was_cr) {
        last_was_cr = false;
        continue;
      }
      last_was_cr = (c == '\r');
      this->write_("\r\n");
      if (len > 0) {
        line[len] = '\0';
        this->run_line_(line);
        len = 0;
      }
      this->write_(this->prompt_.c_str());
      continue;
    }
    last_was_cr = false;

    if (c == 0x7f || c == 0x08) {  // backspace
      if (len > 0) {
        len--;
        this->write_("\b \b");
      }
      continue;
    }
    if (c == 0x03) {  // Ctrl-C
      len = 0;
      this->write_("^C\r\n");
      this->write_(this->prompt_.c_str());
      continue;
    }
    if (c == 0x04) {  // Ctrl-D
      this->write_("\r\n");
      break;
    }
    if (c >= 0x20 && c < 0x7f && len + 1 < sizeof(line)) {
      line[len++] = c;
      if (!this->write_(&c, 1)) {
        break;
      }
    }
  }
}

void SSHConsole::run_line_(char *line) {
  int ret = 0;
  esp_err_t err = esp_console_run(line, &ret);
  if (err == ESP_ERR_NOT_FOUND) {
    this->write_("unknown command\r\n");
  } else if (err != ESP_OK) {
    this->printf_("error: %s\r\n", esp_err_to_name(err));
  }
}

// All bytes or false: a short write continues with the rest; an error or no progress ends it.
bool SSHConsole::write_(const char *data, size_t len) {
  if (this->channel_ == nullptr) {
    return false;
  }
  while (len > 0) {
    int n = ssh_channel_write(this->channel_, data, len);
    if (n == SSH_ERROR || n <= 0) {
      return false;
    }
    data += n;
    len -= static_cast<size_t>(n);
  }
  return true;
}

void SSHConsole::printf_(const char *fmt, ...) {
  char buf[192];
  va_list args;
  va_start(args, fmt);
  int len = vsnprintf(buf, sizeof(buf), fmt, args);
  va_end(args);
  if (len <= 0) {
    return;
  }
  if (static_cast<size_t>(len) >= sizeof(buf)) {
    len = static_cast<int>(sizeof(buf)) - 1;
  }
  this->write_(buf, static_cast<size_t>(len));
}

// Host key without a configured one: the one kept in NVS, or a new Ed25519 key, saved there (runs in the SSH task).
bool SSHConsole::load_or_make_host_key_() {
  nvs_handle_t h;
  if (nvs_open("ssh_console", NVS_READWRITE, &h) != ESP_OK) {
    return false;
  }
  size_t len = 0;
  esp_err_t got = nvs_get_str(h, "host_key", nullptr, &len);
  if (got == ESP_OK && len > 1) {
    this->host_key_.resize(len);
    if (nvs_get_str(h, "host_key", &this->host_key_[0], &len) == ESP_OK) {
      this->host_key_.resize(len - 1);
      nvs_close(h);
      return true;
    }
    this->host_key_.clear();
  }
  // Only a key that is not there is made new. A key that is there but cannot be read keeps SSH off (a new
  // identity would look like a different host to every client).
  if (got != ESP_ERR_NVS_NOT_FOUND) {
    ESP_LOGE(TAG, "saved host key not readable: SSH stays off");
    nvs_close(h);
    return false;
  }
  ssh_key key = nullptr;
  char *b64 = nullptr;
  bool ok = ssh_pki_generate_key(SSH_KEYTYPE_ED25519, nullptr, &key) == SSH_OK &&
            ssh_pki_export_privkey_base64(key, nullptr, nullptr, nullptr, &b64) == SSH_OK && b64 != nullptr;
  if (ok) {
    // Written only with room for it above the reserve of the control records, as a provisioned value (prov_write_ in
    // plug_ext.h): plogic::NVS_FREE_RESERVE (32) plus plogic::nvs_str_entries(len + 1) = 1 + (len + 1 + 31) / 32, a
    // header and one entry per 32 bytes with the terminator. The numbers are kept identical here: the component does
    // not include plug_logic.h. Without room or without a count nothing is written and SSH stays off.
    static constexpr size_t NVS_FREE_RESERVE = 32;
    size_t need = NVS_FREE_RESERVE + 1 + (strlen(b64) + 1 + 31) / 32;
    nvs_stats_t st;
    const char *room = nvs_get_stats(nullptr, &st) != ESP_OK ? "NVS room not known"
                       : st.available_entries < need        ? "not enough NVS room"
                                                            : nullptr;
    if (room != nullptr) {
      ESP_LOGE(TAG, "new host key not saved (%s): SSH stays off", room);
      ok = false;
    }
  }
  if (ok) {
    ok = nvs_set_str(h, "host_key", b64) == ESP_OK && nvs_commit(h) == ESP_OK;
    if (ok) {
      this->host_key_ = b64;
      ESP_LOGI(TAG, "new Ed25519 host key generated and saved");
    } else {
      ESP_LOGE(TAG, "new host key not saved: SSH stays off");
    }
  }
  if (b64 != nullptr) {
    memset(b64, 0, strlen(b64));
    ssh_string_free_char(b64);
  }
  ssh_key_free(key);
  nvs_close(h);
  return ok;
}

int SSHConsole::auth_none_cb(ssh_session session, const char *user, void *userdata) {
  ssh_set_auth_methods(session, SSH_AUTH_METHOD_PASSWORD | SSH_AUTH_METHOD_PUBLICKEY);
  return SSH_AUTH_DENIED;
}

int SSHConsole::auth_password_cb(ssh_session session, const char *user, const char *password, void *userdata) {
  auto *console = static_cast<SSHConsole *>(userdata);
  if (user == nullptr || password == nullptr) {
    return SSH_AUTH_DENIED;
  }
  if (console->username_.empty() || console->password_.empty() || strcmp(user, console->username_.c_str()) != 0 ||
      strcmp(password, console->password_.c_str()) != 0) {
    // The name is the client's, before any check: only printable ASCII reaches the log, at most 32 characters.
    char shown[33];
    size_t k = 0;
    for (; user[k] != '\0' && k < sizeof(shown) - 1; k++) {
      shown[k] = user[k] >= 0x20 && user[k] < 0x7f ? user[k] : '?';
    }
    shown[k] = '\0';
    ESP_LOGW(TAG, "password auth refused for user '%s'%s", shown, user[k] != '\0' ? " (cut)" : "");
    return SSH_AUTH_DENIED;
  }
  console->authenticated_ = true;
  ESP_LOGI(TAG, "password auth accepted for user '%s'", user);
  return SSH_AUTH_SUCCESS;
}

int SSHConsole::auth_pubkey_cb(ssh_session session, const char *user, ssh_key pubkey, char signature_state,
                               void *userdata) {
  auto *console = static_cast<SSHConsole *>(userdata);
  if (user == nullptr || pubkey == nullptr || console->username_.empty() ||
      strcmp(user, console->username_.c_str()) != 0) {
    return SSH_AUTH_DENIED;
  }
  if (!console->key_authorized_(pubkey)) {
    ESP_LOGW(TAG, "public key auth refused for user '%s'", user);
    return SSH_AUTH_DENIED;
  }
  if (signature_state == SSH_PUBLICKEY_STATE_NONE) {
    return SSH_AUTH_SUCCESS;  // key is known, tell the client to sign
  }
  if (signature_state == SSH_PUBLICKEY_STATE_VALID) {
    console->authenticated_ = true;
    ESP_LOGI(TAG, "public key auth accepted for user '%s'", user);
    return SSH_AUTH_SUCCESS;
  }
  return SSH_AUTH_DENIED;
}

bool SSHConsole::key_authorized_(ssh_key pubkey) {
  const char *cursor = this->authorized_keys_.c_str();
  while (*cursor != '\0') {
    const char *line_start = cursor;
    const char *newline = strchr(cursor, '\n');
    size_t line_len = (newline != nullptr) ? static_cast<size_t>(newline - line_start) : strlen(line_start);
    cursor = (newline != nullptr) ? newline + 1 : line_start + line_len;

    std::string line(line_start, line_len);
    size_t first = line.find_first_not_of(" \t\r");
    if (first == std::string::npos || line[first] == '#') {
      continue;
    }
    size_t last = line.find_last_not_of(" \t\r");
    std::string trimmed = line.substr(first, last - first + 1);

    size_t type_end = trimmed.find_first_of(" \t");
    if (type_end == std::string::npos) {
      continue;
    }
    std::string type = trimmed.substr(0, type_end);
    size_t blob_start = trimmed.find_first_not_of(" \t", type_end);
    if (blob_start == std::string::npos) {
      continue;
    }
    size_t blob_end = trimmed.find_first_of(" \t", blob_start);
    std::string blob = trimmed.substr(blob_start, blob_end == std::string::npos ? std::string::npos
                                                                                : blob_end - blob_start);

    enum ssh_keytypes_e key_type = ssh_key_type_from_name(type.c_str());
    if (key_type == SSH_KEYTYPE_UNKNOWN) {
      continue;
    }
    ssh_key authorized = nullptr;
    if (ssh_pki_import_pubkey_base64(blob.c_str(), key_type, &authorized) != SSH_OK || authorized == nullptr) {
      if (authorized != nullptr) {
        ssh_key_free(authorized);
      }
      continue;
    }
    bool match = ssh_key_cmp(authorized, pubkey, SSH_KEY_CMP_PUBLIC) == 0;
    ssh_key_free(authorized);
    if (match) {
      return true;
    }
  }
  return false;
}

ssh_channel SSHConsole::channel_open_cb(ssh_session session, void *userdata) {
  auto *console = static_cast<SSHConsole *>(userdata);
  if (console->channel_ != nullptr) {
    return nullptr;  // one channel at a time
  }
  console->channel_ = ssh_channel_new(session);
  if (console->channel_ == nullptr) {
    return nullptr;
  }
  ssh_set_channel_callbacks(console->channel_, &console->channel_cb_);
  return console->channel_;
}

int SSHConsole::pty_request_cb(ssh_session session, ssh_channel channel, const char *term, int width, int height,
                               int pxwidth, int pwheight, void *userdata) {
  return SSH_OK;
}

int SSHConsole::shell_request_cb(ssh_session session, ssh_channel channel, void *userdata) { return SSH_OK; }

int SSHConsole::cmd_help(void *context, int argc, char **argv) {
  auto *console = static_cast<SSHConsole *>(context);
  for (const auto &command : COMMANDS_) {
    console->printf_("%-8s %s\r\n", command.name, command.help);
  }
  for (size_t i = 0; i < console->read_n_; i++) {
    console->printf_("%-8s %s\r\n", console->read_cmds_[i].name, console->read_cmds_[i].help);
  }
  return 0;
}

void SSHConsole::add_read_command(const char *name, const char *help, ReadCommand fn) {
  if (this->read_n_ >= MAX_READ_COMMANDS) {
    ESP_LOGE(TAG, "too many read commands, '%s' not added", name);
    return;
  }
  ReadEntry &e = this->read_cmds_[this->read_n_++];
  e = ReadEntry{name, help, fn, this};
  if (this->console_ready_) {
    this->register_read_(e);
  }
}

void SSHConsole::register_read_(ReadEntry &e) {
  esp_console_cmd_t console_cmd{};
  console_cmd.command = e.name;
  console_cmd.help = e.help;
  console_cmd.func_w_context = &SSHConsole::cmd_read_;
  console_cmd.context = &e;
  esp_err_t err = esp_console_cmd_register(&console_cmd);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "registering '%s' failed: %s", e.name, esp_err_to_name(err));
  }
}

int SSHConsole::cmd_read_(void *context, int argc, char **argv) {
  auto *e = static_cast<ReadEntry *>(context);
  e->fn(e->console);
  return 0;
}

int SSHConsole::cmd_status(void *context, int argc, char **argv) {
  auto *console = static_cast<SSHConsole *>(context);
  char buf[sizeof(console->status_buf_)];
  {
    LockGuard guard(console->status_mu_);
    memcpy(buf, console->status_buf_, sizeof(buf));
  }
  buf[sizeof(buf) - 1] = '\0';
  console->write_(buf);
  return 0;
}

// The command goes to the main loop, which decides and switches; the answer is the loop's answer to this
// command (the state after it, refused or not).
int SSHConsole::cmd_relay(void *context, int argc, char **argv) {
  auto *console = static_cast<SSHConsole *>(context);
  const char *a = argc >= 2 ? argv[1] : "";
  bool off = strcmp(a, "off") == 0;
  if (!off && strcmp(a, "on") != 0 && strcmp(a, "toggle") != 0) {
    console->write_("usage: relay on|off|toggle\r\n");
    return 1;
  }
  Phase idle = Phase::PHASE_IDLE;
  if (off) {
    if (!console->relay_stop_.phase.compare_exchange_strong(idle, Phase::PHASE_RESERVING)) {
      console->write_("relay busy: an earlier OFF is still with the main loop\r\n");
      return 1;
    }
  } else {
    if (console->relay_stop_.phase.load() != Phase::PHASE_IDLE) {
      console->write_("refused: an OFF is still waiting\r\n");
      return 1;
    }
    if (console->relay_start_.phase.load() != Phase::PHASE_IDLE) {
      console->write_("relay busy: an earlier start is still with the main loop\r\n");
      return 1;
    }
    console->relay_start_.cmd.store(strcmp(a, "on") == 0 ? 1 : 2);
    console->relay_start_ms_.store(millis());
    // The check above keeps the payload of a start still with the loop; the reservation decides busy, so the wait below
    // is only ever for this start.
    if (!console->relay_start_.phase.compare_exchange_strong(idle, Phase::PHASE_RESERVING)) {
      console->write_("relay busy: an earlier start is still with the main loop\r\n");
      return 1;
    }
  }
  Request &r = off ? console->relay_stop_ : console->relay_start_;
  // Reserved first, the restart flag read after: the loop sets the flag before it reads the phases at the restart and
  // waits while a request is reserved, so either this read sees the flag or the loop waits for this request. The loop
  // never claims a reserved request: flag set, it is freed and refused (no relay command runs once the restart is
  // scheduled); flag clear, it is posted and done before the restart. Nothing blocks between reserve and post.
  if (console->restart_pending_.load()) {
    r.phase.store(Phase::PHASE_IDLE);
    console->write_("refused: a restart is scheduled, relay not changed\r\n");
    return 1;
  }
  r.phase.store(Phase::PHASE_POSTED);
  // An unclaimed start is withdrawn (never left to run later); an OFF stays and is done by the loop.
  switch (console->await_(r.phase, !off)) {
    case Wait::WAIT_WITHDRAWN:
      console->write_("relay: not taken by the main loop in 2 s, start withdrawn\r\n");
      return 1;
    case Wait::WAIT_LEFT:
      console->write_("relay: request waiting for the main loop\r\n");
      return 1;
    case Wait::WAIT_UNKNOWN:
      console->write_("relay: taken by the main loop, no answer in 2 s, outcome unknown\r\n");
      return 1;
    case Wait::WAIT_ANSWERED:
      break;
  }
  bool on = r.on.load(), ok = r.ok.load();
  r.phase.store(Phase::PHASE_IDLE);
  console->printf_("relay: %s%s\r\n", on ? "on" : "off", ok ? "" : " (refused)");
  return 0;
}

int SSHConsole::cmd_led(void *context, int argc, char **argv) {
  auto *console = static_cast<SSHConsole *>(context);
  const char *a = argc >= 2 ? argv[1] : "";
  uint8_t cmd = strcmp(a, "off") == 0 ? 1 : strcmp(a, "on") == 0 ? 2 : strcmp(a, "toggle") == 0 ? 3 : 0;
  if (cmd == 0) {
    console->write_("usage: led on|off|toggle\r\n");
    return 1;
  }
  if (console->led_req_.phase.load() != Phase::PHASE_IDLE) {
    console->write_("led busy: an earlier led request is still with the main loop\r\n");
    return 1;
  }
  console->led_req_.cmd.store(cmd);
  Phase idle = Phase::PHASE_IDLE;
  if (!console->led_req_.phase.compare_exchange_strong(idle, Phase::PHASE_POSTED)) {
    console->write_("led busy: an earlier led request is still with the main loop\r\n");
    return 1;
  }
  switch (console->await_(console->led_req_.phase, false)) {
    case Wait::WAIT_LEFT:
      console->write_("led: request waiting for the main loop\r\n");
      return 1;
    case Wait::WAIT_UNKNOWN:
      console->write_("led: taken by the main loop, no answer in 2 s, outcome unknown\r\n");
      return 1;
    default:
      break;
  }
  bool on = console->led_req_.on.load();
  console->led_req_.phase.store(Phase::PHASE_IDLE);
  console->printf_("led: %s\r\n", on ? "on" : "off");
  return 0;
}

int SSHConsole::cmd_heap(void *context, int argc, char **argv) {
  auto *console = static_cast<SSHConsole *>(context);
  console->printf_("free heap: %u bytes\r\n", static_cast<unsigned>(esp_get_free_heap_size()));
  console->printf_("min free heap: %u bytes\r\n", static_cast<unsigned>(esp_get_minimum_free_heap_size()));
  return 0;
}

// A fixed table of task records, one checked row at a time; busy when there are more tasks. The table
// points to the names in the task records, so each name is copied while the scheduler is suspended (a task deleted
// afterwards leaves its record to be reused); the rows are written from the copies once the scheduler runs again.
int SSHConsole::cmd_tasks(void *context, int argc, char **argv) {
  auto *console = static_cast<SSHConsole *>(context);
  static constexpr UBaseType_t MAX_TASKS = 24;
  TaskStatus_t *st = new (std::nothrow) TaskStatus_t[MAX_TASKS];
  char (*names)[configMAX_TASK_NAME_LEN] = new (std::nothrow) char[MAX_TASKS][configMAX_TASK_NAME_LEN];
  if (st == nullptr || names == nullptr) {
    delete[] st;
    delete[] names;
    console->write_("busy: no memory\r\n");
    return 1;
  }
  vTaskSuspendAll();
  UBaseType_t n = uxTaskGetNumberOfTasks() <= MAX_TASKS ? uxTaskGetSystemState(st, MAX_TASKS, nullptr) : 0;
  for (UBaseType_t k = 0; k < n; k++) {
    int j = 0;
    for (; j < configMAX_TASK_NAME_LEN - 1 && st[k].pcTaskName[j] != '\0'; j++) names[k][j] = st[k].pcTaskName[j];
    names[k][j] = '\0';
  }
  xTaskResumeAll();
  if (n == 0) {
    console->printf_("busy: more than %u tasks\r\n", static_cast<unsigned>(MAX_TASKS));
  } else {
    console->write_("name             state prio min free stack (bytes)\r\n");
    static const char STATES[] = "RRBSDI";
    for (UBaseType_t k = 0; k < n; k++) {
      int s = static_cast<int>(st[k].eCurrentState);
      console->printf_("%-16.16s %c     %2u   %u\r\n", names[k], s >= 0 && s < 6 ? STATES[s] : '?',
                       static_cast<unsigned>(st[k].uxCurrentPriority),
                       static_cast<unsigned>(st[k].usStackHighWaterMark));
    }
  }
  delete[] st;
  delete[] names;
  return 0;
}

// The answer is the loop's answer to this restart (restart_phase_), read only after the loop gave it.
int SSHConsole::cmd_restart(void *context, int argc, char **argv) {
  auto *console = static_cast<SSHConsole *>(context);
  Phase idle = Phase::PHASE_IDLE;
  if (!console->restart_phase_.compare_exchange_strong(idle, Phase::PHASE_POSTED)) {
    console->write_("restart busy: an earlier restart request is still with the main loop\r\n");
    return 1;
  }
  // Not taken: withdrawn, never left to restart later. Taken but not answered: left to the loop, which may still
  // restart.
  switch (console->await_(console->restart_phase_, true)) {
    case Wait::WAIT_WITHDRAWN:
      console->write_("restart: not taken by the main loop in 2 s, withdrawn\r\n");
      return 1;
    case Wait::WAIT_UNKNOWN:
      console->write_("restart: taken by the main loop, no answer in 2 s, outcome unknown (may still restart)\r\n");
      return 1;
    default:
      break;
  }
  const char *why = console->restart_why_.load();
  console->restart_phase_.store(Phase::PHASE_IDLE);
  if (why == ALREADY_SCHEDULED) {
    console->write_("restart: already scheduled\r\n");
    return 0;
  }
  if (why != nullptr) {
    console->printf_("restart refused: %s\r\n", why);
    return 1;
  }
  console->write_("restarting\r\n");
  return 0;
}

}  // namespace ssh_console
}  // namespace esphome
