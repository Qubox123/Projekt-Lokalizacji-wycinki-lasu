#pragma once
#include <Arduino.h>

// Version 3: static 0 -> 1 -> 2 chain, with forwarding of timestamped events.
// v3 is deliberately incompatible with v2: flash ALL chain participants.
static constexpr uint16_t PROTO_MAGIC = 0xB47A;
static constexpr uint8_t PROTO_VERSION = 3;
enum : uint8_t {
  SYNC_REQ = 1,
  SYNC_REPLY = 2,
  TEST_EVENT = 3,
  SYNC_FOLLOWUP = 4,
  FORWARDED_EVENT = 5
};
struct __attribute__((packed)) Frame {
  uint16_t magic;
  uint8_t version;
  uint8_t type;
  uint8_t src;
  uint8_t dst;
  uint16_t seq;
  int64_t t1;
  int64_t t2;
  int64_t t3;
};
static_assert(sizeof(Frame) == 32, "Unexpected packet size");
inline Frame makeFrame(uint8_t type, uint8_t src, uint8_t dst, uint16_t seq) {
  Frame f = {};
  f.magic = PROTO_MAGIC;
  f.version = PROTO_VERSION;
  f.type = type;
  f.src = src;
  f.dst = dst;
  f.seq = seq;
  return f;
}
inline bool validFrame(const Frame& f) {
  return f.magic == PROTO_MAGIC && f.version == PROTO_VERSION &&
         f.src <= 2 && f.dst <= 2 &&
         f.type >= SYNC_REQ && f.type <= FORWARDED_EVENT;
}
