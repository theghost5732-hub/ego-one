// tests/test_auth.cpp — native tests for ego::auth (the code that authorizes
// every command on the robot).
//
//   g++ -std=c++11 -Wall -Wextra -fsanitize=address,undefined -o /tmp/test_auth
//       tests/test_auth.cpp firmware/EGO_One_Alpha_v0_9_0/ego_auth.cpp
//       firmware/EGO_One_Alpha_v0_9_0/ego_core.cpp && /tmp/test_auth
//
// What this proves, without a board:
//   * a token is accepted only when it is exactly 32 hex characters;
//   * AUTH2 <nonce> <hmac> <command> is accepted only when the MAC verifies
//     over nonce||' '||command with the device's own token;
//   * the token never has to appear in the line (v1.5.2), and the v1.5.1 AUTH
//     form is refused unless the caller allows legacy (USB serial only);
//   * the nonce must be canonical (digits, no leading zero) and strictly
//     greater than the last accepted one: 0 of 1000 replays get through;
//   * a forged line cannot consume a nonce and make the real host look stale;
//   * the per-source lockout throttles the noisy address and leaves every
//     other address alone.
#include <stdio.h>
#include <string.h>

#include <string>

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

static const char* kToken = "0123456789abcdef0123456789abcdef";
static const char* kOtherToken = "fedcba9876543210fedcba9876543210";

static std::string macFor(const char* token, const std::string& client,
                          const std::string& nonce, const std::string& command) {
  ego::auth::LanAuth helper;
  helper.setToken(token);
  uint8_t mac[ego::auth::kMacLength];
  if (!helper.expectedMac(client.c_str(), nonce.c_str(), command.c_str(), mac)) return "";
  static const char kHex[] = "0123456789abcdef";
  std::string out;
  for (size_t i = 0; i < ego::auth::kMacLength; ++i) {
    out.push_back(kHex[mac[i] >> 4]);
    out.push_back(kHex[mac[i] & 0x0F]);
  }
  return out;
}

static std::string frame(const char* token, const std::string& client,
                         const std::string& nonce, const std::string& command) {
  return "AUTH2 " + client + " " + nonce + " " + macFor(token, client, nonce, command) +
         " " + command;
}

// --------------------------------------------------------------- token shape

static void testTokenShape() {
  ego::auth::LanAuth auth;
  CHECK(!auth.paired());
  CHECK(!auth.setToken(""));
  CHECK(!auth.setToken("0123456789abcdef0123456789abcde"));     // 31 chars
  CHECK(!auth.setToken("0123456789abcdef0123456789abcdef0"));   // 33 chars
  CHECK(!auth.setToken("0123456789abcdef0123456789abcdeg"));    // not hex
  CHECK(!auth.setToken("0123456789abcdef0123456789abcde "));    // trailing space
  CHECK(!auth.paired());
  CHECK(auth.setToken(kToken));
  CHECK(auth.paired());
  CHECK(strcmp(auth.token(), kToken) == 0);
  auth.clearToken();
  CHECK(!auth.paired());
}

// ------------------------------------------------------------- AUTH2 accept

static void testAuth2Accepted() {
  ego::auth::LanAuth auth;
  auth.setToken(kToken);
  const std::string line = frame(kToken, "b1", "1", "FACE HAPPY");
  const char* command = nullptr;
  CHECK(auth.authorizeLine(line.c_str(), 0, &command) == ego::auth::Result::OK);
  CHECK(command != nullptr);
  CHECK(command != nullptr && strcmp(command, "FACE HAPPY") == 0);
  // commandOut points inside the caller's line, never a copy.
  CHECK(command >= line.c_str() && command < line.c_str() + line.size() + 1);
  CHECK(auth.clientFloor(0xb1) == 1);
  CHECK(auth.hasFloor(0xb1));

  // Commands with spaces, punctuation and an empty tail survive intact.
  const std::string notify = frame(kToken, "b1", "2", "NOTIFY hello, world!");
  CHECK(auth.authorizeLine(notify.c_str(), 0, &command) == ego::auth::Result::OK);
  CHECK(command != nullptr && strcmp(command, "NOTIFY hello, world!") == 0);
}

