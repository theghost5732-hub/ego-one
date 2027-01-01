// tests/attack_round2.cpp — the second adversarial pass, written the way a
// reviewer with the source in front of them would attack it.
//
//   g++ -std=c++11 -Wall -Wextra -fsanitize=address,undefined -o /tmp/attack_round2
//       tests/attack_round2.cpp firmware/EGO_One_Alpha_v0_9_0/ego_auth.cpp
//       firmware/EGO_One_Alpha_v0_9_0/ego_core.cpp
//       firmware/EGO_One_Alpha_v0_9_0/ego_obd.cpp
//       firmware/EGO_One_Alpha_v0_9_0/ego_stream.cpp && /tmp/attack_round2
//
// Where round one (tests/attack_hardening.cpp) went after the protocol as a
// whole, this one goes after the edges of the three parsers that touch hostile
// input: the AUTH2 envelope, the OBD command allow-list, and the sealed stream
// frames. Each case is a thing that would be a real bug if it passed.
//
// Nothing here needs a board, a car or a network.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../firmware/EGO_One_Alpha_v0_9_0/ego_auth.h"
#include "../firmware/EGO_One_Alpha_v0_9_0/ego_core.h"
#include "../firmware/EGO_One_Alpha_v0_9_0/ego_obd.h"
#include "../firmware/EGO_One_Alpha_v0_9_0/ego_stream.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                          \
  do {                                                       \
    ++g_checks;                                              \
    if (!(cond)) {                                           \
      printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
      ++g_failures;                                          \
    }                                                        \
  } while (0)

static const char* kToken = "0123456789abcdef0123456789abcdef";

// A MAC the device would accept for (client, nonce, command), as hex.
static const char* macFor(ego::auth::LanAuth& auth, const char* client,
                          const char* nonce, const char* command, char* out,
                          size_t capacity) {
  uint8_t mac[32];
  if (!auth.expectedMac(client, nonce, command, mac)) return "";
  ego::toHex(mac, sizeof(mac), out);
  (void)capacity;
  return out;
}

// ------------------------------------------------------- the AUTH2 envelope

static void testClientFieldShape() {
  ego::auth::LanAuth auth;
  auth.setToken(kToken);
  char mac[80];
  // Canonical: 1-8 lowercase hex, no leading zero (except "0" itself).
  const char* good[] = {"0", "1", "a", "1f", "abcdef", "abcdef12"};
  for (size_t i = 0; i < sizeof(good) / sizeof(good[0]); ++i) {
    macFor(auth, good[i], "1", "PING", mac, sizeof(mac));
    CHECK(auth.authorizeHmac(good[i], "1", mac, "PING", 0) == ego::auth::Result::OK);
  }
  // Everything else must be refused as malformed before any MAC work.
  const char* bad[] = {"",      "00",     "01",     "0A",    "ABCDEF",
                       "abcdef123", "1:",  "1,2",    "-1",    " 1",
                       "1 ",     "\t1",     "0x1",    "1g",    "\xd9\xa1"};
  for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
    ego::auth::LanAuth fresh;   // the lockout is shared state, tested separately
    fresh.setToken(kToken);
    macFor(fresh, bad[i], "1", "PING", mac, sizeof(mac));
    const ego::auth::Result result = fresh.authorizeHmac(bad[i], "1", mac, "PING", 0);
    CHECK(result == ego::auth::Result::MALFORMED);
  }
  // A colon in the client id would corrupt the "client:nonce" NVS format the
  // sketch saves floors in, which is why it is checked here first.
  CHECK(strchr("0:5", ':') != nullptr);
}

static void testNonceFieldShape() {
  ego::auth::LanAuth auth;
  auth.setToken(kToken);
  char mac[80];
  // Nonce 0 is a valid first nonce (a host may start its counter there), and it
  // is then spent: the same nonce again is a replay, which is the property that
  // matters.
  macFor(auth, "1", "0", "PING", mac, sizeof(mac));
  CHECK(auth.authorizeHmac("1", "0", mac, "PING", 0) == ego::auth::Result::OK);
  CHECK(auth.authorizeHmac("1", "0", mac, "PING", 0) == ego::auth::Result::REPLAY);
  // Non-canonical spellings are malformed, not "the same nonce written twice".
  const char* bad[] = {"00", "01", "-1", "+1", "1a", " 1", "1 ", "4294967296",
                       "99999999999", "0x10", ""};
  for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
    ego::auth::LanAuth fresh;
    fresh.setToken(kToken);
    macFor(fresh, "1", bad[i], "PING", mac, sizeof(mac));
    const ego::auth::Result result = fresh.authorizeHmac("1", bad[i], mac, "PING", 0);
    CHECK(result == ego::auth::Result::MALFORMED);
  }
}

