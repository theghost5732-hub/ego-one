// ego_limits.cpp — see ego_limits.h.
//
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#include "ego_limits.h"

namespace ego {
namespace limits {
namespace {

// Elapsed milliseconds between two millis() readings, wrap-safe.
uint32_t elapsedMs(uint32_t nowMs, uint32_t thenMs) {
  return (uint32_t)(nowMs - thenMs);
}

}  // namespace

TokenBucket::TokenBucket() {
  configure(1, 1);
  reset(0);
}

void TokenBucket::configure(uint32_t ratePerSecond, uint32_t burst) {
  ratePerSecond_ = ratePerSecond == 0 ? 1 : ratePerSecond;
  burst_ = burst == 0 ? 1 : burst;
  tokens_ = burst_;
  lastRefillMs_ = 0;
  dropped_ = 0;
  accepted_ = 0;
}

void TokenBucket::reset(uint32_t nowMs) {
  tokens_ = burst_;
  lastRefillMs_ = nowMs;
  dropped_ = 0;
  accepted_ = 0;
}

void TokenBucket::refill(uint32_t nowMs) {
  const uint32_t elapsed = elapsedMs(nowMs, lastRefillMs_);
  if (elapsed == 0) return;
  // tokens += elapsed * rate / 1000, computed in 64-bit so a long gap cannot
  // overflow before it is clamped to the burst.
  const uint64_t add = ((uint64_t)elapsed * (uint64_t)ratePerSecond_) / 1000ULL;
  if (add > 0) {
    const uint64_t total = (uint64_t)tokens_ + add;
    tokens_ = (total > (uint64_t)burst_) ? burst_ : (uint32_t)total;
    lastRefillMs_ = nowMs;
  }
}

bool TokenBucket::take(uint32_t nowMs) {
  refill(nowMs);
  if (tokens_ == 0) {
    ++dropped_;
    return false;
  }
  --tokens_;
  ++accepted_;
  return true;
}

SessionTable::SessionTable() {
  configure(kMaxSlots, 60000);
}

void SessionTable::configure(size_t capacity, uint32_t idleTimeoutMs) {
  if (capacity > kMaxSlots) capacity = kMaxSlots;
  capacity_ = capacity;
  idleTimeoutMs_ = idleTimeoutMs;
  reset();
}

void SessionTable::reset() {
  for (size_t i = 0; i < kMaxSlots; ++i) {
    slots_[i].id = 0;
    slots_[i].lastSeenMs = 0;
    slots_[i].used = false;
  }
  evictions_ = 0;
}

SessionTable::Slot* SessionTable::find(uint32_t id) {
  for (size_t i = 0; i < kMaxSlots; ++i) {
    if (slots_[i].used && slots_[i].id == id) return &slots_[i];
  }
  return nullptr;
}

SessionTable::Slot* SessionTable::oldest() {
  Slot* oldest = nullptr;
  for (size_t i = 0; i < kMaxSlots; ++i) {
    if (!slots_[i].used) continue;
    if (oldest == nullptr ||
        (int32_t)(slots_[i].lastSeenMs - oldest->lastSeenMs) < 0) {
      oldest = &slots_[i];
    }
  }
  return oldest;
}

bool SessionTable::open(uint32_t id, uint32_t nowMs) {
  if (capacity_ == 0) return false;
  Slot* slot = find(id);
  if (slot == nullptr) {
    // A free slot first, then evict the oldest session. Only the first
    // `capacity_` slots are usable: the table has a fixed footprint of
    // kMaxSlots, and configure() decides how much of it this channel gets.
    for (size_t i = 0; i < capacity_; ++i) {
      if (!slots_[i].used) {
        slot = &slots_[i];
        break;
      }
    }
    if (slot == nullptr) {
      slot = oldest();
      if (slot == nullptr) return false;
      ++evictions_;
    }
    slot->id = id;
    slot->used = true;
  }
  slot->lastSeenMs = nowMs;
  return true;
}

void SessionTable::touch(uint32_t id, uint32_t nowMs) {
  Slot* slot = find(id);
  if (slot != nullptr) slot->lastSeenMs = nowMs;
}

void SessionTable::close(uint32_t id) {
  Slot* slot = find(id);
  if (slot != nullptr) {
    slot->used = false;
    slot->id = 0;
  }
}

size_t SessionTable::expire(uint32_t nowMs) {
  size_t closed = 0;
  for (size_t i = 0; i < kMaxSlots; ++i) {
    if (!slots_[i].used) continue;
    if (elapsedMs(nowMs, slots_[i].lastSeenMs) > idleTimeoutMs_) {
      slots_[i].used = false;
      slots_[i].id = 0;
      ++closed;
    }
  }
  return closed;
}

size_t SessionTable::count() const {
  size_t total = 0;
  for (size_t i = 0; i < kMaxSlots; ++i) {
    if (slots_[i].used) ++total;
  }
  return total;
}

bool SessionTable::has(uint32_t id) const {
  for (size_t i = 0; i < kMaxSlots; ++i) {
    if (slots_[i].used && slots_[i].id == id) return true;
  }
  return false;
}

}  // namespace limits
}  // namespace ego
