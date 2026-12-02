// Native tests of the ML audio path pieces that do not need TFLite Micro:
// 32->16 kHz decimator, detector features, envelope ring and event policy.
#include "ml/adc_decimator.h"
#include "ml/audio_dsp.h"
#include "ml/envelope_ring.h"
#include "ml/event_policy.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>

static void testDecimator() {
  Decimator d;
  std::int16_t s = 0;
  bool clipped = false;
  int n = 0;
  for (int i = 0; i < 32000; ++i)
    if (d.push(1600, s, clipped)) {
      ++n;
      assert(!clipped && s == (1600 - 2048) * 16);  // unity DC gain
    }
  assert(n == 16000);
  d.reset();
  n = 0;
  for (int i = 0; i < 32000; ++i)  // 16 kHz tone (Nyquist of the output) is removed
    if (d.push(i % 2 ? 1048 : 3048, s, clipped)) {
      ++n;
      if (i > 100) assert(std::abs(int(s)) <= 50);
    }
  assert(n == 16000);
  // 1 kHz passes with ~unity gain (half-band FIR, flat far below 8 kHz)
  d.reset();
  double sumsq = 0;
  n = 0;
  for (int i = 0; i < 32000; ++i) {
    const int raw = 2048 + int(std::lround(500 * std::sin(2 * M_PI * 1000 * i / 32000.0)));
    if (d.push(std::uint16_t(raw), s, clipped) && i > 200) { sumsq += double(s) * s; ++n; }
  }
  const double rms_adc = std::sqrt(sumsq / n) / 16;
  assert(std::fabs(rms_adc - 500 / std::sqrt(2.0)) < 5);
  std::puts("PASS: half-band decimator 32->16 kHz (DC, 1 kHz, Nyquist)");
}

static void testFeatures() {
  AudioFeatures f;
  static std::int16_t block[CS_STREAM_HOP];
  std::srand(1);
  for (int k = 0; k < 4; ++k) {
    for (auto& v : block) v = std::int16_t((std::rand() % 64) - 32);
    const bool ready = f.push(block);
    assert(ready == (k >= 1));  // first 1 s window after two 0.5 s blocks
  }
  assert(f.finite());
  static std::int8_t q[CS_N_FRAMES * CS_N_MELS];
  f.quantize(q, CS_INPUT_SCALE, CS_INPUT_ZERO_POINT);
  std::puts("PASS: detector features 49x40 from 0.5 s PCM16 blocks");
}

static void testEnvelopeRing() {
  EnvelopeRing ring;
  constexpr std::int64_t t0 = 5000000;  // acquisition time of the first 16 kHz sample
  ring.reset(t0);
  CapturedEnvelope out{};
  // 3 s: quiet, then a 500 LSB (ADC) tone between 1.5 s and 2.0 s
  for (int i = 0; i < 3 * 16000; ++i) {
    const double t = i / 16000.0;
    const double amp = (t >= 1.5 && t < 2.0) ? 500 : 2;
    ring.push(std::int16_t(std::lround(16 * amp * std::sin(2 * M_PI * 440 * t))));
  }
  assert(ring.binsDone() == 300);
  ring.request(t0 + 1000000);  // window 1.0 s .. 3.0 s
  assert(ring.poll(out) == EnvelopeRing::Poll::READY);
  assert(out.first_sample_local_us == t0 + 1000000);
  // bins 50..99 of the window = 1.5..2.0 s; rms 500/sqrt2 * 4 -> clamped to 255
  assert(out.values[10] < 20 && out.values[75] == 255 && out.values[150] < 20);
  // a window that is not complete yet waits, then becomes READY
  ring.request(t0 + 2500000);
  assert(ring.poll(out) == EnvelopeRing::Poll::NONE);
  for (int i = 0; i < 2 * 16000; ++i) ring.push(0);
  assert(ring.poll(out) == EnvelopeRing::Poll::READY);
  assert(out.first_sample_local_us == t0 + 2500000);
  // older than the 4 s ring -> EXPIRED
  ring.request(t0);
  assert(ring.poll(out) == EnvelopeRing::Poll::EXPIRED);
  assert(ring.poll(out) == EnvelopeRing::Poll::NONE);
  // alarm right after (re)start: window would begin before the stream -> stream start
  ring.reset(t0);
  ring.request(t0 - 500000);
  for (int i = 0; i < 2 * 16000; ++i) ring.push(0);
  assert(ring.poll(out) == EnvelopeRing::Poll::READY);
  assert(out.first_sample_local_us == t0);
  // retime: the time base follows the corrected ADC clock, audio stays untouched
  ring.reset(t0);
  for (int i = 0; i < 3 * 16000; ++i) ring.push(0);
  ring.retime(t0 + 3000000 + 6000);          // ADC clock found 6 ms (0.2%) slow
  ring.request(t0 + 1006000);
  assert(ring.poll(out) == EnvelopeRing::Poll::READY);
  assert(out.first_sample_local_us == t0 + 1006000);
  std::puts("PASS: envelope ring 100 Hz, 4 s history, window cut by first-sample time");
}

static void testEventPolicy() {
  ChainsawEventPolicy pol(0.6f, 90000000LL);
  std::int64_t end = 1000000;
  auto step = [&](float p) { auto r = pol.onWindow(p, end); end += 500000; return r; };
  assert(!step(0.1f).event);
  assert(!step(0.9f).event);                 // one vote is not an alarm
  auto r = step(0.8f);                       // 2 of 3 -> event
  assert(r.alarm && r.event && r.envelope_start_us == 2000000 - 2000000);
  assert(std::fabs(r.p_max - 0.9f) < 1e-6f);
  for (int i = 0; i < 100; ++i) assert(!step(0.95f).event);  // cooldown (50 s)
  for (int i = 0; i < 79; ++i) assert(!step(0.95f).event);  // up to 89.5 s: still cooling
  assert(step(0.95f).event);                                 // 90 s: next event
  std::puts("PASS: event policy 2 of 3, cooldown, envelope = 2 s of the voting windows");
}

int main() {
  testDecimator();
  testFeatures();
  testEnvelopeRing();
  testEventPolicy();
}
