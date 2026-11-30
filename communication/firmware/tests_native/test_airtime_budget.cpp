#include "airtime_budget.h"
#include <cassert>
#include <cstdio>
int main() {
  AirtimeBudget d;
  // 30 packets * 1.2s = 36 s airtime, 31st must be refused.
  for (int i = 0; i < 30; ++i) assert(d.reserve(1000000LL, 1200000));
  assert(!d.reserve(1000000LL, 1000));
  assert(!d.reserve(60LL * AirtimeBudget::kMinuteUs, 1000));
  // Past 61 complete minutes, old airtime no longer constrains the budget.
  assert(d.reserve(61LL * AirtimeBudget::kMinuteUs, 1000));
  std::puts("PASS: conservative one-hour LoRa airtime budget");
}
