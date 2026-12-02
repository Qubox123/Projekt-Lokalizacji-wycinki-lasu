#include "envelope_transport.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>

int main() {
  EnvelopeEvent input{};
  input.origin = 2; input.hops = 0; input.flags = AUDIO_FLAG_DEMO;
  input.event_id = 0xaabbccdd;
  input.start_parent_us = 1234567890;
  input.rate_hz = 100;
  input.count = 200;
  for (unsigned i = 0; i < input.count; ++i) input.samples[i] = (i * 17) & 255;
  input.crc32 = envelopeCrc32(input.samples, input.count);
  assert(input.crc32 != 0);
  assert(audioChunkCount(input.count) == 4);
  const AudioMetaFrame meta = makeAudioMeta(input, 2, 1);
  assert(sizeof(meta) == 36 && meta.h.src == 2 && meta.h.dst == 1);
  assert(meta.sample_count == 200 && meta.event_id == input.event_id);
  EnvelopeAssembler r;
  assert(r.onMeta(meta) == EnvelopeReceive::ACCEPTED);
  // Incomplete/lost packet must never look like a complete envelope.
  for (unsigned index : {3u, 0u, 2u}) {
    const auto chunk = makeAudioChunk(input, 2, 1, index);
    assert(r.onChunk(chunk) == EnvelopeReceive::ACCEPTED);
  }
  auto tail = makeAudioChunk(input, 2, 1, 1);
  assert(r.onChunk(tail) == EnvelopeReceive::COMPLETE);
  assert(r.event().start_parent_us == input.start_parent_us);
  assert(std::memcmp(r.event().samples, input.samples, 200) == 0);
  r.markDelivered();
  assert(r.onMeta(meta) == EnvelopeReceive::ALREADY_DELIVERED);
  for (unsigned index = 0; index < 3; ++index)
    assert(r.onChunk(makeAudioChunk(input, 2, 1, index)) == EnvelopeReceive::ACCEPTED);
  assert(r.onChunk(makeAudioChunk(input, 2, 1, 3)) == EnvelopeReceive::ALREADY_DELIVERED);
  // Separate corruption scenario.
  EnvelopeAssembler bad;
  assert(bad.onMeta(meta) == EnvelopeReceive::ACCEPTED);
  for (unsigned index = 0; index < 3; ++index)
    assert(bad.onChunk(makeAudioChunk(input, 2, 1, index)) == EnvelopeReceive::ACCEPTED);
  auto corrupt = makeAudioChunk(input, 2, 1, 3);
  corrupt.samples[0] ^= 0xff;
  assert(bad.onChunk(corrupt) == EnvelopeReceive::CRC_ERROR);
  const auto ack = makeAudioAck(1, 2, 2, input.event_id);
  assert(ack.h.dst == 2 && ack.event_id == input.event_id);
  std::puts("PASS: chunks, out-of-order assembly, missing/corrupt fragments, dedup");
}
