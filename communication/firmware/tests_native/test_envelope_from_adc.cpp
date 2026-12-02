#include "envelope_from_adc.h"
#include <cassert>
#include <cmath>
#include <cstdio>

int main() {
  EnvelopeFromAdc maker;
  CapturedEnvelope out{};
  unsigned complete = 0;
  constexpr std::int64_t start_us = 1234567000;
  for (std::size_t i = 0; i < EnvelopeFromAdc::kWindowSamples; ++i) {
    int v = 2048;
    // Synthetic acoustic energy present around bin 70..90.
    if (i >= 70 * 160 && i < 90 * 160)
      v += static_cast<int>(120.0 * std::sin(i * 0.07));
    const bool ready = maker.pushSample(static_cast<std::uint16_t>(v),
                                        start_us + static_cast<std::int64_t>(i * 1000000ULL / 16000), out);
    if (ready) {
      ++complete;
      assert(i == EnvelopeFromAdc::kWindowSamples - 1);
    }
  }
  assert(complete == 1);
  assert(out.first_sample_local_us == start_us);
  assert(out.values[20] < 2);
  assert(out.values[80] > 30);
  assert(out.values[150] < 2);
  std::puts("PASS: ADC envelope 16 kHz -> 100 Hz, 200 samples, acquisition timestamp");
}
