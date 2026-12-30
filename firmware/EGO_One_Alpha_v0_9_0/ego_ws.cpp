// ego_ws.cpp — see ego_ws.h.
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#include "ego_ws.h"

#include <stdio.h>
#include <string.h>

#include "ego_core.h"

namespace ego {
namespace ws {
namespace {

const char* kGuid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

uint32_t rotl(uint32_t value, uint32_t bits) {
  return (value << bits) | (value >> (32 - bits));
}

}  // namespace

Sha1::Sha1() { begin(); }

void Sha1::begin() {
  state_[0] = 0x67452301u;
  state_[1] = 0xEFCDAB89u;
  state_[2] = 0x98BADCFEu;
  state_[3] = 0x10325476u;
  state_[4] = 0xC3D2E1F0u;
  bitLength_ = 0;
  bufferLength_ = 0;
}

void Sha1::transform(const uint8_t block[64]) {
  uint32_t w[80];
  for (size_t i = 0; i < 16; ++i) {
    w[i] = ((uint32_t)block[i * 4] << 24) | ((uint32_t)block[i * 4 + 1] << 16) |
           ((uint32_t)block[i * 4 + 2] << 8) | (uint32_t)block[i * 4 + 3];
  }
  for (size_t i = 16; i < 80; ++i) w[i] = rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
  uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3], e = state_[4];
  for (size_t i = 0; i < 80; ++i) {
    uint32_t f, k;
    if (i < 20) {
      f = (b & c) | ((~b) & d);
      k = 0x5A827999u;
    } else if (i < 40) {
      f = b ^ c ^ d;
      k = 0x6ED9EBA1u;
    } else if (i < 60) {
      f = (b & c) | (b & d) | (c & d);
      k = 0x8F1BBCDCu;
    } else {
      f = b ^ c ^ d;
      k = 0xCA62C1D6u;
    }
    const uint32_t temp = rotl(a, 5) + f + e + k + w[i];
    e = d;
    d = c;
    c = rotl(b, 30);
    b = a;
    a = temp;
  }
  state_[0] += a;
  state_[1] += b;
  state_[2] += c;
  state_[3] += d;
  state_[4] += e;
}

void Sha1::update(const void* data, size_t length) {
  const uint8_t* bytes = (const uint8_t*)data;
  if (bytes == nullptr) return;
  bitLength_ += (uint64_t)length * 8u;
  for (size_t i = 0; i < length; ++i) {
    buffer_[bufferLength_++] = bytes[i];
    if (bufferLength_ == 64) {
      transform(buffer_);
      bufferLength_ = 0;
    }
  }
}

void Sha1::finish(uint8_t out[20]) {
  const uint64_t bits = bitLength_;
  buffer_[bufferLength_++] = 0x80;
  if (bufferLength_ > 56) {
    while (bufferLength_ < 64) buffer_[bufferLength_++] = 0;
    transform(buffer_);
    bufferLength_ = 0;
  }
  while (bufferLength_ < 56) buffer_[bufferLength_++] = 0;
  for (int i = 7; i >= 0; --i) buffer_[bufferLength_++] = (uint8_t)((bits >> (i * 8)) & 0xff);
  transform(buffer_);
  for (size_t i = 0; i < 5; ++i) {
    out[i * 4] = (uint8_t)(state_[i] >> 24);
    out[i * 4 + 1] = (uint8_t)(state_[i] >> 16);
    out[i * 4 + 2] = (uint8_t)(state_[i] >> 8);
    out[i * 4 + 3] = (uint8_t)state_[i];
  }
  begin();
}

void sha1(const void* data, size_t length, uint8_t out[20]) {
  Sha1 hash;
  hash.update(data, length);
  hash.finish(out);
}

bool makeKey(const uint8_t randomBytes[kKeyBytes], char out[kKeyBase64Length + 1]) {
  if (randomBytes == nullptr || out == nullptr) return false;
  const size_t written = base64Encode(randomBytes, kKeyBytes, out, kKeyBase64Length + 1);
  return written == kKeyBase64Length;
}

size_t buildHandshake(char* out, size_t capacity, const char* host, const char* path,
                      const char* keyBase64, uint16_t port) {
  if (out == nullptr || host == nullptr || path == nullptr || keyBase64 == nullptr) return 0;
  if (*host == '\0' || *path == '\0' || strlen(keyBase64) != kKeyBase64Length) return 0;
  const int written = snprintf(
      out, capacity,
      "GET %s HTTP/1.1\r\n"
      "Host: %s:%u\r\n"
      "Upgrade: websocket\r\n"
      "Connection: Upgrade\r\n"
      "Sec-WebSocket-Key: %s\r\n"
      "Sec-WebSocket-Version: 13\r\n"
      "\r\n",
      path, host, (unsigned)port, keyBase64);
  if (written <= 0 || (size_t)written >= capacity) return 0;
  return (size_t)written;
}

bool verifyAccept(const char* keyBase64, const char* acceptHeaderValue) {
  if (keyBase64 == nullptr || acceptHeaderValue == nullptr) return false;
  // A short or padded accept value must not be compared byte-for-byte past its
  // own end (found by AddressSanitizer in tests/test_ws.cpp).
  if (strlen(acceptHeaderValue) != kAcceptLength) return false;
  char joined[kKeyBase64Length + 64];
  const int written = snprintf(joined, sizeof(joined), "%s%s", keyBase64, kGuid);
  if (written <= 0 || (size_t)written >= sizeof(joined)) return false;
  uint8_t digest[20];
  sha1(joined, (size_t)written, digest);
  char expected[kAcceptLength + 1];
  const size_t length = base64Encode(digest, sizeof(digest), expected, sizeof(expected));
  if (length != kAcceptLength) return false;
  // Constant-time compare keeps a wrong accept from leaking a prefix.
  return constantTimeEqual(expected, acceptHeaderValue, kAcceptLength);
}

size_t encodeFrame(uint8_t* out, size_t capacity, Opcode opcode, const char* payload,
                   size_t payloadLength, uint32_t mask) {
  if (out == nullptr || payloadLength > kMaxFramePayload) return 0;
  const bool control = ((uint8_t)opcode & 0x08) != 0;
  if (control && payloadLength > 125) return 0;
  if (payload == nullptr && payloadLength > 0) return 0;
  size_t needed = 2 + payloadLength;
  if (payloadLength > 125) needed += 2;
  else if (payloadLength > 65535) needed += 8;
  needed += 4;  // mask key
  if (needed > capacity) return 0;

  size_t offset = 0;
  out[offset++] = (uint8_t)(0x80 | (uint8_t)opcode);
  if (payloadLength <= 125) {
    out[offset++] = (uint8_t)(0x80 | payloadLength);
  } else {
    out[offset++] = (uint8_t)(0x80 | 126);
    out[offset++] = (uint8_t)(payloadLength >> 8);
    out[offset++] = (uint8_t)(payloadLength & 0xff);
  }
  const uint8_t maskBytes[4] = {(uint8_t)(mask >> 24), (uint8_t)(mask >> 16),
                                (uint8_t)(mask >> 8), (uint8_t)mask};
  memcpy(out + offset, maskBytes, 4);
  offset += 4;
  for (size_t i = 0; i < payloadLength; ++i) {
    out[offset + i] = (uint8_t)payload[i] ^ maskBytes[i % 4];
  }
  return offset + payloadLength;
}

bool decodeFrame(const uint8_t* data, size_t available, Frame& frame, size_t& consumed) {
  consumed = 0;
  frame.payloadLength = 0;
  frame.payload[0] = '\0';
  if (data == nullptr || available < 2) return false;

  const bool final = (data[0] & 0x80) != 0;
  const uint8_t opcode = (uint8_t)(data[0] & 0x0f);
  const bool masked = (data[1] & 0x80) != 0;
  uint64_t length = (uint64_t)(data[1] & 0x7f);
  size_t offset = 2;

  if (opcode != 0x0 && opcode != 0x1 && opcode != 0x2 && opcode != 0x8 && opcode != 0x9 &&
      opcode != 0xA) {
    return false;  // reserved opcode
  }
  const bool control = (opcode & 0x08) != 0;
  if (control && (!final || length > 125)) return false;
  if (opcode == 0x0) return false;      // continuation: we never reassemble
  if (!final) return false;             // fragmented data frames are refused

  if (length == 126) {
    if (available < offset + 2) return false;
    length = ((uint64_t)data[offset] << 8) | data[offset + 1];
    offset += 2;
  } else if (length == 127) {
    if (available < offset + 8) return false;
    length = 0;
    for (size_t i = 0; i < 8; ++i) length = (length << 8) | data[offset + i];
    offset += 8;
  }
  if (length > kMaxFramePayload) return false;

  uint8_t maskBytes[4] = {0, 0, 0, 0};
  if (masked) {
    if (available < offset + 4) return false;
    memcpy(maskBytes, data + offset, 4);
    offset += 4;
  }
  if (available < offset + length) return false;  // truncated
  for (size_t i = 0; i < (size_t)length; ++i) {
    const uint8_t byte = data[offset + i];
    frame.payload[i] = (char)(masked ? (byte ^ maskBytes[i % 4]) : byte);
  }
  frame.payload[length] = '\0';
  frame.payloadLength = (size_t)length;
  frame.opcode = (Opcode)opcode;
  frame.final = final;
  frame.masked = masked;
  consumed = offset + (size_t)length;
  return true;
}

}  // namespace ws
}  // namespace ego
