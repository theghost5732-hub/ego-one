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
    case State::VERSION_TOO_OLD: return "version_too_old";
    case State::DEVICE_MISMATCH: return "device_mismatch";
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
       haveDevice = false, haveSignature = false;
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
      if (strcmp(line, kMagic) != 0) {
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
    if (startsWith(line, "device=")) {
      if (haveDevice) {
        if (error) snprintf(error, errorCapacity, "duplicate device");
        return false;
      }
      const char* value = line + 7;
      const size_t valueLength = strlen(value);
      if (valueLength == 0 || valueLength >= kDeviceIdLength) {
        if (error) snprintf(error, errorCapacity, "bad device");
        return false;
      }
      for (size_t i = 0; i < valueLength; ++i) {
        const char c = value[i];
        const bool allowed = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                             (c >= 'A' && c <= 'Z') || c == '-' || c == '_' || c == '*';
        if (!allowed) {
          if (error) snprintf(error, errorCapacity, "bad device");
          return false;
        }
      }
      memcpy(out.device, value, valueLength + 1);
      haveDevice = true;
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

  if (!haveMagic || !haveVersion || !haveSize || !haveHash || !haveDevice || !haveSignature) {
    if (error) snprintf(error, errorCapacity, "missing field");
    return false;
  }
  out.valid = true;
  return true;
}

int compareVersions(const char* left, const char* right) {
  for (int part = 0; part < 3; ++part) {
    uint32_t a = 0, b = 0;
    while (left != nullptr && *left >= '0' && *left <= '9') a = a * 10u + (uint32_t)(*left++ - '0');
    while (right != nullptr && *right >= '0' && *right <= '9') b = b * 10u + (uint32_t)(*right++ - '0');
    if (a != b) return a < b ? -1 : 1;
    if (left != nullptr && *left == '.') ++left;
    if (right != nullptr && *right == '.') ++right;
  }
  return 0;
}

bool versionBelow(const char* candidate, const char* running) {
  return compareVersions(candidate, running) < 0;
}

Job::Job() : received_(0), state_(State::IDLE) {
  memset(&manifest_, 0, sizeof(manifest_));
  memset(digest_, 0, sizeof(digest_));
  memset(bound_, 0, sizeof(bound_));
  runningVersion_[0] = '\0';
  deviceId_[0] = '\0';
}

void Job::begin(const Manifest& manifest, const char* runningVersion, const char* deviceId) {
  manifest_ = manifest;
  hash_.begin();
  memset(digest_, 0, sizeof(digest_));
  memset(bound_, 0, sizeof(bound_));
  snprintf(runningVersion_, sizeof(runningVersion_), "%s", runningVersion ? runningVersion : "0.0.0");
  snprintf(deviceId_, sizeof(deviceId_), "%s", deviceId ? deviceId : "");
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
  // Anti-rollback: a correctly signed older image is still refused.
  if (versionBelow(manifest_.version, runningVersion_)) {
    state_ = State::VERSION_TOO_OLD;
    return state_;
  }
  // The manifest names the device it is for, so one robot's update cannot be
  // installed on another.
  if (strcmp(manifest_.device, "*") != 0 && strcmp(manifest_.device, deviceId_) != 0) {
    state_ = State::DEVICE_MISMATCH;
    return state_;
  }
  // The signature covers the image hash, the version and the device id.
  Sha256 bound;
  bound.begin();
  bound.update(digest_, sizeof(digest_));
  bound.update(manifest_.version, strlen(manifest_.version));
  bound.update(manifest_.device, strlen(manifest_.device));
  bound.finish(bound_);
  if (verify == nullptr || !verify(bound_, manifest_.signature, kSignatureBytes, context)) {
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
