#pragma once
#include <cstdint>
#include <cstddef>

// LoRa v4: all radios in a chain must use the same protocol version.
// CONTROL frames remain 32 bytes; audio meta/chunks/acks have distinct lengths.
static constexpr std::uint16_t PROTO_MAGIC = 0xB47A;
static constexpr std::uint8_t PROTO_VERSION = 4;
static constexpr std::size_t AUDIO_MAX_SAMPLES = 200;
static constexpr std::size_t AUDIO_CHUNK_SAMPLES = 64;
static constexpr std::uint8_t AUDIO_FLAG_DEMO = 1;
// Highest node id the protocol accepts (gateway 0 + up to 3 sensors in the chain).
static constexpr std::uint8_t MAX_NODE_ID = 3;

enum : std::uint8_t {
  SYNC_REQ = 1, SYNC_REPLY = 2, TEST_EVENT = 3,
  SYNC_FOLLOWUP = 4, FORWARDED_EVENT = 5,
  AUDIO_META = 6, AUDIO_CHUNK = 7, AUDIO_ACK = 8
};

#pragma pack(push, 1)
struct WireHeader {
  std::uint16_t magic;
  std::uint8_t version, type, src, dst;
  std::uint16_t seq;
};
struct Frame {
  std::uint16_t magic;
  std::uint8_t version, type, src, dst;
  std::uint16_t seq;
  std::int64_t t1, t2, t3;
};
struct AudioMetaFrame {
  WireHeader h;
  std::uint8_t origin, hops, flags, reserved;
  std::uint32_t sync_age_ms;
  std::uint32_t event_id;
  std::int64_t window_start_parent_us;
  std::uint16_t sample_rate_hz, sample_count;
  std::uint32_t crc32;
};
struct AudioChunkFrame {
  WireHeader h;
  std::uint8_t origin, chunk_index, used, reserved;
  std::uint32_t event_id;
  std::uint8_t samples[AUDIO_CHUNK_SAMPLES];
};
struct AudioAckFrame {
  WireHeader h;
  std::uint8_t origin, code;
  std::uint16_t reserved;
  std::uint32_t event_id;
};
#pragma pack(pop)

static_assert(sizeof(WireHeader) == 8, "Unexpected header size");
static_assert(sizeof(Frame) == 32, "Unexpected control size");
static_assert(sizeof(AudioMetaFrame) == 36, "Unexpected audio meta size");
static_assert(sizeof(AudioChunkFrame) == 80, "Unexpected chunk size");
static_assert(sizeof(AudioAckFrame) == 16, "Unexpected ack size");

inline WireHeader wireHeader(std::uint8_t type, std::uint8_t src,
                            std::uint8_t dst, std::uint16_t seq) {
  return {PROTO_MAGIC, PROTO_VERSION, type, src, dst, seq};
}
inline Frame makeFrame(std::uint8_t type, std::uint8_t src,
                       std::uint8_t dst, std::uint16_t seq) {
  Frame f{};
  f.magic = PROTO_MAGIC; f.version = PROTO_VERSION;
  f.type = type; f.src = src; f.dst = dst; f.seq = seq;
  return f;
}
inline bool validHeader(const WireHeader& h) {
  return h.magic == PROTO_MAGIC && h.version == PROTO_VERSION &&
         h.src <= MAX_NODE_ID && h.dst <= MAX_NODE_ID;
}
inline bool validFrame(const Frame& f) {
  return f.magic == PROTO_MAGIC && f.version == PROTO_VERSION &&
         f.src <= MAX_NODE_ID && f.dst <= MAX_NODE_ID && f.type >= SYNC_REQ && f.type <= FORWARDED_EVENT;
}
