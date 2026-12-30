// ego_core.h — portable core logic for EGO One (no Arduino dependencies).
//
// Everything in this module is plain C++11 so the exact code that runs on the
// ESP32 can also be compiled and tested on a PC (tests/test_core.cpp).
// That is how the parser, the crypto helpers, the router state machine, the
// timer store and the gesture classifier are verified without hardware.
//
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#ifndef EGO_CORE_H
#define EGO_CORE_H

#include <stddef.h>
#include <stdint.h>

namespace ego {

// ------------------------------------------------------------------ limits
constexpr size_t kMaxCommandLen = 192;  // longest accepted command line
constexpr size_t kMaxArgs = 8;          // arguments after the command name
constexpr size_t kMaxArgLen = 72;       // longest accepted single argument
constexpr size_t kMaxTextLen = 96;      // longest free-text payload kept
constexpr size_t kMaxContextEntries = 4;

// -------------------------------------------------------------- parsing
struct Command {
  char name[24];
  char* args[kMaxArgs];
  size_t argCount;
};

// Splits a mutable, NUL-terminated line in place. Collapses runs of spaces,
// rejects lines that are empty or longer than kMaxCommandLen, and refuses
// more than kMaxArgs arguments (returns false instead of truncating silently).
bool parseCommand(char* line, size_t length, Command& out);

// Strict decimal parsing: optional leading '-', digits only, no whitespace,
// no overflow, value must fall inside [minValue, maxValue].
bool parseInt(const char* text, long minValue, long maxValue, long& out);
bool parseUInt(const char* text, unsigned long maxValue, unsigned long& out);

// Strict "aa:bb:cc:dd:ee:ff" or "aabbccddeeff" parsing.
bool parseMac(const char* text, uint8_t out[6]);

// Strict lowercase/uppercase hex of exactly outLen bytes (2*outLen chars).
bool parseHex(const char* text, uint8_t* out, size_t outLen);

// True when every byte of the string is a visible ASCII character.
bool isPrintableAscii(const char* text, size_t maxLen);

// ---------------------------------------------------------------- JSON out
// Small, bounded JSON writer used for status replies. It never writes past
// the buffer: on overflow it keeps the buffer NUL-terminated and sets ok()
// to false, so a caller can answer with a fixed "too big" error instead of
// emitting truncated JSON that the host would misparse.
class JsonWriter {
 public:
  JsonWriter(char* buffer, size_t capacity);
  void reset();
  void beginObject();
  void endObject();
  void beginArray();
  void endArray();
  void key(const char* name);
  void string(const char* value);
  void number(long value);
  void boolean(bool value);
  void raw(const char* value);
  bool ok() const { return !overflow_; }
  size_t length() const { return length_; }
  const char* c_str() const { return buffer_; }

 private:
  void putChar(char c);
  void putText(const char* text);
  void putEscaped(const char* text);
  void maybeComma();
  void openContainer(char c);

  char* buffer_;
  size_t capacity_;
  size_t length_;
  bool overflow_;
  uint8_t depth_;
  bool needComma_[8];
};

// --------------------------------------------------------------- hashing
// SHA-256 (FIPS 180-4) and HMAC-SHA256 (RFC 2104). Implemented here so the
// same code path is unit-tested against published vectors on a PC and used
// for protocol authentication on the device.
class Sha256 {
 public:
  Sha256();
  void begin();
  void update(const void* data, size_t length);
  void finish(uint8_t out[32]);

 private:
  void transform(const uint8_t block[64]);
  uint32_t state_[8];
  uint64_t bitLength_;
  uint8_t buffer_[64];
  size_t bufferLength_;
};

void sha256(const void* data, size_t length, uint8_t out[32]);
void hmacSha256(const uint8_t* key, size_t keyLength, const void* data,
                size_t dataLength, uint8_t out[32]);

// Comparison whose running time does not depend on where the first difference
// is, so a token check does not leak a prefix match.
bool constantTimeEqual(const void* a, const void* b, size_t length);

void toHex(const uint8_t* input, size_t length, char* out);  // length*2+1
size_t base64Encode(const uint8_t* input, size_t length, char* out,
                    size_t capacity);

// ---------------------------------------------------------------- buffers
// Fixed-capacity byte ring. Used for per-provider context memory so the
// firmware never allocates on the heap for conversation state.
class TextRing {
 public:
  TextRing();
  void clear();
  bool push(const char* role, const char* text);
  size_t count() const { return count_; }
  const char* roleAt(size_t index) const;
  const char* textAt(size_t index) const;
  // Writes "role: text\n" lines oldest-first; returns bytes written.
  size_t render(char* out, size_t capacity) const;

