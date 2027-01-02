// tests/test_limits.cpp — native tests for the flood limits (ego_limits.*,
// EGO-SEC-005).
//
//   g++ -std=c++11 -Wall -Wextra -fsanitize=address,undefined -o /tmp/test_limits
//       tests/test_limits.cpp firmware/EGO_One_Alpha_v0_9_0/ego_limits.cpp
//       && /tmp/test_limits
//
// What this proves:
//   * a bucket allows the burst, then one packet per 1/rate seconds, and counts
//     what it dropped;
//   * the refill cannot overflow after a long silence, and the burst is the cap;
//   * the bucket is wrap-safe across the 49-day millis rollover;
//   * the session table caps concurrency, evicts the oldest session rather than
//     refusing forever, expires idle sessions, and a capacity of zero refuses
//     everything instead of pretending.
#include <stdio.h>

#include "../firmware/EGO_One_Alpha_v0_9_0/ego_limits.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                          \
  do {                                                       \
    ++g_checks;                                              \
    if (!(cond)) {                                           \
      ++g_failures;                                          \
      printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
    }                                                        \
  } while (0)

namespace {

using ego::limits::SessionTable;
using ego::limits::TokenBucket;

void testBucket() {
  TokenBucket bucket;
  bucket.configure(10, 5);       // 10 per second, burst 5
  bucket.reset(1000);

  // The burst goes through, the sixth does not.
  for (int i = 0; i < 5; ++i) CHECK(bucket.take(1000));
  CHECK(!bucket.take(1000));
  CHECK(bucket.dropped() == 1);
  CHECK(bucket.accepted() == 5);

  // 100 ms later one token is back (10/s), and only one.
  CHECK(bucket.take(1100));
  CHECK(!bucket.take(1100));
  CHECK(bucket.take(1200));

  // A long silence refills to the burst, not beyond it.
  for (int i = 0; i < 5; ++i) CHECK(bucket.take(600000));
  CHECK(!bucket.take(600000));
  CHECK(bucket.burst() == 5);

  // Wrap-safe: a bucket filled just before the rollover works after it.
  TokenBucket rollover;
  rollover.configure(10, 2);
  rollover.reset(0xFFFFFF00u);
  CHECK(rollover.take(0xFFFFFF00u));
  CHECK(rollover.take(0xFFFFFF00u));
  CHECK(!rollover.take(0xFFFFFF00u));
  CHECK(rollover.take(0x00000064u));   // 100 ms later, across the wrap
}

void testSessions() {
  SessionTable table;
  table.configure(2, 5000);

  CHECK(table.open(1, 1000));
  CHECK(table.open(2, 1000));
  CHECK(table.count() == 2);
  CHECK(table.has(1));

  // A third session evicts the oldest (both are 1000 ms; slot order decides, so
  // touch one first to make the order unambiguous).
  table.touch(1, 2000);
  CHECK(table.open(3, 3000));
  CHECK(table.count() == 2);
  CHECK(table.has(1));       // touched, so not the oldest
  CHECK(!table.has(2));      // evicted
  CHECK(table.evictions() == 1);

  // Re-opening an existing session refreshes it, it does not consume a slot.
  CHECK(table.open(1, 4000));
  CHECK(table.count() == 2);

  // Idle sessions expire.
  CHECK(table.expire(4000 + 6000) == 2);
  CHECK(table.count() == 0);

  // Closing frees a slot.
  CHECK(table.open(7, 10000));
  table.close(7);
  CHECK(!table.has(7));

  // A zero capacity refuses instead of pretending.
  SessionTable none;
  none.configure(0, 1000);
  CHECK(!none.open(1, 0));
  CHECK(none.count() == 0);

  // Capacity is clamped to the fixed footprint: no allocation, no surprise.
  SessionTable big;
  big.configure(100, 1000);
  for (uint32_t id = 0; id < SessionTable::kMaxSlots; ++id) {
    CHECK(big.open(id + 1, 1000));
  }
  CHECK(big.count() == SessionTable::kMaxSlots);
  CHECK(big.open(999, 1000));   // still works, by evicting
  CHECK(big.count() == SessionTable::kMaxSlots);
}

void testWrapExpiry() {
  SessionTable table;
  table.configure(4, 1000);
  CHECK(table.open(1, 0xFFFFFF00u));
  CHECK(table.expire(0xFFFFFF00u) == 0);
  CHECK(table.expire(0x00000100u) == 0);   // 512 ms later, across the wrap
  CHECK(table.expire(0x00001000u) == 1);   // 4352 ms later
}

}  // namespace

int main() {
  printf("== token bucket ==\n");
  testBucket();
  printf("== session table ==\n");
  testSessions();
  printf("== wrap-safe expiry ==\n");
  testWrapExpiry();
  printf("\nTOTAL: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
