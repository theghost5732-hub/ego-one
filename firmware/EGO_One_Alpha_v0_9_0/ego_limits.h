// ego_limits.h — the bounds that keep a flood from becoming a denial of service.
//
// EGO-SEC-005. The device already throttles *failures* per source address
// (ego::auth::SourceLimiter), which stops a stranger from locking the owner out.
// It did not bound *successful* traffic: a paired host — or anything that
// captured one valid frame — could push commands and media packets as fast as
// the radio allowed, and the loop would spend every pass serving them. The face
// would freeze, the microphone would drop frames, and the owner would call it a
// crash.
//
// Two portable pieces:
//
//   * TokenBucket: a rate limit with a burst allowance, per channel. Costs
//     nothing to run and cannot overflow (all arithmetic is 64-bit and clamped).
//   * SessionTable: a fixed number of concurrent sessions with a last-seen
//     timestamp, so "how many hosts may be connected" is a number, not a hope.
//
// Both are tested on a PC (tests/test_limits.cpp) and used unchanged on the
// device.
//
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#ifndef EGO_LIMITS_H
#define EGO_LIMITS_H

#include <stddef.h>
#include <stdint.h>

namespace ego {
namespace limits {

// A token bucket: `ratePerSecond` tokens per second, up to `burst` saved.
class TokenBucket {
 public:
  TokenBucket();
  void configure(uint32_t ratePerSecond, uint32_t burst);
  void reset(uint32_t nowMs);

  // Takes one token. False means "over the limit": the caller drops the packet
  // and counts it. The bucket refills from the millis clock, wrap-safe.
  bool take(uint32_t nowMs);

  uint32_t ratePerSecond() const { return ratePerSecond_; }
  uint32_t burst() const { return burst_; }
  uint32_t dropped() const { return dropped_; }
  uint32_t accepted() const { return accepted_; }

 private:
  void refill(uint32_t nowMs);

  uint32_t ratePerSecond_;
  uint32_t burst_;
  uint32_t tokens_;
  uint32_t lastRefillMs_;
  uint32_t dropped_;
  uint32_t accepted_;
};

// A fixed table of concurrent sessions (hosts, links, streams).
class SessionTable {
 public:
  static constexpr size_t kMaxSlots = 8;

  SessionTable();
  void configure(size_t capacity, uint32_t idleTimeoutMs);
  void reset();

  // Opens (or refreshes) a session for `id`. Returns false when the table is
  // full and the oldest session could not be evicted (it always can, unless the
  // capacity is zero), so a caller can log a refusal.
  bool open(uint32_t id, uint32_t nowMs);
  void touch(uint32_t id, uint32_t nowMs);
  void close(uint32_t id);
  // Drops sessions idle for longer than the timeout. Returns how many.
  size_t expire(uint32_t nowMs);
  size_t count() const;
  bool has(uint32_t id) const;
  uint32_t evictions() const { return evictions_; }

 private:
  struct Slot {
    uint32_t id;
    uint32_t lastSeenMs;
    bool used;
  };
  Slot* find(uint32_t id);
  Slot* oldest();

  Slot slots_[kMaxSlots];
  size_t capacity_;
  uint32_t idleTimeoutMs_;
  uint32_t evictions_;
};

}  // namespace limits
}  // namespace ego

#endif  // EGO_LIMITS_H
