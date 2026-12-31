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
    case Result::BAD_MAC: return "bad_mac";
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

bool nonceSaveDue(uint32_t floor, uint32_t lastSaved, uint32_t nowMs, uint32_t lastSaveAtMs) {
  if (floor == lastSaved) return false;
  const bool strideDue = (uint32_t)(floor - lastSaved) >= kNonceSaveStride;
  if (strideDue) return true;
  // No write since boot: save the first nonce at once, so the floor on disk is
  // never a whole boot behind.
  if (lastSaveAtMs == 0) return true;
  return (uint32_t)(nowMs - lastSaveAtMs) >= kNonceSaveIntervalMs;
}

bool decodeHex(const char* hex, uint8_t* out, size_t count) {
  if (hex == nullptr || out == nullptr) return false;
  for (size_t i = 0; i < count; ++i) {
    const char high = hex[i * 2];
    const char low = hex[i * 2 + 1];
    if (!isHex(high) || !isHex(low)) return false;
    const uint8_t hi = (high <= '9') ? (uint8_t)(high - '0') : (uint8_t)((high | 0x20) - 'a' + 10);
    const uint8_t lo = (low <= '9') ? (uint8_t)(low - '0') : (uint8_t)((low | 0x20) - 'a' + 10);
    out[i] = (uint8_t)((hi << 4) | lo);
  }
  return true;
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

Result LanAuth::authorizeLine(const char* line, uint32_t nowMs, const char** commandOut,
                             bool allowLegacy) {
  if (commandOut != nullptr) *commandOut = nullptr;
  if (line == nullptr) return Result::MALFORMED;
  if (locked(nowMs)) return Result::LOCKED;
  if (!paired()) return Result::NOT_PAIRED;

  if (strncmp(line, "AUTH2", 5) == 0) {
    if (line[5] != ' ') {
      recordFailure(nowMs);
      return Result::MALFORMED;
    }
    const char* cursor = line + 6;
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

    char mac[kMacHexLength + 1];
    const size_t macLength = takeField(cursor, mac, sizeof(mac));
    if (macLength != kMacHexLength) {
      recordFailure(nowMs);
      return Result::MALFORMED;
    }
    cursor += macLength;
    if (*cursor != ' ') {
      recordFailure(nowMs);
      return Result::MALFORMED;
    }
    ++cursor;
    if (*cursor == '\0') {
      recordFailure(nowMs);
      return Result::MALFORMED;
    }

    const Result result = authorizeHmac(nonce, mac, cursor, nowMs);
    if (result == Result::OK && commandOut != nullptr) *commandOut = cursor;
    return result;
  }

  if (!allowLegacy) {
    // v1.5.2 removed the token-in-the-clear envelope from every network
    // channel. Refuse it by name so the host's log says why, and count it as
    // a failure: a host that still sends AUTH is running the old bridge.
    if (strncmp(line, "AUTH ", 5) == 0) {
      recordFailure(nowMs);
      return Result::MISSING_TOKEN;
    }
    return Result::MISSING_TOKEN;
  }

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

bool LanAuth::expectedMac(const char* nonce, const char* command, uint8_t out[kMacLength]) const {
  if (!paired() || nonce == nullptr || command == nullptr || out == nullptr) return false;
  // message = nonce || ' ' || command. The space is what keeps the encoding
  // unambiguous: a nonce never contains a space, and there is exactly one
  // separator, so two different (nonce, command) pairs cannot produce the same
  // bytes.
  uint8_t message[kMaxLine + kMaxNonceDigits + 2];
  size_t used = 0;
  for (const char* p = nonce; *p != '\0' && used < sizeof(message); ++p) message[used++] = (uint8_t)*p;
  if (used >= sizeof(message)) return false;
  message[used++] = ' ';
  for (const char* p = command; *p != '\0' && used < sizeof(message); ++p) message[used++] = (uint8_t)*p;
  if (used >= sizeof(message)) return false;
  hmacSha256(reinterpret_cast<const uint8_t*>(token_), kTokenLength, message, used, out);
  return true;
}

Result LanAuth::authorizeHmac(const char* nonce, const char* macHex, const char* command,
                              uint32_t nowMs) {
  if (locked(nowMs)) return Result::LOCKED;
  if (!paired()) return Result::NOT_PAIRED;
  if (nonce == nullptr || macHex == nullptr || command == nullptr) return Result::MALFORMED;

  // The nonce field is canonical: digits only, at most kMaxNonceDigits, and no
  // leading zero (so "01" and "1" cannot both be valid spellings of one
  // nonce, which would give an attacker two packets with one MAC).
  const size_t nonceLength = strlen(nonce);
  if (nonceLength == 0 || nonceLength > kMaxNonceDigits) {
    recordFailure(nowMs);
    return Result::MALFORMED;
  }
  for (size_t i = 0; i < nonceLength; ++i) {
    if (nonce[i] < '0' || nonce[i] > '9') {
      recordFailure(nowMs);
      return Result::MALFORMED;
    }
  }
  if (nonceLength > 1 && nonce[0] == '0') {
    recordFailure(nowMs);
    return Result::MALFORMED;
  }

  unsigned long value = 0;
  if (!parseUInt(nonce, 0xfffffffful, value)) {
    recordFailure(nowMs);
    return Result::MALFORMED;
  }

  uint8_t supplied[kMacLength];
  if (strlen(macHex) != kMacHexLength || !decodeHex(macHex, supplied, kMacLength)) {
    recordFailure(nowMs);
    return Result::MALFORMED;
  }
  uint8_t expected[kMacLength];
  if (!expectedMac(nonce, command, expected)) {
    recordFailure(nowMs);
    return Result::BAD_MAC;
  }
  if (!constantTimeEqual(supplied, expected, kMacLength)) {
    recordFailure(nowMs);
    return Result::BAD_MAC;
  }
  // The MAC proves the sender holds the token. Only now is it safe to consume
  // the nonce: a forged line must not be able to push the floor up and make
  // the real host's next packet look stale.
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

// ------------------------------------------------------------ SourceLimiter

SourceLimiter::SourceLimiter() : policy_() {
  clear();
}

void SourceLimiter::clear() {
  for (size_t i = 0; i < kSlots; ++i) {
    entries_[i].source = 0;
    entries_[i].failures = 0;
    entries_[i].lockUntil = 0;
    entries_[i].lastSeen = 0;
    entries_[i].used = false;
  }
}

SourceLimiter::Entry* SourceLimiter::find(uint32_t source) {
  for (size_t i = 0; i < kSlots; ++i) {
    if (entries_[i].used && entries_[i].source == source) return &entries_[i];
  }
  return nullptr;
}

SourceLimiter::Entry* SourceLimiter::findOrCreate(uint32_t source, uint32_t nowMs) {
  Entry* entry = find(source);
  if (entry != nullptr) return entry;
  for (size_t i = 0; i < kSlots; ++i) {
    if (!entries_[i].used) {
      entry = &entries_[i];
      entry->used = true;
      entry->source = source;
      entry->failures = 0;
      entry->lockUntil = 0;
      entry->lastSeen = nowMs;
      return entry;
    }
  }
  // Table full: evict the least recently seen source. The victim keeps no
  // state, so an attacker cycling addresses can dilute its own lockout, but it
  // cannot touch another source's entry and the owner's address is the one
  // that keeps talking.
  entry = &entries_[0];
  for (size_t i = 1; i < kSlots; ++i) {
    if ((int32_t)(entries_[i].lastSeen - entry->lastSeen) < 0) entry = &entries_[i];
  }
  entry->source = source;
  entry->failures = 0;
  entry->lockUntil = 0;
  entry->lastSeen = nowMs;
  entry->used = true;
  return entry;
}

bool SourceLimiter::allow(uint32_t source, uint32_t nowMs) {
  Entry* entry = find(source);
  if (entry == nullptr) return true;
  entry->lastSeen = nowMs;
  return (int32_t)(nowMs - entry->lockUntil) >= 0;
}

void SourceLimiter::recordFailure(uint32_t source, uint32_t nowMs) {
  Entry* entry = findOrCreate(source, nowMs);
  entry->lastSeen = nowMs;
  if (entry->failures < 0xffffffffu) ++entry->failures;
  if (entry->failures < policy_.lockAfterFailures) return;
  uint32_t shift = entry->failures - policy_.lockAfterFailures;
  if (shift > 5) shift = 5;
  uint32_t lock = policy_.initialLockMs << shift;
  if (lock > policy_.maxLockMs) lock = policy_.maxLockMs;
  entry->lockUntil = nowMs + lock;
}

void SourceLimiter::recordSuccess(uint32_t source) {
  Entry* entry = find(source);
  if (entry == nullptr) return;
  entry->failures = 0;
  entry->lockUntil = 0;
}

uint32_t SourceLimiter::failures(uint32_t source) const {
  for (size_t i = 0; i < kSlots; ++i) {
    if (entries_[i].used && entries_[i].source == source) return entries_[i].failures;
  }
  return 0;
}

size_t SourceLimiter::lockedSources(uint32_t nowMs) const {
  size_t count = 0;
  for (size_t i = 0; i < kSlots; ++i) {
    if (entries_[i].used && (int32_t)(nowMs - entries_[i].lockUntil) < 0) ++count;
  }
  return count;
}

}  // namespace auth
}  // namespace ego