static void testTokenIsNotInTheLine() {
  ego::auth::LanAuth auth;
  auth.setToken(kToken);
  const std::string line = frame(kToken, "b1", "7", "STATE IDLE");
  CHECK(line.find(kToken) == std::string::npos);
  const char* command = nullptr;
  CHECK(auth.authorizeLine(line.c_str(), 0, &command) == ego::auth::Result::OK);
}

// ------------------------------------------------------------ AUTH2 refusals

static void testAuth2Refusals() {
  ego::auth::LanAuth auth;
  auth.setToken(kToken);
  const char* command = nullptr;

  // MAC made with a different token.
  const std::string wrongKey = frame(kOtherToken, "b1", "5", "FACE HAPPY");
  CHECK(auth.authorizeLine(wrongKey.c_str(), 0, &command) ==
        ego::auth::Result::BAD_MAC);
  CHECK(command == nullptr);
  CHECK(auth.clientFloor(0xb1) == 0);   // a forged line must not consume the nonce

  // MAC over a different command than the one in the line.
  const std::string swapped =
      "AUTH2 b1 5 " + macFor(kToken, "b1", "5", "FACE SAD") + " FACE HAPPY";
  CHECK(auth.authorizeLine(swapped.c_str(), 0, &command) ==
        ego::auth::Result::BAD_MAC);

  // MAC over a different nonce than the one in the line.
  const std::string shifted =
      "AUTH2 b1 6 " + macFor(kToken, "b1", "5", "FACE HAPPY") + " FACE HAPPY";
  CHECK(auth.authorizeLine(shifted.c_str(), 0, &command) ==
        ego::auth::Result::BAD_MAC);

  // Truncated, oversized and non-hex MACs are malformed, not crashes.
  const std::string mac = macFor(kToken, "b1", "8", "PING");
  CHECK(auth.authorizeLine(("AUTH2 b1 8 " + mac.substr(0, 63) + " PING").c_str(), 0,
                           &command) == ego::auth::Result::MALFORMED);
  CHECK(auth.authorizeLine(("AUTH2 b1 8 " + mac + "0 PING").c_str(), 0, &command) ==
        ego::auth::Result::MALFORMED);
  auth.reset();   // the five failures above locked the channel for 2 s
  std::string nonHex = mac;
  nonHex[3] = 'z';
  CHECK(auth.authorizeLine(("AUTH2 b1 8 " + nonHex + " PING").c_str(), 0, &command) ==
        ego::auth::Result::MALFORMED);

  // Uppercase hex is the same 32 bytes: accepted.
  std::string upper = mac;
  for (size_t i = 0; i < upper.size(); ++i) {
    if (upper[i] >= 'a' && upper[i] <= 'f') upper[i] = (char)(upper[i] - 'a' + 'A');
  }
  CHECK(auth.authorizeLine(("AUTH2 b1 8 " + upper + " PING").c_str(), 0, &command) ==
        ego::auth::Result::OK);

  // Structure: missing pieces, extra spaces, empty command.
  auth.reset();
  CHECK(auth.authorizeLine("AUTH2", 0, &command) == ego::auth::Result::MALFORMED);
  CHECK(auth.authorizeLine("AUTH2 9", 0, &command) == ego::auth::Result::MALFORMED);
  CHECK(auth.authorizeLine("AUTH2 9 ", 0, &command) == ego::auth::Result::MALFORMED);
  CHECK(auth.authorizeLine(
            ("AUTH2  b1 9 " + macFor(kToken, "b1", "9", "PING") + " PING").c_str(), 0,
            &command) == ego::auth::Result::MALFORMED);
  CHECK(auth.authorizeLine(("AUTH2 b1 9 " + macFor(kToken, "b1", "9", "") + " ").c_str(), 0,
                           &command) == ego::auth::Result::MALFORMED);
  CHECK(auth.authorizeLine(nullptr, 0, &command) == ego::auth::Result::MALFORMED);
}

