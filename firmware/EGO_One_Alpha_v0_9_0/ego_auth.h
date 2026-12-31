// ego_auth.h — one credential, one comparison, no replays.
//
// This replaces the three ad-hoc checks the sketch used to do on UDP, MQTT and
// WebSocket input. It is portable C++11 with no Arduino dependency, so the
// exact code that authorizes a command on the device is also what
// tests/test_auth.cpp runs on a PC.
//
// Wire format (one line, every network channel, since v1.5.2):
//
//   AUTH2 <nonce> <hmac> <command...>
//
//   nonce : decimal, 1-10 digits, no leading zero ("0" itself is allowed).
//           Strictly greater than the last accepted nonce since boot.
//   hmac  : 64 hex chars = HMAC-SHA256(key = the 32 ASCII characters of the
//           pairing token, message = nonce ASCII || 0x20 || command ASCII),
//           where `command` is everything after the second space, with no
//           trailing newline. The 32 raw bytes are compared with
//           ego::constantTimeEqual, so nothing about the MAC leaks through
//           timing.
//
//   The token itself never crosses the network in v1.5.2. A captured packet
//   is useless: it carries a MAC, not the key, and its nonce is spent.
//
//   AUTH <token 32 hex> <nonce decimal> <command...>   (legacy, v1.5.1)
//
//   Still parsed for USB serial only, where the channel is physical access.
//   `authorizeLine(..., allowLegacy = false)` refuses it everywhere else.
//
// Failures lock the channel: 2 s, 4 s, 8 s ... capped at maxLockMs. In the
// firmware that lockout is per source address (SourceLimiter below), so a
// stranger on the LAN cannot lock the owner out of their own robot; LanAuth's
// own global lockout is disabled there. The token is compared with
// ego::constantTimeEqual, so the comparison time does not depend on where the
// first wrong character is.
//
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#ifndef EGO_AUTH_H
#define EGO_AUTH_H

#include <stddef.h>
#include <stdint.h>

namespace ego {
namespace auth {

constexpr size_t kTokenLength = 32;                 // 32 hex chars = 128 bits
constexpr size_t kTokenCapacity = kTokenLength + 1; // + NUL
constexpr size_t kMaxLine = 192;                    // same ceiling as the parser
constexpr size_t kMaxNonceDigits = 10;
constexpr size_t kMacLength = 32;                   // HMAC-SHA256 output
constexpr size_t kMacHexLength = kMacLength * 2;    // 64 hex chars on the wire

enum class Result : uint8_t {
  OK,
  NOT_PAIRED,    // no token on the device yet: only pairing commands may run
  MISSING_TOKEN, // line does not start with "AUTH "
  MALFORMED,     // token, nonce or MAC field is the wrong shape
  BAD_TOKEN,     // constant-time compare failed
  BAD_MAC,       // AUTH2 MAC did not verify
  REPLAY,        // nonce not greater than the last accepted one
  LOCKED         // too many failures, still inside the lockout window
};

const char* resultName(Result result);

struct Policy {
  uint32_t lockAfterFailures;
  uint32_t initialLockMs;
  uint32_t maxLockMs;
  Policy() : lockAfterFailures(5), initialLockMs(2000), maxLockMs(30000) {}
};

class LanAuth {
 public:
  LanAuth();

  // True when the token is exactly 32 hex characters; otherwise false and the
  // stored token is left untouched.
  bool setToken(const char* hexToken);
  void clearToken();
  bool paired() const { return token_[0] != '\0'; }
  const char* token() const { return token_; }

  // Parses and authorizes one line. On OK, `commandOut` points inside `line` at
  // the command (never a copy, never past the NUL). `allowLegacy` permits the
  // v1.5.1 "AUTH <token> <nonce> <command>" form, which carries the token in
  // clear; pass false on every network channel.
  Result authorizeLine(const char* line, uint32_t nowMs, const char** commandOut,
                       bool allowLegacy = false);

