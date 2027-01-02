// tests/test_audio.cpp — native tests for the encrypted audio channel
// (ego_audio.*): the handshake, the frames, and everything an attacker on the
// same Wi-Fi can try.
//
//   g++ -std=c++11 -Wall -Wextra -fsanitize=address,undefined -o /tmp/test_audio
//       tests/test_audio.cpp firmware/EGO_One_Alpha_v0_9_0/ego_audio.cpp
//       firmware/EGO_One_Alpha_v0_9_0/ego_aead.cpp
//       firmware/EGO_One_Alpha_v0_9_0/ego_auth.cpp
//       firmware/EGO_One_Alpha_v0_9_0/ego_core.cpp && /tmp/test_audio
//
// What this proves, without a board:
//   * the device and the host derive the same keys from the same token, both
//     salts and the boot id, and a host with the wrong token cannot produce a
//     confirm the device accepts (EGO-SEC-001, mutual authentication);
//   * a microphone frame sealed by the device opens on the host with the same
//     samples, so the audio path is confidential rather than only tagged;
//   * nothing in a frame can be changed: every header byte, every payload byte
//     and the tag are covered, and a change makes the open fail;
//   * a frame replayed, reordered beyond the window, or captured in an earlier
//     session or before a reboot is refused;
//   * a v1 raw packet ("EGA1") is not mistaken for a v2 one;
//   * random bytes never crash the open path;
//   * what sealing one 10 ms microphone frame costs on this machine, which is
//     the number docs/security-audio.md quotes next to the on-device figure.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <ctime>
#include <vector>

#include "../firmware/EGO_One_Alpha_v0_9_0/ego_audio.h"
#include "../firmware/EGO_One_Alpha_v0_9_0/ego_auth.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                          \
  do {                                                       \
    ++g_checks;                                              \
    if (!(cond)) {                                           \
      ++g_failures;                                          \
      printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
    }                                                        \
  } while (0)

