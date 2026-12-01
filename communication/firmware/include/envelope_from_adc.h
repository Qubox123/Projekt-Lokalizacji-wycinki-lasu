#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>

// Host-testable DSP block, not an ADC driver.
// Takes uninterrupted 16 kHz, 12-bit ADC samples and produces 200 amplitude
// samples at 100 Hz (2 seconds). The caller must supply the *acquisition*
// timestamp of the FIRST ADC sample, not the DMA read/inference time.
// When a DMA overrun occurs, reset() the stream: timestamps are invalid across gaps.
struct CapturedEnvelope {
  static constexpr std::size_t kCount = 200;
  static constexpr std::uint16_t kRateHz = 100;
  std::uint8_t values[kCount]{};
  std::int64_t first_sample_local_us = 0;
};

class EnvelopeFromAdc {
 public:
  static constexpr std::size_t kInputHz = 16000;
  static constexpr std::size_t kSamplesPerBin = 160;
  static constexpr std::size_t kWindowSamples = CapturedEnvelope::kCount * kSamplesPerBin;

  void reset() {
    clearWindow();
    dc_q16_ = 0;
    dc_ready_ = false;
  }

  // Return true exactly when a complete 2-second window is available in out.
  // The next sample begins a new window. This first version emits consecutive
  // windows; ML-based event selection is a separate step.
  bool pushSample(std::uint16_t raw, std::int64_t sample_local_us,
                  CapturedEnvelope& out) {
    if (total_ == 0) current_.first_sample_local_us = sample_local_us;
    if (raw > 4095) raw = 4095;
    const std::int32_t scaled = static_cast<std::int32_t>(raw) * 65536;
    if (!dc_ready_) { dc_q16_ = scaled; dc_ready_ = true; }
    dc_q16_ += (scaled - dc_q16_) / 1024; // DC removal ~64ms at 16 kHz
    const std::int32_t ac = static_cast<std::int32_t>(raw) - (dc_q16_ / 65536);
    bin_square_sum_ += static_cast<std::uint64_t>(ac * ac);
    ++bin_count_;
    ++total_;
    if (bin_count_ == kSamplesPerBin) {
      const double rms = std::sqrt(static_cast<double>(bin_square_sum_) / kSamplesPerBin);
      // Fixed demonstrator gain; calibrate against actual microphone levels.
      const unsigned u8 = static_cast<unsigned>(rms * 4.0 + 0.5);
      current_.values[(total_ / kSamplesPerBin) - 1] =
          static_cast<std::uint8_t>(u8 > 255 ? 255 : u8);
      bin_count_ = 0;
      bin_square_sum_ = 0;
    }
    if (total_ < kWindowSamples) return false;
    out = current_;
    clearWindow(); // Keep running DC estimate across continuous windows.
    return true;
  }

 private:
  void clearWindow() {
    current_ = CapturedEnvelope{};
    total_ = 0;
    bin_count_ = 0;
    bin_square_sum_ = 0;
  }
  CapturedEnvelope current_{};
  std::size_t total_ = 0;
  std::size_t bin_count_ = 0;
  std::uint64_t bin_square_sum_ = 0;
  std::int32_t dc_q16_ = 0;
  bool dc_ready_ = false;
};