  // Same decision with the fields already split, used by tests and by any
  // channel that decodes its own framing.
  Result authorize(const char* token, const char* nonce, uint32_t nowMs);

  // AUTH2 fields already split: the MAC over nonce||' '||command is checked
  // and the nonce must be fresh.
  Result authorizeHmac(const char* nonce, const char* macHex, const char* command,
                       uint32_t nowMs);

  // The MAC the device expects for (nonce, command) under the stored token.
  // Returns false when the device has no token. Used by the host bridge, the
  // Android app and the tests, so all three derive the same bytes.
  bool expectedMac(const char* nonce, const char* command, uint8_t out[kMacLength]) const;

  bool locked(uint32_t nowMs) const;
  uint32_t failures() const { return failures_; }
  uint32_t lastNonce() const { return lastNonce_; }
  bool haveNonce() const { return haveNonce_; }

  // The last accepted nonce is worth keeping across a reboot: without a floor,
  // a frame captured before the restart is replayable after it. The sketch
  // saves nonceFloor() to NVS (throttled) and calls setNonceFloor() at boot.
  void setNonceFloor(uint32_t nonce);
  uint32_t nonceFloor() const { return lastNonce_; }

  // Clears the lockout and the failure count. Deliberately keeps the nonce
  // floor: a reconnect must not reopen the replay window.
  void reset();

  const Policy& policy() const { return policy_; }
  void setPolicy(const Policy& policy) { policy_ = policy; }

 private:
  void recordFailure(uint32_t nowMs);

  char token_[kTokenCapacity];
  Policy policy_;
  uint32_t lastNonce_;
  bool haveNonce_;
  uint32_t failures_;
  uint32_t lockUntil_;
};

// True when `text` is exactly kTokenLength hexadecimal characters.
bool isTokenHex(const char* text);

// How often the sketch writes the replay floor to NVS. Bounds the window in
// which a frame captured just before a power cut is still replayable after it:
// at most kNonceSaveStride accepted commands, or kNonceSaveIntervalMs.
constexpr uint32_t kNonceSaveStride = 64;
constexpr uint32_t kNonceSaveIntervalMs = 30000;

// True when the floor must be written now: it moved at least kNonceSaveStride
// past the last saved value, or kNonceSaveIntervalMs elapsed since that write.
// Portable so tests/attack_hardening.cpp measures the same rule the sketch
// applies (H4b).
bool nonceSaveDue(uint32_t floor, uint32_t lastSaved, uint32_t nowMs, uint32_t lastSaveAtMs);

// Decodes `count` bytes from `2 * count` hex characters. Returns false on a
// short string or a non-hex character. Case-insensitive.
bool decodeHex(const char* hex, uint8_t* out, size_t count);

// Per-source lockout. LanAuth's own lockout is one global counter: five wrong
// lines from one stranger would lock every other host out of the robot. This
// table keeps the backoff per source address instead, with a fixed footprint
// (no allocation) and least-recently-seen eviction.
class SourceLimiter {
 public:
  static constexpr size_t kSlots = 8;

  SourceLimiter();

  // False while this source is inside its lockout window.
  bool allow(uint32_t source, uint32_t nowMs);
  // Counts one failed line from `source` and extends that source's lockout.
  void recordFailure(uint32_t source, uint32_t nowMs);
  // Clears that source's failures and lockout.
  void recordSuccess(uint32_t source);
  void clear();

  uint32_t failures(uint32_t source) const;
  size_t lockedSources(uint32_t nowMs) const;

  const Policy& policy() const { return policy_; }
  void setPolicy(const Policy& policy) { policy_ = policy; }

 private:
  struct Entry {
    uint32_t source;
    uint32_t failures;
    uint32_t lockUntil;
    uint32_t lastSeen;
    bool used;
  };

  Entry* find(uint32_t source);
  Entry* findOrCreate(uint32_t source, uint32_t nowMs);

  Entry entries_[kSlots];
  Policy policy_;
};

}  // namespace auth
}  // namespace ego

#endif  // EGO_AUTH_H
