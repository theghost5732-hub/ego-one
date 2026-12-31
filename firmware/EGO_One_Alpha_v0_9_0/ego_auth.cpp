// ego_auth.cpp — see ego_auth.h.
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#include "ego_auth.h"

#include <string.h>

#include "ego_core.h"

namespace ego {
namespace auth {
namespace {

bool isHex(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

// Reads up to `capacity - 1` characters of `text` into `out`, stopping at the
// first space. Returns the number of characters consumed, or 0 on overflow.
size_t takeField(const char* text, char* out, size_t capacity) {
  size_t length = 0;
  while (text[length] != '\0' && text[length] != ' ') {
    if (length + 1 >= capacity) return 0;
    out[length] = text[length];
    ++length;
  }
  out[length] = '\0';
  return length;
}

}  // namespace

const char* resultName(Result result) {
  switch (result) {
    case Result::OK: return "ok";
    case Result::NOT_PAIRED: return "not_paired";
    case Result::MISSING_TOKEN: return "missing_token";
    case Result::MALFORMED: return "malformed";
    case Result::BAD_TOKEN: return "bad_token";
    case Result::REPLAY: return "replay";
    case Result::LOCKED: return "locked";
  }
  return "unknown";
}

bool isTokenHex(const char* text) {
  if (text == nullptr) return false;
  for (size_t i = 0; i < kTokenLength; ++i) {
    if (!isHex(text[i])) return false;
  }
  return text[kTokenLength] == '\0';
}

LanAuth::LanAuth()
    : policy_(), lastNonce_(0), haveNonce_(false), failures_(0), lockUntil_(0) {
  token_[0] = '\0';
}

bool LanAuth::setToken(const char* hexToken) {
  if (!isTokenHex(hexToken)) return false;
  memcpy(token_, hexToken, kTokenLength);
  token_[kTokenLength] = '\0';
  failures_ = 0;
  lockUntil_ = 0;
  return true;
}

void LanAuth::clearToken() {
  token_[0] = '\0';
  haveNonce_ = false;
  lastNonce_ = 0;
  failures_ = 0;
  lockUntil_ = 0;
}

void LanAuth::reset() {
  // The nonce floor stays: dropping it on a reconnect would let a captured
  // frame through again. clearToken() is the only path that resets it.
  failures_ = 0;
  lockUntil_ = 0;
}

void LanAuth::setNonceFloor(uint32_t nonce) {
  if (!haveNonce_ || nonce > lastNonce_) {
    haveNonce_ = true;
    lastNonce_ = nonce;
  }
}

bool LanAuth::locked(uint32_t nowMs) const {
  return (int32_t)(nowMs - lockUntil_) < 0;
}

void LanAuth::recordFailure(uint32_t nowMs) {
  if (failures_ < 0xffffffffu) ++failures_;
  if (failures_ < policy_.lockAfterFailures) return;
  uint32_t shift = failures_ - policy_.lockAfterFailures;
  if (shift > 5) shift = 5;
  uint32_t lock = policy_.initialLockMs << shift;
  if (lock > policy_.maxLockMs) lock = policy_.maxLockMs;
  lockUntil_ = nowMs + lock;
}

Result LanAuth::authorize(const char* token, const char* nonce, uint32_t nowMs) {
  if (locked(nowMs)) return Result::LOCKED;
  if (!paired()) return Result::NOT_PAIRED;
  if (token == nullptr || nonce == nullptr) return Result::MALFORMED;

  if (strlen(token) != kTokenLength || !isTokenHex(token)) {
    recordFailure(nowMs);
    return Result::MALFORMED;
  }
  unsigned long value = 0;
  if (!parseUInt(nonce, 0xfffffffful, value)) {
    recordFailure(nowMs);
    return Result::MALFORMED;
  }
  // Constant time, and the length is fixed above, so nothing about the token
  // leaks through timing or through an early return.
  if (!constantTimeEqual(token, token_, kTokenLength)) {
    recordFailure(nowMs);
    return Result::BAD_TOKEN;
  }
  if (haveNonce_ && (uint32_t)value <= lastNonce_) {
    recordFailure(nowMs);
    return Result::REPLAY;
  }
  haveNonce_ = true;
  lastNonce_ = (uint32_t)value;
  failures_ = 0;
  lockUntil_ = 0;
  return Result::OK;
}

Result LanAuth::authorizeLine(const char* line, uint32_t nowMs, const char** commandOut) {
  if (commandOut != nullptr) *commandOut = nullptr;
  if (line == nullptr) return Result::MALFORMED;
  if (locked(nowMs)) return Result::LOCKED;
  if (!paired()) return Result::NOT_PAIRED;
  if (strncmp(line, "AUTH ", 5) != 0) return Result::MISSING_TOKEN;

  const char* cursor = line + 5;
  char token[kTokenCapacity];
  const size_t tokenLength = takeField(cursor, token, sizeof(token));
  if (tokenLength == 0 || tokenLength != kTokenLength) {
    recordFailure(nowMs);
    return Result::MALFORMED;
  }
  cursor += tokenLength;
  if (*cursor != ' ') {
    recordFailure(nowMs);
    return Result::MALFORMED;
  }
  ++cursor;

  char nonce[kMaxNonceDigits + 1];
  const size_t nonceLength = takeField(cursor, nonce, sizeof(nonce));
  if (nonceLength == 0) {
    recordFailure(nowMs);
    return Result::MALFORMED;
  }
  cursor += nonceLength;
  if (*cursor != ' ') {
    recordFailure(nowMs);
    return Result::MALFORMED;
  }
  ++cursor;
  if (*cursor == '\0') {
    recordFailure(nowMs);
    return Result::MALFORMED;
  }

  const Result result = authorize(token, nonce, nowMs);
  if (result == Result::OK && commandOut != nullptr) *commandOut = cursor;
  return result;
}

}  // namespace auth
}  // namespace ego