static void testNonceMustBeCanonical() {
  ego::auth::LanAuth auth;
  auth.setToken(kToken);
  const char* command = nullptr;
  // "007" and "7" would be two packets with one MAC input; only the canonical
  // spelling is allowed.
  const std::string padded = frame(kToken, "b1", "007", "PING");
  CHECK(auth.authorizeLine(padded.c_str(), 0, &command) ==
        ego::auth::Result::MALFORMED);
  CHECK(auth.authorizeLine(("AUTH2 b1 -1 " + macFor(kToken, "b1", "-1", "PING") + " PING").c_str(),
                           0, &command) == ego::auth::Result::MALFORMED);
  CHECK(auth.authorizeLine(("AUTH2 b1 1e3 " + macFor(kToken, "b1", "1e3", "PING") + " PING").c_str(),
                           0, &command) == ego::auth::Result::MALFORMED);
  // 11 digits is past the field width.
  const std::string longNonce = "12345678901";
  CHECK(auth.authorizeLine(
            ("AUTH2 b1 " + longNonce + " " + macFor(kToken, "b1", longNonce, "PING") + " PING")
                .c_str(),
            0, &command) == ego::auth::Result::MALFORMED);
  // "0" is canonical and valid for the first command.
  CHECK(auth.authorizeLine(frame(kToken, "b1", "0", "PING").c_str(), 0, &command) ==
        ego::auth::Result::OK);
}

// -------------------------------------------------------------------- replay

static void testReplayIsRefused() {
  ego::auth::LanAuth auth;
  auth.setToken(kToken);
  const char* command = nullptr;
  const std::string line = frame(kToken, "b1", "100", "FACE HAPPY");
  CHECK(auth.authorizeLine(line.c_str(), 0, &command) == ego::auth::Result::OK);
  // The identical packet, a thousand times: every one is a replay.
  int accepted = 0;
  for (int i = 0; i < 1000; ++i) {
    const char* inner = nullptr;
    if (auth.authorizeLine(line.c_str(), 0, &inner) == ego::auth::Result::OK) ++accepted;
  }
  CHECK(accepted == 0);
  // A lower nonce is a replay too, even with a valid MAC. (The 1000 refusals
  // above locked the channel; reset clears the lock and keeps the floor.)
  auth.reset();
  const std::string older = frame(kToken, "b1", "99", "FACE HAPPY");
  CHECK(auth.authorizeLine(older.c_str(), 0, &command) == ego::auth::Result::REPLAY);
  // The next one is fine.
  CHECK(auth.authorizeLine(frame(kToken, "b1", "101", "PING").c_str(), 0, &command) ==
        ego::auth::Result::OK);
}

static void testNonceFloorSurvivesReboot() {
  // The sketch restores the floors from NVS in setup(); this is that restore.
  ego::auth::LanAuth auth;
  auth.setToken(kToken);
  auth.setClientFloor(0xb1, 500);
  const char* command = nullptr;
  CHECK(auth.authorizeLine(frame(kToken, "b1", "500", "PING").c_str(), 0, &command) ==
        ego::auth::Result::REPLAY);
  CHECK(auth.authorizeLine(frame(kToken, "b1", "501", "PING").c_str(), 0, &command) ==
        ego::auth::Result::OK);
  // reset() (a reconnect) keeps the floor; clearToken() is the only reset.
  auth.reset();
  CHECK(auth.authorizeLine(frame(kToken, "b1", "501", "PING").c_str(), 0, &command) ==
        ego::auth::Result::REPLAY);
  CHECK(auth.authorizeLine(frame(kToken, "b1", "502", "PING").c_str(), 0, &command) ==
        ego::auth::Result::OK);
}

// --------------------------------------------------------- legacy AUTH form

