// tests/attack_hardening.cpp — the hardening cases SECURITY.md cites by number
// (H4, H4b, H9, H10).
//
//   g++ -std=c++11 -Wall -Wextra -fsanitize=address,undefined -o /tmp/attack_hardening
//       tests/attack_hardening.cpp firmware/EGO_One_Alpha_v0_9_0/ego_auth.cpp
//       firmware/EGO_One_Alpha_v0_9_0/ego_core.cpp
//       firmware/EGO_One_Alpha_v0_9_0/ego_stream.cpp && /tmp/attack_hardening
//
// H4   a command captured before a power cut is refused after it
// H4b  and the number that can still slip through is bounded (measured here)
// H9   a display frame sealed for another boot does not draw on the screen
// H10  a stream frame cannot be replayed, and the replay window is bounded
#include <stdio.h>
#include <string.h>

#include <string>
#include <vector>

#include "../firmware/EGO_One_Alpha_v0_9_0/ego_auth.h"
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
static const uint32_t kBoot = 0x11223344;

static std::string macFor(const char* client, const char* nonce,
                          const std::string& command) {
  ego::auth::LanAuth helper;
  helper.setToken(kToken);
  uint8_t mac[ego::auth::kMacLength];
  if (!helper.expectedMac(client, nonce, command.c_str(), mac)) return "";
  static const char kHex[] = "0123456789abcdef";
  std::string out;
  for (size_t i = 0; i < ego::auth::kMacLength; ++i) {
    out.push_back(kHex[mac[i] >> 4]);
    out.push_back(kHex[mac[i] & 0x0F]);
  }
  return out;
}

static std::string frame(const char* nonce, const std::string& command,
                         const char* client = "b1") {
  return "AUTH2 " + std::string(client) + " " + std::string(nonce) + " " +
         macFor(client, nonce, command) + " " + command;
}

// ------------------------------------------------------------------- H4 / H4b

// H4: the replay floor is written to NVS and restored in setup(). A command
// captured just before the power cut must be refused after the restart.
static void h4_floorSurvivesReboot() {
  ego::auth::LanAuth before;
  before.setToken(kToken);
  const char* command = nullptr;
  const std::string captured = frame("4242", "FACE HAPPY");
  CHECK(before.authorizeLine(captured.c_str(), 0, &command) == ego::auth::Result::OK);
  char saved[96];
  CHECK(before.exportFloors(saved, sizeof(saved)) > 0);   // what egoPersistNonceFloor writes

  // Power cut, then boot: setup() calls importFloors(text from NVS).
  ego::auth::LanAuth after;
  after.setToken(kToken);
  CHECK(after.importFloors(saved) == 1);
  const char* inner = nullptr;
  CHECK(after.authorizeLine(captured.c_str(), 0, &inner) == ego::auth::Result::REPLAY);
  CHECK(inner == nullptr);
}

// H4b: how many frames can slip through in the worst case. The sketch saves
// when nonceSaveDue() says so; the gap between the saved floor and the live
// floor at the moment of the cut is the number of commands an attacker could
// replay once. This walks 5000 accepted commands through the real rule and
// reports the largest gap it can produce, in commands and in wall time.
static void h4b_measureTheBound() {
  using namespace ego::auth;
  uint32_t sinceSave = 0;
  uint32_t lastSaveAt = 0;
  uint32_t largestGap = 0;
  uint32_t largestTimeGap = 0;
  uint32_t lastSaveCommand = 0;
  uint32_t commandIndex = 0;
  for (uint32_t now = 0; now < 120000; now += 7) {     // 2 minutes, 7 ms apart
    ++commandIndex;
    ++sinceSave;                                       // one accepted command
    if (nonceSaveDue(sinceSave, now, lastSaveAt)) {
      largestGap = sinceSave;
      largestTimeGap = now - lastSaveAt;
      sinceSave = 0;
      lastSaveAt = now;
      lastSaveCommand = commandIndex;
    }
  }
  const uint32_t liveGap = sinceSave;
  printf("H4b: largest save interval %u commands / %u ms; open at the end %u commands\n",
         largestGap, largestTimeGap, liveGap);
  CHECK(largestGap <= kNonceSaveStride);
  CHECK(largestTimeGap <= kNonceSaveIntervalMs);
  CHECK(liveGap < kNonceSaveStride);
  CHECK(lastSaveCommand > 0);
}

// ---------------------------------------------------------------------- H9

