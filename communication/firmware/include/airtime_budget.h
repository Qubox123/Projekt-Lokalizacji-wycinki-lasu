#pragma once
#include <cstddef>
#include <cstdint>

// Conservative rolling ~61-minute accounting for 868.0 MHz EU sub-band.
// At most 36s of estimated time-on-air in a rolling 60-minute interval.
// Minute bucket boundary is included on both sides to be conservative.
// It does not implement LBT and is not an alternative to checking local rules.
class AirtimeBudget {
public:
  static constexpr std::uint32_t kMaxUsPerHour = 36000000u; // 1% of 3600 s.
  static constexpr std::int64_t kMinuteUs = 60000000LL;
  static constexpr std::size_t kBucketCount = 62;

  bool reserve(std::int64_t nowUs, std::uint32_t estimatedAirUs) {
    if (nowUs < 0 || estimatedAirUs == 0 || estimatedAirUs > kMaxUsPerHour)
      return false;
    const std::int64_t minute = nowUs / kMinuteUs;
    std::uint64_t used = 0;
    for (const Bucket& b : buckets_) {
      if (b.minute >= 0 && minute >= b.minute && minute - b.minute <= 60)
        used += b.usedUs;
    }
    if (used + estimatedAirUs > kMaxUsPerHour) return false;
    Bucket& slot = buckets_[static_cast<std::size_t>(minute % kBucketCount)];
    if (slot.minute != minute) slot = {minute, 0};
    slot.usedUs += estimatedAirUs;
    return true;
  }
private:
  struct Bucket { std::int64_t minute = -1; std::uint32_t usedUs = 0; };
  Bucket buckets_[kBucketCount]{};
};
