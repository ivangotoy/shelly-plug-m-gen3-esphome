#pragma once

#include <atomic>
#include <cstddef>
#include <cstring>
#include <functional>
#include <string>

#include <libssh/callbacks.h>
#include <libssh/libssh.h>

#include "esphome/components/light/light_state.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/switch/switch.h"
#ifdef USE_TEXT_SENSOR
#include "esphome/components/text_sensor/text_sensor.h"
#endif
#include "esphome/core/component.h"
#include "esphome/core/helpers.h"
#include <vector>

namespace esphome {
namespace ssh_console {

class SSHConsole : public Component {
 public:
  struct ConsoleCommand {
    const char *name;
    const char *help;
    int (*func)(void *context, int argc, char **argv);
  };

  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI; }

  void set_username(const std::string &username) { this->username_ = username; }
  void set_password(const std::string &password) { this->password_ = password; }
  void set_host_key(const std::string &host_key) { this->host_key_ = host_key; }
  void set_authorized_keys(const std::string &keys) { this->authorized_keys_ = keys; }
  void set_relay(switch_::Switch *relay) { this->relay_ = relay; }
  // Relay command of the console: runs in the main loop with 0 off, 1 on, 2 toggle; returns the relay state.
  void set_relay_request(std::function<bool(int, uint32_t)> fn) { this->relay_request_ = std::move(fn); }
  // Restart of the console: runs in the main loop; returns why it is refused, else nullptr. With now false it only
  // answers; with now true it restarts. Without it the console refuses every restart.
  using RestartRequest = const char *(*)(bool now);
  void set_restart_request(RestartRequest fn) { this->restart_request_ = fn; }
  void set_voltage(sensor::Sensor *voltage) { this->voltage_ = voltage; }
  void set_current(sensor::Sensor *current) { this->current_ = current; }
  void set_power(sensor::Sensor *power) { this->power_ = power; }
  void set_ntc(sensor::Sensor *ntc) { this->ntc_ = ntc; }
  void set_led(light::LightState *led) { this->led_ = led; }
#ifdef USE_TEXT_SENSOR
  void add_status_text(text_sensor::TextSensor *text) { this->status_texts_.push_back(text); }
#endif
  // Read-only diagnostic command added by other code (bounded status, event, queue and history reads). The function
  // runs in the SSH task, writes with out() and must only read data that is safe to read from another task.
  using ReadCommand = void (*)(SSHConsole *console);
  void add_read_command(const char *name, const char *help, ReadCommand fn);
  void out(const char *text) { this->write_(text); }

 protected:
  struct ReadEntry {
    const char *name;
    const char *help;
    ReadCommand fn;
    SSHConsole *console;
  };
  static const size_t MAX_READ_COMMANDS = 4;
  ReadEntry read_cmds_[MAX_READ_COMMANDS]{};
  size_t read_n_{0};
  bool console_ready_{false};
  void register_read_(ReadEntry &e);
  static int cmd_read_(void *context, int argc, char **argv);

  // libssh callbacks; userdata is this
  static int auth_none_cb(ssh_session session, const char *user, void *userdata);
  static int auth_password_cb(ssh_session session, const char *user, const char *password, void *userdata);
  static int auth_pubkey_cb(ssh_session session, const char *user, ssh_key pubkey, char signature_state,
                            void *userdata);
  static ssh_channel channel_open_cb(ssh_session session, void *userdata);
  static int pty_request_cb(ssh_session session, ssh_channel channel, const char *term, int width, int height,
                            int pxwidth, int pwheight, void *userdata);
  static int shell_request_cb(ssh_session session, ssh_channel channel, void *userdata);

  // esp_console commands; context is this
  static int cmd_help(void *context, int argc, char **argv);
  static int cmd_status(void *context, int argc, char **argv);
  static int cmd_relay(void *context, int argc, char **argv);
  static int cmd_led(void *context, int argc, char **argv);
  static int cmd_heap(void *context, int argc, char **argv);
  static int cmd_tasks(void *context, int argc, char **argv);
  static int cmd_restart(void *context, int argc, char **argv);

  static const ConsoleCommand COMMANDS_[];

  static void task_entry_(void *arg);

  void run_();
  void handle_session_(ssh_session session);
  void console_loop_(ssh_channel channel);
  void run_line_(char *line);
  bool key_authorized_(ssh_key pubkey);
  bool load_or_make_host_key_();
  bool write_(const char *data, size_t len);
  void write_(const char *text) { this->write_(text, strlen(text)); }
  void printf_(const char *fmt, ...) __attribute__((format(printf, 2, 3)));

  std::string username_;
  std::string password_;
  std::string host_key_;
  std::string authorized_keys_;
  std::string prompt_;

  switch_::Switch *relay_{nullptr};  // read in the main loop only
  std::function<bool(int, uint32_t)> relay_request_;
  sensor::Sensor *voltage_{nullptr};
  sensor::Sensor *current_{nullptr};
  sensor::Sensor *power_{nullptr};
  sensor::Sensor *ntc_{nullptr};
  light::LightState *led_{nullptr};
#ifdef USE_TEXT_SENSOR
  std::vector<text_sensor::TextSensor *> status_texts_;
#endif
  // Copy of the status, made in the main loop once per second; the SSH task copies it under the lock and sends the
  // copy after it (no write while the lock is held).
  Mutex status_mu_;
  char status_buf_[1024]{};
  uint32_t status_ms_{0};
  // Commands for the main loop: a stop is always taken and cancels a waiting start; a start is refused while a
  // stop waits. done_ counts the handled commands; relay_on_ and led_on_ are the states after the last loop.
  std::atomic<uint8_t> relay_stop_{0}, relay_start_{0}, led_cmd_{0};
  std::atomic<uint32_t> relay_start_ms_{0};  // millis() when the waiting start was asked
  std::atomic<uint32_t> done_{0};
  std::atomic<bool> relay_on_{false}, led_on_{false}, relay_ok_{true};
  bool wait_done_(uint32_t before);
  void snapshot_();

  struct ssh_server_callbacks_struct server_cb_{};
  struct ssh_channel_callbacks_struct channel_cb_{};
  ssh_channel channel_{nullptr};
  bool authenticated_{false};
  std::atomic<bool> restart_requested_{false};
  RestartRequest restart_request_{nullptr};
  std::atomic<const char *> restart_why_{nullptr};  // the refusal of the last restart, nullptr when it goes ahead
  bool restart_due_{false};                         // main loop only
  uint32_t restart_at_{0};
};

}  // namespace ssh_console
}  // namespace esphome