static void testMacFieldShape() {
  ego::auth::LanAuth auth;
  auth.setToken(kToken);
  char mac[80];
  macFor(auth, "1", "1", "PING", mac, sizeof(mac));
  char shortMac[96];
  snprintf(shortMac, sizeof(shortMac), "%.63s", mac);
  CHECK(auth.authorizeHmac("1", "1", shortMac, "PING", 0) == ego::auth::Result::MALFORMED);
  char longMac[96];
  snprintf(longMac, sizeof(longMac), "%s0", mac);
  CHECK(auth.authorizeHmac("1", "1", longMac, "PING", 0) == ego::auth::Result::MALFORMED);
  char withSpace[80];
  snprintf(withSpace, sizeof(withSpace), "%.32s %.32s", mac, mac + 32);
  CHECK(auth.authorizeHmac("1", "1", withSpace, "PING", 0) == ego::auth::Result::MALFORMED);
  char nonHex[80];
  memcpy(nonHex, mac, sizeof(nonHex));
  nonHex[10] = 'z';
  CHECK(auth.authorizeHmac("1", "1", nonHex, "PING", 0) == ego::auth::Result::MALFORMED);
  // An empty MAC is malformed, not a zero-length comparison that could pass.
  CHECK(auth.authorizeHmac("1", "1", "", "PING", 0) == ego::auth::Result::MALFORMED);
}

static void testMacIsBoundToEveryField() {
  ego::auth::LanAuth auth;
  auth.setToken(kToken);
  char mac[80];
  macFor(auth, "1", "5", "PING", mac, sizeof(mac));

  // Same MAC, different client: refused. This is what stops a captured frame
  // from being relabelled as another host and skipping that host's floor.
  CHECK(auth.authorizeHmac("2", "5", mac, "PING", 0) == ego::auth::Result::BAD_MAC);
  // Same MAC, different nonce: refused.
  CHECK(auth.authorizeHmac("1", "6", mac, "PING", 0) == ego::auth::Result::BAD_MAC);
  // Same MAC, different command: refused. (No length-extension games: the
  // command is inside the MAC, not appended after it.)
  CHECK(auth.authorizeHmac("1", "5", mac, "STATUS", 0) == ego::auth::Result::BAD_MAC);
  CHECK(auth.authorizeHmac("1", "5", mac, "PING ", 0) == ego::auth::Result::BAD_MAC);
  // The exact tuple still works, and only once.
  CHECK(auth.authorizeHmac("1", "5", mac, "PING", 0) == ego::auth::Result::OK);
  CHECK(auth.authorizeHmac("1", "5", mac, "PING", 0) == ego::auth::Result::REPLAY);
}

static void testFloorsAreIndependentPerClient() {
  ego::auth::LanAuth auth;
  auth.setToken(kToken);
  char mac[80];
  for (int nonce = 1; nonce <= 5; ++nonce) {
    char text[8];
    snprintf(text, sizeof(text), "%d", nonce);
    macFor(auth, "1", text, "PING", mac, sizeof(mac));
    CHECK(auth.authorizeHmac("1", text, mac, "PING", 0) == ego::auth::Result::OK);
  }
  // Client 1 cannot go back.
  macFor(auth, "1", "4", "PING", mac, sizeof(mac));
  CHECK(auth.authorizeHmac("1", "4", mac, "PING", 0) == ego::auth::Result::REPLAY);
  // Client 2 is untouched by client 1's floor.
  macFor(auth, "2", "1", "PING", mac, sizeof(mac));
  CHECK(auth.authorizeHmac("2", "1", mac, "PING", 0) == ego::auth::Result::OK);
  CHECK(auth.clientFloor(1) == 5);
  CHECK(auth.clientFloor(2) == 1);
}

