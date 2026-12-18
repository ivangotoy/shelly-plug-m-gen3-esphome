// Settings import: values, checks and the apply.
// Part of plug_ext.h (namespace plugext), kept in its own file so the host tests compile the same code.
// Only plug_ext.h includes it, with PLUG_GLUE_INSIDE defined; the copy ESPHome includes at file scope is empty.
#ifdef PLUG_GLUE_INSIDE
static const int SDEF_MAX = 64;

struct SVal {
  bool has{false};
  bool b{false};
  float f{NAN};
  int idx{0};
  uint8_t h{0}, m{0};
  std::string s;
};

inline void sdef_current_(const SDef &d, SVal &v) {
  v.has = true;
  switch (d.kind) {
    case SK::SW: v.b = static_cast<switch_::Switch *>(d.e)->state; break;
    case SK::NUM: v.f = static_cast<number::Number *>(d.e)->state; break;
    case SK::SEL: v.idx = (int) static_cast<select::Select *>(d.e)->active_index().value_or(0); break;
    case SK::TIME: {
      auto *t = static_cast<datetime::TimeEntity *>(d.e);
      v.h = t->hour;
      v.m = t->minute;
      break;
    }
    case SK::TEXT: v.s = static_cast<text::Text *>(d.e)->state; break;
  }
}
inline std::string sval_text_(const SDef &d, const SVal &v) {
  char b[48];
  switch (d.kind) {
    case SK::SW: return v.b ? "true" : "false";
    case SK::NUM: snprintf(b, sizeof(b), "%g", (double) v.f); return b;
    case SK::SEL: return static_cast<select::Select *>(d.e)->option_at((size_t) v.idx);
    case SK::TIME: snprintf(b, sizeof(b), "%02u:%02u", v.h, v.m); return b;
    case SK::TEXT: return v.s;
  }
  return "";
}
inline bool sval_same_(const SDef &d, const SVal &a, const SVal &b) {
  switch (d.kind) {
    case SK::SW: return a.b == b.b;
    case SK::NUM: return a.f == b.f || (std::isnan(a.f) && std::isnan(b.f));
    case SK::SEL: return a.idx == b.idx;
    case SK::TIME: return a.h == b.h && a.m == b.m;
    case SK::TEXT: return a.s == b.s;
  }
  return true;
}

