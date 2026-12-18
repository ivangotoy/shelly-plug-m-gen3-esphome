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

namespace esphome {
namespace ssh_console {

static const char *const TAG = "ssh_console";

static const uint16_t SSH_PORT = 22;
// libssh peaks at about 4.7 KB of stack during key exchange; the console adds a 1.5 KB task list buffer.
static const size_t SSH_TASK_STACK_SIZE = 12288;
// Same priority as ESPHome's loopTask: the task only ever blocks on sockets, so it never starves the main loop.
static const UBaseType_t SSH_TASK_PRIORITY = 1;
static const uint32_t AUTH_TIMEOUT_MS = 30000;
static const uint32_t AUTH_POLL_MS = 100;
static const uint32_t READ_TIMEOUT_MS = 200;
static const size_t MAX_LINE_LEN = 256;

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
  // fault that came in between still refuses it, logged).
  if (this->restart_due_ && millis() - this->restart_at_ >= 300) {
    this->restart_due_ = false;
    this->restart_request_(true);
  }
  // Console commands, in the main loop.
  bool handled = false;
  if (this->restart_requested_.exchange(false)) {
    const char *why = this->restart_request_ ? this->restart_request_(false) : "not available";
    this->restart_why_.store(why);
    if (why == nullptr) {
      this->restart_due_ = true;
      this->restart_at_ = millis();
    }
    handled = true;
  }
  if (this->relay_stop_.exchange(0) != 0) {
    this->relay_start_.store(0);
    if (this->relay_request_) this->relay_ok_.store(this->relay_request_(0, 0));
    handled = true;
  } else if (uint8_t s = this->relay_start_.exchange(0)) {
    // The age lets the controller refuse a start older than the last OFF (a stop always wins).
    if (this->relay_request_) {
      this->relay_ok_.store(this->relay_request_(s == 2 ? 2 : 1, millis() - this->relay_start_ms_.load()));
    }
    handled = true;
  }
  if (uint8_t l = this->led_cmd_.exchange(0)) {
    bool on = l == 3 ? !this->led_->remote_values.is_on() : l == 2;
    this->led_->make_call().set_state(on).perform();
    handled = true;
  }
  if (handled) {
    this->status_ms_ = 0;  // a new snapshot now
    this->snapshot_();
    this->done_.fetch_add(1);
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
  add("uptime:    %u s\r\n", static_cast<unsigned>(millis() / 1000));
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

// Waits up to 2 s for the main loop to handle the command given after done_ was before.
bool SSHConsole::wait_done_(uint32_t before) {
  uint32_t start = millis();
  while (this->done_.load() == before) {
    if (millis() - start > 2000) return false;
    vTaskDelay(pdMS_TO_TICKS(20));
  }
  return true;
}

void SSHConsole::dump_config() {
  ESP_LOGCONFIG(TAG, "SSH console:");
  ESP_LOGCONFIG(TAG, "  Port: %u", SSH_PORT);
  ESP_LOGCONFIG(TAG, "  Username: %s", this->username_.empty() ? "(none: no login)" : this->username_.c_str());
  ESP_LOGCONFIG(TAG, "  Password login: %s", this->password_.empty() ? "off" : "on");
  ESP_LOGCONFIG(TAG, "  Task stack: %u bytes, priority %u", static_cast<unsigned>(SSH_TASK_STACK_SIZE),
                static_cast<unsigned>(SSH_TASK_PRIORITY));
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

  while (true) {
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

// The command goes to the main loop, which decides and switches; the answer is the state after it.
int SSHConsole::cmd_relay(void *context, int argc, char **argv) {
  auto *console = static_cast<SSHConsole *>(context);
  const char *a = argc >= 2 ? argv[1] : "";
  uint32_t before = console->done_.load();
  if (strcmp(a, "off") == 0) {
    console->relay_start_.store(0);
    console->relay_stop_.store(1);
  } else if (strcmp(a, "on") == 0 || strcmp(a, "toggle") == 0) {
    if (console->relay_stop_.load() != 0) {
      console->write_("refused: an OFF is still waiting\r\n");
      return 1;
    }
    console->relay_start_ms_.store(millis());
    console->relay_start_.store(strcmp(a, "on") == 0 ? 1 : 2);
  } else {
    console->write_("usage: relay on|off|toggle\r\n");
    return 1;
  }
  if (!console->wait_done_(before)) {
    // An unclaimed start is withdrawn (never left to run later); an OFF stays and is done by the loop.
    if (console->relay_start_.exchange(0) != 0) {
      console->write_("relay: not taken by the main loop in 2 s, start withdrawn\r\n");
    } else {
      console->write_("relay: request waiting for the main loop\r\n");
    }
    return 1;
  }
  console->printf_("relay: %s%s\r\n", console->relay_on_.load() ? "on" : "off",
                   console->relay_ok_.load() ? "" : " (refused)");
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
  uint32_t before = console->done_.load();
  console->led_cmd_.store(cmd);
  if (!console->wait_done_(before)) {
    console->write_("led: request waiting for the main loop\r\n");
    return 1;
  }
  console->printf_("led: %s\r\n", console->led_on_.load() ? "on" : "off");
  return 0;
}

int SSHConsole::cmd_heap(void *context, int argc, char **argv) {
  auto *console = static_cast<SSHConsole *>(context);
  console->printf_("free heap: %u bytes\r\n", static_cast<unsigned>(esp_get_free_heap_size()));
  console->printf_("min free heap: %u bytes\r\n", static_cast<unsigned>(esp_get_minimum_free_heap_size()));
  return 0;
}

// A fixed table of task records, one checked row at a time; busy when there are more tasks.
int SSHConsole::cmd_tasks(void *context, int argc, char **argv) {
  auto *console = static_cast<SSHConsole *>(context);
  static constexpr UBaseType_t MAX_TASKS = 24;
  TaskStatus_t *st = new (std::nothrow) TaskStatus_t[MAX_TASKS];
  if (st == nullptr) {
    console->write_("busy: no memory\r\n");
    return 1;
  }
  UBaseType_t n = uxTaskGetNumberOfTasks() <= MAX_TASKS ? uxTaskGetSystemState(st, MAX_TASKS, nullptr) : 0;
  if (n == 0) {
    console->printf_("busy: more than %u tasks\r\n", static_cast<unsigned>(MAX_TASKS));
  } else {
    console->write_("name             state prio min free stack (bytes)\r\n");
    static const char STATES[] = "RRBSDI";
    for (UBaseType_t k = 0; k < n; k++) {
      int s = static_cast<int>(st[k].eCurrentState);
      console->printf_("%-16.16s %c     %2u   %u\r\n", st[k].pcTaskName, s >= 0 && s < 6 ? STATES[s] : '?',
                       static_cast<unsigned>(st[k].uxCurrentPriority),
                       static_cast<unsigned>(st[k].usStackHighWaterMark));
    }
  }
  delete[] st;
  return 0;
}

int SSHConsole::cmd_restart(void *context, int argc, char **argv) {
  auto *console = static_cast<SSHConsole *>(context);
  uint32_t before = console->done_.load();
  console->restart_requested_ = true;
  if (!console->wait_done_(before)) {
    // Not taken: withdrawn, never left to restart later.
    console->restart_requested_ = false;
    console->write_("restart: not taken by the main loop in 2 s, withdrawn\r\n");
    return 1;
  }
  const char *why = console->restart_why_.load();
  if (why != nullptr) {
    console->printf_("restart refused: %s\r\n", why);
    return 1;
  }
  console->write_("restarting\r\n");
  return 0;
}

}  // namespace ssh_console
}  // namespace esphome
