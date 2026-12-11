#pragma once
#include <cstdint>
#include <cstddef>
#include <cstring>
#include "protocol.h"

// Transport representation is uint8 envelope @ fixed sample rate per event.
// The actual 16 kHz microphone/ML pipeline will call submitEnvelope() later.
struct EnvelopeEvent {
  std::uint8_t origin = 0, hops = 0, flags = 0;
  std::uint32_t sync_age_ms = 0;
  std::uint32_t event_id = 0;
  std::int64_t start_parent_us = 0;
  std::uint16_t rate_hz = 0, count = 0;
  std::uint32_t crc32 = 0;
  std::uint8_t samples[AUDIO_MAX_SAMPLES]{};
};

inline std::uint32_t envelopeCrc32(const std::uint8_t* data, std::size_t len) {
  std::uint32_t crc = 0xffffffffu;
  for (std::size_t i = 0; i < len; ++i) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; ++bit)
      crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
  }
  return ~crc;
}
inline std::uint8_t audioChunkCount(std::uint16_t n) {
  return static_cast<std::uint8_t>((n + AUDIO_CHUNK_SAMPLES - 1) / AUDIO_CHUNK_SAMPLES);
}
inline bool envelopeValid(const EnvelopeEvent& e) {
  return e.origin <= MAX_NODE_ID && e.count >= 1 && e.count <= AUDIO_MAX_SAMPLES &&
         e.rate_hz >= 1 && e.rate_hz <= 1000 && e.start_parent_us >= 0;
}
inline AudioMetaFrame makeAudioMeta(const EnvelopeEvent& e,
                                   std::uint8_t sender, std::uint8_t receiver) {
  AudioMetaFrame m{};
  m.h = wireHeader(AUDIO_META, sender, receiver, static_cast<std::uint16_t>(e.event_id));
  m.origin = e.origin; m.hops = e.hops; m.flags = e.flags;
  m.sync_age_ms = e.sync_age_ms;
  m.event_id = e.event_id; m.window_start_parent_us = e.start_parent_us;
  m.sample_rate_hz = e.rate_hz; m.sample_count = e.count; m.crc32 = e.crc32;
  return m;
}
inline AudioChunkFrame makeAudioChunk(const EnvelopeEvent& e,
                                     std::uint8_t sender, std::uint8_t receiver,
                                     std::uint8_t idx) {
  AudioChunkFrame p{};
  p.h = wireHeader(AUDIO_CHUNK, sender, receiver, static_cast<std::uint16_t>(e.event_id));
  p.origin = e.origin; p.event_id = e.event_id; p.chunk_index = idx;
  if (idx < audioChunkCount(e.count)) {
    const std::size_t start = std::size_t(idx) * AUDIO_CHUNK_SAMPLES;
    const std::size_t n = e.count - start < AUDIO_CHUNK_SAMPLES ?
      e.count - start : AUDIO_CHUNK_SAMPLES;
    p.used = static_cast<std::uint8_t>(n);
    std::memcpy(p.samples, e.samples + start, n);
  }
  return p;
}
inline AudioAckFrame makeAudioAck(std::uint8_t sender, std::uint8_t receiver,
                                 std::uint8_t origin, std::uint32_t event_id) {
  AudioAckFrame a{};
  a.h = wireHeader(AUDIO_ACK, sender, receiver, static_cast<std::uint16_t>(event_id));
  a.origin = origin; a.event_id = event_id;
  return a;
}

enum class EnvelopeReceive : std::uint8_t {
  INVALID, ACCEPTED, COMPLETE, CRC_ERROR, ALREADY_DELIVERED
};

