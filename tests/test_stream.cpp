// tests/test_stream.cpp — native tests for the authenticated media/speaker
// streams (ego_stream.*).
//
//   g++ -std=c++11 -Wall -Wextra -fsanitize=address,undefined -o /tmp/test_stream
//       tests/test_stream.cpp firmware/EGO_One_Alpha_v0_9_0/ego_stream.cpp
//       firmware/EGO_One_Alpha_v0_9_0/ego_core.cpp && /tmp/test_stream
//
// What this proves, without a board:
//   * the tag is exactly HMAC-SHA256(key, counter || payload) truncated to 16
//     bytes, checked against ego::hmacSha256 and against RFC 4231 vectors;
//   * a frame from a host that does not hold the pairing token is refused, so
//     spoofing the sender's IP address no longer draws on the display or talks
//     through the speaker;
//   * a frame captured before a reboot is refused after it, because the key
//     includes the boot id;
//   * replays, reordering, truncation and bit flips are refused;
//   * random input never crashes the parser.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <ctime>   // clock(), used by the tag-timing report

#include <string>
#include <vector>

#include "../firmware/EGO_One_Alpha_v0_9_0/ego_core.h"
#include "../firmware/EGO_One_Alpha_v0_9_0/ego_stream.h"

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

static const char* kToken = "0123456789abcdef0123456789abcdef";
static const char* kOtherToken = "fedcba9876543210fedcba9876543210";
static const uint32_t kBoot = 0x1a2b3c4d;

static void fillPattern(uint8_t* data, size_t length, uint8_t seed) {
  for (size_t i = 0; i < length; ++i) data[i] = (uint8_t)(seed + i * 7);
}

// ---------------------------------------------------------------- tag == HMAC

static void testTagMatchesHmac() {
  uint8_t key[ego::stream::kKeyLength];
  ego::stream::deriveKey(kToken, kBoot, key);
  for (size_t length : {0u, 1u, 17u, 320u, 1024u}) {
    std::vector<uint8_t> payload(length ? length : 1);
    fillPattern(payload.data(), payload.size(), (uint8_t)length);
    uint8_t counterBytes[4] = {0x00, 0x00, 0x01, 0x02};
    std::vector<uint8_t> message(counterBytes, counterBytes + 4);
    message.insert(message.end(), payload.begin(), payload.begin() + length);
    uint8_t reference[32];
    ego::hmacSha256(key, sizeof(key), message.data(), message.size(), reference);
    uint8_t got[ego::stream::kTagLength];
    ego::stream::tag(key, 0x00000102u, payload.data(), length, got);
    CHECK(memcmp(got, reference, ego::stream::kTagLength) == 0);
  }
}