namespace {

using ego::audio::kConfirmLength;
using ego::audio::kHeaderLength;
using ego::audio::kMaxFrameLength;
using ego::audio::kMicSamples;
using ego::audio::kSaltLength;
using ego::audio::kTagLength;

const char* kToken = "0123456789abcdef0123456789abcdef";
const char* kOtherToken = "fedcba9876543210fedcba9876543210";
const uint32_t kBoot = 0x1a2b3c4d;

uint32_t g_randomState = 12345;
uint32_t nextRandom() {
  g_randomState = g_randomState * 1664525u + 1013904223u;
  return g_randomState;
}

void makeSalts(uint8_t hostSalt[kSaltLength], uint8_t deviceSalt[kSaltLength]) {
  ego::audio::fillSalt(hostSalt, nextRandom);
  ego::audio::fillSalt(deviceSalt, nextRandom);
}

struct Pair {
  ego::audio::Session device;
  ego::audio::Session host;
  uint8_t hostSalt[kSaltLength];
  uint8_t deviceSalt[kSaltLength];
};

bool pairUp(Pair& pair, const char* token = kToken, uint32_t boot = kBoot) {
  makeSalts(pair.hostSalt, pair.deviceSalt);
  const bool deviceOk = pair.device.beginDevice(token, boot, pair.hostSalt, pair.deviceSalt);
  const bool hostOk = pair.host.beginHost(token, boot, pair.hostSalt, pair.deviceSalt);
  return deviceOk && hostOk;
}

void fillSamples(int16_t* samples, size_t count, int seed) {
  for (size_t i = 0; i < count; ++i) {
    samples[i] = (int16_t)((int)(i * 31 + seed * 7) - 16000);
  }
}

// ------------------------------------------------------------- handshake
void testHandshake() {
  Pair pair;
  CHECK(pairUp(pair));
  CHECK(pair.device.ready());
  CHECK(pair.host.ready());

  // Both sides compute the same confirm: the device proves it holds the token.
  uint8_t deviceConfirm[kConfirmLength];
  uint8_t hostConfirm[kConfirmLength];
  pair.device.confirmTag(deviceConfirm);
  pair.host.confirmTag(hostConfirm);
  CHECK(memcmp(deviceConfirm, hostConfirm, kConfirmLength) == 0);
  CHECK(pair.host.verifyConfirm(deviceConfirm));
  CHECK(pair.device.verifyConfirm(hostConfirm));

  // A host with the wrong token derives a different confirm, and the device
  // rejects it.
  ego::audio::Session impostor;
  CHECK(impostor.beginHost(kOtherToken, kBoot, pair.hostSalt, pair.deviceSalt));
  uint8_t impostorConfirm[kConfirmLength];
  impostor.confirmTag(impostorConfirm);
  CHECK(!pair.device.verifyConfirm(impostorConfirm));
  CHECK(!pair.device.verifyConfirm(nullptr));

  // A confirm from an earlier boot does not verify against this one.
  ego::audio::Session oldBoot;
  CHECK(oldBoot.beginHost(kToken, kBoot + 1, pair.hostSalt, pair.deviceSalt));
  uint8_t oldConfirm[kConfirmLength];
  oldBoot.confirmTag(oldConfirm);
  CHECK(!pair.device.verifyConfirm(oldConfirm));

  // A malformed token is refused outright rather than silently producing keys.
  ego::audio::Session bad;
  CHECK(!bad.beginHost("not-a-token", kBoot, pair.hostSalt, pair.deviceSalt));
  CHECK(!bad.beginHost(kToken, kBoot, nullptr, pair.deviceSalt));
  CHECK(!bad.ready());
}

// ---------------------------------------------------------- microphone
void testMicrophone() {
  Pair pair;
  CHECK(pairUp(pair));
  int16_t samples[kMicSamples];
  fillSamples(samples, kMicSamples, 3);

  uint8_t frame[kMaxFrameLength];
  const size_t length = pair.device.sealMic(7, (uint16_t)kMicSamples, samples, frame,
                                            sizeof(frame));
  CHECK(length == kHeaderLength + kMicSamples * 2 + kTagLength);
  CHECK(memcmp(frame, "EGA2", 4) == 0);

  // The payload on the wire is not the plaintext: the room audio is encrypted.
  CHECK(memcmp(frame + kHeaderLength, samples, kMicSamples * 2) != 0);

  int16_t received[kMicSamples];
  uint16_t sequence = 0;
  uint16_t count = 0;
  CHECK(pair.host.openMic(frame, length, &sequence, &count, received));
  CHECK(sequence == 7);
  CHECK(count == (uint16_t)kMicSamples);
  CHECK(memcmp(received, samples, kMicSamples * 2) == 0);

  // The same frame again is a replay.
  CHECK(!pair.host.openMic(frame, length, &sequence, &count, received));

  // A truncated or extended frame is refused before anything is decrypted.
  CHECK(!pair.host.openMic(frame, length - 1, &sequence, &count, received));
  uint8_t longer[kMaxFrameLength + 1];
  memcpy(longer, frame, length);
  longer[length] = 0;
  CHECK(!pair.host.openMic(longer, length + 1, &sequence, &count, received));

  // A v1 raw packet has a different magic and is not accepted.
  uint8_t raw[8 + kMicSamples * 2];
  memcpy(raw, "EGA1", 4);
  memcpy(raw + 8, samples, kMicSamples * 2);
  CHECK(!pair.host.openMic(raw, sizeof(raw), &sequence, &count, received));

  // Every header byte and the tag are inside the tag: flipping any of them
  // must be refused.
  for (size_t position = 0; position < length; ++position) {
    uint8_t broken[kMaxFrameLength];
    memcpy(broken, frame, length);
    broken[position] ^= 0x01;
    CHECK(!pair.host.openMic(broken, length, &sequence, &count, received));
  }

  // A frame sealed by a host that does not hold the token is refused, and so is
  // a frame sealed with the speaker key.
  ego::audio::Session impostor;
  CHECK(impostor.beginDevice(kOtherToken, kBoot, pair.hostSalt, pair.deviceSalt));
  uint8_t forged[kMaxFrameLength];
  const size_t forgedLength = impostor.sealMic(9, (uint16_t)kMicSamples, samples,
                                               forged, sizeof(forged));
  CHECK(forgedLength > 0);
  CHECK(!pair.host.openMic(forged, forgedLength, &sequence, &count, received));

  uint8_t speakerFrame[kMaxFrameLength];
  const size_t speakerLength = pair.host.sealSpeaker(1, (uint16_t)kMicSamples, samples,
                                                     speakerFrame, sizeof(speakerFrame));
  CHECK(speakerLength > 0);
  CHECK(!pair.host.openMic(speakerFrame, speakerLength, &sequence, &count, received));
}

// -------------------------------------------------------------- speaker
void testSpeaker() {
  Pair pair;
  CHECK(pairUp(pair));
  int16_t samples[kMicSamples];
  fillSamples(samples, kMicSamples, 11);

  uint8_t frame[kMaxFrameLength];
  const size_t length = pair.host.sealSpeaker(1, (uint16_t)kMicSamples, samples, frame,
                                              sizeof(frame));
  CHECK(length > 0);
  CHECK(memcmp(frame, "EGS2", 4) == 0);

  int16_t received[kMicSamples];
  uint16_t sequence = 0;
  uint16_t count = 0;
  CHECK(pair.device.openSpeaker(frame, length, &sequence, &count, received));
  CHECK(memcmp(received, samples, kMicSamples * 2) == 0);
  CHECK(!pair.device.openSpeaker(frame, length, &sequence, &count, received));

  // The microphone key does not open a speaker frame.
  uint8_t micFrame[kMaxFrameLength];
  const size_t micLength = pair.device.sealMic(1, (uint16_t)kMicSamples, samples,
                                               micFrame, sizeof(micFrame));
  CHECK(micLength > 0);
  CHECK(!pair.device.openSpeaker(micFrame, micLength, &sequence, &count, received));
}

// -------------------------------------------------------------- freshness
void testFreshness() {
  Pair first;
  CHECK(pairUp(first));
  int16_t samples[kMicSamples];
  fillSamples(samples, kMicSamples, 5);
  uint8_t frame[kMaxFrameLength];
  const size_t length = first.device.sealMic(1, (uint16_t)kMicSamples, samples, frame,
                                             sizeof(frame));
  CHECK(length > 0);

  // The same salts and token on a new boot id: the key changed, so a captured
  // frame does not open after a reboot.
  Pair rebooted;
  memcpy(rebooted.hostSalt, first.hostSalt, kSaltLength);
  memcpy(rebooted.deviceSalt, first.deviceSalt, kSaltLength);
  CHECK(rebooted.host.beginHost(kToken, kBoot + 1, rebooted.hostSalt, rebooted.deviceSalt));
  int16_t received[kMicSamples];
  uint16_t sequence = 0;
  uint16_t count = 0;
  CHECK(!rebooted.host.openMic(frame, length, &sequence, &count, received));

  // A new session with fresh salts: same token, different key.
  Pair second;
  CHECK(pairUp(second));
  CHECK(!second.host.openMic(frame, length, &sequence, &count, received));

  // Reordering inside the window is fine; falling behind it is not.
  int16_t payload[kMicSamples];
  fillSamples(payload, kMicSamples, 9);
  uint8_t frames[100][kMaxFrameLength];
  size_t lengths[100];
  for (int i = 0; i < 100; ++i) {
    lengths[i] = second.device.sealMic((uint16_t)i, (uint16_t)kMicSamples, payload,
                                       frames[i], kMaxFrameLength);
    CHECK(lengths[i] > 0);
  }
  CHECK(second.host.openMic(frames[50], lengths[50], &sequence, &count, received));
  CHECK(second.host.openMic(frames[49], lengths[49], &sequence, &count, received));
  CHECK(second.host.openMic(frames[60], lengths[60], &sequence, &count, received));
  // Frame 1 is 59 behind the highest accepted counter, inside the 64-frame
  // window and never seen, so it is still accepted: UDP reordering is normal.
  CHECK(second.host.openMic(frames[1], lengths[1], &sequence, &count, received));
  // The same frame twice is not.
  CHECK(!second.host.openMic(frames[49], lengths[49], &sequence, &count, received));

  // After a jump forward, a counter that falls outside the window is refused.
  CHECK(second.host.openMic(frames[99], lengths[99], &sequence, &count, received));
  CHECK(!second.host.openMic(frames[10], lengths[10], &sequence, &count, received));
}

// ------------------------------------------------------------- rejection
void testFuzz() {
  Pair pair;
  CHECK(pairUp(pair));
  int16_t received[kMicSamples];
  uint16_t sequence = 0;
  uint16_t count = 0;
  uint8_t packet[kMaxFrameLength + 8];

  for (int round = 0; round < 400; ++round) {
    const size_t length = 1 + (size_t)(nextRandom() % sizeof(packet));
    for (size_t i = 0; i < length; ++i) packet[i] = (uint8_t)nextRandom();
    // Some rounds start with the right magic, so the parser gets past the first
    // check and into the length and tag paths.
    if (round % 3 == 0) memcpy(packet, "EGA2", 4);
    pair.host.openMic(packet, length, &sequence, &count, received);
  }
  CHECK(pair.host.rejected() > 0);
}

// --------------------------------------------------------------- timing
void testTiming() {
  Pair pair;
  CHECK(pairUp(pair));
  const double us = ego::audio::benchmarkMicSealUs(pair.device, 2000);
  printf("  one 10 ms microphone frame (352 bytes): seal %.2f us (this machine)\n", us);
  printf("  = %.1f %% of one core at 100 frames/s\n", us * 100.0 / 10000.0);
  CHECK(us < 10000.0);   // a frame must cost far less than the frame period
}

}  // namespace

int main() {
  printf("== handshake ==\n");
  testHandshake();
  printf("== microphone ==\n");
  testMicrophone();
  printf("== speaker ==\n");
  testSpeaker();
  printf("== freshness ==\n");
  testFreshness();
  printf("== fuzz ==\n");
  testFuzz();
  printf("== timing ==\n");
  testTiming();
  printf("\nTOTAL: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
