#pragma once

#include <functional>

#include "esphome/core/component.h"
#include "esphome/core/defines.h"
#ifdef USE_WEBSERVER_OTA
#include "esphome/components/web_server_base/web_server_base.h"
#endif

namespace esphome {
namespace ota_key_required {

// Keeps the native upload (and the native API of a unit without its key) from taking a client unless admitted
//. The gated component's loop is held off; ESPHome's own wake-up (a new connection) re-enables it at the
// start of the next main loop pass, where this component, earlier in the active list, holds it off again before it
// runs. A last check sits in the upload's start callback (plugext::ota_begin).
#ifdef USE_WEBSERVER_OTA
// ESPHome's web upload (POST /update) comes with captive_portal and is served while the portal is up. It writes the
// image without the unit key and without admit, and in safe mode without any login (the web login is set after the
// safe-mode return). This handler is registered first, takes every such request, writes nothing and answers 403:
// uploads go only through the native upload above, in every boot mode. Wi-Fi setup through the portal stays.
class UploadRefuse : public AsyncWebHandler {
 public:
  bool canHandle(AsyncWebServerRequest *request) const override;
  void handleRequest(AsyncWebServerRequest *request) override;
  void handleUpload(AsyncWebServerRequest *request, const std::string &filename, size_t index, uint8_t *data,
                    size_t len, bool final) override {}
  void handleBody(AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total) override {}
};
#endif

class OtaGate : public Component {
 public:
  void set_ota(Component *ota) { this->ota_ = ota; }
  void set_admit(std::function<bool()> fn) { this->admit_ = std::move(fn); }
  void set_api(Component *api) { this->api_ = api; }
  void set_api_admit(std::function<bool()> fn) { this->api_admit_ = std::move(fn); }

  void setup() override;
  void loop() override;
  void dump_config() override;
  // Ahead of the upload and the API in the loop order (same group, sorted first), and set up before the web upload
  // (AFTER_WIFI), so the refusing handler is matched first.
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI + 1.0f; }

 protected:
  bool key_present_() const;
  static void hold_(Component *c, bool open, bool &was_open);

  Component *ota_{nullptr};
  Component *api_{nullptr};
  std::function<bool()> admit_;
  std::function<bool()> api_admit_;
  bool saved_key_{false};  // safe mode: the saved unit key exists
  bool ota_open_{true}, api_open_{true};
};

}  // namespace ota_key_required
}  // namespace esphome
