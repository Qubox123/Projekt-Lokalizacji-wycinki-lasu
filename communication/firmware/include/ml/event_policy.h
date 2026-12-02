#pragma once
#include <cstdint>
#include "audio_dsp.h"  // AlarmDecision (2 of 3)

#ifndef ML_THRESHOLD_PERCENT
#define ML_THRESHOLD_PERCENT 60   // see README_ML_LORA.md: 0.6 after the decimator fix
#endif
#ifndef ML_EVENT_COOLDOWN_S
#define ML_EVENT_COOLDOWN_S 90    // same spacing as the previous NOT_ML probe
#endif

// Turns the stream of p(chainsaw) results (one per 1 s window, every 0.5 s) into
// LoRa events. An event is raised when the 2-of-3 alarm is on and the cooldown has
// passed. The envelope sent with it covers the 2 s spanned by the three windows that
// voted (end of the newest window - 2 s .. end), so its first sample is what TDOA needs.
// Header-only, pure C++ (tests_native).
class ChainsawEventPolicy {
 public:
  static constexpr std::int64_t kEnvelopeUs = 2000000;

  explicit ChainsawEventPolicy(float threshold = ML_THRESHOLD_PERCENT / 100.0f,
                               std::int64_t cooldown_us = ML_EVENT_COOLDOWN_S * 1000000LL)
      : threshold_(threshold), cooldown_us_(cooldown_us) {}

  struct Result {
    bool alarm = false;       // 2-of-3 state after this window
    bool event = false;       // send an envelope now
    float p_max = 0;          // max p over the last 3 windows (for the log / metadata)
    std::int64_t envelope_start_us = 0;
  };

  // window_end_us: acquisition time just after the last sample of this 1 s window.
  Result onWindow(float p, std::int64_t window_end_us) {
    Result r;
    r.alarm = alarm_.push(p, threshold_);
    last_p_[n_++ % 3] = p;
    for (float v : last_p_) if (v > r.p_max) r.p_max = v;
    if (r.alarm && (!sent_ || window_end_us - last_event_end_us_ >= cooldown_us_)) {
      r.event = true;
      r.envelope_start_us = window_end_us - kEnvelopeUs;
      sent_ = true;
      last_event_end_us_ = window_end_us;
    }
    return r;
  }

  // Audio gap / input fault: forget the votes (cooldown is kept on purpose).
  void reset() {
    alarm_.reset();
    last_p_[0] = last_p_[1] = last_p_[2] = 0;
  }
  float threshold() const { return threshold_; }

 private:
  AlarmDecision alarm_;
  float threshold_;
  std::int64_t cooldown_us_;
  float last_p_[3]{};
  unsigned n_ = 0;
  bool sent_ = false;
  std::int64_t last_event_end_us_ = 0;
};
