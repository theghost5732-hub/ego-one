// ego_stream.h — the media and speaker streams are authenticated by the token,
// not by the sender's IP address.
//
// Before this, the only check on a 1025-byte display frame or a speaker packet
// was "did it come from the bound host's address". An attacker who can spoof an
// address (ARP spoofing on a shared Wi-Fi, a second device with a static IP, a
// guest network that does not isolate clients) could draw on the display or
// talk through the speaker. An IP address is a location, not an identity.
//
// Now every frame carries a truncated HMAC-SHA256 tag computed with a key
// derived from the pairing token and the current boot id, plus a 32-bit counter
// that must be fresh. A frame is accepted only if the tag verifies and the
// counter has not been seen.
//
//   media frame   [type 1][counter 4 BE][payload 1024][tag 16]     = 1045 bytes
//   speaker frame "EGT1"[seq 2 LE][count 2 LE][counter 4 BE][samples count][tag 8]
//
// The boot id is a random 32-bit value the device generates at boot and
// advertises in PONG ("BOOT=<8 hex>"). It is part of the key, so a frame
// captured before a reboot does not verify after it: the key changed.
//
// Portable C++11, no Arduino dependency: the same code the device runs is what
// tests/test_stream.cpp exercises on a PC.
//
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#ifndef EGO_STREAM_H
#define EGO_STREAM_H

#include <stddef.h>
#include <stdint.h>

namespace ego {
namespace stream {

constexpr size_t kTagLength = 16;     // 128 bits of HMAC-SHA256 per frame
// v1.7.0 (EGO-SEC-007): the tag was 8 bytes. 64 bits is a birthday bound
// of 2^32 frames for a forgery, and the display runs at 30 fps: a LAN
// attacker with a few days of capture has more than enough samples to
// look for a collision. 16 bytes costs 8 bytes per frame and removes the
// question (see docs/security-audio.md for the measured cost).
constexpr size_t kKeyLength = 32;     // SHA-256 output
constexpr uint32_t kWindow = 64;      // replay window, frames

constexpr size_t kMediaPayload = 1024;
constexpr size_t kMediaCounterOffset = 1;
constexpr size_t kMediaPayloadOffset = 5;
constexpr size_t kMediaFrameLength = 1 + 4 + kMediaPayload + kTagLength;  // 1045

constexpr size_t kSpeakerHeader = 8;  // "EGT1" + sequence + count
constexpr size_t kSpeakerMaxSamples = 320;
constexpr size_t kSpeakerCounterOffset = kSpeakerHeader;
constexpr size_t kSpeakerSamplesOffset = kSpeakerHeader + 4;
constexpr size_t kSpeakerOverhead = 4 + kTagLength;

// Key = HMAC-SHA256(key = the 32 ASCII characters of the pairing token,
//                   message = the four bytes of the boot id, big endian).
void deriveKey(const char* hexToken, uint32_t bootId, uint8_t key[kKeyLength]);

// tag = HMAC-SHA256(key, counter big endian || header || payload)[0..7]
// The header is the frame type byte for a media frame and the four bytes
// "sequence || count" for a speaker packet. Both used to sit outside the tag,
// which let anyone holding a captured packet flip the renderer or renumber the
// audio without breaking it. (Review round two, finding 1.)
void tag(const uint8_t key[kKeyLength], uint32_t counter, const void* payload,
         size_t length, uint8_t out[kTagLength]);

// Sliding replay window: accepts a counter greater than the highest seen, and
// counters up to kWindow behind it that have not been used yet.
class ReplayWindow {
 public:
  ReplayWindow() { reset(); }
  void reset();
  bool accept(uint32_t counter);
  bool started() const { return started_; }
  uint32_t highest() const { return highest_; }

 private:
  bool started_;
  uint32_t highest_;
  uint64_t seen_;
};

// The receiving side, one instance per channel (media, speaker).
class Verifier {
 public:
  Verifier();
  void begin(const char* hexToken, uint32_t bootId);
  void clear();
  bool ready() const { return ready_; }
  uint32_t highestMedia() const { return media_.highest(); }
  uint32_t highestSpeaker() const { return speaker_.highest(); }

  // A media frame: checks length, tag and freshness. On success the payload
  // points inside `packet` at the 1024 XBM bytes.
  bool openMedia(const uint8_t* packet, size_t length, uint8_t* typeOut,
                 const uint8_t** payloadOut, size_t* payloadLengthOut);

  // A speaker frame: checks magic, length, tag and freshness.
  bool openSpeaker(const uint8_t* packet, size_t length, uint16_t* sequenceOut,
                   uint16_t* countOut, const uint8_t** samplesOut);

 private:
  bool ready_;
  uint8_t key_[kKeyLength];
  ReplayWindow media_;
  ReplayWindow speaker_;
};

// Sealing side, used by the tests and by the host tools that build frames.
void sealMedia(const uint8_t key[kKeyLength], uint8_t type, uint32_t counter,
               const uint8_t* payload, uint8_t* out);
// Returns the number of bytes written (kSpeakerHeader + 4 + count + tag), or 0.
size_t sealSpeaker(const uint8_t key[kKeyLength], uint16_t sequence,
                   uint16_t count, uint32_t counter, const uint8_t* samples,
                   uint8_t* out, size_t capacity);

}  // namespace stream
}  // namespace ego

#endif  // EGO_STREAM_H
