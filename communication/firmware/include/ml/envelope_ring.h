#pragma once
#include <cmath>
#include <cstdint>
#include "../envelope_from_adc.h"  // CapturedEnvelope (200 x uint8 @ 100 Hz)

// Continuous 100 Hz acoustic envelope of the 16 kHz PCM stream that also feeds the
// chainsaw detector. The last kBins (4 s) are kept, so that after an alarm (which comes
// ~1-1.5 s after the sound started, plus inference lag) the 2 s window that triggered it
// can still be cut out and sent with the timestamp of its FIRST sample.
//
// Single-threaded on purpose: the capture task owns it (push/request/poll); other tasks
// only send it requests through a queue. Header-only, pure C++ (tests_native).
//
// Amplitude scale matches EnvelopeFromAdc: RMS of the DC-free signal in ADC LSB, x4,
// clamped to 255. PCM16 from the Decimator is (ADC - 2048) * 16, hence the /16 below.
class EnvelopeRing {
 public:
  static constexpr int kInputHz = 16000;
  static constexpr int kSamplesPerBin = kInputHz / CapturedEnvelope::kRateHz;  // 160
  static constexpr int kBinUs = 1000000 / CapturedEnvelope::kRateHz;           // 10 ms
  static constexpr int kBins = 400;                                            // 4 s
  static constexpr int kWindowBins = static_cast<int>(CapturedEnvelope::kCount);
  static_assert(kBins >= kWindowBins, "ring must hold one window");

  // Start of a continuous stream; first_sample_us = acquisition time of the first
  // 16 kHz sample that will be pushed. Call again after any gap (DMA overflow).
  void reset(std::int64_t first_sample_us) {
    t0_us_ = first_sample_us;
    bins_done_ = 0;
    in_bin_ = 0;
    sumsq_ = 0;
    dc_ready_ = false;
    pending_ = false;
  }

  void push(std::int16_t pcm) {
    const std::int32_t x_q8 = std::int32_t(pcm) * 256;
    if (!dc_ready_) { dc_q8_ = x_q8; dc_ready_ = true; }
    dc_q8_ += (x_q8 - dc_q8_) / 1024;  // DC removal, ~64 ms @ 16 kHz (as EnvelopeFromAdc)
    const std::int32_t ac = std::int32_t(pcm) - dc_q8_ / 256;
    sumsq_ += std::uint64_t(std::int64_t(ac) * ac);
    if (++in_bin_ < kSamplesPerBin) return;
    // rms_adc * 4 = sqrt(mean(ac^2)) / 16 * 4
    const float v = std::sqrt(float(sumsq_) / kSamplesPerBin) * 0.25f + 0.5f;
    bins_[bins_done_ % kBins] = static_cast<std::uint8_t>(v > 255.0f ? 255.0f : v);
    ++bins_done_;
    in_bin_ = 0;
    sumsq_ = 0;
  }

  // Ask for the 2 s window starting at window_start_us (rounded to the nearest bin).
  // A start before the beginning of this continuous stream (alarm within the first
  // 2 s after boot or a gap) is moved to the stream start; the reported first-sample
  // time is always the real one. A newer request replaces an older one.
  void request(std::int64_t window_start_us) {
    pending_ = true;
    pending_start_us_ = window_start_us;
  }

  enum class Poll : std::uint8_t { NONE, READY, EXPIRED };
  // Call after push(). READY: out holds the window. EXPIRED: it is no longer (or was
  // never) in the ring, e.g. across a gap; the request is dropped.
  Poll poll(CapturedEnvelope& out) {
    if (!pending_) return Poll::NONE;
    const std::int64_t first = firstBin(pending_start_us_);
    const std::int64_t oldest = std::int64_t(bins_done_) - kBins;
    if (first < oldest) { pending_ = false; return Poll::EXPIRED; }
    if (first + kWindowBins > std::int64_t(bins_done_)) return Poll::NONE;  // not yet
    for (int i = 0; i < kWindowBins; ++i)
      out.values[i] = bins_[(first + i) % kBins];
    out.first_sample_local_us = t0_us_ + first * kBinUs;
    pending_ = false;
    return Poll::READY;
  }

  // The ADC clock is not exactly nominal (~0.2% off on the C6), so the capture task
  // keeps correcting its time base; this moves the ring's time base along, without
  // touching the audio: next_sample_us = acquisition time of the next pushed sample.
  void retime(std::int64_t next_sample_us) {
    const std::int64_t pushed = std::int64_t(bins_done_) * kSamplesPerBin + in_bin_;
    t0_us_ = next_sample_us - pushed * 1000000LL / kInputHz;
  }

  std::uint64_t binsDone() const { return bins_done_; }
  // Acquisition time of the next bin to be completed.
  std::int64_t nowUs() const { return t0_us_ + std::int64_t(bins_done_) * kBinUs; }

 private:
  std::int64_t firstBin(std::int64_t start_us) const {
    const std::int64_t d = start_us - t0_us_;
    return d > 0 ? (d + kBinUs / 2) / kBinUs : 0;
  }
  std::uint8_t bins_[kBins]{};
  std::int64_t t0_us_ = 0, pending_start_us_ = 0;
  std::uint64_t bins_done_ = 0, sumsq_ = 0;
  std::int32_t dc_q8_ = 0;
  int in_bin_ = 0;
  bool dc_ready_ = false, pending_ = false;
};