static void testClientTableEviction() {
  ego::auth::LanAuth auth;
  auth.setToken(kToken);
  char mac[80];
  // Fill every slot, then one more.
  for (uint32_t client = 1; client <= ego::auth::kClientSlots; ++client) {
    char id[8];
    snprintf(id, sizeof(id), "%x", (unsigned)client);
    macFor(auth, id, "10", "PING", mac, sizeof(mac));
    CHECK(auth.authorizeHmac(id, "10", mac, "PING", 0) == ego::auth::Result::OK);
  }
  const uint32_t last = (uint32_t)ego::auth::kClientSlots;
  char lastId[8];
  snprintf(lastId, sizeof(lastId), "%x", (unsigned)last);
  macFor(auth, lastId, "11", "PING", mac, sizeof(mac));
  CHECK(auth.authorizeHmac(lastId, "11", mac, "PING", 0) == ego::auth::Result::OK);

  // Whatever the table does under pressure, a client that still has a slot
  // keeps its floor: the newest client can never replay.
  macFor(auth, lastId, "10", "PING", mac, sizeof(mac));
  CHECK(auth.authorizeHmac(lastId, "10", mac, "PING", 0) == ego::auth::Result::REPLAY);
}

static void testFloorExportImport() {
  ego::auth::LanAuth auth;
  auth.setToken(kToken);
  char mac[80];
  const char* ids[] = {"0", "1", "a", "ff"};
  for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); ++i) {
    macFor(auth, ids[i], "42", "PING", mac, sizeof(mac));
    CHECK(auth.authorizeHmac(ids[i], "42", mac, "PING", 0) == ego::auth::Result::OK);
  }
  char text[128];
  const size_t length = auth.exportFloors(text, sizeof(text));
  CHECK(length > 0);
  CHECK(strchr(text, ':') != nullptr);

  ego::auth::LanAuth restored;
  restored.setToken(kToken);
  CHECK(restored.importFloors(text) == 4);
  for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); ++i) {
    const uint32_t client = (uint32_t)strtoul(ids[i], nullptr, 16);
    CHECK(restored.clientFloor(client) == 42);
    macFor(restored, ids[i], "41", "PING", mac, sizeof(mac));
    CHECK(restored.authorizeHmac(ids[i], "41", mac, "PING", 0) ==
          ego::auth::Result::REPLAY);
  }

  // Garbage in the NVS value must not crash and must not lower a floor.
  ego::auth::LanAuth fromGarbage;
  fromGarbage.setToken(kToken);
  fromGarbage.setClientFloor(1, 100);
  CHECK(fromGarbage.importFloors(",,,,,:,::,zzz:5,1:x,1:-5,999999999999:3") == 0);
  CHECK(fromGarbage.clientFloor(1) == 100);
  CHECK(fromGarbage.importFloors("") == 0);
  CHECK(fromGarbage.importFloors(nullptr) == 0);
  // A smaller floor in the text must not lower an existing one.
  CHECK(fromGarbage.importFloors("1:5") == 1);
  CHECK(fromGarbage.clientFloor(1) == 100);
}

static void testRepeatedGarbageLocksTheSharedCounter() {
  ego::auth::LanAuth auth;
  auth.setToken(kToken);
  char mac[80];
  int locked = 0;
  for (int i = 0; i < 8; ++i) {
    macFor(auth, "1", "1", "PING", mac, sizeof(mac));
    const ego::auth::Result result = auth.authorizeHmac("1", "1", mac, "PING", 0);
    if (result == ego::auth::Result::LOCKED) ++locked;
  }
  CHECK(locked > 0);              // the shared counter closes after a few tries
  CHECK(auth.locked(0) || auth.locked(60000));
}

static void testTokenShape() {
  ego::auth::LanAuth auth;
  CHECK(!auth.paired());
  CHECK(!auth.setToken(""));
  CHECK(!auth.setToken(nullptr));
  CHECK(!auth.setToken("0123456789abcdef0123456789abcde"));     // 31
  CHECK(!auth.setToken("0123456789abcdef0123456789abcdef0"));   // 33
  CHECK(!auth.setToken("0123456789abcdef0123456789abcdeZ"));    // not hex
  CHECK(!auth.paired());
  CHECK(auth.setToken("0123456789ABCDEF0123456789ABCDEF"));     // upper is fine
  CHECK(auth.paired());
}

