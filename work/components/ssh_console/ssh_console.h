#pragma once

#include <atomic>
#include <cstddef>
#include <cstring>
#include <string>

#include <libssh/callbacks.h>
#include <libssh/libssh.h>

#include "esphome/components/light/light_state.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/switch/switch.h"
#include "esphome/core/component.h"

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
  void set_voltage(sensor::Sensor *voltage) { this->voltage_ = voltage; }
  void set_current(sensor::Sensor *current) { this->current_ = current; }
  void set_power(sensor::Sensor *power) { this->power_ = power; }
  void set_ntc(sensor::Sensor *ntc) { this->ntc_ = ntc; }
  void set_led(light::LightState *led) { this->led_ = led; }

 protected:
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
  bool write_(const char *data, size_t len);
  void write_(const char *text) { this->write_(text, strlen(text)); }
  void printf_(const char *fmt, ...) __attribute__((format(printf, 2, 3)));

  std::string username_;
  std::string password_;
  std::string host_key_;
  std::string authorized_keys_;
  std::string prompt_;

  switch_::Switch *relay_{nullptr};
  sensor::Sensor *voltage_{nullptr};
  sensor::Sensor *current_{nullptr};
  sensor::Sensor *power_{nullptr};
  sensor::Sensor *ntc_{nullptr};
  light::LightState *led_{nullptr};

  struct ssh_server_callbacks_struct server_cb_{};
  struct ssh_channel_callbacks_struct channel_cb_{};
  ssh_channel channel_{nullptr};
  bool authenticated_{false};
  std::atomic<bool> restart_requested_{false};
};

}  // namespace ssh_console
}  // namespace esphome
