// Settings, state, nonce and confirm handler.
// Part of plug_ext.h (namespace plugext), kept in its own file so the host tests compile the same code.
// Only plug_ext.h includes it, with PLUG_GLUE_INSIDE defined; the copy ESPHome includes at file scope is empty.
#ifdef PLUG_GLUE_INSIDE
class SettingsHandler : public AsyncWebHandler {
 public:
  bool canHandle(AsyncWebServerRequest *request) const override {
    char buf[AsyncWebServerRequest::URL_BUF_SIZE];
    auto url = request->url_to(buf);
    if (request->method() == HTTP_GET) return url == "/settings.json" || url == "/state.json" || url == "/nonce";
    if (request->method() == HTTP_POST) return url == "/settings" || url == "/confirm";
    return false;
  }
  // The body belongs to the request being read: only POST /settings may carry one, its chunks must arrive in
  // order up to the announced length (1..4096 bytes). Every answer takes the body out and clears the state, so no
  // byte of one request can reach the next one.
  void handleBody(AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total) override {
    if (index == 0) {
      this->drop_();
      this->total_ = total;
    }
    char buf[AsyncWebServerRequest::URL_BUF_SIZE];
    auto url = request->url_to(buf);
    if (this->bad_ || request->method() != HTTP_POST || !(url == "/settings") || total == 0 || total > 4096 ||
        total != this->total_ || index != this->got_ || len > total - this->got_) {
      this->drop_();
      this->bad_ = true;
      this->total_ = total;
      return;
    }
    this->body_.append(reinterpret_cast<const char *>(data), len);
    this->got_ += len;
  }
  void handleRequest(AsyncWebServerRequest *request) override {
    char buf[AsyncWebServerRequest::URL_BUF_SIZE];
    auto url = request->url_to(buf);
    std::string body;
    body.swap(this->body_);
    size_t got = this->got_, total = this->total_;
    bool bad = this->bad_;
    this->drop_();
    bool had_body = bad || got != 0;
    // Exact arguments: every key once, nothing unknown, no escapes.
    const char *q = req_query_(request);
    char v[2][24];
    if (url == "/settings.json" || url == "/state.json") {
      if (had_body || !plogic::query_exact(q, nullptr, 0, v)) {
        request->send(400, "text/plain", "no body and no arguments expected");
        return;
      }
      web_job_(request, url == "/settings.json" ? 1 : 6, std::string());
    } else if (url == "/settings") {
      // apply=0[&from=UNIT] checks and answers a digest; apply=1&check=DIGEST[&from=UNIT] applies exactly what that
      // check showed. from= confirms a file of another unit.
      static const char *const K0[] = {"apply"}, *const K1[] = {"apply", "from"}, *const K2[] = {"apply", "check"},
                               *const K3[] = {"apply", "check", "from"};
      char w[3][24];
      bool ap_ok = false;
      uint64_t chk = 0;
      const char *from = "";
      if (plogic::query_exact(q, K0, 1, w) || plogic::query_exact(q, K1, 2, w)) {
        ap_ok = strcmp(w[0], "0") == 0;
        from = plogic::query_exact(q, K1, 2, w) ? w[1] : "";
      } else if (plogic::query_exact(q, K2, 2, w) || plogic::query_exact(q, K3, 3, w)) {
        bool three = plogic::query_exact(q, K3, 3, w);
        uint64_t x = 0;
        ap_ok = strcmp(w[0], "1") == 0 && strlen(w[1]) == 8 && plogic::hex16((std::string(8, '0') + w[1]).c_str(), &x);
        chk = x + 1;
        from = three ? w[2] : "";
      }
      strncpy(v[0], from, sizeof(v[0]) - 1);
      v[0][sizeof(v[0]) - 1] = '\0';
      char ct[64];
      size_t cn = request->get_header_to("Content-Type", ct);
      bool json = cn != 0 && cn != SIZE_MAX && plogic::json_media(ct, cn);
      if (bad && total > 4096) {
        request->send(413, "text/plain", "settings file larger than 4096 bytes");
      } else if (!json) {
        request->send(415, "text/plain", "settings file must be sent as Content-Type: application/json");
      } else if (bad || got == 0 || got != total || got != request->contentLength()) {
        request->send(400, "text/plain", "settings file missing or incomplete");
      } else if (!ap_ok) {
        request->send(400, "text/plain", "expected apply=0[&from=UNIT] or apply=1&check=DIGEST[&from=UNIT]");
      } else {
        web_job_(request, chk ? 3 : 2, std::move(body), chk, v[0]);
      }
    } else if (had_body) {
      request->send(400, "text/plain", "no body expected");
    } else if (url == "/nonce") {
      // GET /nonce?action=on&rev=<revision shown>: only ON is confirmed through this path.
      static const char *const K[] = {"action", "rev"};
      bool ok = plogic::query_exact(q, K, 2, v) && strcmp(v[0], "on") == 0 && strlen(v[1]) <= 9;
      for (const char *c = v[1]; ok && *c; c++) ok = *c >= '0' && *c <= '9';
      if (!ok) {
        request->send(400, "text/plain", "expected action=on&rev=<number>");
        return;
      }
      web_job_(request, 4, std::string(), strtoul(v[1], nullptr, 10));
    } else {
      static const char *const K[] = {"action", "nonce"};
      uint64_t n = 0;
      if (!plogic::query_exact(q, K, 2, v) || strcmp(v[0], "on") != 0 || !plogic::hex16(v[1], &n)) {
        request->send(400, "text/plain", "expected action=on&nonce=<16 hex digits>");
        return;
      }
      web_job_(request, 5, std::string(), n);
    }
  }

 protected:
  void drop_() {
    std::string().swap(this->body_);  // no capacity kept
    this->got_ = 0;
    this->total_ = 0;
    this->bad_ = false;
  }
  std::string body_;
  size_t got_{0}, total_{0};
  bool bad_{false};
};
#endif  // PLUG_GLUE_INSIDE
