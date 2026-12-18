// Settings, state, trip trace, nonce and confirm handler.
// Part of plug_ext.h (namespace plugext), kept in its own file so the host tests compile the same code.
// Only plug_ext.h includes it, with PLUG_GLUE_INSIDE defined; the copy ESPHome includes at file scope is empty.
#ifdef PLUG_GLUE_INSIDE
class SettingsHandler : public AsyncWebHandler {
 public:
  bool canHandle(AsyncWebServerRequest *request) const override {
    char buf[AsyncWebServerRequest::URL_BUF_SIZE];
    auto url = request->url_to(buf);
    if (request->method() == HTTP_GET) {
      return url == "/settings.json" || url == "/state.json" || url == "/trip_trace" || url == "/nonce";
    }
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
    std::string body;
    body.swap(this->body_);
    size_t got = this->got_, total = this->total_;
    bool bad = this->bad_;
    this->drop_();
    Route r;
    route_(request, bad || got != 0, bad, got, total, r);
    if (r.code != 0) {
      request->send(r.code, "text/plain", r.msg);
      return;
    }
    web_job_(request, r.job, r.job == 2 || r.job == 3 ? std::move(body) : std::string(), r.arg, r.from);
  }

 protected:
  // What a request asks for: an answer (code and text) or a web job with its argument and source unit. Only this
  // leaves route_(): the URL, query and header buffers live in its frame, which is gone before web_job_() waits for
  // the loop and sends (noinline keeps them out of handleRequest's frame).
  struct Route {
    int code{0};
    const char *msg{""};
    int job{0};
    uint64_t arg{0};
    char from[24]{};
  };
  __attribute__((noinline)) static void route_(AsyncWebServerRequest *request, bool had_body, bool bad, size_t got,
                                               size_t total, Route &r) {
    char buf[AsyncWebServerRequest::URL_BUF_SIZE];
    auto url = request->url_to(buf);
    auto answer = [&r](int code, const char *msg) {
      r.code = code;
      r.msg = msg;
    };
    // Exact arguments: every key once, nothing unknown, no escapes.
    const char *q = req_query_(request);
    char v[2][24];
    if (url == "/settings.json" || url == "/state.json" || url == "/trip_trace") {
      if (had_body || !plogic::query_exact(q, nullptr, 0, v)) {
        answer(400, "no body and no arguments expected");
        return;
      }
      r.job = url == "/settings.json" ? 1 : url == "/state.json" ? 6 : 7;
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
      strncpy(r.from, from, sizeof(r.from) - 1);
      r.from[sizeof(r.from) - 1] = '\0';
      char ct[64];
      size_t cn = request->get_header_to("Content-Type", ct);
      bool json = cn != 0 && cn != SIZE_MAX && plogic::json_media(ct, cn);
      if (bad && total > 4096) {
        answer(413, "settings file larger than 4096 bytes");
      } else if (!json) {
        answer(415, "settings file must be sent as Content-Type: application/json");
      } else if (bad || got == 0 || got != total || got != request->contentLength()) {
        answer(400, "settings file missing or incomplete");
      } else if (!ap_ok) {
        answer(400, "expected apply=0[&from=UNIT] or apply=1&check=DIGEST[&from=UNIT]");
      } else {
        r.job = chk ? 3 : 2;
        r.arg = chk;
      }
    } else if (had_body) {
      answer(400, "no body expected");
    } else if (url == "/nonce") {
      // GET /nonce?action=on&rev=<revision shown>: only ON is confirmed through this path.
      static const char *const K[] = {"action", "rev"};
      bool ok = plogic::query_exact(q, K, 2, v) && strcmp(v[0], "on") == 0 && strlen(v[1]) <= 9;
      for (const char *c = v[1]; ok && *c; c++) ok = *c >= '0' && *c <= '9';
      if (!ok) {
        answer(400, "expected action=on&rev=<number>");
        return;
      }
      r.job = 4;
      r.arg = strtoul(v[1], nullptr, 10);
    } else {
      static const char *const K[] = {"action", "nonce"};
      uint64_t n = 0;
      if (!plogic::query_exact(q, K, 2, v) || strcmp(v[0], "on") != 0 || !plogic::hex16(v[1], &n)) {
        answer(400, "expected action=on&nonce=<16 hex digits>");
        return;
      }
      r.job = 5;
      r.arg = n;
    }
  }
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