// Digest of the last successful check (also in its answer as "check").
inline uint32_t &settings_check_digest_() {
  static uint32_t d = 0;
  return d;
}
// Checks (and with apply, applies) an import; returns the HTTP code and the JSON answer.
// from: the source unit confirmed by the owner (from=), needed when the file is of another unit.
// check: 0 for a check; for an apply the digest the check answered + 1: the apply goes ahead only when the file and
// the changes it would make are the same as at that check.
inline int settings_import_(const std::string &body, bool apply, std::string &out, const std::string &from = "",
                            uint64_t check = 0) {
  int n;
  const SDef *d = sdefs_(n);
  std::vector<SVal> nv(n);  // on the heap for the time of the request only
  std::vector<std::string> errors, changes;
  const char *strict = plogic::json_strict(body.data(), body.size());
  JsonDocument doc = json::parse_json(reinterpret_cast<const uint8_t *>(body.data()), body.size());
  JsonObject root = doc.as<JsonObject>();
  JsonObject set = root.isNull() ? JsonObject() : root["settings"].as<JsonObject>();
  // The value lives as long as the parameter (a string read from a temporary would dangle).
  auto str_is = [](JsonVariant v, const char *want) {
    const char *x = v.as<const char *>();
    return x != nullptr && strcmp(x, want) == 0;
  };
  if (strict != nullptr) {
    errors.push_back(std::string("not a valid settings file: ") + strict);
  } else if (root.isNull() || set.isNull()) {
    errors.emplace_back("not a settings file (JSON object with \"settings\")");
  } else if (!str_is(root["format"], "shelly-plug-settings")) {
    errors.emplace_back("format must be \"shelly-plug-settings\"");
  } else if (!root["version"].is<float>() || root["version"].as<float>() != 1.0f) {
    errors.emplace_back("version must be 1");
  } else {
    for (JsonPair kv : root) {
      const char *rk = kv.key().c_str();
      if (strcmp(rk, "format") != 0 && strcmp(rk, "version") != 0 && strcmp(rk, "unit") != 0 &&
          strcmp(rk, "settings") != 0) {
        errors.push_back(std::string(rk) + ": unknown entry");
      }
    }
    const char *src = root["unit"].as<const char *>();
    if (src == nullptr) {
      errors.emplace_back("unit: missing or not a string");
    } else if (strcmp(src, U().name) != 0 && from != src) {
      errors.push_back(std::string("file of unit ") + src + ": add from=" + src + " to import it into " + U().name);
    } else if (!from.empty() && from != src) {
      errors.emplace_back("from does not match the unit of the file");
    }
  }
  if (errors.empty()) {
    for (JsonPair kv : set) {
      const char *key = kv.key().c_str();
      int k = 0;
      while (k < n && strcmp(d[k].key, key) != 0) k++;
      if (k == n) {
        errors.push_back(std::string(key) + ": not importable");
        continue;
      }
      SVal &v = nv[k];
      JsonVariant x = kv.value();
      const char *why = nullptr;
      switch (d[k].kind) {
        case SK::SW:
          if (!x.is<bool>()) {
            why = "not true or false";
          } else {
            v.b = x.as<bool>();
          }
          break;
        case SK::NUM: {
          auto *num = static_cast<number::Number *>(d[k].e);
          if (!x.is<float>()) {
            why = "not a number";
          } else {
            v.f = x.as<float>();
            why = plogic::number_check(v.f, num->traits.get_min_value(), num->traits.get_max_value(),
                                       num->traits.get_step());
          }
          break;
        }
        case SK::SEL: {
          auto *sel = static_cast<select::Select *>(d[k].e);
          const char *o = x.as<const char *>();
          auto i = o != nullptr ? sel->index_of(o) : optional<size_t>{};
          if (!i.has_value()) {
            why = "not one of the options";
          } else {
            v.idx = (int) *i;
          }
          break;
        }
        case SK::TIME: {
          int hh, mm;
          if (!plogic::parse_hhmm(x.as<const char *>(), hh, mm)) {
            why = "not HH:MM";
          } else {
            v.h = (uint8_t) hh;
            v.m = (uint8_t) mm;
          }
          break;
        }
        case SK::TEXT: {
          const char *o = x.as<const char *>();
          uint32_t a;
          if (o == nullptr) {
            why = "not a string";
          } else if ((int) strlen(o) > static_cast<text::Text *>(d[k].e)->traits.get_max_length()) {
            why = "too long";
          } else if (o[0] != '\0' && !plogic::ipv4_unicast(o, a)) {
            why = "not a unicast IPv4 address in a.b.c.d form";
          } else {
            v.s = o;
          }
          break;
        }
      }
      if (why != nullptr) {
        errors.push_back(std::string(key) + ": " + why);
      } else {
        v.has = true;
      }
    }
  }
  // Pairs, on the values after the import.
  auto final_f = [&](void *e) {
    for (int k = 0; k < n; k++) {
      if (d[k].e == e && nv[k].has) return nv[k].f;
    }
    return static_cast<number::Number *>(e)->state;
  };
  auto nb = [](number::Number *x) { return static_cast<void *>(x); };
  if (!plogic::pair_ok(final_f(nb(&id(done_idle_power))), final_f(nb(&id(done_run_power))))) {
    errors.emplace_back("done_idle_power must stay below done_run_power");
  }
  if (!plogic::pair_ok(final_f(nb(&id(sag_threshold))), final_f(nb(&id(surge_threshold))))) {
    errors.emplace_back("sag_threshold must stay below surge_threshold");
  }
  for (int k = 0; k < n && errors.empty(); k++) {
    if (!nv[k].has) continue;
    SVal cur;
    sdef_current_(d[k], cur);
    if (sval_same_(d[k], cur, nv[k])) {
      nv[k].has = false;
      continue;
    }
    changes.push_back(std::string(d[k].key) + ": " + sval_text_(d[k], cur) + " -> " + sval_text_(d[k], nv[k]));
  }
  int code = errors.empty() ? 200 : 400;
  bool applied = false;
  // Digest of the file and of the change list (current -> new values): what the owner saw at the check.
  uint32_t digest = plogic::fnv32(body.data(), body.size());
  for (auto &x : changes) digest = plogic::fnv32(x.data(), x.size(), digest);
  if (code == 200 && !apply) settings_check_digest_() = digest;
  if (code == 200 && apply && (check == 0 || (uint32_t) (check - 1) != digest)) {
    code = 409;
    errors.emplace_back("the file or the current settings changed since the check (apply=0): check again");
  }
  // Every value was checked above; the import changes nothing unless the relay is off with no start
  // pending and no storage fault (as maint_block_), so no automatic start can follow from a half-applied file. The
  // values are read back.
  if (code == 200 && apply && !changes.empty()) {
    const auto &c = P().ctrl;
    if (c.store_fault() || c.cmd || c.pending_start()) {
      code = 409;
      errors.emplace_back(c.store_fault() ? "storage fault" : "switch the relay off first (no start pending)");
    } else {
      // Old values, to put back when one does not take (only old or new values).
      std::vector<SVal> old(n);
      for (int k = 0; k < n; k++) {
        if (nv[k].has) sdef_current_(d[k], old[k]);
      }
      P().pair_import = true;  // pairs were checked on the final values; no refusal of an intermediate step
      auto put = [&](int k, const SVal &v) {
        switch (d[k].kind) {
          case SK::SW: {
            auto *sw = static_cast<switch_::Switch *>(d[k].e);
            if (v.b) {
              sw->turn_on();
            } else {
              sw->turn_off();
            }
            break;
          }
          case SK::NUM: static_cast<number::Number *>(d[k].e)->make_call().set_value(v.f).perform(); break;
          case SK::SEL: static_cast<select::Select *>(d[k].e)->make_call().set_index((size_t) v.idx).perform(); break;
          case SK::TIME:
            static_cast<datetime::TimeEntity *>(d[k].e)->make_call().set_time(v.h, v.m, 0).perform();
            break;
          case SK::TEXT: static_cast<text::Text *>(d[k].e)->make_call().set_value(v.s).perform(); break;
        }
      };
      for (int k = 0; k < n; k++) {
        if (nv[k].has) put(k, nv[k]);
      }
      applied = true;
      for (int k = 0; k < n; k++) {
        if (!nv[k].has) continue;
        SVal now;
        sdef_current_(d[k], now);
        if (!sval_same_(d[k], now, nv[k])) {
          applied = false;
          errors.push_back(std::string(d[k].key) + ": not applied (is " + sval_text_(d[k], now) + ")");
        }
      }
      if (!applied) {
        for (int k = 0; k < n; k++) {
          if (nv[k].has) put(k, old[k]);
        }
        errors.emplace_back("rolled back to the values before the import");
        code = 500;
      }
      P().pair_import = false;
      ESP_LOGI(PX_TAG, "settings import: %u values %s", (unsigned) changes.size(),
               applied ? "applied" : "refused by a setter, rolled back");
    }
  }
  auto res = json::build_json([&](JsonObject root2) {
    root2["ok"] = code == 200;
    root2["applied"] = applied;
    if (code == 200 && !apply) {
      char dg[9];
      snprintf(dg, sizeof(dg), "%08lx", (unsigned long) digest);
      root2["check"] = dg;  // give it as check= with apply=1
    }
    JsonArray c = root2["changes"].to<JsonArray>();
    for (auto &x : changes) c.add(x);
    JsonArray e = root2["errors"].to<JsonArray>();
    for (auto &x : errors) e.add(x);
  });
  out = res.c_str();
  return code;
}
#endif  // PLUG_GLUE_INSIDE