class EnvelopeAssembler {
public:
  // One assembler per origin. 'already delivered' lets us re-ack lost ACKs.
  EnvelopeReceive onMeta(const AudioMetaFrame& m) {
    if (!validHeader(m.h) || m.h.type != AUDIO_META || m.origin > MAX_NODE_ID ||
        m.sample_count < 1 || m.sample_count > AUDIO_MAX_SAMPLES ||
        m.sample_rate_hz < 1 || m.sample_rate_hz > 1000 ||
        m.window_start_parent_us < 0) return EnvelopeReceive::INVALID;
    if (delivered_ && delivered_id_ == m.event_id) {
      // The previous ACK may have been lost. Do not ACK on META: the sender
      // is still transmitting chunks and cannot receive that early ACK.
      duplicate_active_ = true;
      duplicate_sender_ = m.h.src;
      duplicate_origin_ = m.origin;
      duplicate_count_ = m.sample_count;
      duplicate_seen_ = 0;
      active_ = false;
      return EnvelopeReceive::ALREADY_DELIVERED;
    }
    duplicate_active_ = false;
    event_ = EnvelopeEvent{};
    event_.origin = m.origin; event_.hops = m.hops;
    event_.flags = m.flags; event_.sync_age_ms = m.sync_age_ms;
    event_.event_id = m.event_id; event_.start_parent_us = m.window_start_parent_us;
    event_.rate_hz = m.sample_rate_hz; event_.count = m.sample_count;
    event_.crc32 = m.crc32;
    received_mask_ = 0;
    sender_ = m.h.src;
    active_ = true;
    return EnvelopeReceive::ACCEPTED;
  }
  EnvelopeReceive onChunk(const AudioChunkFrame& c) {
    if (duplicate_active_ && validHeader(c.h) && c.h.type == AUDIO_CHUNK &&
        c.h.src == duplicate_sender_ && c.origin == duplicate_origin_ &&
        c.event_id == delivered_id_ && c.chunk_index < audioChunkCount(duplicate_count_)) {
      const std::size_t offset = std::size_t(c.chunk_index) * AUDIO_CHUNK_SAMPLES;
      const std::size_t n = duplicate_count_ - offset < AUDIO_CHUNK_SAMPLES ?
        duplicate_count_ - offset : AUDIO_CHUNK_SAMPLES;
      if (c.used != n) return EnvelopeReceive::INVALID;
      duplicate_seen_ |= (1u << c.chunk_index);
      if (duplicate_seen_ == (1u << audioChunkCount(duplicate_count_)) - 1u) {
        duplicate_active_ = false;
        return EnvelopeReceive::ALREADY_DELIVERED;
      }
      return EnvelopeReceive::ACCEPTED;
    }
    if (!active_ || !validHeader(c.h) || c.h.type != AUDIO_CHUNK ||
        c.event_id != event_.event_id || c.origin != event_.origin ||
        c.h.src != sender_ || c.chunk_index >= audioChunkCount(event_.count))
      return EnvelopeReceive::INVALID;
    const std::size_t offset = std::size_t(c.chunk_index) * AUDIO_CHUNK_SAMPLES;
    const std::size_t required = event_.count - offset < AUDIO_CHUNK_SAMPLES ?
      event_.count - offset : AUDIO_CHUNK_SAMPLES;
    if (c.used != required) return EnvelopeReceive::INVALID;
    std::memcpy(event_.samples + offset, c.samples, required);
    received_mask_ |= (1u << c.chunk_index);
    const std::uint32_t expected = (1u << audioChunkCount(event_.count)) - 1u;
    if (received_mask_ != expected) return EnvelopeReceive::ACCEPTED;
    if (envelopeCrc32(event_.samples, event_.count) != event_.crc32) {
      active_ = false;
      return EnvelopeReceive::CRC_ERROR;
    }
    return EnvelopeReceive::COMPLETE;
  }
  const EnvelopeEvent& event() const { return event_; }
  std::uint8_t sender() const { return sender_; }
  void markDelivered() {
    delivered_ = true; delivered_id_ = event_.event_id; active_ = false;
  }
private:
  EnvelopeEvent event_{};
  std::uint32_t received_mask_ = 0, delivered_id_ = 0;
  std::uint8_t sender_ = 0;
  bool active_ = false, delivered_ = false;
  bool duplicate_active_ = false;
  std::uint32_t duplicate_seen_ = 0;
  std::uint8_t duplicate_sender_ = 0, duplicate_origin_ = 0;
  std::uint16_t duplicate_count_ = 0;
};
