#include "ota_gate.h"

#include "esphome/components/api/api_server.h"
#include "esphome/core/log.h"

namespace esphome {
namespace ota_key_required {

static const char *const TAG = "ota_gate";

#ifdef USE_WEBSERVER_OTA
bool UploadRefuse::canHandle(AsyncWebServerRequest *request) const {
  if (request->method() != HTTP_POST) return false;
  char buf[AsyncWebServerRequest::URL_BUF_SIZE];
  return request->url_to(buf) == "/update";  // the same match as ESPHome's web upload
}

void UploadRefuse::handleRequest(AsyncWebServerRequest *request) {
  ESP_LOGW(TAG, "web upload refused: uploads only through the native upload with the unit key");
  request->send(403, "text/plain", "Web upload is off: uploads only with the unit key");
}
#endif

void OtaGate::setup() {
#ifdef USE_WEBSERVER_OTA
  // Runs in safe mode too (registered before safe_mode); without a web server base there is no web upload either.
  if (web_server_base::global_web_server_base != nullptr)
    web_server_base::global_web_server_base->add_handler_without_auth(new UploadRefuse());  // NOLINT
#endif
  // Safe mode never constructs the API server: the upload uses the saved key then; without one it is refused.
#if defined(USE_API_NOISE) && defined(USE_OTA_ENCRYPTION_PROVISIONED)
  noise::psk_t psk{};
  this->saved_key_ = api::global_api_server == nullptr && api::load_saved_noise_psk(psk);
  psk.fill(0);
#endif
}

bool OtaGate::key_present_() const {
  auto *a = api::global_api_server;
  if (a != nullptr) return a->get_noise_ctx().has_psk();
  return this->saved_key_;
}

void OtaGate::hold_(Component *c, bool open, bool &was_open) {
  if (c == nullptr) return;
  if (open) {
    if (!was_open) c->enable_loop();  // a client that waited is taken now
  } else {
    c->disable_loop();  // no effect when it is already off
  }
  was_open = open;
}

void OtaGate::loop() {
  bool ota = this->key_present_() && this->admit_ && this->admit_();
  hold_(this->ota_, ota, this->ota_open_);
  if (this->api_ != nullptr) {
    bool api = this->api_admit_ && this->api_admit_();
    hold_(this->api_, api, this->api_open_);
  }
}

void OtaGate::dump_config() {
  ESP_LOGCONFIG(TAG, "Upload gate: unit key required (%s), maintenance rule from the YAML",
                api::global_api_server == nullptr ? (this->saved_key_ ? "safe mode, saved key" : "safe mode, NO key")
                                                  : "API key");
}

}  // namespace ota_key_required
}  // namespace esphome
