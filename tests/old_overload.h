#pragma once
// OLD overload curve of an earlier work/plug_ext.h (its lines 33 to 76 with the 3 lines of the 10 s boot
// skip removed), for the boot sample reproduction in tests/run.sh. The struct body is copied unchanged; millis() and
// the logger are host stand-ins.
#include <cmath>
#include <cstdint>

namespace oldovl {

inline uint32_t g_millis = 0;
inline uint32_t millis() { return g_millis; }
template<typename... A> inline void ESP_LOGW(const char *, const char *, A...) {}
static const char *const PX_TAG = "plugext";

// BEGIN copied
struct OverloadCurve {
  float acc{0.0f};
  uint32_t last_ms{0};
  bool tripped{false};

  // A missing reading counts as 0; a limit of 0 trips on any load (as the plain comparison did before).
  static float ratio(float x, float lim) {
    if (std::isnan(x) || x <= 0.0f || std::isnan(lim)) return 0.0f;
    if (lim <= 0.0f) return INFINITY;
    return x / lim;
  }

  bool update(float p, float i, float plim, float ilim) {
    uint32_t now = millis();
    float dt = this->last_ms == 0 ? 0.0f : (now - this->last_ms) / 1000.0f;
    this->last_ms = now ? now : 1;
    float rp = ratio(p, plim);
    float ri = ratio(i, ilim);
    float r = rp > ri ? rp : ri;
    bool hard = r > 1.5f || (!std::isnan(i) && i >= 16.0f);
    if (!hard && r <= 1.0f) {
      this->tripped = false;
      this->acc -= dt / 60.0f;
      if (this->acc < 0.0f) this->acc = 0.0f;
      return false;
    }
    if (this->tripped) return true;
    if (hard) {
      this->acc = 1.0f;
    } else {
      float t = r <= 1.1f ? 60.0f : (r <= 1.3f ? 10.0f : 2.0f);
      this->acc += dt / t;
    }
    if (this->acc >= 1.0f) {
      this->tripped = true;
      this->acc = 0.0f;
      ESP_LOGW(PX_TAG, "overload curve: trip at %.2f x limit (%.1f W, %.3f A)", r, p, i);
    }
    return this->tripped;
  }
};
// END copied

}  // namespace oldovl
