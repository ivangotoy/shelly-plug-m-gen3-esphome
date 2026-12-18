// Relay pin writer and the controller I/O.
// Part of plug_ext.h (namespace plugext), kept in its own file so the host tests compile the same code.
// Only plug_ext.h includes it, with PLUG_GLUE_INSIDE defined; the copy ESPHome includes at file scope is empty.
#ifdef PLUG_GLUE_INSIDE
// ---------------------------------------------------------------------------------------------------------------
// Pin state kept over a software restart: RTC memory is not cleared by esp_restart(), a panic or a
// watchdog, and holds garbage after a power-on (the magic tells). Read once by boot() before the first pin write.
// Bit 0: the pin was on. Bit 1 (RTC_PIN_HELD): the pad was held on for a planned upload restart (pin_hold_for_restart).
constexpr uint32_t RTC_PIN_MAGIC = 0x5A1E0C30u;
constexpr uint32_t RTC_PIN_HELD = 2u;
static RTC_NOINIT_ATTR uint32_t rtc_pin_state_;
inline bool rtc_pin_was_on() { return (rtc_pin_state_ & ~RTC_PIN_HELD) == (RTC_PIN_MAGIC | 1u); }
inline bool rtc_pin_was_held() { return rtc_pin_state_ == (RTC_PIN_MAGIC | 1u | RTC_PIN_HELD); }

// Safe mode: the relay output component is not set up; the pin (GPIO0, see relay_out in the YAML) is driven low
// directly and never high.
static bool pin_direct_ = false;

// Pad hold of GPIO0: a relay that is on stays on through the restart after an upload. Set only by
// pin_hold_for_restart() right before that restart; a held pad ignores writes, so every pin write releases it right
// after setting the level (an OFF, a cut-off or a trip lands at once). Cleared only by a release that worked: after a
// failed one the next pin write releases again. True at start: whether an earlier boot left the pad held is not
// known (a crash after the hold, for one), so the first write of every boot releases it.
static bool pin_held_ = true;

// The only function that writes the relay pin (relay_out). Everything else goes through the controller.
inline void pin_write(bool on) {
  if (pin_direct_) {
    if (gpio_hold_dis(GPIO_NUM_0) == ESP_OK) {  // a held pad ignores the level below
      pin_held_ = false;
    } else {
      ESP_LOGE(PX_TAG, "relay pin: hold release failed");
    }
    gpio_reset_pin(GPIO_NUM_0);
    gpio_set_direction(GPIO_NUM_0, GPIO_MODE_OUTPUT);
    gpio_set_level(GPIO_NUM_0, 0);
    rtc_pin_state_ = RTC_PIN_MAGIC;
    return;
  }
  if (on) {
    id(relay_out).turn_on();
  } else {
    id(relay_out).turn_off();
  }
  if (pin_held_) {  // after the level: the pad goes straight to it
    if (gpio_hold_dis(GPIO_NUM_0) == ESP_OK) {
      pin_held_ = false;
    } else {
      ESP_LOGE(PX_TAG, "relay pin: hold release failed");
    }
  }
  rtc_pin_state_ = RTC_PIN_MAGIC | (on ? 1u : 0u);
}

// Right before the restart after a committed upload (ota_end): a relay that is on keeps its pad level through the
// reset and the bootloader; boot() drives the pin to the restored state first and then releases the hold. Never in
// safe mode and never for a relay that is off. Returns true when the pad is held; a failed hold is not recorded (the
// relay takes the normal restart path).
inline bool pin_hold_for_restart(bool relay_on) {
  if (pin_direct_ || !relay_on) return false;
  if (gpio_hold_en(GPIO_NUM_0) != ESP_OK) {
    ESP_LOGE(PX_TAG, "relay pin: hold failed");
    return false;
  }
  pin_held_ = true;
  rtc_pin_state_ = RTC_PIN_MAGIC | 1u | RTC_PIN_HELD;
  return true;
}

// Boot (plug_ext.h boot()): the controller drives the pin to the restored state first (a relay kept on through an
// upload restart inside Controller::boot), then any hold still on is released with the pin at the controller's state
// (an OFF or a waiting boot ON writes it off), so a hold left by a crash never outlives the boot.
inline void pin_boot(plogic::Controller &k, plogic::BootKind kind, bool want_on, uint64_t now, const plogic::Ctx &c,
                     plogic::Io &io, bool pin_was_held) {
  k.boot(kind, want_on, now, c, io, plogic::kept_through_restart(kind, pin_was_held));
  if (pin_held_) pin_write(k.cmd);
}

inline plogic::Ctx ctx();  // glue/ctl.h
inline void save_took_(uint32_t ms);  // Diagnostics (plug_ext.h)

struct DevIo : plogic::Io {
  ESPPreferenceObject pref;
  plogic::Record durable{};  // the record last read back from flash
  bool ready{false};
  void pin(bool on) override { pin_write(on); }
  // After the save of an ON: the inputs read again (ages, readings, limits, cut-offs) must still pass.
  plogic::Reason recheck() override { return plogic::ctx_gate(ctx()); }
  // Saved, synced (this preference only) and read back; the caller writes the pin after it for an ON. A failed
  // candidate stays in the deferred queue of the preferences, where a later global sync could still commit it
  //: the durable record is queued again in its place.
  bool save(const plogic::Record &r) override {
    if (!this->ready) return false;
    plogic::Record back{};
    uint64_t t0 = now_ms();
    bool ok = this->pref.save(&r) && this->pref.sync() && this->pref.load(&back) &&
              memcmp(&back, &r, sizeof(r)) == 0;
    save_took_((uint32_t) (now_ms() - t0));
    if (ok) {
      this->durable = r;
    } else {
      this->pref.save(&this->durable);
      ESP_LOGE(PX_TAG, "relay record: save failed");
    }
    return ok;
  }
};
#endif  // PLUG_GLUE_INSIDE
