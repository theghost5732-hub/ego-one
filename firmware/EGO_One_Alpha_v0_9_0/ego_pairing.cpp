// ego_pairing.cpp — see ego_pairing.h.
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#include "ego_pairing.h"

#include <string.h>

#include "ego_auth.h"

namespace ego {
namespace pairing {
namespace {

char hexDigit(uint8_t value) {
  return (char)(value < 10 ? ('0' + value) : ('a' + (value - 10)));
}

}  // namespace

const char* stateName(State state) {
  switch (state) {
    case State::UNPAIRED: return "unpaired";
    case State::AWAITING_CONFIRM: return "awaiting_confirm";
    case State::PAIRED: return "paired";
  }
  return "unknown";
}

const char* resultName(Result result) {
  switch (result) {
    case Result::OK: return "ok";
    case Result::ALREADY_PAIRED: return "already_paired";
    case Result::NOT_WAITING: return "not_waiting";
    case Result::EXPIRED: return "expired";
    case Result::WRONG_CODE: return "wrong_code";
    case Result::TOO_MANY_ATTEMPTS: return "too_many_attempts";
    case Result::BAD_INPUT: return "bad_input";
  }
  return "unknown";
}

Manager::Manager()
    : state_(State::UNPAIRED), expiresAt_(0), lastWindowAt_(0), windowsOpened_(0), attempts_(0) {
  code_[0] = '\0';
  token_[0] = '\0';
}

bool Manager::restore(const char* token) {
  if (!auth::isTokenHex(token)) return false;
  memcpy(token_, token, kTokenLength);
  token_[kTokenLength] = '\0';
  state_ = State::PAIRED;
  code_[0] = '\0';
  return true;
}

uint32_t Manager::cooldownMs(uint32_t nowMs) const {
  if (windowsOpened_ >= kMaxWindowsPerHour) return 0xffffffffu;   // until reboot
  if (windowsOpened_ == 0) return 0;
  const int32_t since = (int32_t)(nowMs - lastWindowAt_);
  if (since >= (int32_t)kMinWindowGapMs) return 0;
  return (uint32_t)(kMinWindowGapMs - (uint32_t)since);
}

bool Manager::begin(uint32_t nowMs, RandomFn rng) {
  if (state_ == State::PAIRED) return false;
  if (windowsOpened_ >= kMaxWindowsPerHour) return false;
  if (windowsOpened_ > 0 && (int32_t)(nowMs - lastWindowAt_) < (int32_t)kMinWindowGapMs) {
    return false;
  }
  const uint32_t value = rng ? rng() : 0u;
  // 100000..999999: always six digits, no leading zero to lose on a display.
  const uint32_t code = 100000u + (value % 900000u);
  code_[0] = (char)('0' + (code / 100000u) % 10u);
  code_[1] = (char)('0' + (code / 10000u) % 10u);
  code_[2] = (char)('0' + (code / 1000u) % 10u);
  code_[3] = (char)('0' + (code / 100u) % 10u);
  code_[4] = (char)('0' + (code / 10u) % 10u);
  code_[5] = (char)('0' + code % 10u);
  code_[6] = '\0';
  expiresAt_ = nowMs + kWindowMs;
  lastWindowAt_ = nowMs;
  ++windowsOpened_;
  attempts_ = 0;
  state_ = State::AWAITING_CONFIRM;
  return true;
}

Result Manager::confirm(const char* code, uint32_t nowMs, RandomFn rng, char* tokenOut,
                        size_t capacity) {
  if (tokenOut == nullptr || capacity < kTokenCapacity) return Result::BAD_INPUT;
  if (state_ == State::PAIRED) return Result::ALREADY_PAIRED;
  if (state_ != State::AWAITING_CONFIRM) return Result::NOT_WAITING;
  if ((int32_t)(nowMs - expiresAt_) >= 0) {
    state_ = State::UNPAIRED;
    code_[0] = '\0';
    return Result::EXPIRED;
  }
  if (code == nullptr || strlen(code) != kCodeLength) {
    return Result::BAD_INPUT;
  }
  if (strncmp(code, code_, kCodeLength) != 0) {
    ++attempts_;
    if (attempts_ >= kMaxAttempts) {
      state_ = State::UNPAIRED;
      code_[0] = '\0';
      return Result::TOO_MANY_ATTEMPTS;
    }
    return Result::WRONG_CODE;
  }

  // Four 32-bit draws from the device RNG: 128 bits, rendered as 32 hex chars.
  for (size_t word = 0; word < 4; ++word) {
    uint32_t value = rng ? rng() : 0u;
    for (size_t byte = 0; byte < 4; ++byte) {
      const uint8_t chunk = (uint8_t)((value >> (24 - byte * 8)) & 0xff);
      token_[word * 8 + byte * 2] = hexDigit((uint8_t)(chunk >> 4));
      token_[word * 8 + byte * 2 + 1] = hexDigit((uint8_t)(chunk & 0x0f));
    }
  }
  token_[kTokenLength] = '\0';
  code_[0] = '\0';
  state_ = State::PAIRED;
  memcpy(tokenOut, token_, kTokenCapacity);
  return Result::OK;
}

uint32_t Manager::secondsLeft(uint32_t nowMs) const {
  if (state_ != State::AWAITING_CONFIRM) return 0;
  const int32_t remaining = (int32_t)(expiresAt_ - nowMs);
  return remaining <= 0 ? 0 : (uint32_t)(remaining / 1000);
}

void Manager::cancel() {
  if (state_ == State::AWAITING_CONFIRM) {
    state_ = State::UNPAIRED;
    code_[0] = '\0';
    attempts_ = 0;
  }
}

void Manager::forget() {
  state_ = State::UNPAIRED;
  code_[0] = '\0';
  token_[0] = '\0';
  attempts_ = 0;
  windowsOpened_ = 0;
  lastWindowAt_ = 0;
}

}  // namespace pairing
}  // namespace ego