 private:
  char roles_[kMaxContextEntries][12];
  char texts_[kMaxContextEntries][kMaxTextLen];
  size_t next_;
  size_t count_;
};

// ---------------------------------------------------------------- router
// Provider-agnostic AI router state machine. The firmware never talks to a
// vendor directly: it asks the host bridge, which owns the provider list.
// New providers are added on the host, so the firmware does not change.
enum class RouterStatus : uint8_t { IDLE, BUSY, ERROR, OFFLINE };

struct ProviderInfo {
  char id[20];
  char label[24];
  char model[28];
  bool requiresKey;
  bool available;
};

class RouterState {
 public:
  RouterState();
  void reset();
  bool addProvider(const char* id, const char* label, const char* model,
                   bool requiresKey, bool available);
  size_t providerCount() const { return providerCount_; }
  const ProviderInfo* providerAt(size_t index) const;
  int indexOf(const char* id) const;
  bool select(const char* idOrNull, const char* modelOrNull);
  int currentIndex() const { return currentIndex_; }
  const ProviderInfo* current() const;

  RouterStatus status() const { return status_; }
  bool beginRequest(uint32_t now, uint32_t timeoutMs);
  bool appendDelta(const char* text);
  void complete();
  void fail(const char* reason);
  bool timedOut(uint32_t now) const;
  uint32_t elapsedMs(uint32_t now) const;
  bool failover();  // move to the next available provider, returns success

  const char* reply() const { return reply_; }
  const char* lastError() const { return lastError_; }
  uint32_t requests() const { return requests_; }
  uint32_t failures() const { return failures_; }
  uint32_t fallbacks() const { return fallbacks_; }
  TextRing& context(int providerIndex);
  const TextRing& context(int providerIndex) const;

 private:
  ProviderInfo providers_[6];
  size_t providerCount_;
  int currentIndex_;
  RouterStatus status_;
  uint32_t startedAt_;
  uint32_t timeoutMs_;
  char reply_[384];
  size_t replyLength_;
  char lastError_[48];
  uint32_t requests_;
  uint32_t failures_;
  uint32_t fallbacks_;
  TextRing contexts_[6];
};

// ---------------------------------------------------------------- timers
enum class TimerKind : uint8_t { COUNTDOWN, REMINDER };

struct TimerSlot {
  bool active;
  TimerKind kind;
  uint32_t dueAt;
  uint32_t durationMs;
  char label[24];
};

class TimerStore {
 public:
  TimerStore();
  bool add(TimerKind kind, uint32_t now, uint32_t durationMs, const char* label);
  bool cancel(size_t index);
  void cancelAll();
  size_t count() const { return count_; }
  const TimerSlot* at(size_t index) const;  // compaction order, oldest first
  // Removes and returns the first timer whose deadline passed.
  bool popDue(uint32_t now, TimerSlot& out);
  int32_t remainingMs(size_t index, uint32_t now) const;

 private:
  TimerSlot slots_[4];
  size_t count_;
};

// ----------------------------------------------------------------- mood
// Base mood decays back to neutral; transient impulses ride on top. Keeps the
// face expressive without a per-frame random walk.
class MoodEngine {
 public:
  MoodEngine();
  void setBase(int value);
  void impulse(int delta, uint32_t now, uint32_t holdMs);
  int8_t base() const { return base_; }
  int8_t transient(uint32_t now) const;
  int8_t value(uint32_t now) const;
  void tick(uint32_t now);

 private:
  int8_t base_;
  int8_t impulse_;
  uint32_t impulseUntil_;
  uint32_t lastTick_;
};

// --------------------------------------------------------------- gestures
enum class Gesture : uint8_t { NONE, TAP, DOUBLE_TAP, TRIPLE_TAP, LONG_PRESS };

class GestureDetector {
 public:
  GestureDetector();
  void configure(uint32_t debounceMs, uint32_t doubleMs, uint32_t longMs);
  // Feed the debounced state of the pad once per loop; returns a gesture on
  // the single loop pass where it is recognised.
  Gesture update(bool pressed, uint32_t now);
  void reset();

 private:
  uint32_t debounceMs_;
  uint32_t doubleMs_;
  uint32_t longMs_;
  bool last_;
  uint32_t changedAt_;
  uint32_t pressedAt_;
  uint32_t lastReleaseAt_;
  uint8_t tapCount_;
  bool longSent_;
};

// ------------------------------------------------------------ auth helpers
// Challenge-response values are 32-byte HMACs rendered as 64 hex chars.
constexpr size_t kAuthHexLen = 64;

// A session is valid while nonce matches and the window has not expired.
struct SessionState {
  bool authenticated;
  uint32_t authenticatedAt;
  uint32_t lastSeenAt;
  uint32_t failures;
  uint32_t lockUntil;
};

bool sessionAllowed(const SessionState& session, uint32_t now);
void sessionFail(SessionState& session, uint32_t now, uint32_t lockMs);
void sessionSuccess(SessionState& session, uint32_t now);
void sessionTouch(SessionState& session, uint32_t now);

// Anti-replay: rejects a nonce that equals the last accepted one.
bool nonceAcceptable(const char* nonce, const char* lastNonce);

}  // namespace ego

#endif  // EGO_CORE_H
