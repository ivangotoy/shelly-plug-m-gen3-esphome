// Alert sender task.
// Part of plug_ext.h (namespace plugext), kept in its own file so the host tests compile the same code.
// Only plug_ext.h includes it, with PLUG_GLUE_INSIDE defined; the copy ESPHome includes at file scope is empty.
#ifdef PLUG_GLUE_INSIDE
// Alert sender: one FreeRTOS task does the HTTP POST, so a slow or hung Gotify never blocks the main loop
// (protection, relay requests). The main loop hands over one message at a time and reads the result. The app token
// goes in the X-Gotify-Key header, never in the URL. HTTPS only, verified: with the CA in gotify_ca when it is set,
// otherwise with the ESP-IDF certificate bundle; no redirect is followed. A 2xx answer must be a complete JSON object
// with a top-level numeric "id", otherwise the delivery counts as unconfirmed. A Retry-After header is passed
// to the queue. Every attempt starts with cleared outputs. A failed attempt leaves its cause in why: client setup,
// DNS, connect timeout, refused, certificate rejected, TLS handshake, no answer, closed or the HTTP status.
struct Sender {
  TaskHandle_t task{nullptr};
  char url[160]{};
  char token[128]{};
  std::string ca;
  char body[640]{};
  plogic::JsonIdScan scan;
  uint32_t retry_after{0};
  std::atomic<int> state{0};  // 0 idle, 1 busy, 2 done
  std::atomic<int> code{0};
  std::atomic<bool> confirmed{false};
  std::atomic<uint32_t> retry_after_out{0};
  // Why the last attempt failed ("" after a 2xx answer); written before state 2, read after it.
  char why[160]{};
  static constexpr int TIMEOUT_MS = 10000;

  // The cause of a failure without an HTTP answer, from the perform result, the last TLS error (its mbedTLS code
  // and certificate verify flags) and the socket errno; the raw values follow so nothing is lost.
  static void cause_(char *out, size_t n, esp_err_t err, esp_err_t tls, int tls_code, int flags, int sock_errno) {
    char what[48];
    if (err == ESP_ERR_HTTP_EAGAIN || err == ESP_ERR_HTTP_READ_TIMEOUT) {
      snprintf(what, sizeof(what), "no answer within %d s", TIMEOUT_MS / 1000);
    } else if (err == ESP_ERR_HTTP_CONNECTION_CLOSED) {
      snprintf(what, sizeof(what), "connection closed");
    } else if (tls == ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME) {
      snprintf(what, sizeof(what), "DNS: host name not resolved");
    } else if (tls == ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT) {
      snprintf(what, sizeof(what), "connect timeout");
    } else if (tls == ESP_ERR_ESP_TLS_FAILED_CONNECT_TO_HOST && sock_errno == ECONNREFUSED) {
      snprintf(what, sizeof(what), "connection refused");
    } else if (tls == ESP_ERR_ESP_TLS_FAILED_CONNECT_TO_HOST) {
      snprintf(what, sizeof(what), "connect failed: errno %d", sock_errno);
    } else if (tls == ESP_ERR_MBEDTLS_SSL_HANDSHAKE_FAILED && flags != 0) {
      snprintf(what, sizeof(what), "certificate rejected: flags 0x%x", (unsigned) flags);
    } else if (tls == ESP_ERR_MBEDTLS_SSL_HANDSHAKE_FAILED) {
      snprintf(what, sizeof(what), "TLS handshake failed: mbedTLS -0x%04x", (unsigned) tls_code);
    } else {
      snprintf(what, sizeof(what), "%s", esp_err_to_name(err));
    }
    snprintf(out, n, "%s (%s 0x%x, tls 0x%x code %d flags 0x%x errno %d)", what, esp_err_to_name(err), (unsigned) err,
             (unsigned) tls, tls_code, (unsigned) flags, sock_errno);
  }