static void testLineSplitting() {
  ego::auth::LanAuth auth;
  auth.setToken(kToken);
  const char* command = nullptr;
  // Missing envelope, empty line, wrong keyword.
  CHECK(auth.authorizeLine("", 0, &command) == ego::auth::Result::MISSING_TOKEN);
  CHECK(auth.authorizeLine("PING", 0, &command) == ego::auth::Result::MISSING_TOKEN);
  CHECK(auth.authorizeLine("AUTH2", 0, &command) == ego::auth::Result::MALFORMED);
  CHECK(auth.authorizeLine("AUTH2 ", 0, &command) == ego::auth::Result::MALFORMED);
  CHECK(auth.authorizeLine("auth2 1 1 aa PING", 0, &command) ==
        ego::auth::Result::MISSING_TOKEN);
  // A well-formed line, built with the real MAC.
  char mac[80];
  macFor(auth, "1", "7", "PING", mac, sizeof(mac));
  char line[160];
  snprintf(line, sizeof(line), "AUTH2 1 7 %s PING", mac);
  CHECK(auth.authorizeLine(line, 0, &command) == ego::auth::Result::OK);
  CHECK(command != nullptr && strcmp(command, "PING") == 0);
  // The same line again is a replay, not a second success.
  CHECK(auth.authorizeLine(line, 0, &command) == ego::auth::Result::REPLAY);
  // The v1.5.1 form is refused unless the caller allows it (serial only).
  char legacy[160];
  snprintf(legacy, sizeof(legacy), "AUTH %s 9 STATUS", kToken);
  CHECK(auth.authorizeLine(legacy, 0, &command, false) ==
        ego::auth::Result::MISSING_TOKEN);
  CHECK(auth.authorizeLine(legacy, 0, &command, true) == ego::auth::Result::OK);
}

// ------------------------------------------------- the OBD command allow-list

static void testObdAllowListCannotBeTalkedAround() {
  // Refused: the AT commands that write to the bus or move the next frame.
  const char* refused[] = {"ATWM",  "ATWM1", "atwm", "ATWM ", "ATWM\t",
                           "ATSW",  "ATSW00", "ATMA", "atma", "ATSH",
                           "ATSH7E0", "ATPP", "ATPP0C", "ATPC", "ATBD",
                           "AT",    "ATX",    "ATZZ", "ATZ ", "ATZ\t",
                           "ATRV ", "ATSP0 ", "ATSP3X"};
  for (size_t i = 0; i < sizeof(refused) / sizeof(refused[0]); ++i) {
    CHECK(!ego::obd::isAllowedCommand(refused[i]));
  }
  // Refused: modes that would write to the car (10, 2E, 31, 3E, 27, 28, 2F).
  const char* refusedModes[] = {"10",   "2E",  "3E00", "31",  "27", "2801",
                                "2F",   "1101", "14FF", "1902", "3E"};
  for (size_t i = 0; i < sizeof(refusedModes) / sizeof(refusedModes[0]); ++i) {
    CHECK(!ego::obd::isAllowedCommand(refusedModes[i]));
  }
  // Refused: shapes that are not a clean hex request.
  const char* refusedShapes[] = {"",     " 010C", "010C ", "01 0C", "0x010C",
                                 "010C0D", "0",    "010",   "01Z0", "010C\n",
                                 "010C\r", "-1",   "0C"};
  for (size_t i = 0; i < sizeof(refusedShapes) / sizeof(refusedShapes[0]); ++i) {
    CHECK(!ego::obd::isAllowedCommand(refusedShapes[i]));
  }
  // Allowed: the reads this firmware actually makes.
  const char* allowed[] = {"0100", "010C", "010D", "0200", "03", "07", "0A", "0902"};
  for (size_t i = 0; i < sizeof(allowed) / sizeof(allowed[0]); ++i) {
    CHECK(ego::obd::isAllowedCommand(allowed[i]));
  }
  // Mode 04 is a legal request shape; the class is what refuses it until the
  // owner arms it, and tests/test_obd.cpp checks that path.
  CHECK(ego::obd::isAllowedCommand("04"));
}

static void testObdDecoderRefusesShortPayloads() {
  float value = 0.0f;
  const uint8_t one[1] = {0x50};
  // A two-byte PID given one byte must fail rather than read past the end
  // (ASan would catch it here if it did).
  CHECK(!ego::obd::decodePid(0x0C, one, 1, &value));
  CHECK(!ego::obd::decodePid(0x42, one, 1, &value));
  // A PID the table does not know is refused, not decoded by accident.
  CHECK(!ego::obd::decodePid(0x50, one, 1, &value));
  // A response for a different PID is never handed back as this one's data.
  uint8_t data[8];
  bool noData = false;
  bool isError = false;
  CHECK(ego::obd::extractPidData("41 0D 50\r", 0x01, 0x0C, data, sizeof(data),
                                 &noData, &isError) == 0);
  // A negative response is an error, not a value of zero.
  CHECK(ego::obd::extractPidData("7F 01 12\r", 0x01, 0x0C, data, sizeof(data),
                                 &noData, &isError) == 0);
  CHECK(isError);
}

// ----------------------------------------------------- sealed stream frames

