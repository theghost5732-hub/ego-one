// ego_audio.h — the microphone and speaker streams are encrypted and
// authenticated end to end, with a session key both ends prove they hold.
//
// Before v1.7.0 the microphone stream was raw PCM in a plain UDP datagram: a
// tag proved who sent it, but anyone on the same Wi-Fi could record the room,
// and the tag was only 8 bytes. This module replaces that with a session:
//
//   1. The host opens a session on the authenticated command channel with
//      "AUDIO OPEN <hostSalt>". The command is already an AUTH2 frame, so the
//      device knows the sender holds the pairing token.
//   2. The device answers over UDP with "AUDIOKEY <deviceSalt> <confirm>",
//      where confirm = HMAC-SHA256(kConfirm, hostSalt || deviceSalt || bootId).
//      A host that does not hold the token cannot produce a confirm, and a
//      recorded confirm from an older session does not match the new salt.
//   3. Both sides derive kMic and kSpk from HKDF-SHA256 with the pairing token
//      as the input key material and hostSalt||deviceSalt as the salt. The two
//      salts are fresh per session, so a recorded packet is useless in the next
//      one, and the boot id in the info string means a frame captured before a
//      reboot does not open after it.
//   4. Every packet is sealed with ChaCha20-Poly1305 over the 16-byte header
//      (magic, sequence, sample count, 64-bit counter). A counter must be
//      strictly fresh per direction, and the header is inside the tag, so a
//      captured frame cannot be renumbered or relabelled.
//
//   mic frame   "EGA2" | seq u16 LE | count u16 LE | counter u64 LE | ct | tag 16
//   speaker     "EGS2" | seq u16 LE | count u16 LE | counter u64 LE | ct | tag 16
//
// Portable C++11 with no Arduino dependency, so the device code is what
// tests/test_audio.cpp and tests/test_audio_interop.py exercise on a PC.
//
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#ifndef EGO_AUDIO_H
#define EGO_AUDIO_H

#include <stddef.h>
#include <stdint.h>

namespace ego {
namespace audio {

constexpr size_t kSaltLength = 16;
constexpr size_t kConfirmLength = 32;   // HMAC-SHA256, not truncated
constexpr size_t kTagLength = 16;       // the full Poly1305 tag
constexpr size_t kHeaderLength = 16;    // magic(4) + seq(2) + count(2) + counter(8)
constexpr size_t kOverhead = kHeaderLength + kTagLength;  // 32 bytes per frame
constexpr size_t kMaxSamples = 320;     // 10 ms of 16 kHz stereo would be 320
constexpr size_t kMicSamples = 160;     // 10 ms at 16 kHz mono
constexpr uint64_t kWindow = 64;        // frames of reordering tolerated

// Longest frame this module will ever produce or accept.
constexpr size_t kMaxFrameLength = kHeaderLength + kMaxSamples * 2 + kTagLength;

// The magic numbers, so a v1 (raw) packet is never mistaken for a v2 one.
extern const char kMicMagic[4];      // "EGA2"
extern const char kSpeakerMagic[4];  // "EGS2"

// Fills `out` with unpredictable bytes. On the device the sketch passes
// esp_random() output; the host passes os.urandom(). Provided so the tests and
// both ends use one call site.
void fillSalt(uint8_t out[kSaltLength], uint32_t (*random)(void));

// A 64-bit sliding replay window, one per direction.
class Window {
 public:
  Window() { reset(); }
  void reset();
  bool accept(uint64_t counter);

 private:
  bool started_;
  uint64_t highest_;
  uint64_t seen_;
};

// One audio session. Construct with beginDevice() on the robot and beginHost()
// on the PC; the two derivations are identical, so a test can run both sides in
// one process and check that a frame sealed by one opens with the other.
class Session {
 public:
  Session();

  // Returns false when the token is not 32 hex characters or a salt is null.
  bool beginDevice(const char* hexToken, uint32_t bootId,
                   const uint8_t hostSalt[kSaltLength],
                   const uint8_t deviceSalt[kSaltLength]);
  bool beginHost(const char* hexToken, uint32_t bootId,
                 const uint8_t hostSalt[kSaltLength],
                 const uint8_t deviceSalt[kSaltLength]);

  void clear();
  bool ready() const { return ready_; }
  uint32_t bootId() const { return bootId_; }

  // The device computes this and sends it in AUDIOKEY; the host checks it.
  void confirmTag(uint8_t out[kConfirmLength]) const;
  bool verifyConfirm(const uint8_t tag[kConfirmLength]) const;

  // Microphone: the device seals, the host opens.
  size_t sealMic(uint16_t sequence, uint16_t count, const int16_t* samples,
                 uint8_t* out, size_t capacity);
  bool openMic(const uint8_t* packet, size_t length, uint16_t* sequence,
               uint16_t* count, int16_t* samples);

  // Speaker: the host seals, the device opens.
  size_t sealSpeaker(uint16_t sequence, uint16_t count, const int16_t* samples,
                     uint8_t* out, size_t capacity);
  bool openSpeaker(const uint8_t* packet, size_t length, uint16_t* sequence,
                   uint16_t* count, int16_t* samples);

  uint64_t micFrames() const { return micFrames_; }
  uint64_t speakerFrames() const { return speakerFrames_; }
  uint64_t rejected() const { return rejected_; }

 private:
  bool begin(const char* hexToken, uint32_t bootId, const uint8_t* hostSalt,
             const uint8_t* deviceSalt);
  bool seal(bool microphone, uint16_t sequence, uint16_t count,
            const int16_t* samples, uint8_t* out, size_t capacity, size_t* written);
  bool open(bool microphone, const uint8_t* packet, size_t length,
            uint16_t* sequence, uint16_t* count, int16_t* samples);

  bool ready_;
  uint32_t bootId_;
  uint8_t micKey_[32];
  uint8_t speakerKey_[32];
  uint8_t confirmKey_[32];
  uint8_t micNoncePrefix_[4];
  uint8_t speakerNoncePrefix_[4];
  uint64_t micCounter_;
  uint64_t speakerCounter_;
  Window micWindow_;
  Window speakerWindow_;
  uint64_t micFrames_;
  uint64_t speakerFrames_;
  uint64_t rejected_;
};

// Microseconds per sealed 10 ms microphone frame on the machine running this,
// measured over `rounds` iterations. Used by the on-device AUDIOBENCH command
// and by the tests; the numbers on a PC are not the numbers on an ESP32.
double benchmarkMicSealUs(Session& session, int rounds);

}  // namespace audio
}  // namespace ego

#endif  // EGO_AUDIO_H
