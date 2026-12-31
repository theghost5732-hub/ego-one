// ego_auth.h — one credential, one comparison, no replays.
//
// This replaces the three ad-hoc checks the sketch used to do on UDP, MQTT and
// WebSocket input. It is portable C++11 with no Arduino dependency, so the
// exact code that authorizes a command on the device is also what
// tests/test_auth.cpp runs on a PC.
//
// Wire format (one line, every channel):
//
//   AUTH <token 32 hex> <nonce decimal> <command...>
//
//   token : 128 bits, generated on the device during pairing, stored in NVS.
//           Never taken from a network message.
//   nonce : strictly greater than the last accepted nonce since boot. A
//           captured frame can be replayed only by beating the counter, and
//           the counter never goes backwards.
//
// Failures lock the channel: 2 s, 4 s, 8 s ... capped at maxLockMs. The token
// is compared with ego::constantTimeEqual, so the comparison time does not
// depend on where the first wrong character is.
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

enum class Result : uint8_t {
  OK,
  NOT_PAIRED,    // no token on the device yet: only pairing commands may run
  MISSING_TOKEN, // line does not start with "AUTH "
  MALFORMED,     // token or nonce field is the wrong shape
  BAD_TOKEN,     // constant-time compare failed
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
  // the command that follows the nonce (never a copy, never past the NUL).
  Result authorizeLine(const char* line, uint32_t nowMs, const char** commandOut);

  // Same decision with the fields already split, used by tests and by any
  // channel that decodes its own framing.
  Result authorize(const char* token, const char* nonce, uint32_t nowMs);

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

}  // namespace auth
}  // namespace ego

#endif  // EGO_AUTH_H