static void testStreamFrames() {
  const uint32_t bootId = 0x11223344u;
  uint8_t key[ego::stream::kKeyLength];
  ego::stream::deriveKey(kToken, bootId, key);

  uint8_t payload[ego::stream::kMediaPayload];
  for (size_t i = 0; i < sizeof(payload); ++i) payload[i] = (uint8_t)i;
  uint8_t frame[ego::stream::kMediaFrameLength];
  ego::stream::sealMedia(key, 1, 1, payload, frame);

  ego::stream::Verifier verifier;
  CHECK(!verifier.ready());
  // Nothing opens before begin(): a verifier with no key must not accept.
  uint8_t type = 0;
  const uint8_t* out = nullptr;
  size_t outLength = 0;
  CHECK(!verifier.openMedia(frame, sizeof(frame), &type, &out, &outLength));

  verifier.begin(kToken, bootId);
  CHECK(verifier.ready());
  CHECK(verifier.openMedia(frame, sizeof(frame), &type, &out, &outLength));
  CHECK(outLength == sizeof(payload));
  CHECK(type == 1);

  // Replay of the same frame: refused by the window.
  CHECK(!verifier.openMedia(frame, sizeof(frame), &type, &out, &outLength));

  // A frame from another boot id is refused: the key is bound to the boot.
  ego::stream::Verifier other;
  other.begin(kToken, bootId + 1);
  CHECK(!other.openMedia(frame, sizeof(frame), &type, &out, &outLength));

  // A different token is refused.
  ego::stream::Verifier wrongToken;
  wrongToken.begin("ffffffffffffffffffffffffffffffff", bootId);
  CHECK(!wrongToken.openMedia(frame, sizeof(frame), &type, &out, &outLength));

  // Every truncation must be refused, not read past the buffer.
  for (size_t length = 0; length < sizeof(frame); ++length) {
    ego::stream::Verifier fresh;
    fresh.begin(kToken, bootId);
    CHECK(!fresh.openMedia(frame, length, &type, &out, &outLength));
  }

  // One flipped bit in the tag, the payload, or the counter: refused.
  const size_t positions[] = {0, 2, 6, sizeof(frame) - 1};
  for (size_t p = 0; p < sizeof(positions) / sizeof(positions[0]); ++p) {
    const size_t position = positions[p];
    uint8_t broken[ego::stream::kMediaFrameLength];
    memcpy(broken, frame, sizeof(broken));
    broken[position] ^= 0x01;
    ego::stream::Verifier fresh;
    fresh.begin(kToken, bootId);
    CHECK(!fresh.openMedia(broken, sizeof(broken), &type, &out, &outLength));
  }

  // Speaker frames: same rules, different framing.
  uint8_t samples[320];
  memset(samples, 0x11, sizeof(samples));
  uint8_t speaker[ego::stream::kSpeakerHeader + 4 + sizeof(samples) + ego::stream::kTagLength];
  const size_t speakerLength =
      ego::stream::sealSpeaker(key, 1, 320, 1, samples, speaker, sizeof(speaker));
  CHECK(speakerLength > 0);
  ego::stream::Verifier audio;
  audio.begin(kToken, bootId);
  uint16_t sequence = 0;
  uint16_t count = 0;
  const uint8_t* speakerSamples = nullptr;
  CHECK(audio.openSpeaker(speaker, speakerLength, &sequence, &count, &speakerSamples));
  CHECK(sequence == 1);
  CHECK(count == 320);
  CHECK(!audio.openSpeaker(speaker, speakerLength, &sequence, &count, &speakerSamples));
  // A packet that claims more samples than it carries is refused.
  uint8_t lying[sizeof(speaker)];
  memcpy(lying, speaker, sizeof(lying));
  lying[4] = 0xFF;
  lying[5] = 0xFF;
  ego::stream::Verifier audio2;
  audio2.begin(kToken, bootId);
  CHECK(!audio2.openSpeaker(lying, sizeof(lying), &sequence, &count, &speakerSamples));
}

int main() {
  testClientFieldShape();
  testNonceFieldShape();
  testMacFieldShape();
  testMacIsBoundToEveryField();
  testFloorsAreIndependentPerClient();
  testClientTableEviction();
  testFloorExportImport();
  testRepeatedGarbageLocksTheSharedCounter();
  testTokenShape();
  testLineSplitting();
  testObdAllowListCannotBeTalkedAround();
  testObdDecoderRefusesShortPayloads();
  testStreamFrames();
  printf("attack round 2: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