// RFC 4231, test case 1 and 2: proves hmacSha256 itself before the stream
// layer relies on it.
static void testRfc4231() {
  uint8_t key1[20];
  memset(key1, 0x0b, sizeof(key1));
  const char* data1 = "Hi There";
  uint8_t out[32];
  ego::hmacSha256(key1, sizeof(key1), data1, strlen(data1), out);
  std::string hex(64, '0');
  ego::toHex(out, sizeof(out), &hex[0]);
  CHECK(hex == "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");

  uint8_t key2[4] = {'J', 'e', 'f', 'e'};
  const char* data2 = "what do ya want for nothing?";
  ego::hmacSha256(key2, sizeof(key2), data2, strlen(data2), out);
  ego::toHex(out, sizeof(out), &hex[0]);
  CHECK(hex == "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
}

// ------------------------------------------------------------- key derivation

static void testKeyDerivation() {
  uint8_t a[32], b[32], c[32];
  ego::stream::deriveKey(kToken, kBoot, a);
  ego::stream::deriveKey(kToken, kBoot, b);
  ego::stream::deriveKey(kToken, kBoot + 1, c);
  CHECK(memcmp(a, b, 32) == 0);            // deterministic
  CHECK(memcmp(a, c, 32) != 0);            // changes with the boot id
  uint8_t d[32];
  ego::stream::deriveKey(kOtherToken, kBoot, d);
  CHECK(memcmp(a, d, 32) != 0);            // changes with the token
  // A different boot id must not produce a key that verifies old frames; this
  // is the post-reboot replay guard, checked through the real verify path below.
}

// -------------------------------------------------------------- media frames

static void testMedia() {
  uint8_t key[32];
  ego::stream::deriveKey(kToken, kBoot, key);
  std::vector<uint8_t> payload(ego::stream::kMediaPayload);
  fillPattern(payload.data(), payload.size(), 0x40);
  std::vector<uint8_t> frame(ego::stream::kMediaFrameLength);
  ego::stream::sealMedia(key, 0, 7, payload.data(), frame.data());

  ego::stream::Verifier device;
  device.begin(kToken, kBoot);
  uint8_t type = 0xFF;
  const uint8_t* got = nullptr;
  size_t gotLength = 0;
  CHECK(device.openMedia(frame.data(), frame.size(), &type, &got, &gotLength));
  CHECK(type == 0);
  CHECK(gotLength == ego::stream::kMediaPayload);
  CHECK(got != nullptr && memcmp(got, payload.data(), payload.size()) == 0);

  // Replay of the same frame is refused.
  CHECK(!device.openMedia(frame.data(), frame.size(), &type, &got, &gotLength));

  // A frame sealed by someone without the token is refused, even with the right
  // counter and the right length: this is the IP-spoofing case.
  uint8_t strangerKey[32];
  ego::stream::deriveKey("ffffffffffffffffffffffffffffffff", kBoot, strangerKey);
  std::vector<uint8_t> forged(ego::stream::kMediaFrameLength);
  ego::stream::sealMedia(strangerKey, 1, 8, payload.data(), forged.data());
  CHECK(!device.openMedia(forged.data(), forged.size(), &type, &got, &gotLength));

  // One flipped bit in the payload breaks the tag.
  std::vector<uint8_t> next(ego::stream::kMediaFrameLength);
  ego::stream::sealMedia(key, 1, 9, payload.data(), next.data());
  next[ego::stream::kMediaPayloadOffset + 100] ^= 0x01;
  CHECK(!device.openMedia(next.data(), next.size(), &type, &got, &gotLength));

  // One flipped bit in the tag breaks it too.
  ego::stream::sealMedia(key, 1, 10, payload.data(), next.data());
  next[next.size() - 1] ^= 0x80;
  CHECK(!device.openMedia(next.data(), next.size(), &type, &got, &gotLength));

  // Truncated and oversized frames are refused before any hashing.
  ego::stream::sealMedia(key, 1, 11, payload.data(), next.data());
  CHECK(!device.openMedia(next.data(), next.size() - 1, &type, &got, &gotLength));
  std::vector<uint8_t> longer(next.size() + 1, 0);
  memcpy(longer.data(), next.data(), next.size());
  CHECK(!device.openMedia(longer.data(), longer.size(), &type, &got, &gotLength));

  // A frame with an unknown type is refused even when the tag is right.
  ego::stream::sealMedia(key, 2, 12, payload.data(), next.data());
  CHECK(!device.openMedia(next.data(), next.size(), &type, &got, &gotLength));

  // The correct frame for counter 11 is still accepted: the refusals above did
  // not poison the window.
  ego::stream::sealMedia(key, 1, 11, payload.data(), next.data());
  CHECK(device.openMedia(next.data(), next.size(), &type, &got, &gotLength));
  CHECK(type == 1);

  // After a reboot the boot id changes, so a captured frame no longer verifies.
  ego::stream::Verifier afterReboot;
  afterReboot.begin(kToken, kBoot + 1);
  std::vector<uint8_t> captured(ego::stream::kMediaFrameLength);
  ego::stream::sealMedia(key, 0, 500, payload.data(), captured.data());
  CHECK(!afterReboot.openMedia(captured.data(), captured.size(), &type, &got, &gotLength));

  // An unpaired device accepts nothing at all.
  ego::stream::Verifier unpaired;
  CHECK(!unpaired.ready());
  CHECK(!unpaired.openMedia(captured.data(), captured.size(), &type, &got, &gotLength));
}

// ------------------------------------------------------------ speaker frames

static void testSpeaker() {
  uint8_t key[32];
  ego::stream::deriveKey(kToken, kBoot, key);
  std::vector<uint8_t> samples(ego::stream::kSpeakerMaxSamples);
  fillPattern(samples.data(), samples.size(), 0x11);
  std::vector<uint8_t> frame(ego::stream::kSpeakerSamplesOffset +
                             ego::stream::kSpeakerMaxSamples + ego::stream::kTagLength);
  const size_t length = ego::stream::sealSpeaker(key, 1, 320, 100, samples.data(),
                                                 frame.data(), frame.size());
  CHECK(length == frame.size());

  ego::stream::Verifier device;
  device.begin(kToken, kBoot);
  uint16_t sequence = 0, count = 0;
  const uint8_t* got = nullptr;
  CHECK(device.openSpeaker(frame.data(), length, &sequence, &count, &got));
  CHECK(sequence == 1);
  CHECK(count == 320);
  CHECK(got != nullptr && memcmp(got, samples.data(), 320) == 0);

  // Same packet again: replay.
  CHECK(!device.openSpeaker(frame.data(), length, &sequence, &count, &got));

  // Bad magic.
  std::vector<uint8_t> next(frame.size());
  ego::stream::sealSpeaker(key, 2, 64, 101, samples.data(), next.data(), next.size());
  next[0] = 'X';
  CHECK(!device.openSpeaker(next.data(), 12 + 64 + 8, &sequence, &count, &got));

  // A short packet (the old 8-byte-header format) is refused: a 1.4.0 host
  // cannot drive the speaker any more, which is the point.
  uint8_t legacy[8 + 64];
  memcpy(legacy, "EGT1", 4);
  legacy[4] = 2;
  legacy[6] = 64;
  CHECK(!device.openSpeaker(legacy, sizeof(legacy), &sequence, &count, &got));

  // Count larger than the packet holds.
  ego::stream::sealSpeaker(key, 3, 64, 102, samples.data(), next.data(), next.size());
  next[7] = 200;  // claim 200 samples in a 64-sample packet
  CHECK(!device.openSpeaker(next.data(), 12 + 64 + 8, &sequence, &count, &got));

  // Out-of-order but fresh counters are accepted (UDP reorders), the too-old one
  // is not.
  std::vector<uint8_t> a(frame.size()), b(frame.size());
  const size_t aLength = ego::stream::sealSpeaker(key, 10, 64, 110, samples.data(),
                                                  a.data(), a.size());
  const size_t bLength = ego::stream::sealSpeaker(key, 11, 64, 111, samples.data(),
                                                  b.data(), b.size());
  CHECK(aLength == 12 + 64 + ego::stream::kTagLength);
  CHECK(device.openSpeaker(b.data(), bLength, &sequence, &count, &got));
  CHECK(device.openSpeaker(a.data(), aLength, &sequence, &count, &got));
  std::vector<uint8_t> old(frame.size());
  const size_t oldLength = ego::stream::sealSpeaker(key, 1, 64, 5, samples.data(),
                                                    old.data(), old.size());
  CHECK(!device.openSpeaker(old.data(), oldLength, &sequence, &count, &got));

  // Counter wrap: after 0xFFFFFFFE, a frame with counter 0 is 4 billion behind.
  ego::stream::Verifier wrap;
  wrap.begin(kToken, kBoot);
  std::vector<uint8_t> high(frame.size());
  const size_t highLength = ego::stream::sealSpeaker(key, 1, 64, 0xFFFFFFFEu,
                                                     samples.data(), high.data(), high.size());
  CHECK(wrap.openSpeaker(high.data(), highLength, &sequence, &count, &got));
  std::vector<uint8_t> low(frame.size());
  const size_t lowLength = ego::stream::sealSpeaker(key, 2, 64, 0, samples.data(),
                                                    low.data(), low.size());
  CHECK(!wrap.openSpeaker(low.data(), lowLength, &sequence, &count, &got));
}

// ------------------------------------------------------------- replay window

static void testWindow() {
  ego::stream::ReplayWindow window;
  CHECK(window.accept(1000));
  CHECK(!window.accept(1000));
  CHECK(window.accept(1001));
  CHECK(window.accept(1064));       // exactly kWindow ahead: resets the bitmap
  CHECK(!window.accept(1000));      // far behind now
  CHECK(window.accept(1063));       // inside the new window, unused
  CHECK(!window.accept(1063));      // used
  ego::stream::ReplayWindow fresh;
  CHECK(fresh.accept(0));           // counter zero is a valid first frame
  CHECK(!fresh.accept(0));
}

// ------------------------------------------------------------------- fuzzing

static void testFuzz() {
  uint8_t key[32];
  ego::stream::deriveKey(kToken, kBoot, key);
  ego::stream::Verifier device;
  device.begin(kToken, kBoot);
  uint32_t rng = 0x12345678;
  int accepted = 0;
  for (int i = 0; i < 200000; ++i) {
    rng = rng * 1103515245u + 12345u;
    const size_t length = (rng >> 16) % 2100;
    std::vector<uint8_t> packet(length ? length : 1);
    for (size_t b = 0; b < packet.size(); ++b) {
      rng = rng * 1103515245u + 12345u;
      packet[b] = (uint8_t)(rng >> 24);
    }
    uint8_t type = 0;
    const uint8_t* payload = nullptr;
    size_t payloadLength = 0;
    uint16_t sequence = 0, count = 0;
    const uint8_t* samples = nullptr;
    if (device.openMedia(packet.data(), packet.size(), &type, &payload, &payloadLength)) {
      ++accepted;
    }
    if (device.openSpeaker(packet.data(), packet.size(), &sequence, &count, &samples)) {
      ++accepted;
    }
  }
  // Random bytes cannot produce a valid tag under a 64-bit check.
  CHECK(accepted == 0);
  printf("  fuzz: 200000 random frames, %d accepted\n", accepted);
}

// -------------------------------------------------------------------- timing

static void testTiming() {
  uint8_t key[32];
  ego::stream::deriveKey(kToken, kBoot, key);
  std::vector<uint8_t> payload(ego::stream::kMediaPayload);
  fillPattern(payload.data(), payload.size(), 1);
  const int iterations = 2000;
  const clock_t began = clock();
  uint8_t out[ego::stream::kTagLength];
  for (int i = 0; i < iterations; ++i) {
    ego::stream::tag(key, (uint32_t)i, payload.data(), payload.size(), out);
  }
  const double micros = (double)(clock() - began) * 1e6 / CLOCKS_PER_SEC / iterations;
  printf("  media tag: %.1f us per 1024-byte frame on this PC\n", micros);
  CHECK(micros < 5000.0);  // the device has ~30 ms of budget per frame at 30 FPS
}

int main() {
  printf("== tag == HMAC-SHA256 ==\n");
  testTagMatchesHmac();
  testRfc4231();
  printf("== key derivation ==\n");
  testKeyDerivation();
  printf("== media frames ==\n");
  testMedia();
  printf("== speaker frames ==\n");
  testSpeaker();
  printf("== replay window ==\n");
  testWindow();
  printf("== fuzz ==\n");
  testFuzz();
  printf("== timing ==\n");
  testTiming();
  printf("\nTOTAL: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
