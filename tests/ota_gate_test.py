#!/usr/bin/env python3
"""The web upload of the captive portal (POST /update) must not write an image, in either boot mode.

Compiles the real work/components/ota_key_required/ota_gate.cpp against small stand-ins for the ESPHome headers it
uses. The components are set up in ESPHome's order (higher setup priority first): the OtaGate with its own
get_setup_priority(), then a recording stand-in for ESPHome's WebServerOTAComponent (setup priority AFTER_WIFI, which
adds its /update handler through add_handler in setup()). Requests are dispatched like web_server_idf: the first
handler in insertion order whose canHandle() is true gets the upload chunks and the request.
Run both with the API server present (normal boot) and absent (safe mode). One line per test, then "passed N failed M".
"""

import os
import subprocess
import sys
import tempfile

R = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GATE = os.path.join(R, "work", "components", "ota_key_required")

STUBS = {
    "esphome/core/defines.h": """#pragma once
#define USE_WEBSERVER_OTA
#define USE_CAPTIVE_PORTAL
#define USE_WEBSERVER_OTA_DISABLED
""",
    "esphome/core/log.h": """#pragma once
#define ESP_LOGW(...) ((void) 0)
#define ESP_LOGI(...) ((void) 0)
#define ESP_LOGCONFIG(...) ((void) 0)
""",
    "esphome/core/component.h": """#pragma once
namespace esphome {
namespace setup_priority {
inline constexpr float WIFI = 250.0f;
inline constexpr float AFTER_WIFI = 200.0f;
}  // namespace setup_priority
class Component {
 public:
  virtual ~Component() = default;
  virtual void setup() {}
  virtual void loop() {}
  virtual void dump_config() {}
  virtual float get_setup_priority() const { return 600.0f; }
  void enable_loop() { this->loop_on = true; }
  void disable_loop() { this->loop_on = false; }
  bool loop_on{true};
};
}  // namespace esphome
""",
    "esphome/components/api/api_server.h": """#pragma once
namespace esphome::api {
struct NoiseCtx {
  bool psk{false};
  bool has_psk() const { return psk; }
};
struct APIServer {
  NoiseCtx ctx;
  NoiseCtx &get_noise_ctx() { return ctx; }
};
inline APIServer *global_api_server = nullptr;
}  // namespace esphome::api
""",
    "esphome/components/web_server_base/web_server_base.h": """#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>
namespace esphome::web_server_idf {
enum http_method { HTTP_GET = 1, HTTP_POST = 3 };
class AsyncWebServerRequest {
 public:
  static constexpr size_t URL_BUF_SIZE = 64;
  http_method method_v;
  std::string url_v;
  int code{0};
  http_method method() const { return method_v; }
  std::string url_to(std::span<char, URL_BUF_SIZE>) const { return url_v; }
  void send(int c, const char * = nullptr, const char * = nullptr) { code = c; }
};
class AsyncWebHandler {
 public:
  virtual ~AsyncWebHandler() {}
  virtual bool canHandle(AsyncWebServerRequest *) const { return false; }
  virtual void handleRequest(AsyncWebServerRequest *) {}
  virtual void handleUpload(AsyncWebServerRequest *, const std::string &, size_t, uint8_t *, size_t, bool) {}
  virtual void handleBody(AsyncWebServerRequest *, uint8_t *, size_t, size_t, size_t) {}
};
}  // namespace esphome::web_server_idf
using namespace esphome::web_server_idf;
namespace esphome::web_server_base {
// Handlers in insertion order; add_handler (with login) and add_handler_without_auth keep one order.
class WebServerBase {
 public:
  std::vector<AsyncWebHandler *> handlers;
  void add_handler(AsyncWebHandler *h) { handlers.push_back(h); }
  void add_handler_without_auth(AsyncWebHandler *h) { handlers.push_back(h); }
};
inline WebServerBase *global_web_server_base = nullptr;
}  // namespace esphome::web_server_base
""",
}

