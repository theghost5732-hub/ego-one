// ego_auth.h — one credential, one comparison, no replays, one floor per client.
//
// This replaces the three ad-hoc checks the sketch used to do on UDP, MQTT and
// WebSocket input. It is portable C++11 with no Arduino dependency, so the
// exact code that authorizes a command on the device is also what
// tests/test_auth.cpp runs on a PC.
//
// Wire format (one line, every network channel, since v1.5.2):
//
//   AUTH2 <client> <nonce> <hmac> <command...>
//
//   client : 1-8 lowercase hex characters, canonical (no leading zero, so "0"
//            is the only spelling of zero). It names the host that is sending:
//            the PC bridge uses "b1", the Android app "a1". Client 0 is the
//            legacy serial path.
//   nonce  : decimal, 1-10 digits, no leading zero ("0" itself is allowed).
//            Strictly greater than the last nonce accepted FROM THAT CLIENT.
//   hmac   : 64 hex chars = HMAC-SHA256(key = the 32 ASCII characters of the
//            pairing token,
//            message = client || ' ' || nonce || ' ' || epoch || ' ' || command),
//            where `command` is everything after the third space, with no
//            trailing newline. The 32 raw bytes are compared with
//            ego::constantTimeEqual, so nothing about the MAC leaks through
//            timing.
//
//   The client id is inside the MAC, which is what makes per-client floors
//   safe: a frame captured from the PC cannot be replayed as the phone, because
//   changing the client id breaks the MAC. Two hosts no longer share one
//   counter, so the phone's next command is not refused because the PC's
//   counter is ahead.
//
//   The token itself never crosses the network in v1.5.2. A captured packet is
//   useless: it carries a MAC, not the key, and its nonce is spent.
//
//   AUTH <token 32 hex> <nonce decimal> <command...>   (legacy, v1.5.1)
//
//   Still parsed for USB serial only, where the channel is physical access. It
//   uses client 0. `authorizeLine(..., allowLegacy = false)` refuses it
//   everywhere else.
//
// Failures lock the channel: 2 s, 4 s, 8 s ... capped at maxLockMs. In the
// firmware that lockout is per source address (SourceLimiter below), so a
// stranger on the LAN cannot lock the owner out of their own robot; LanAuth's
// own global lockout is disabled there. The MAC is compared with
// ego::constantTimeEqual, so the comparison time does not depend on where the
// first wrong byte is.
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
constexpr size_t kMaxClientDigits = 8;              // uint32 as hex
constexpr size_t kClientSlots = 4;                  // hosts the device tracks

enum class Result : uint8_t {
  OK,
  NOT_PAIRED,    // no token on the device yet: only pairing commands may run
  MISSING_TOKEN, // line does not start with "AUTH2 "
  MALFORMED,     // client, nonce or MAC field is the wrong shape
  BAD_TOKEN,     // constant-time compare failed
  BAD_MAC,       // AUTH2 MAC did not verify
  REPLAY,        // nonce not greater than the last accepted one from this client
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

  // AUTH2 fields already split: the MAC over client||' '||nonce||' '||command
  // is checked, then the nonce must be fresh for that client.
  Result authorizeHmac(const char* client, const char* nonce, const char* macHex,
                       const char* command, uint32_t nowMs);

  // The MAC the device expects for (client, nonce, command) under the stored
  // token. Returns false when the device has no token. Used by the host bridge,
  // the Android app and the tests, so all of them derive the same bytes.
  bool expectedMac(const char* client, const char* nonce, const char* command,
                   uint8_t out[kMacLength]) const;

  // v1.7.0 (EGO-SEC-008): the boot epoch is part of every MAC. It only ever
  // goes up, so a command captured before a reboot cannot verify after it, even
  // if the saved nonce floor were rolled back. The device sets it from its
  // two-slot record in setup(); the host learns it from PONG ("EPOCH=<n>").
  void setBootEpoch(uint32_t epoch) { bootEpoch_ = epoch; }
  uint32_t bootEpoch() const { return bootEpoch_; }

  bool locked(uint32_t nowMs) const;
  uint32_t failures() const { return failures_; }
  uint32_t lastNonce() const { return clientFloor(0); }
  bool haveNonce() const { return hasFloor(0); }

  // Replay floors, one per client. The sketch saves the whole table to NVS
  // (throttled) and restores it at boot.
  uint32_t clientFloor(uint32_t client) const;
  bool hasFloor(uint32_t client) const;
  void setClientFloor(uint32_t client, uint32_t nonce);
  // Compatibility: client 0, which is the legacy serial path.
  void setNonceFloor(uint32_t nonce) { setClientFloor(0, nonce); }
  uint32_t nonceFloor() const { return clientFloor(0); }
  // The highest floor of any client, for status output.
  uint32_t highestFloor() const;

  // "client:floor,client:floor" in hex:decimal. Returns the length written, or
  // 0 when the buffer is too small.
  size_t exportFloors(char* out, size_t capacity) const;
  // Parses the text exportFloors() produces. Malformed entries are skipped and
  // the rest are applied; returns how many were applied.
  size_t importFloors(const char* text);

  // Clears the lockout and the failure count. Deliberately keeps the floors: a
  // reconnect must not reopen the replay window.
  void reset();

  const Policy& policy() const { return policy_; }
  void setPolicy(const Policy& policy) { policy_ = policy; }

 private:
  void recordFailure(uint32_t nowMs);
  struct Floor {
    uint32_t client;
    uint32_t nonce;
    bool used;
  };
  Floor* findFloor(uint32_t client);
  const Floor* findFloor(uint32_t client) const;
  Floor* findOrCreateFloor(uint32_t client);

  char token_[kTokenCapacity];
  uint32_t bootEpoch_;
  Policy policy_;
  Floor floors_[kClientSlots];
  uint32_t failures_;
  uint32_t lockUntil_;
};

// True when `text` is exactly kTokenLength hexadecimal characters.
bool isTokenHex(const char* text);

// Decodes `count` bytes from `2 * count` hex characters. Returns false on a
// short string or a non-hex character. Case-insensitive.
bool decodeHex(const char* hex, uint8_t* out, size_t count);

// Encodes `count` bytes as lowercase hex plus a NUL (2*count+1 bytes).
void encodeHex(const uint8_t* input, size_t count, char* out);

// Parses 1..kMaxClientDigits hex characters into a uint32. Rejects a leading
// zero ("0" alone is fine), so each client has exactly one spelling.
bool parseClient(const char* text, uint32_t& out);

// How often the sketch writes the replay floors to NVS. Bounds the window in
// which a frame captured just before a power cut is still replayable after it:
// at most kNonceSaveStride accepted commands, or kNonceSaveIntervalMs.
constexpr uint32_t kNonceSaveStride = 64;
constexpr uint32_t kNonceSaveIntervalMs = 30000;

// True when the floors must be written now: kNonceSaveStride commands were
// accepted since the last save, or kNonceSaveIntervalMs elapsed with at least
// one command in that time. Portable so tests/attack_hardening.cpp measures the
// same rule the sketch applies (H4b).
bool nonceSaveDue(uint32_t commandsSinceSave, uint32_t nowMs, uint32_t lastSaveAtMs);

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