  static esp_err_t on_event_(esp_http_client_event_t *e) {
    auto *s = static_cast<Sender *>(e->user_data);
    if (e->event_id == HTTP_EVENT_ON_HEADER && e->header_key != nullptr && e->header_value != nullptr &&
        strcasecmp(e->header_key, "Retry-After") == 0) {
      s->retry_after = (uint32_t) strtoul(e->header_value, nullptr, 10);
    } else if (e->event_id == HTTP_EVENT_ON_DATA && e->data != nullptr && e->data_len > 0) {
      s->scan.feed(static_cast<const char *>(e->data), (size_t) e->data_len);
    }
    return ESP_OK;
  }
  static void run_(void *arg) {
    auto *s = static_cast<Sender *>(arg);
    while (true) {
      ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
      s->code.store(s->post_());
      s->state.store(2);
    }
  }
  int post_() {
    this->scan = plogic::JsonIdScan{};
    this->retry_after = 0;
    this->confirmed.store(false);
    this->retry_after_out.store(0);
    this->why[0] = '\0';
    esp_http_client_config_t cfg{};
    cfg.url = this->url;
    cfg.method = HTTP_METHOD_POST;
    cfg.timeout_ms = TIMEOUT_MS;
    cfg.disable_auto_redirect = true;
    cfg.event_handler = &Sender::on_event_;
    cfg.user_data = this;
    if (!this->ca.empty()) {
      cfg.cert_pem = this->ca.c_str();
    } else {
      cfg.crt_bundle_attach = esp_crt_bundle_attach;
    }
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (c == nullptr) {
      snprintf(this->why, sizeof(this->why), "client setup failed");
      return -1;
    }
    if (esp_http_client_set_header(c, "Content-Type", "application/json") != ESP_OK ||
        esp_http_client_set_header(c, "X-Gotify-Key", this->token) != ESP_OK ||
        esp_http_client_set_post_field(c, this->body, (int) strlen(this->body)) != ESP_OK) {
      esp_http_client_cleanup(c);
      snprintf(this->why, sizeof(this->why), "client setup failed");
      return -1;
    }
    esp_err_t err = esp_http_client_perform(c);
    int status = err == ESP_OK ? esp_http_client_get_status_code(c) : -1;
    if (err != ESP_OK) {
      int tls_code = 0, flags = 0;
      esp_err_t tls = esp_http_client_get_and_clear_last_tls_error(c, &tls_code, &flags);
      cause_(this->why, sizeof(this->why), err, tls, tls_code, flags, esp_http_client_get_errno(c));
    } else if (status < 200 || status >= 300) {
      snprintf(this->why, sizeof(this->why), "HTTP %d", status);
    }
    esp_http_client_cleanup(c);
    this->confirmed.store(status >= 200 && status < 300 && this->scan.confirmed());
    this->retry_after_out.store(this->retry_after);
    return status;
  }
  // False when the address is not https:// or a value does not fit: no task, no alert is sent.
  bool start(const char *u, const char *t, const char *c) {
    if (strncmp(u, "https://", 8) != 0 || strlen(u) >= sizeof(this->url) || strlen(t) >= sizeof(this->token)) {
      ESP_LOGE(PX_TAG, "alerts off: Gotify address must be https:// and fit, token must fit");
      return false;
    }
    snprintf(this->url, sizeof(this->url), "%s", u);
    snprintf(this->token, sizeof(this->token), "%s", t);
    this->ca = c;
    if (xTaskCreate(&Sender::run_, "alerts", 8192, this, 1, &this->task) != pdPASS) {
      this->task = nullptr;
      ESP_LOGE(PX_TAG, "could not create the alert task");
      return false;
    }
    return true;
  }
  bool idle() const { return this->task != nullptr && this->state.load() == 0; }
  // False when the message does not fit (nothing is sent).
  bool set_body(const char *b) {
    if (strlen(b) >= sizeof(this->body)) return false;
    snprintf(this->body, sizeof(this->body), "%s", b);
    return true;
  }
  void send() {
    this->state.store(1);
    xTaskNotifyGive(this->task);
  }
};
#endif  // PLUG_GLUE_INSIDE
