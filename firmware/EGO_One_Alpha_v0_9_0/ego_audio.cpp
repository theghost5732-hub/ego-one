// ego_audio.cpp — see ego_audio.h for the handshake and the wire format.
//
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#include "ego_audio.h"

#include <string.h>
#include <time.h>

#include "ego_aead.h"
#include "ego_auth.h"
#include "ego_core.h"

namespace ego {
namespace audio {

const char kMicMagic[4] = {'E', 'G', 'A', '2'};
const char kSpeakerMagic[4] = {'E', 'G', 'S', '2'};

namespace {

constexpr size_t kKeyLength = 32;
constexpr size_t kNonceLength = 12;

void putU16Le(uint8_t* out, uint16_t value) {
  out[0] = (uint8_t)value;
  out[1] = (uint8_t)(value >> 8);
}

void putU64Le(uint8_t* out, uint64_t value) {
  for (int i = 0; i < 8; ++i) out[i] = (uint8_t)(value >> (8 * i));
}

uint16_t readU16Le(const uint8_t* in) {
  return (uint16_t)((uint16_t)in[0] | ((uint16_t)in[1] << 8));
}

uint64_t readU64Le(const uint8_t* in) {
  uint64_t value = 0;
  for (int i = 7; i >= 0; --i) value = (value << 8) | in[i];
  return value;
}

// The nonce is the session's 4-byte prefix plus the 64-bit counter. Both are
// unique per direction because each session derives fresh keys from fresh salts,
// and the counter only ever moves forward inside a session.
void makeNonce(const uint8_t prefix[4], uint64_t counter, uint8_t out[kNonceLength]) {
  memcpy(out, prefix, 4);
  putU64Le(out + 4, counter);
}

// The header is the AAD: magic, sequence, sample count and counter. Nothing
// about a frame can be changed without the tag failing.
void buildHeader(const char magic[4], uint16_t sequence, uint16_t count,
                 uint64_t counter, uint8_t out[kHeaderLength]) {
  memcpy(out, magic, 4);
  putU16Le(out + 4, sequence);
  putU16Le(out + 6, count);
  putU64Le(out + 8, counter);
}

}  // namespace

void fillSalt(uint8_t out[kSaltLength], uint32_t (*random)(void)) {
  if (out == nullptr) return;
  for (size_t i = 0; i < kSaltLength; i += 4) {
    const uint32_t value = random ? random() : 0;
    for (size_t j = 0; j < 4 && i + j < kSaltLength; ++j) {
      out[i + j] = (uint8_t)(value >> (8 * j));
    }
  }
}

void Window::reset() {
  started_ = false;
  highest_ = 0;
  seen_ = 0;
}

bool Window::accept(uint64_t counter) {
  if (!started_) {
    started_ = true;
    highest_ = counter;
    seen_ = 1;
    return true;
  }
  if (counter > highest_) {
    const uint64_t shift = counter - highest_;
    if (shift >= kWindow) {
      seen_ = 1;
    } else {
      seen_ = (seen_ << shift) | 1u;
    }
    highest_ = counter;
    return true;
  }
  const uint64_t behind = highest_ - counter;
  if (behind >= kWindow) return false;
  const uint64_t bit = (uint64_t)1 << behind;
  if ((seen_ & bit) != 0) return false;
  seen_ |= bit;
  return true;
}

Session::Session() { clear(); }

void Session::clear() {
  ready_ = false;
  bootId_ = 0;
  memset(micKey_, 0, sizeof(micKey_));
  memset(speakerKey_, 0, sizeof(speakerKey_));
  memset(confirmKey_, 0, sizeof(confirmKey_));
  memset(micNoncePrefix_, 0, sizeof(micNoncePrefix_));
  memset(speakerNoncePrefix_, 0, sizeof(speakerNoncePrefix_));
  micCounter_ = 0;
  speakerCounter_ = 0;
  micWindow_.reset();
  speakerWindow_.reset();
  micFrames_ = 0;
  speakerFrames_ = 0;
  rejected_ = 0;
}

bool Session::begin(const char* hexToken, uint32_t bootId, const uint8_t* hostSalt,
                    const uint8_t* deviceSalt) {
  clear();
  if (hexToken == nullptr || !ego::auth::isTokenHex(hexToken)) return false;
  if (hostSalt == nullptr || deviceSalt == nullptr) return false;

  // salt = hostSalt || deviceSalt. Both ends contribute: the host's salt makes
  // a recorded session unusable for a new one, and the device's salt stops an
  // attacker from predicting the key before the device answers.
  uint8_t salt[kSaltLength * 2];
  memcpy(salt, hostSalt, kSaltLength);
  memcpy(salt + kSaltLength, deviceSalt, kSaltLength);

  // info binds the derivation to this protocol version and this boot.
  uint8_t info[16];
  const char* label = "EGO-AUDIO-2";
  memcpy(info, label, 11);
  info[11] = (uint8_t)(bootId >> 24);
  info[12] = (uint8_t)(bootId >> 16);
  info[13] = (uint8_t)(bootId >> 8);
  info[14] = (uint8_t)bootId;
  info[15] = 0;

  uint8_t material[96];
  ego::aead::hkdf(salt, sizeof(salt), hexToken, strlen(hexToken), info, sizeof(info),
                  material, sizeof(material));
  memcpy(micKey_, material, 32);
  memcpy(speakerKey_, material + 32, 32);
  memcpy(confirmKey_, material + 64, 32);

  // The nonce prefix is taken from the confirm key, so two sessions never share
  // a nonce even if both counters start at zero.
  memcpy(micNoncePrefix_, confirmKey_, 4);
  memcpy(speakerNoncePrefix_, confirmKey_ + 4, 4);

  memset(material, 0, sizeof(material));
  bootId_ = bootId;
  ready_ = true;
  return true;
}

bool Session::beginDevice(const char* hexToken, uint32_t bootId,
                          const uint8_t hostSalt[kSaltLength],
                          const uint8_t deviceSalt[kSaltLength]) {
  return begin(hexToken, bootId, hostSalt, deviceSalt);
}

bool Session::beginHost(const char* hexToken, uint32_t bootId,
                        const uint8_t hostSalt[kSaltLength],
                        const uint8_t deviceSalt[kSaltLength]) {
  return begin(hexToken, bootId, hostSalt, deviceSalt);
}

void Session::confirmTag(uint8_t out[kConfirmLength]) const {
  if (out == nullptr) return;
  uint8_t message[4];
  message[0] = (uint8_t)(bootId_ >> 24);
  message[1] = (uint8_t)(bootId_ >> 16);
  message[2] = (uint8_t)(bootId_ >> 8);
  message[3] = (uint8_t)bootId_;
  ego::hmacSha256(confirmKey_, sizeof(confirmKey_), message, sizeof(message), out);
}

bool Session::verifyConfirm(const uint8_t tag[kConfirmLength]) const {
  if (!ready_ || tag == nullptr) return false;
  uint8_t expected[kConfirmLength];
  confirmTag(expected);
  return ego::constantTimeEqual(expected, tag, kConfirmLength);
}

bool Session::seal(bool microphone, uint16_t sequence, uint16_t count,
                   const int16_t* samples, uint8_t* out, size_t capacity,
                   size_t* written) {
  if (written) *written = 0;
  if (!ready_ || out == nullptr || samples == nullptr) return false;
  if (count == 0 || count > kMaxSamples) return false;
  const size_t payload = (size_t)count * 2;
  const size_t total = kHeaderLength + payload + kTagLength;
  if (capacity < total) return false;

  const uint64_t counter = microphone ? micCounter_ : speakerCounter_;
  buildHeader(microphone ? kMicMagic : kSpeakerMagic, sequence, count, counter, out);
  const uint8_t* key = microphone ? micKey_ : speakerKey_;
  const uint8_t* prefix = microphone ? micNoncePrefix_ : speakerNoncePrefix_;
  uint8_t nonce[kNonceLength];
  makeNonce(prefix, counter, nonce);
  const bool ok = ego::aead::seal(key, nonce, out, kHeaderLength, samples, payload,
                                  out + kHeaderLength, out + kHeaderLength + payload);
  if (!ok) return false;
  if (microphone) {
    ++micCounter_;
    ++micFrames_;
  } else {
    ++speakerCounter_;
    ++speakerFrames_;
  }
  if (written) *written = total;
  return true;
}

bool Session::open(bool microphone, const uint8_t* packet, size_t length,
                   uint16_t* sequence, uint16_t* count, int16_t* samples) {
  if (!ready_ || packet == nullptr || samples == nullptr) return false;
  if (length < kHeaderLength + 2 + kTagLength) {
    ++rejected_;
    return false;
  }
  if (memcmp(packet, microphone ? kMicMagic : kSpeakerMagic, 4) != 0) {
    ++rejected_;
    return false;
  }
  const uint16_t seq = readU16Le(packet + 4);
  const uint16_t samplesInFrame = readU16Le(packet + 6);
  if (samplesInFrame == 0 || samplesInFrame > kMaxSamples) {
    ++rejected_;
    return false;
  }
  const size_t payload = (size_t)samplesInFrame * 2;
  if (length != kHeaderLength + payload + kTagLength) {
    ++rejected_;
    return false;
  }
  const uint64_t counter = readU64Le(packet + 8);
  const uint8_t* key = microphone ? micKey_ : speakerKey_;
  const uint8_t* prefix = microphone ? micNoncePrefix_ : speakerNoncePrefix_;
  uint8_t nonce[kNonceLength];
  makeNonce(prefix, counter, nonce);

  // open() writes nothing when the tag fails, so a rejected frame cannot leak
  // into the caller's buffer.
  if (!ego::aead::open(key, nonce, packet, kHeaderLength, packet + kHeaderLength,
                       payload, packet + kHeaderLength + payload,
                       (uint8_t*)samples)) {
    ++rejected_;
    return false;
  }
  Window& window = microphone ? micWindow_ : speakerWindow_;
  if (!window.accept(counter)) {
    ++rejected_;
    return false;
  }
  if (sequence) *sequence = seq;
  if (count) *count = samplesInFrame;
  if (microphone) {
    ++micFrames_;
  } else {
    ++speakerFrames_;
  }
  return true;
}

size_t Session::sealMic(uint16_t sequence, uint16_t count, const int16_t* samples,
                        uint8_t* out, size_t capacity) {
  size_t written = 0;
  if (!seal(true, sequence, count, samples, out, capacity, &written)) return 0;
  return written;
}

bool Session::openMic(const uint8_t* packet, size_t length, uint16_t* sequence,
                      uint16_t* count, int16_t* samples) {
  return open(true, packet, length, sequence, count, samples);
}

size_t Session::sealSpeaker(uint16_t sequence, uint16_t count, const int16_t* samples,
                            uint8_t* out, size_t capacity) {
  size_t written = 0;
  if (!seal(false, sequence, count, samples, out, capacity, &written)) return 0;
  return written;
}

bool Session::openSpeaker(const uint8_t* packet, size_t length, uint16_t* sequence,
                          uint16_t* count, int16_t* samples) {
  return open(false, packet, length, sequence, count, samples);
}

double benchmarkMicSealUs(Session& session, int rounds) {
  if (rounds <= 0) return 0.0;
  int16_t samples[kMicSamples];
  for (size_t i = 0; i < kMicSamples; ++i) samples[i] = (int16_t)(i * 17);
  uint8_t frame[kMaxFrameLength];
  const clock_t start = clock();
  for (int i = 0; i < rounds; ++i) {
    session.sealMic((uint16_t)i, (uint16_t)kMicSamples, samples, frame, sizeof(frame));
  }
  const clock_t end = clock();
  return 1e6 * (double)(end - start) / CLOCKS_PER_SEC / (double)rounds;
}

}  // namespace audio
}  // namespace ego