static void testLegacyFormIsSerialOnly() {
  ego::auth::LanAuth auth;
  auth.setToken(kToken);
  const char* command = nullptr;
  const std::string legacy = std::string("AUTH ") + kToken + " 42 FACE HAPPY";

  // Network default: refused. This is the v1.5.1 envelope that put the token
  // in every packet.
  CHECK(auth.authorizeLine(legacy.c_str(), 0, &command) ==
        ego::auth::Result::MISSING_TOKEN);
  CHECK(command == nullptr);

  // USB serial: still parsed, so an old tool that pastes a line keeps working.
  CHECK(auth.authorizeLine(legacy.c_str(), 0, &command, true) == ego::auth::Result::OK);
  CHECK(command != nullptr && strcmp(command, "FACE HAPPY") == 0);

  // A bare command with no envelope is refused on both paths.
  CHECK(auth.authorizeLine("FACE HAPPY", 0, &command) ==
        ego::auth::Result::MISSING_TOKEN);
  CHECK(auth.authorizeLine("FACE HAPPY", 0, &command, true) ==
        ego::auth::Result::MISSING_TOKEN);

  // An unpaired device answers nothing but PAIR, and that is the sketch's rule;
  // the module itself reports NOT_PAIRED for any line.
  ego::auth::LanAuth blank;
  CHECK(blank.authorizeLine(legacy.c_str(), 0, &command, true) ==
        ego::auth::Result::NOT_PAIRED);
  CHECK(blank.authorizeLine(frame(kToken, "b1", "1", "PING").c_str(), 0, &command) ==
        ego::auth::Result::NOT_PAIRED);
}

// -------------------------------------------------------------- lockout math

static void testGlobalLockout() {
  ego::auth::LanAuth auth;
  auth.setToken(kToken);
  const char* command = nullptr;
  for (uint32_t i = 0; i < 4; ++i) {
    CHECK(auth.authorizeLine(("AUTH2 b1 1 " + std::string(64, 'a') + " PING").c_str(), 0,
                             &command) == ego::auth::Result::BAD_MAC);
  }
  CHECK(!auth.locked(0));
  CHECK(auth.authorizeLine(("AUTH2 b1 1 " + std::string(64, 'a') + " PING").c_str(), 0,
                           &command) == ego::auth::Result::BAD_MAC);
  // Fifth failure: the channel locks for 2 s.
  CHECK(auth.locked(0));
  CHECK(auth.authorizeLine(frame(kToken, "b1", "5", "PING").c_str(), 0, &command) ==
        ego::auth::Result::LOCKED);
  CHECK(auth.authorizeLine(frame(kToken, "b1", "5", "PING").c_str(), 2100, &command) ==
        ego::auth::Result::OK);
}

static void testPerSourceLockout() {
  ego::auth::SourceLimiter limiter;
  const uint32_t attacker = 0xC0A80199;   // 192.168.1.153
  const uint32_t owner = 0xC0A8010A;      // 192.168.1.10
  CHECK(limiter.allow(attacker, 0));
  CHECK(limiter.allow(owner, 0));

  for (int i = 0; i < 5; ++i) limiter.recordFailure(attacker, 0);
  CHECK(!limiter.allow(attacker, 0));
  // The owner is untouched: this is the whole point of the per-source table.
  CHECK(limiter.allow(owner, 0));
  CHECK(limiter.failures(owner) == 0);
  CHECK(limiter.lockedSources(0) == 1);

  // Backoff: 2 s after the fifth failure, 4 s after the sixth, capped at 30 s.
  CHECK(limiter.allow(attacker, 1999) == false);
  CHECK(limiter.allow(attacker, 2001));
  limiter.recordFailure(attacker, 2001);
  CHECK(!limiter.allow(attacker, 5000));
  CHECK(limiter.allow(attacker, 2001 + 4000 + 1));
  for (int i = 0; i < 12; ++i) limiter.recordFailure(attacker, 20000);
  CHECK(!limiter.allow(attacker, 20000 + 29000));
  CHECK(limiter.allow(attacker, 20000 + 30000 + 1));

  // A success clears that source only.
  limiter.recordSuccess(attacker);
  CHECK(limiter.allow(attacker, 20000 + 30000 + 2));
  CHECK(limiter.failures(attacker) == 0);
}

