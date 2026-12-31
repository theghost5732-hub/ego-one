// ego_pairing.h — pairing that needs a human at the device.
//
// The old sketch let the first AUDIOHOST message on the LAN claim the robot,
// with a token chosen by whoever sent it. That is trust-on-first-use with no
// user in the loop, and it was the second finding in the security review.
//
// This module makes pairing a two-step exchange:
//
//   1. someone asks the device to pair (button, serial, or any LAN host);
//   2. the device shows a six-digit code on its own display for 60 seconds;
//   3. the person holding the device types the code back;
//   4. only then does the device generate a 128-bit token, from its own
//      hardware RNG, and store it. The token never comes from the network.
//
// Wrong codes are limited to three per window. A new request replaces the old
// one, so a stranger cannot keep a window open.
//
// Portable C++11, no Arduino dependency: tests/test_auth.cpp runs this file.
//
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#ifndef EGO_PAIRING_H
#define EGO_PAIRING_H

#include <stddef.h>
#include <stdint.h>

namespace ego {
namespace pairing {

constexpr uint32_t kWindowMs = 60000;   // how long the code is valid
constexpr uint8_t kMaxAttempts = 3;     // wrong codes per window
constexpr size_t kCodeLength = 6;
constexpr size_t kTokenLength = 32;     // 32 hex chars = 128 bits
constexpr size_t kTokenCapacity = kTokenLength + 1;

// The device passes esp_random(); the tests pass a deterministic generator.
typedef uint32_t (*RandomFn)();

enum class State : uint8_t { UNPAIRED, AWAITING_CONFIRM, PAIRED };

enum class Result : uint8_t {
  OK,
  ALREADY_PAIRED,
  NOT_WAITING,
  EXPIRED,
  WRONG_CODE,
  TOO_MANY_ATTEMPTS,
  BAD_INPUT
};

const char* stateName(State state);
const char* resultName(Result result);

class Manager {
 public:
  Manager();

  // Loads a token from NVS at boot. False when the token is not 32 hex chars.
  bool restore(const char* token);
  bool paired() const { return state_ == State::PAIRED; }
  const char* token() const { return token_; }

  // Opens a pairing window and picks a six-digit code. Returns false when a
  // device is already paired (rotate the token first, on purpose).
  bool begin(uint32_t nowMs, RandomFn rng);

  // Checks the code and, on success, generates the token with `rng`.
  // `tokenOut` receives the 32 hex characters plus a NUL.
  Result confirm(const char* code, uint32_t nowMs, RandomFn rng, char* tokenOut,
                 size_t capacity);

  State state() const { return state_; }
  const char* code() const { return code_; }
  uint32_t secondsLeft(uint32_t nowMs) const;
  void cancel();
  void forget();

 private:
  State state_;
  char code_[kCodeLength + 1];
  char token_[kTokenCapacity];
  uint32_t expiresAt_;
  uint8_t attempts_;
};

}  // namespace pairing
}  // namespace ego

#endif  // EGO_PAIRING_H