MAIN = r"""
#include <algorithm>
#include <cstdio>
#include <functional>
#include <utility>
#include "esphome/components/web_server_base/web_server_base.h"
#include "ota_gate.h"
#include "esphome/components/api/api_server.h"

using namespace esphome;
static int passed = 0, failed = 0;
#define CHECK(name, cond) do { if (cond) { std::printf("PASS %s\n", name); passed++; } \
  else { std::printf("FAIL %s\n", name); failed++; } } while (0)

// Stand-in for ESPHome's WebServerOTAComponent: setup priority AFTER_WIFI, registers its handler in setup() through
// add_handler, takes POST /update (USE_WEBSERVER_OTA_DISABLED with an active captive portal) and writes every byte.
struct WebOta : Component, AsyncWebHandler {
  size_t written{0};
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI; }
  void setup() override { web_server_base::global_web_server_base->add_handler(this); }
  bool canHandle(AsyncWebServerRequest *r) const override {
    char buf[AsyncWebServerRequest::URL_BUF_SIZE];
    return r->method() == HTTP_POST && r->url_to(buf) == "/update";
  }
  void handleUpload(AsyncWebServerRequest *, const std::string &, size_t, uint8_t *, size_t len, bool) override {
    written += len;
  }
  void handleRequest(AsyncWebServerRequest *r) override { r->send(200, "text/plain", "Update Successful!"); }
};
// Stand-in for the captive portal page: GET and POST /wifisave (Wi-Fi setup must keep working).
struct Portal : AsyncWebHandler {
  int hits{0};
  bool canHandle(AsyncWebServerRequest *r) const override {
    char buf[AsyncWebServerRequest::URL_BUF_SIZE];
    return r->url_to(buf) == "/wifisave";
  }
  void handleRequest(AsyncWebServerRequest *r) override { hits++; r->send(200); }
};

// web_server_idf: the first matching handler in insertion order gets the chunks, then the request.
static int dispatch(web_server_base::WebServerBase &b, http_method m, const char *url, size_t body) {
  AsyncWebServerRequest req{m, url};
  for (auto *h : b.handlers) {
    if (!h->canHandle(&req)) continue;
    uint8_t chunk[256] = {0xE9};
    for (size_t i = 0; i < body; i += sizeof(chunk))
      h->handleUpload(&req, "firmware.bin", i, chunk, std::min(sizeof(chunk), body - i), i + sizeof(chunk) >= body);
    h->handleRequest(&req);
    return req.code;
  }
  return 404;
}

static void run(const char *mode, bool safe_mode) {
  web_server_base::WebServerBase base;
  web_server_base::global_web_server_base = &base;
  api::APIServer api;
  api.ctx.psk = true;
  api::global_api_server = safe_mode ? nullptr : &api;
  ota_key_required::OtaGate gate;
  WebOta webota;
  Portal portal;
  // App.setup(): higher setup priority first (stable for equal priorities).
  std::vector<Component *> comps{&webota, &gate};
  std::stable_sort(comps.begin(), comps.end(),
                   [](Component *a, Component *b) { return a->get_setup_priority() > b->get_setup_priority(); });
  for (auto *c : comps) c->setup();
  base.add_handler_without_auth(&portal);  // the portal adds its handler when it starts, after setup
  char n[96];
  int code = dispatch(base, HTTP_POST, "/update", 1600000);
  std::snprintf(n, sizeof(n), "%s_web_upload_writes_nothing", mode);
  CHECK(n, webota.written == 0);
  std::snprintf(n, sizeof(n), "%s_web_upload_answers_403", mode);
  CHECK(n, code == 403);
  std::snprintf(n, sizeof(n), "%s_wifi_setup_still_served", mode);
  CHECK(n, dispatch(base, HTTP_POST, "/wifisave", 0) == 200 && portal.hits == 1);
  std::snprintf(n, sizeof(n), "%s_get_update_not_taken", mode);
  CHECK(n, dispatch(base, HTTP_GET, "/update", 0) == 404);
}

int main() {
  run("normal_boot", false);
  run("safe_mode", true);
  std::printf("passed %d failed %d\n", passed, failed);
  return failed == 0 ? 0 : 1;
}
"""


def main():
    with tempfile.TemporaryDirectory() as d:
        for rel, text in STUBS.items():
            p = os.path.join(d, "stub", rel)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, "w", encoding="utf-8") as f:
                f.write(text)
        m = os.path.join(d, "main.cpp")
        with open(m, "w", encoding="utf-8") as f:
            f.write(MAIN)
        exe = os.path.join(d, "ota_gate_test")
        cc = subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Wno-unused-parameter", "-I", os.path.join(d, "stub"),
                             "-I", GATE, "-o", exe, m, os.path.join(GATE, "ota_gate.cpp")],
                            capture_output=True, text=True, check=False)
        if cc.returncode != 0:
            print(cc.stderr[-3000:])
            print("FAIL ota_gate_build")
            print("passed 0 failed 1")
            return 1
        r = subprocess.run([exe], capture_output=True, text=True, check=False)
        sys.stdout.write(r.stdout)
        sys.stderr.write(r.stderr)
        return r.returncode


if __name__ == "__main__":
    sys.exit(main())
