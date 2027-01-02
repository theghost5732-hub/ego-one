// ego_auth.cpp — see ego_auth.h.
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#include "ego_auth.h"

#include <stdio.h>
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

// Nonce fields are canonical: digits only, at most kMaxNonceDigits, and no
// leading zero, so "01" and "1" cannot both be valid spellings of one nonce
// (which would give an attacker two packets with one MAC).
bool parseCanonicalNonce(const char* text, uint32_t& out) {
  if (text == nullptr) return false;
  const size_t length = strlen(text);
  if (length == 0 || length > kMaxNonceDigits) return false;
  for (size_t i = 0; i < length; ++i) {
    if (text[i] < '0' || text[i] > '9') return false;
  }
  if (length > 1 && text[0] == '0') return false;
  unsigned long value = 0;
  if (!parseUInt(text, 0xfffffffful, value)) return false;
  out = (uint32_t)value;
  return true;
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

void encodeHex(const uint8_t* input, size_t count, char* out) {
  static const char kHex[] = "0123456789abcdef";
  if (input == nullptr || out == nullptr) return;
  for (size_t i = 0; i < count; ++i) {
    out[i * 2] = kHex[input[i] >> 4];
    out[i * 2 + 1] = kHex[input[i] & 0x0F];
  }
  out[count * 2] = '\0';
}

bool parseClient(const char* text, uint32_t& out) {
  if (text == nullptr) return false;
  const size_t length = strlen(text);
  if (length == 0 || length > kMaxClientDigits) return false;
  for (size_t i = 0; i < length; ++i) {
    if (!isHex(text[i])) return false;
    // Lowercase only. The client id is the key the replay floors are stored
    // under ("client:nonce"), and two spellings of one client is one spelling
    // too many: round two of the review found "ABCDEF" accepted where the
    // protocol says lowercase hex.
    if (text[i] >= 'A' && text[i] <= 'F') return false;
  }
  if (length > 1 && text[0] == '0') return false;
  uint32_t value = 0;
  for (size_t i = 0; i < length; ++i) {
    const char c = (char)(text[i] | 0x20);
    const uint32_t digit = (c <= '9') ? (uint32_t)(c - '0') : (uint32_t)(c - 'a' + 10);
    value = (value << 4) | digit;
  }
  out = value;
  return true;
}

bool nonceSaveDue(uint32_t commandsSinceSave, uint32_t nowMs, uint32_t lastSaveAtMs) {
  if (commandsSinceSave == 0) return false;
  // The stride is what bounds the replay window across a reboot: without it a
  // frame captured seconds before the power cut could be replayed after it.
  if (commandsSinceSave >= kNonceSaveStride) return true;
  // No write since boot: save the first change at once, so the floors on disk
  // are never a whole boot behind.
  if (lastSaveAtMs == 0) return true;
  return (uint32_t)(nowMs - lastSaveAtMs) >= kNonceSaveIntervalMs;
}

// ------------------------------------------------------------------ LanAuth

LanAuth::LanAuth() : bootEpoch_(0), policy_(), failures_(0), lockUntil_(0) {
  token_[0] = '\0';
  for (size_t i = 0; i < kClientSlots; ++i) {
    floors_[i].client = 0;
    floors_[i].nonce = 0;
    floors_[i].used = false;
  }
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
  for (size_t i = 0; i < kClientSlots; ++i) {
    floors_[i].client = 0;
    floors_[i].nonce = 0;
    floors_[i].used = false;
  }
  failures_ = 0;
  lockUntil_ = 0;
}

void LanAuth::reset() {
  // The floors stay: dropping them on a reconnect would let a captured frame
  // through again. clearToken() is the only path that resets them.
  failures_ = 0;
  lockUntil_ = 0;
}

LanAuth::Floor* LanAuth::findFloor(uint32_t client) {
  for (size_t i = 0; i < kClientSlots; ++i) {
    if (floors_[i].used && floors_[i].client == client) return &floors_[i];
  }
  return nullptr;
}

const LanAuth::Floor* LanAuth::findFloor(uint32_t client) const {
  for (size_t i = 0; i < kClientSlots; ++i) {
    if (floors_[i].used && floors_[i].client == client) return &floors_[i];
  }
  return nullptr;
}

LanAuth::Floor* LanAuth::findOrCreateFloor(uint32_t client) {
  Floor* floor = findFloor(client);
  if (floor != nullptr) return floor;
  for (size_t i = 0; i < kClientSlots; ++i) {
    if (!floors_[i].used) {
      floor = &floors_[i];
      floor->used = true;
      floor->client = client;
      floor->nonce = 0;
      return floor;
    }
  }
  // Table full: evict the slot with the lowest floor. That is the client that
  // has been quietest, and losing its floor costs a retry, not a hole: a
  // captured frame still has to carry a MAC for its own client id.
  floor = &floors_[0];
  for (size_t i = 1; i < kClientSlots; ++i) {
    if (floors_[i].nonce < floor->nonce) floor = &floors_[i];
  }
  floor->client = client;
  floor->nonce = 0;
  return floor;
}

uint32_t LanAuth::clientFloor(uint32_t client) const {
  const Floor* floor = findFloor(client);
  return floor ? floor->nonce : 0;
}

bool LanAuth::hasFloor(uint32_t client) const { return findFloor(client) != nullptr; }

void LanAuth::setClientFloor(uint32_t client, uint32_t nonce) {
  Floor* floor = findOrCreateFloor(client);
  if (floor == nullptr) return;
  if (!floor->used || nonce > floor->nonce) {
    floor->used = true;
    floor->nonce = nonce;
  }
}

uint32_t LanAuth::highestFloor() const {
  uint32_t highest = 0;
  for (size_t i = 0; i < kClientSlots; ++i) {
    if (floors_[i].used && floors_[i].nonce > highest) highest = floors_[i].nonce;
  }
  return highest;
}

size_t LanAuth::exportFloors(char* out, size_t capacity) const {
  if (out == nullptr || capacity == 0) return 0;
  size_t used = 0;
  bool first = true;
  for (size_t i = 0; i < kClientSlots; ++i) {
    if (!floors_[i].used) continue;
    char entry[24];
    const int written = snprintf(entry, sizeof(entry), "%s%lx:%lu", first ? "" : ",",
                                 (unsigned long)floors_[i].client,
                                 (unsigned long)floors_[i].nonce);
    if (written <= 0 || used + (size_t)written + 1 > capacity) return 0;
    memcpy(out + used, entry, (size_t)written);
    used += (size_t)written;
    first = false;
  }
  out[used] = '\0';
  return used;
}

size_t LanAuth::importFloors(const char* text) {
  if (text == nullptr) return 0;
  size_t applied = 0;
  const char* cursor = text;
  while (*cursor != '\0') {
    const char* end = strchr(cursor, ',');
    const size_t length = end ? (size_t)(end - cursor) : strlen(cursor);
    if (length > 0 && length < 24) {
      char entry[24];
      memcpy(entry, cursor, length);
      entry[length] = '\0';
      char* colon = strchr(entry, ':');
      if (colon != nullptr) {
        *colon = '\0';
        uint32_t client = 0;
        uint32_t nonce = 0;
        if (parseClient(entry, client) && parseCanonicalNonce(colon + 1, nonce)) {
          setClientFloor(client, nonce);
          ++applied;
        }
      }
    }
    if (end == nullptr) break;
    cursor = end + 1;
  }
  return applied;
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
  // Legacy path (v1.5.1 envelope, serial only). Client 0.
  if (locked(nowMs)) return Result::LOCKED;
  if (!paired()) return Result::NOT_PAIRED;
  if (token == nullptr || nonce == nullptr) return Result::MALFORMED;

  if (strlen(token) != kTokenLength || !isTokenHex(token)) {
    recordFailure(nowMs);
    return Result::MALFORMED;
  }
  uint32_t value = 0;
  if (!parseCanonicalNonce(nonce, value)) {
    recordFailure(nowMs);
    return Result::MALFORMED;
  }
  // Constant time, and the length is fixed above, so nothing about the token
  // leaks through timing or through an early return.
  if (!constantTimeEqual(token, token_, kTokenLength)) {
    recordFailure(nowMs);
    return Result::BAD_TOKEN;
  }
  const Floor* floor = findFloor(0);
  if (floor != nullptr && value <= floor->nonce) {
    recordFailure(nowMs);
    return Result::REPLAY;
  }
  setClientFloor(0, value);
  failures_ = 0;
  lockUntil_ = 0;
  return Result::OK;
}

bool LanAuth::expectedMac(const char* client, const char* nonce, const char* command,
                          uint8_t out[kMacLength]) const {
  if (!paired() || client == nullptr || nonce == nullptr || command == nullptr ||
      out == nullptr) {
    return false;
  }
  // message = client || ' ' || nonce || ' ' || epoch || ' ' || command. The
  // spaces are what keep the encoding unambiguous: none of the fields contains a
  // space, and there is exactly one separator between them, so two different
  // field sets cannot produce the same bytes. The epoch is decimal, no leading
  // zeros, and comes from this device's own record, so a captured command from
  // an earlier boot cannot verify in this one.
  uint8_t message[kMaxLine + kMaxNonceDigits + kMaxClientDigits + 16];
  size_t used = 0;
  char epochText[12];
  snprintf(epochText, sizeof(epochText), "%lu", (unsigned long)bootEpoch_);
  const char* parts[4] = {client, nonce, epochText, command};
  for (size_t p = 0; p < 4; ++p) {
    if (p != 0) {
      if (used >= sizeof(message)) return false;
      message[used++] = ' ';
    }
    for (const char* c = parts[p]; *c != '\0'; ++c) {
      if (used >= sizeof(message)) return false;
      message[used++] = (uint8_t)*c;
    }
  }
  hmacSha256(reinterpret_cast<const uint8_t*>(token_), kTokenLength, message, used, out);
  return true;
}

Result LanAuth::authorizeHmac(const char* client, const char* nonce, const char* macHex,
                              const char* command, uint32_t nowMs) {
  if (locked(nowMs)) return Result::LOCKED;
  if (!paired()) return Result::NOT_PAIRED;
  if (client == nullptr || nonce == nullptr || macHex == nullptr || command == nullptr) {
    return Result::MALFORMED;
  }

  uint32_t clientId = 0;
  if (!parseClient(client, clientId)) {
    recordFailure(nowMs);
    return Result::MALFORMED;
  }
  uint32_t value = 0;
  if (!parseCanonicalNonce(nonce, value)) {
    recordFailure(nowMs);
    return Result::MALFORMED;
  }

  uint8_t supplied[kMacLength];
  if (strlen(macHex) != kMacHexLength || !decodeHex(macHex, supplied, kMacLength)) {
    recordFailure(nowMs);
    return Result::MALFORMED;
  }
  uint8_t expected[kMacLength];
  if (!expectedMac(client, nonce, command, expected)) {
    recordFailure(nowMs);
    return Result::BAD_MAC;
  }
  if (!constantTimeEqual(supplied, expected, kMacLength)) {
    recordFailure(nowMs);
    return Result::BAD_MAC;
  }
  // The MAC proves the sender holds the token AND that it chose this client id.
  // Only now is it safe to consume the nonce: a forged line must not be able to
  // push a floor up and make the real host's next packet look stale.
  const Floor* floor = findFloor(clientId);
  if (floor != nullptr && value <= floor->nonce) {
    recordFailure(nowMs);
    return Result::REPLAY;
  }
  setClientFloor(clientId, value);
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

    char client[kMaxClientDigits + 1];
    const size_t clientLength = takeField(cursor, client, sizeof(client));
    if (clientLength == 0) {
      recordFailure(nowMs);
      return Result::MALFORMED;
    }
    cursor += clientLength;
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

    const Result result = authorizeHmac(client, nonce, mac, cursor, nowMs);
    if (result == Result::OK && commandOut != nullptr) *commandOut = cursor;
    return result;
  }

  if (!allowLegacy) {
    // v1.5.2 removed the token-in-the-clear envelope from every network
    // channel. Refuse it by name so the host's log says why, and count it as a
    // failure: a host that still sends AUTH is running the old bridge.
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
