// Host replay of the on-device ML audio path, driven by check_ml_pipeline.py.
//
//   ml_pipeline_host <raw_u16_32khz_file>
//
// Runs exactly the firmware code (Decimator -> AudioFeatures -> ChainsawEventPolicy,
// EnvelopeRing) on raw 12-bit ADC samples at 32 kHz. The model itself runs in Python
// (TFLite, same int8 model): per 1 s window this program writes the quantized
// 49x40 int8 input to stdout and reads one float p from stdin, so the noise-profile
// feedback (update only when p < 0.3) behaves as on the ESP32.
// Text results go to stderr: one "WIN" line per window, "EVENT"/"ENVELOPE" lines.
#include "ml/adc_decimator.h"
#include "ml/audio_dsp.h"
#include "ml/envelope_ring.h"
#include "ml/event_policy.h"
#include <cstdio>
#include <cstdlib>

int main(int argc, char** argv) {
  if (argc != 2) { std::fprintf(stderr, "usage: %s raw_u16_32khz\n", argv[0]); return 2; }
  FILE* in = std::fopen(argv[1], "rb");
  if (!in) return 3;
  Decimator decimator;
  static AudioFeatures features;
  EnvelopeRing ring;
  ChainsawEventPolicy policy;
  ring.reset(0);  // t = 0 at the first 16 kHz sample
  static std::int16_t block[CS_STREAM_HOP];
  static std::int8_t q[CS_N_FRAMES * CS_N_MELS];
  int filled = 0;
  long blocks = 0;
  std::uint16_t raw;
  while (std::fread(&raw, 2, 1, in) == 1) {
    std::int16_t pcm;
    bool clipped;
    if (!decimator.push(raw, pcm, clipped)) continue;
    ring.push(pcm);
    CapturedEnvelope env;
    if (ring.poll(env) == EnvelopeRing::Poll::READY) {
      std::fprintf(stderr, "ENVELOPE first_us=%lld values=", (long long)env.first_sample_local_us);
      for (unsigned i = 0; i < CapturedEnvelope::kCount; ++i)
        std::fprintf(stderr, "%s%u", i ? "," : "", unsigned(env.values[i]));
      std::fputc('\n', stderr);
    }
    block[filled++] = pcm;
    if (filled < CS_STREAM_HOP) continue;
    filled = 0;
    ++blocks;
    if (!features.push(block)) continue;
    features.quantize(q, CS_INPUT_SCALE, CS_INPUT_ZERO_POINT);
    std::fwrite(q, 1, sizeof(q), stdout);
    std::fflush(stdout);
    float p;
    if (std::fread(&p, sizeof(p), 1, stdin) != 1) return 4;
    features.update_noise(p);
    const std::int64_t window_end_us = blocks * (CS_STREAM_HOP * 1000000LL / CS_SAMPLE_RATE);
    const auto r = policy.onWindow(p, window_end_us);
    std::fprintf(stderr, "WIN end_us=%lld p=%.4f alarm=%d\n", (long long)window_end_us, p, int(r.alarm));
    if (r.event) {
      std::fprintf(stderr, "EVENT end_us=%lld p_max=%.3f envelope_start_us=%lld\n",
                   (long long)window_end_us, r.p_max, (long long)r.envelope_start_us);
      ring.request(r.envelope_start_us);
    }
  }
  return 0;
}
