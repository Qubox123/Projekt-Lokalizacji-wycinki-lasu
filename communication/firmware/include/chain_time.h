#pragma once
#include <cstdint>
#include "clock_discipline.h"

// Leaf event time must first be translated to relay's clock domain.
// Then the relay maps that timestamp to the root's clock domain.
inline std::int64_t relayToRootTime(const ClockDiscipline& relayToRoot,
                                    std::int64_t timestampInRelayClockUs) {
  return relayToRoot.corrected(timestampInRelayClockUs);
}

inline bool validSyncAge(std::int64_t eventLocalUs, std::int64_t lastSyncLocalUs,
                         std::int64_t maxAgeUs = ClockDiscipline::kMaxAgeUs) {
  return lastSyncLocalUs > 0 && eventLocalUs >= lastSyncLocalUs &&
         eventLocalUs - lastSyncLocalUs <= maxAgeUs;
}
