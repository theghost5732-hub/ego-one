// ego_stream.cpp — see ego_stream.h for the wire format and the reason.
//
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#include "ego_stream.h"

#include <string.h>

#include "ego_core.h"

namespace ego {
namespace stream {
namespace {

void putU32Big(uint8_t* out, uint32_t value) {
  out[0] = (uint8_t)(value >> 24);
  out[1] = (uint8_t)(value >> 16);
  out[2] = (uint8_t)(value >> 8);
  out[3] = (uint8_t)value;
}

uint32_t readU32Big(const uint8_t* in) {
  return ((uint32_t)in[0] << 24) | ((uint32_t)in[1] << 16) | ((uint32_t)in[2] << 8) |
         (uint32_t)in[3];
}

uint16_t readU16Little(const uint8_t* in) {
  return (uint16_t)((uint16_t)in[0] | ((uint16_t)in[1] << 8));
}

// The message the tag covers: counter || header || payload. The counter is
// inside the hash so a frame cannot be moved to a different position in the
// stream, and the header is inside it because a speaker packet's sequence and
// count used to sit outside the tag: anyone who captured a valid packet could
// renumber it without breaking the tag. (Round two of the review, finding 1.)
void computeTag(const uint8_t key[kKeyLength], uint32_t counter, const void* header,
                size_t headerLength, const void* payload, size_t length,
                uint8_t out[kTagLength]) {
  uint8_t counterBytes[4];
  putU32Big(counterBytes, counter);
  // HMAC-SHA256, streaming: the 1 KB payload is never copied.
  // kKeyLength is 32, below the 64-byte block size, so no key hashing is needed.
  uint8_t pad[64];
  Sha256 inner;
  for (size_t i = 0; i < 64; ++i) pad[i] = (i < kKeyLength) ? (uint8_t)(key[i] ^ 0x36) : 0x36;
  inner.update(pad, sizeof(pad));
  inner.update(counterBytes, sizeof(counterBytes));
  if (header != nullptr && headerLength > 0) inner.update(header, headerLength);
  inner.update(payload, length);
  uint8_t innerDigest[32];
  inner.finish(innerDigest);

  Sha256 outer;
  for (size_t i = 0; i < 64; ++i) pad[i] = (i < kKeyLength) ? (uint8_t)(key[i] ^ 0x5c) : 0x5c;
  outer.update(pad, sizeof(pad));
  outer.update(innerDigest, sizeof(innerDigest));
  uint8_t full[32];
  outer.finish(full);
  memcpy(out, full, kTagLength);
  memset(full, 0, sizeof(full));
  memset(innerDigest, 0, sizeof(innerDigest));
  memset(pad, 0, sizeof(pad));
}

}  // namespace

void deriveKey(const char* hexToken, uint32_t bootId, uint8_t key[kKeyLength]) {
  uint8_t boot[4];
  putU32Big(boot, bootId);
  const char* token = hexToken ? hexToken : "";
  ego::hmacSha256((const uint8_t*)token, strlen(token), boot, sizeof(boot), key);
}

void tag(const uint8_t key[kKeyLength], uint32_t counter, const void* payload,
         size_t length, uint8_t out[kTagLength]) {
  computeTag(key, counter, nullptr, 0, payload, length, out);
}

void ReplayWindow::reset() {
  started_ = false;
  highest_ = 0;
  seen_ = 0;
}

bool ReplayWindow::accept(uint32_t counter) {
  if (!started_) {
    started_ = true;
    highest_ = counter;
    seen_ = 1;
    return true;
  }
  if (counter > highest_) {
    const uint32_t shift = counter - highest_;
    if (shift >= (uint32_t)kWindow) {
      seen_ = 1;
    } else {
      seen_ = (seen_ << shift) | 1u;
    }
    highest_ = counter;
    return true;
  }
  const uint32_t behind = highest_ - counter;
  if (behind >= (uint32_t)kWindow) return false;   // too old to judge
  const uint64_t bit = (uint64_t)1 << behind;
  if ((seen_ & bit) != 0) return false;            // already used: replay
  seen_ |= bit;
  return true;
}

Verifier::Verifier() : ready_(false) { memset(key_, 0, sizeof(key_)); }

void Verifier::begin(const char* hexToken, uint32_t bootId) {
  deriveKey(hexToken, bootId, key_);
  media_.reset();
  speaker_.reset();
  ready_ = hexToken != nullptr && hexToken[0] != '\0';
}

void Verifier::clear() {
  memset(key_, 0, sizeof(key_));
  media_.reset();
  speaker_.reset();
  ready_ = false;
}

bool Verifier::openMedia(const uint8_t* packet, size_t length, uint8_t* typeOut,
                         const uint8_t** payloadOut, size_t* payloadLengthOut) {
  if (!ready_ || packet == nullptr) return false;
  if (length != kMediaFrameLength) return false;
  const uint8_t type = packet[0];
  if (type > 1) return false;
  const uint32_t counter = readU32Big(packet + kMediaCounterOffset);
  const uint8_t* payload = packet + kMediaPayloadOffset;
  uint8_t expected[kTagLength];
  computeTag(key_, counter, packet, 1, payload, kMediaPayload, expected);
  if (!ego::constantTimeEqual(expected, packet + kMediaPayloadOffset + kMediaPayload,
                              kTagLength)) {
    return false;
  }
  if (!media_.accept(counter)) return false;
  if (typeOut) *typeOut = type;
  if (payloadOut) *payloadOut = payload;
  if (payloadLengthOut) *payloadLengthOut = kMediaPayload;
  return true;
}

bool Verifier::openSpeaker(const uint8_t* packet, size_t length, uint16_t* sequenceOut,
                           uint16_t* countOut, const uint8_t** samplesOut) {
  if (!ready_ || packet == nullptr) return false;
  if (length < kSpeakerSamplesOffset + 1 + kTagLength) return false;
  if (length > kSpeakerSamplesOffset + kSpeakerMaxSamples + kTagLength) return false;
  if (packet[0] != 'E' || packet[1] != 'G' || packet[2] != 'T' || packet[3] != '1') {
    return false;
  }
  const uint16_t sequence = readU16Little(packet + 4);
  const uint16_t count = readU16Little(packet + 6);
  if (count == 0 || count > kSpeakerMaxSamples) return false;
  if (length != kSpeakerSamplesOffset + count + kTagLength) return false;
  const uint32_t counter = readU32Big(packet + kSpeakerCounterOffset);
  const uint8_t* samples = packet + kSpeakerSamplesOffset;
  uint8_t expected[kTagLength];
  computeTag(key_, counter, packet + 4, 4, samples, count, expected);
  if (!ego::constantTimeEqual(expected, samples + count, kTagLength)) return false;
  if (!speaker_.accept(counter)) return false;
  if (sequenceOut) *sequenceOut = sequence;
  if (countOut) *countOut = count;
  if (samplesOut) *samplesOut = samples;
  return true;
}

void sealMedia(const uint8_t key[kKeyLength], uint8_t type, uint32_t counter,
               const uint8_t* payload, uint8_t* out) {
  out[0] = type;
  putU32Big(out + kMediaCounterOffset, counter);
  if (payload != nullptr) memcpy(out + kMediaPayloadOffset, payload, kMediaPayload);
  computeTag(key, counter, out, 1, out + kMediaPayloadOffset, kMediaPayload,
             out + kMediaPayloadOffset + kMediaPayload);
}

size_t sealSpeaker(const uint8_t key[kKeyLength], uint16_t sequence, uint16_t count,
                   uint32_t counter, const uint8_t* samples, uint8_t* out,
                   size_t capacity) {
  if (out == nullptr || count == 0 || count > kSpeakerMaxSamples) return 0;
  const size_t length = kSpeakerSamplesOffset + count + kTagLength;
  if (capacity < length) return 0;
  out[0] = 'E';
  out[1] = 'G';
  out[2] = 'T';
  out[3] = '1';
  out[4] = (uint8_t)(sequence & 0xFF);
  out[5] = (uint8_t)(sequence >> 8);
  out[6] = (uint8_t)(count & 0xFF);
  out[7] = (uint8_t)(count >> 8);
  putU32Big(out + kSpeakerCounterOffset, counter);
  if (samples != nullptr) memcpy(out + kSpeakerSamplesOffset, samples, count);
  computeTag(key, counter, out + 4, 4, out + kSpeakerSamplesOffset, count,
             out + kSpeakerSamplesOffset + count);
  return length;
}

}  // namespace stream
}  // namespace ego
