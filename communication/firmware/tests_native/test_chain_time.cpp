#include "chain_time.h"
#include <cassert>
#include <cstdlib>
#include <cstdio>
int main() {
  ClockDiscipline relayToRoot;
  ClockDiscipline leafToRelay;
  for (int i=0; i<8; ++i) {
    const int64_t leaf = 1000000LL + i*60000000LL;
    const int64_t relay = leaf + 110000LL;
    assert(leafToRelay.add(leaf, 110000LL, 2000));
    assert(relayToRoot.add(relay, 400000LL, 2500));
  }
  const int64_t rawLeaf = 480000000LL;
  const int64_t inRelay = leafToRelay.corrected(rawLeaf);
  const int64_t inRoot = relayToRootTime(relayToRoot, inRelay);
  assert(inRelay == rawLeaf + 110000LL);
  assert(inRoot == rawLeaf + 510000LL);
  assert(validSyncAge(500000000LL, 490000000LL));
  assert(!validSyncAge(500000000LL, 0));
  assert(!validSyncAge(500000000LL, 500000001LL));
  assert(!validSyncAge(500000000LL, 200000000LL));
  std::puts("PASS: two-hop clock-domain conversion and age checks");
}
