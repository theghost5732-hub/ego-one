// ego_ota.cpp — see ego_ota.h.
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#include "ego_ota.h"

#include <stdio.h>
#include <string.h>

namespace ego {
namespace ota {
namespace {

bool startsWith(const char* text, const char* prefix) {
  const size_t length = strlen(prefix);
  return strncmp(text, prefix, length) == 0;
}

bool parseU32(const char* text, uint32_t& out) {
  if (text == nullptr || *text == '\0') return false;
  uint32_t value = 0;
  for (size_t i = 0; text[i] != '\0'; ++i) {
    if (text[i] < '0' || text[i] > '9') return false;
    if (value > (0xffffffffu - 9u) / 10u) return false;  // overflow guard
    value = value * 10u + (uint32_t)(text[i] - '0');
  }
  out = value;
  return true;
}

// Copies one manifest line (no newline) into `out`, trimming a trailing CR.
size_t copyLine(const char* line, size_t length, char* out, size_t capacity) {
  while (length > 0 && (line[length - 1] == '\r' || line[length - 1] == ' ')) --length;
  if (length + 1 > capacity) return 0;
  memcpy(out, line, length);
  out[length] = '\0';
  return length;
}

}  // namespace

const char* stateName(State state) {
  switch (state) {
    case State::IDLE: return "idle";
    case State::RECEIVING: return "receiving";
    case State::SIZE_MISMATCH: return "size_mismatch";
    case State::HASH_MISMATCH: return "hash_mismatch";
    case State::SIGNATURE_INVALID: return "signature_invalid";
    case State::READY: return "ready";
  }
  return "unknown";
}

bool parseManifest(const char* text, size_t length, Manifest& out, char* error,
                   size_t errorCapacity) {
  memset(&out, 0, sizeof(out));
  if (error != nullptr && errorCapacity > 0) error[0] = '\0';
  if (text == nullptr || length == 0) {
    if (error) snprintf(error, errorCapacity, "empty manifest");
    return false;
  }
  if (length > kMaxManifestBytes) {
    if (error) snprintf(error, errorCapacity, "manifest too large");
    return false;
  }

  bool haveMagic = false, haveVersion = false, haveSize = false, haveHash = false,
       haveSignature = false;
  size_t position = 0;
  char line[600];
  while (position < length) {
    size_t end = position;
    while (end < length && text[end] != '\n') ++end;
    const size_t lineLength = end - position;
    if (lineLength == 0) {
      position = end + 1;
      continue;
    }
    if (copyLine(text + position, lineLength, line, sizeof(line)) == 0) {
      if (error) snprintf(error, errorCapacity, "manifest line too long");
      return false;
    }
    position = end + 1;

    if (!haveMagic) {
      if (strcmp(line, "EGO-OTA 1") != 0) {
        if (error) snprintf(error, errorCapacity, "bad magic");
        return false;
      }
      haveMagic = true;
      continue;
    }
    if (startsWith(line, "version=")) {
      if (haveVersion) {
        if (error) snprintf(error, errorCapacity, "duplicate version");
        return false;
      }
      const char* value = line + 8;
      const size_t valueLength = strlen(value);
      if (valueLength == 0 || valueLength >= kVersionLength) {
        if (error) snprintf(error, errorCapacity, "bad version");
        return false;
      }
      for (size_t i = 0; i < valueLength; ++i) {
        const char c = value[i];
        const bool allowed = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                             (c >= 'A' && c <= 'Z') || c == '.' || c == '-' || c == '+';
        if (!allowed) {
          if (error) snprintf(error, errorCapacity, "bad version");
          return false;
        }
      }
      memcpy(out.version, value, valueLength + 1);
      haveVersion = true;
      continue;
    }
    if (startsWith(line, "size=")) {
      if (haveSize || !parseU32(line + 5, out.size) || out.size == 0 ||
          out.size > kMaxImageBytes) {
        if (error) snprintf(error, errorCapacity, "bad size");
        return false;
      }
      haveSize = true;
      continue;
    }
    if (startsWith(line, "sha256=")) {
      if (haveHash || !parseHex(line + 7, out.sha256, sizeof(out.sha256))) {
        if (error) snprintf(error, errorCapacity, "bad sha256");
        return false;
      }
      haveHash = true;
      continue;
    }
    if (startsWith(line, "sig=")) {
      if (haveSignature || !parseHex(line + 4, out.signature, sizeof(out.signature))) {
        if (error) snprintf(error, errorCapacity, "bad signature");
        return false;
      }
      haveSignature = true;
      continue;
    }
    if (error) snprintf(error, errorCapacity, "unknown field");
    return false;
  }

  if (!haveMagic || !haveVersion || !haveSize || !haveHash || !haveSignature) {
    if (error) snprintf(error, errorCapacity, "missing field");
    return false;
  }
  out.valid = true;
  return true;
}

Job::Job() : received_(0), state_(State::IDLE) {
  memset(&manifest_, 0, sizeof(manifest_));
  memset(digest_, 0, sizeof(digest_));
}

void Job::begin(const Manifest& manifest) {
  manifest_ = manifest;
  hash_.begin();
  memset(digest_, 0, sizeof(digest_));
  received_ = 0;
  state_ = manifest.valid ? State::RECEIVING : State::IDLE;
}

bool Job::feed(const uint8_t* data, size_t length) {
  if (state_ != State::RECEIVING || data == nullptr || length == 0) return false;
  if (received_ > manifest_.size || length > manifest_.size - received_) {
    state_ = State::SIZE_MISMATCH;
    return false;
  }
  hash_.update(data, length);
  received_ += (uint32_t)length;
  return true;
}

State Job::finish(VerifyFn verify, void* context) {
  if (state_ != State::RECEIVING) return state_;
  if (received_ != manifest_.size) {
    state_ = State::SIZE_MISMATCH;
    return state_;
  }
  hash_.finish(digest_);
  if (!constantTimeEqual(digest_, manifest_.sha256, sizeof(digest_))) {
    state_ = State::HASH_MISMATCH;
    return state_;
  }
  if (verify == nullptr || !verify(digest_, manifest_.signature, kSignatureBytes, context)) {
    state_ = State::SIGNATURE_INVALID;
    return state_;
  }
  state_ = State::READY;
  return state_;
}

void rollbackBegin(RollbackGuard& guard, uint32_t now, uint32_t deadlineMs) {
  guard.pending = true;
  guard.confirmed = false;
  guard.bootAt = now;
  guard.deadlineMs = deadlineMs;
}

void rollbackConfirm(RollbackGuard& guard) {
  guard.pending = false;
  guard.confirmed = true;
}

bool rollbackDue(const RollbackGuard& guard, uint32_t now) {
  if (!guard.pending || guard.confirmed) return false;
  return (uint32_t)(now - guard.bootAt) >= guard.deadlineMs;
}

uint32_t rollbackRemainingMs(const RollbackGuard& guard, uint32_t now) {
  if (!guard.pending || guard.confirmed) return 0;
  const uint32_t elapsed = now - guard.bootAt;
  return elapsed >= guard.deadlineMs ? 0 : guard.deadlineMs - elapsed;
}

}  // namespace ota
}  // namespace ego
