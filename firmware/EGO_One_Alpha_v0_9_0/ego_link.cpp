// ego_link.cpp — see ego_link.h.
//
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#include "ego_link.h"

#include <string.h>

namespace ego {
namespace link {

Framer::Framer() { reset(); }

void Framer::reset() {
  memset(buffer_, 0, sizeof(buffer_));
  length_ = 0;
  overflow_ = false;
  dropped_ = 0;
}

size_t Framer::feed(const uint8_t* data, size_t length, LineSink sink, void* context) {
  if (data == nullptr || length == 0) return 0;
  size_t delivered = 0;
  for (size_t i = 0; i < length; ++i) {
    const char byte = (char)data[i];
    if (byte == '\n') {
      if (overflow_) {
        // The line was too long: it is gone, and the next line starts clean.
        overflow_ = false;
        length_ = 0;
        continue;
      }
      if (length_ > 0 && buffer_[length_ - 1] == '\r') --length_;
      buffer_[length_] = '\0';
      if (length_ > 0) {
        ++delivered;
        if (sink != nullptr) sink(buffer_, context);
      }
      length_ = 0;
      continue;
    }
    if (overflow_) continue;
    if (byte == '\0') {
      // A NUL inside a line is not a command character. Dropping the whole line
      // stops anyone from smuggling a truncated command past the parser.
      overflow_ = true;
      ++dropped_;
      length_ = 0;
      continue;
    }
    if (length_ >= kMaxLine) {
      // Anything else on this line is discarded; the counter says it happened.
      overflow_ = true;
      ++dropped_;
      length_ = 0;
      continue;
    }
    buffer_[length_++] = byte;
  }
  return delivered;
}

Backoff::Backoff() { configure(2000, 60000); }

void Backoff::configure(uint32_t initialMs, uint32_t maxMs) {
  initialMs_ = initialMs == 0 ? 1 : initialMs;
  maxMs_ = maxMs < initialMs_ ? initialMs_ : maxMs;
  reset();
}

void Backoff::reset() {
  delayMs_ = 0;
  failures_ = 0;
  readyAtMs_ = 0;
}

void Backoff::recordFailure(uint32_t nowMs) {
  ++failures_;
  if (delayMs_ == 0) {
    delayMs_ = initialMs_;
  } else if (delayMs_ < maxMs_) {
    delayMs_ = (delayMs_ > maxMs_ / 2) ? maxMs_ : delayMs_ * 2;
  }
  readyAtMs_ = nowMs + delayMs_;
}

void Backoff::recordSuccess() {
  delayMs_ = 0;
  failures_ = 0;
  readyAtMs_ = 0;
}

bool Backoff::ready(uint32_t nowMs) const {
  return (int32_t)(nowMs - readyAtMs_) >= 0;
}

bool configValid(bool tls, const char* host, uint16_t port) {
  if (!tls) return false;
  if (port == 0) return false;
  if (host == nullptr) return false;
  const size_t length = strlen(host);
  if (length < 7 || length > 64) return false;
  if (strncmp(host, "0.0.0.0", 7) == 0) return false;
  if (strncmp(host, "example", 7) == 0) return false;
  return true;
}

}  // namespace link
}  // namespace ego