static void testSourceTableIsBounded() {
  ego::auth::SourceLimiter limiter;
  // 40 distinct addresses against 8 slots: no allocation, no overflow, and the
  // table never reports more locked sources than it has slots.
  for (uint32_t i = 0; i < 40; ++i) {
    const uint32_t source = 0x0A000001u + i;
    for (int j = 0; j < 5; ++j) limiter.recordFailure(source, i);
  }
  CHECK(limiter.lockedSources(39) <= ego::auth::SourceLimiter::kSlots);
  limiter.clear();
  CHECK(limiter.lockedSources(39) == 0);
  CHECK(limiter.allow(0x0A000001u, 39));
}

// ------------------------------------------------------ per-client floors

static void testClientsKeepSeparateFloors() {
  // The defect this fixes: one counter for every host, so the phone's next
  // command was refused because the PC bridge's counter was ahead.
  ego::auth::LanAuth auth;
  auth.setToken(kToken);
  const char* command = nullptr;
  CHECK(auth.authorizeLine(frame(kToken, "b1", "900", "FACE HAPPY").c_str(), 0, &command) ==
        ego::auth::Result::OK);
  // The phone's counter is far behind the PC's, and its command still runs.
  CHECK(auth.authorizeLine(frame(kToken, "a1", "5", "STATE THINKING").c_str(), 0,
                           &command) == ego::auth::Result::OK);
  CHECK(auth.clientFloor(0xb1) == 900);
  CHECK(auth.clientFloor(0xa1) == 5);
  // Each client still cannot replay its own frames.
  CHECK(auth.authorizeLine(frame(kToken, "b1", "900", "FACE HAPPY").c_str(), 0, &command) ==
        ego::auth::Result::REPLAY);
  CHECK(auth.authorizeLine(frame(kToken, "a1", "5", "STATE THINKING").c_str(), 0,
                           &command) == ego::auth::Result::REPLAY);
  // A captured PC frame relabelled as the phone fails: the client id is inside
  // the MAC.
  std::string stolen = frame(kToken, "b1", "901", "FACE HAPPY");
  stolen.replace(6, 2, "a1");
  CHECK(auth.authorizeLine(stolen.c_str(), 0, &command) == ego::auth::Result::BAD_MAC);
  // Export and import round-trip, which is how the floors survive a reboot.
  char text[96];
  const size_t length = auth.exportFloors(text, sizeof(text));
  CHECK(length > 0);
  ego::auth::LanAuth restored;
  restored.setToken(kToken);
  CHECK(restored.importFloors(text) == 2);
  CHECK(restored.clientFloor(0xb1) == 900);
  CHECK(restored.clientFloor(0xa1) == 5);
  CHECK(restored.authorizeLine(frame(kToken, "b1", "900", "FACE HAPPY").c_str(), 0,
                               &command) == ego::auth::Result::REPLAY);
}

// -------------------------------------------------------- save throttle rule

static void testNonceSaveThrottle() {
  using namespace ego::auth;
  // Nothing accepted since the last write: no write.
  CHECK(!nonceSaveDue(0, 60000, 5000));
  // 64 commands since the last write: write, regardless of the clock.
  CHECK(nonceSaveDue(64, 0, 5000));
  // No write since boot: the first accepted command is saved at once.
  CHECK(nonceSaveDue(1, 0, 0));
  // Fewer than 64, but 30 s of wall time: write.
  CHECK(nonceSaveDue(1, 35000, 5000));
  // Fewer than 64 and less than 30 s: wait.
  CHECK(!nonceSaveDue(1, 34999, 5000));
  // The stride constant is the documented one.
  CHECK(kNonceSaveStride == 64);
  CHECK(kNonceSaveIntervalMs == 30000);
}

// --------------------------------------------------------------------- fuzz

static uint32_t g_seed = 0x12345678;
static uint32_t nextRandom() {
  g_seed ^= g_seed << 13;
  g_seed ^= g_seed >> 17;
  g_seed ^= g_seed << 5;
  return g_seed;
}