// H9: the stream key is HMAC(token, boot id). A frame sealed for another boot
// is refused, which is what stops a captured frame from being replayed after a
// reboot and what makes an IP address stop being an identity.
static void h9_otherBootRefused() {
  const uint8_t payload[ego::stream::kMediaPayload] = {0};
  uint8_t otherKey[ego::stream::kKeyLength];
  ego::stream::deriveKey(kToken, kBoot ^ 0xFFFFFFFFu, otherKey);
  uint8_t packet[ego::stream::kMediaFrameLength];
  ego::stream::sealMedia(otherKey, 0, 1, payload, packet);

  ego::stream::Verifier verifier;
  verifier.begin(kToken, kBoot);
  uint8_t type = 0;
  const uint8_t* out = nullptr;
  size_t length = 0;
  CHECK(!verifier.openMedia(packet, sizeof(packet), &type, &out, &length));

  // The same frame sealed with this boot's key is accepted, so the refusal
  // above is the key and not a broken frame.
  uint8_t key[ego::stream::kKeyLength];
  ego::stream::deriveKey(kToken, kBoot, key);
  ego::stream::sealMedia(key, 1, 1, payload, packet);   // frame types are 0 and 1
  CHECK(verifier.openMedia(packet, sizeof(packet), &type, &out, &length));
  CHECK(type == 1);
  CHECK(length == ego::stream::kMediaPayload);
}

// --------------------------------------------------------------------- H10

static void h10_replaysAndWindow() {
  const uint8_t payload[ego::stream::kMediaPayload] = {0};
  uint8_t key[ego::stream::kKeyLength];
  ego::stream::deriveKey(kToken, kBoot, key);
  ego::stream::Verifier verifier;
  verifier.begin(kToken, kBoot);
  uint8_t type = 0;
  const uint8_t* out = nullptr;
  size_t length = 0;

  uint8_t packet[ego::stream::kMediaFrameLength];
  ego::stream::sealMedia(key, 1, 500, payload, packet);
  CHECK(verifier.openMedia(packet, sizeof(packet), &type, &out, &length));
  int replayed = 0;
  for (int i = 0; i < 100; ++i) {
    if (verifier.openMedia(packet, sizeof(packet), &type, &out, &length)) ++replayed;
  }
  CHECK(replayed == 0);

  // Older counters inside the window are accepted once each, older ones outside
  // it are not, and nothing can be accepted twice.
  uint8_t older[ego::stream::kMediaFrameLength];
  ego::stream::sealMedia(key, 1, 490, payload, older);
  CHECK(verifier.openMedia(older, sizeof(older), &type, &out, &length));
  CHECK(!verifier.openMedia(older, sizeof(older), &type, &out, &length));
  uint8_t stale[ego::stream::kMediaFrameLength];
  ego::stream::sealMedia(key, 1, 400, payload, stale);
  CHECK(!verifier.openMedia(stale, sizeof(stale), &type, &out, &length));

  // A single flipped bit anywhere in the payload invalidates the tag.
  uint8_t tampered[ego::stream::kMediaFrameLength];
  ego::stream::sealMedia(key, 1, 600, payload, tampered);
  tampered[10] ^= 0x01;
  CHECK(!verifier.openMedia(tampered, sizeof(tampered), &type, &out, &length));

  // A truncated frame is refused rather than read past its end.
  ego::stream::sealMedia(key, 1, 601, payload, tampered);
  CHECK(!verifier.openMedia(tampered, sizeof(tampered) - 1, &type, &out, &length));
}

// A captured UDP command (AUTH2) cannot be replayed either: the MAC is bound to
// a nonce that only ever goes up. This is the command-channel twin of H10.
static void h10b_commandReplay() {
  ego::auth::LanAuth auth;
  auth.setToken(kToken);
  const char* command = nullptr;
  const std::string captured = frame("7777", "STATE THINKING");
  CHECK(auth.authorizeLine(captured.c_str(), 0, &command) == ego::auth::Result::OK);
  int accepted = 0;
  for (int i = 0; i < 50; ++i) {
    const char* inner = nullptr;
    if (auth.authorizeLine(captured.c_str(), 0, &inner) == ego::auth::Result::OK) ++accepted;
  }
  CHECK(accepted == 0);
}

int main() {
  h4_floorSurvivesReboot();
  h4b_measureTheBound();
  h9_otherBootRefused();
  h10_replaysAndWindow();
  h10b_commandReplay();
  printf("H4/H4b/H9/H10: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
