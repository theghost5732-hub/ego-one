// ego_serial.cpp — see ego_serial.h.
//
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#include "ego_serial.h"

#include <string.h>

#include "ego_auth.h"
#include "ego_core.h"

namespace ego {
namespace serial {
namespace {

// The commands that change the device's identity, credentials or network. They
// are the ones worth stealing a robot's serial port for.
// PAIR is deliberately NOT in this list: pairing is how a device gets a token,
// so requiring the token to pair would be a chicken and egg. PAIRFORGET, which
// destroys the token, does need the unlock.
const char* const kSensitive[] = {
    "WIFI",      "TOKEN",     "PAIRFORGET", "FACTORY",
    "AUDIOHOST", "OTA",       "LINK",       "MQTT",     "WS",
    "PROVISION", "MDNS",      "AUDIO",      "TTS",      "SECURITY",
    "ROUTER",    "SECURE",    "TEST",       "SELFTEST", "RENAME",
};

bool firstWordIs(const char* line, const char* word) {
  if (line == nullptr || word == nullptr) return false;
  const size_t length = strlen(word);
  if (strncmp(line, word, length) != 0) return false;
  return line[length] == '\0' || line[length] == ' ';
}

}  // namespace

Guard::Guard() {
  unlocked_ = false;
  unlockedAt_ = 0;
  failures_ = 0;
  lockoutActive_ = false;
  lockoutAt_ = 0;
  refused_ = 0;
  unlocks_ = 0;
}

void Guard::lock() {
  unlocked_ = false;
  unlockedAt_ = 0;
}

bool Guard::sensitive(const char* line) {
  if (line == nullptr) return false;
  for (const char* word : kSensitive) {
    if (firstWordIs(line, word)) return true;
  }
  return false;
}

bool Guard::unlocked(uint32_t nowMs) const {
  if (!unlocked_) return false;
  const int32_t elapsed = (int32_t)(nowMs - unlockedAt_);
  return elapsed >= 0 && elapsed < (int32_t)kWindowMs;
}

bool Guard::lockedOut(uint32_t nowMs) const {
  if (!lockoutActive_) return false;
  const int32_t elapsed = (int32_t)(nowMs - lockoutAt_);
  return elapsed >= 0 && elapsed < (int32_t)kLockoutMs;
}

uint32_t Guard::secondsLeft(uint32_t nowMs) const {
  if (!unlocked(nowMs)) return 0;
  const int32_t elapsed = (int32_t)(nowMs - unlockedAt_);
  return (uint32_t)((kWindowMs - (uint32_t)elapsed) / 1000UL);
}

Decision Guard::check(const char* line, const char* token, uint32_t nowMs) {
  if (line == nullptr || *line == '\0') return Decision::ALLOWED;

  if (firstWordIs(line, "SERIAL")) {
    const char* rest = line + 6;
    while (*rest == ' ') ++rest;
    if (firstWordIs(rest, "LOCK")) {
      lock();
      return Decision::HANDLED;
    }
    if (firstWordIs(rest, "STATUS")) {
      return Decision::HANDLED;
    }
    if (firstWordIs(rest, "AUTH")) {
      const char* supplied = rest + 4;
      while (*supplied == ' ') ++supplied;
      if (lockedOut(nowMs)) return Decision::LOCKED_OUT;
      // A token is 32 hex characters. Compare in constant time so the console
      // does not leak a prefix.
      if (token != nullptr && token[0] != '\0' && strlen(supplied) == 32 &&
          ego::constantTimeEqual(token, supplied, 32)) {
        unlocked_ = true;
        unlockedAt_ = nowMs;
        failures_ = 0;
        ++unlocks_;
        return Decision::HANDLED;
      }
      ++failures_;
      if (failures_ >= kMaxFailures) {
        lockoutActive_ = true;
        lockoutAt_ = nowMs;
        failures_ = 0;
        lock();
        return Decision::LOCKED_OUT;
      }
      return Decision::NEEDS_TOKEN;
    }
    return Decision::NEEDS_TOKEN;
  }

  if (!sensitive(line)) return Decision::ALLOWED;
  if (lockedOut(nowMs)) return Decision::LOCKED_OUT;
  if (unlocked(nowMs)) return Decision::ALLOWED;
  ++refused_;
  return Decision::NEEDS_TOKEN;
}

}  // namespace serial
}  // namespace ego