static void testFuzz() {
  ego::auth::LanAuth auth;
  auth.setToken(kToken);
  char line[ego::auth::kMaxLine + 1];
  for (int round = 0; round < 20000; ++round) {
    const size_t length = nextRandom() % ego::auth::kMaxLine;
    for (size_t i = 0; i < length; ++i) {
      const uint32_t r = nextRandom();
      line[i] = (r & 0x80) ? (char)(0x20 + (r % 0x5F)) : (char)("0123456789ABC"[r % 13]);
    }
    line[length] = '\0';
    const char* command = nullptr;
    const ego::auth::Result result = auth.authorizeLine(line, 0, &command);
    // Whatever happens, an accepted line must point inside the buffer.
    if (result == ego::auth::Result::OK) {
      CHECK(command >= line && command <= line + length);
    }
  }
}


// EGO-SEC-008: the boot epoch is inside every MAC. A command captured in one
// boot must not verify in the next, even with the same token and a fresh nonce.
void testBootEpochIsBoundToTheMac() {
  ego::auth::LanAuth auth;
  CHECK(auth.setToken(kToken));
  auth.setBootEpoch(7);

  // The MAC the device expects at epoch 7...
  uint8_t mac7[ego::auth::kMacLength];
  CHECK(auth.expectedMac("b1", "10", "STATUS", mac7));

  // ...is not the MAC it expected at epoch 6.
  ego::auth::LanAuth previousBoot;
  CHECK(previousBoot.setToken(kToken));
  previousBoot.setBootEpoch(6);
  uint8_t mac6[ego::auth::kMacLength];
  CHECK(previousBoot.expectedMac("b1", "10", "STATUS", mac6));
  CHECK(memcmp(mac6, mac7, ego::auth::kMacLength) != 0);

  // A frame captured at epoch 6 and replayed at epoch 7 is refused, with a
  // nonce that would otherwise be fresh.
  char mac6Hex[ego::auth::kMacHexLength + 1];
  ego::auth::encodeHex(mac6, ego::auth::kMacLength, mac6Hex);
  CHECK(auth.authorizeHmac("b1", "10", mac6Hex, "STATUS", 0) ==
        ego::auth::Result::BAD_MAC);
  // The right epoch with a fresh nonce is accepted.
  char mac7Hex[ego::auth::kMacHexLength + 1];
  ego::auth::encodeHex(mac7, ego::auth::kMacLength, mac7Hex);
  CHECK(auth.authorizeHmac("b1", "10", mac7Hex, "STATUS", 0) == ego::auth::Result::OK);

  // A whole AUTH2 line carries the same rule: the epoch is not on the wire, it
  // is what the device is running now.
  ego::auth::LanAuth lineAuth;
  CHECK(lineAuth.setToken(kToken));
  lineAuth.setBootEpoch(9);
  char line[160];
  uint8_t mac9[ego::auth::kMacLength];
  CHECK(lineAuth.expectedMac("b1", "1", "PING", mac9));
  char mac9Hex[ego::auth::kMacHexLength + 1];
  ego::auth::encodeHex(mac9, ego::auth::kMacLength, mac9Hex);
  snprintf(line, sizeof(line), "AUTH2 b1 1 %s PING", mac9Hex);
  const char* inner = nullptr;
  CHECK(lineAuth.authorizeLine(line, 0, &inner, false) == ego::auth::Result::OK);
  CHECK(inner != nullptr && strcmp(inner, "PING") == 0);

  // The same line at a later boot: the epoch changed, the MAC no longer covers
  // it, and the line is refused before the nonce is even looked at.
  ego::auth::LanAuth laterBoot;
  CHECK(laterBoot.setToken(kToken));
  laterBoot.setBootEpoch(10);
  CHECK(laterBoot.authorizeLine(line, 0, &inner, false) == ego::auth::Result::BAD_MAC);
}

int main() {
  testTokenShape();
  testAuth2Accepted();
  testTokenIsNotInTheLine();
  testAuth2Refusals();
  testNonceMustBeCanonical();
  testReplayIsRefused();
  testNonceFloorSurvivesReboot();
  testLegacyFormIsSerialOnly();
  testGlobalLockout();
  testPerSourceLockout();
  testSourceTableIsBounded();
  testNonceSaveThrottle();
  testClientsKeepSeparateFloors();
  testFuzz();
  printf("== boot epoch ==\n");
  testBootEpochIsBoundToTheMac();

  printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
