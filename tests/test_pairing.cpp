// tests/test_pairing.cpp — native tests for ego::pairing (how a robot becomes
// paired in the first place).
//
//   g++ -std=c++11 -Wall -Wextra -fsanitize=address,undefined -o /tmp/test_pairing
//       tests/test_pairing.cpp firmware/EGO_One_Alpha_v0_9_0/ego_pairing.cpp
//       firmware/EGO_One_Alpha_v0_9_0/ego_auth.cpp
//       firmware/EGO_One_Alpha_v0_9_0/ego_core.cpp && /tmp/test_pairing
//
// What this proves, without a board:
//   * a pairing window shows six digits and nothing else is accepted;
//   * the code expires after 60 s and three wrong codes close the window;
//   * the token is generated on the device from its own RNG and never comes
//     from the caller;
//   * windows are rate-limited (30 s apart, 10 per boot), so six digits cannot
//     be brute-forced at line rate;
//   * a paired device refuses to pair again;
//   * restore() only accepts a well-formed token.
#include <stdio.h>
#include <string.h>

#include "../firmware/EGO_One_Alpha_v0_9_0/ego_auth.h"
#include "../firmware/EGO_One_Alpha_v0_9_0/ego_pairing.h"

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

static uint32_t g_seed = 0x9e3779b9u;
static uint32_t testRandom() {
  g_seed ^= g_seed << 13;
  g_seed ^= g_seed >> 17;
  g_seed ^= g_seed << 5;
  return g_seed;
}

// A window at t=0, with a code that is known to the test.
static const char* openWindow(ego::pairing::Manager& manager, uint32_t now) {
  CHECK(manager.begin(now, testRandom));
  return manager.code();
}

// --------------------------------------------------------------- the window

static void testWindowShowsSixDigits() {
  ego::pairing::Manager manager;
  CHECK(!manager.paired());
  CHECK(manager.state() == ego::pairing::State::UNPAIRED);
  const char* code = openWindow(manager, 0);
  CHECK(strlen(code) == ego::pairing::kCodeLength);
  for (size_t i = 0; i < ego::pairing::kCodeLength; ++i) {
    CHECK(code[i] >= '0' && code[i] <= '9');
  }
  // No leading zero: a display that trims it would show five digits.
  CHECK(code[0] != '0');
  CHECK(manager.state() == ego::pairing::State::AWAITING_CONFIRM);
  CHECK(manager.secondsLeft(0) == 60);
  CHECK(manager.secondsLeft(30000) == 30);
  CHECK(manager.secondsLeft(60000) == 0);
}

static void testWrongCodesCloseTheWindow() {
  ego::pairing::Manager manager;
  openWindow(manager, 0);
  char token[ego::pairing::kTokenCapacity];
  CHECK(manager.confirm("000000", 1000, testRandom, token, sizeof(token)) ==
        ego::pairing::Result::WRONG_CODE);
  CHECK(manager.confirm("111111", 2000, testRandom, token, sizeof(token)) ==
        ego::pairing::Result::WRONG_CODE);
  // Third wrong code closes the window: no more guesses against this code.
  CHECK(manager.confirm("222222", 3000, testRandom, token, sizeof(token)) ==
        ego::pairing::Result::TOO_MANY_ATTEMPTS);
  CHECK(manager.state() == ego::pairing::State::UNPAIRED);
  // Even the right code is refused now: the window is gone.
  CHECK(manager.confirm(manager.code(), 4000, testRandom, token, sizeof(token)) ==
        ego::pairing::Result::NOT_WAITING);
  CHECK(!manager.paired());
}

static void testExpiry() {
  ego::pairing::Manager manager;
  const char* code = openWindow(manager, 1000);
  char expected[ego::pairing::kCodeLength + 1];
  memcpy(expected, code, sizeof(expected));
  char token[ego::pairing::kTokenCapacity];
  // 60 s after the window opened, the code is dead.
  CHECK(manager.confirm(expected, 1000 + ego::pairing::kWindowMs, testRandom, token,
                        sizeof(token)) == ego::pairing::Result::EXPIRED);
  CHECK(!manager.paired());
  CHECK(manager.state() == ego::pairing::State::UNPAIRED);
}

static void testCorrectCodePairs() {
  ego::pairing::Manager manager;
  char expected[ego::pairing::kCodeLength + 1];
  memcpy(expected, openWindow(manager, 0), sizeof(expected));
  char token[ego::pairing::kTokenCapacity];
  CHECK(manager.confirm(expected, 1000, testRandom, token, sizeof(token)) ==
        ego::pairing::Result::OK);
  CHECK(manager.paired());
  CHECK(manager.state() == ego::pairing::State::PAIRED);
  CHECK(strlen(token) == ego::pairing::kTokenLength);
  // The token is exactly what the device will authorize against, and the auth
  // module accepts it as a credential.
  CHECK(ego::auth::isTokenHex(token));
  CHECK(strcmp(token, manager.token()) == 0);
  ego::auth::LanAuth auth;
  CHECK(auth.setToken(manager.token()));
  CHECK(auth.paired());
}

// The token is generated on the device. Two devices with different RNG streams
// produce different tokens even with the same code, and nothing the caller
// passes in becomes part of the token.
static void testTokenComesFromTheDeviceRng() {
  ego::pairing::Manager first;
  ego::pairing::Manager second;
  char codeA[ego::pairing::kCodeLength + 1];
  char codeB[ego::pairing::kCodeLength + 1];
  memcpy(codeA, openWindow(first, 0), sizeof(codeA));
  memcpy(codeB, openWindow(second, 0), sizeof(codeB));
  char tokenA[ego::pairing::kTokenCapacity];
  char tokenB[ego::pairing::kTokenCapacity];
  CHECK(first.confirm(codeA, 0, testRandom, tokenA, sizeof(tokenA)) == ego::pairing::Result::OK);
  CHECK(second.confirm(codeB, 0, testRandom, tokenB, sizeof(tokenB)) == ego::pairing::Result::OK);
  CHECK(strcmp(tokenA, tokenB) != 0);
  // 128 bits, all hex: the credential is not derived from the six digits.
  CHECK(strlen(tokenA) == 32);
  for (size_t i = 0; i < 32; ++i) {
    CHECK((tokenA[i] >= '0' && tokenA[i] <= '9') || (tokenA[i] >= 'a' && tokenA[i] <= 'f'));
  }
}

// A caller that sends a token of its own gets nowhere: confirm() only takes a
// code, and the token comes back from the device.
static void testCallerCannotChooseTheToken() {
  ego::pairing::Manager manager;
  char code[ego::pairing::kCodeLength + 1];
  memcpy(code, openWindow(manager, 0), sizeof(code));
  char token[ego::pairing::kTokenCapacity];
  const char* attempt = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
  // The only string input is the code; there is no API that accepts a token
  // from outside except restore(), which is the NVS path. A token-shaped
  // string is not even a guess: it is the wrong length, so it is BAD_INPUT and
  // does not count against the three attempts.
  CHECK(manager.confirm(attempt, 0, testRandom, token, sizeof(token)) ==
        ego::pairing::Result::BAD_INPUT);
  CHECK(!manager.paired());
}

static void testTooManyWindows() {
  ego::pairing::Manager manager;
  uint32_t now = 0;
  int opened = 0;
  for (int i = 0; i < 40; ++i) {
    if (manager.begin(now, testRandom)) ++opened;
    now += ego::pairing::kMinWindowGapMs;
  }
  printf("pairing: %d windows opened in 40 attempts spaced 30 s apart\n", opened);
  CHECK(opened == (int)ego::pairing::kMaxWindowsPerHour);
  CHECK(!manager.begin(now, testRandom));
  CHECK(manager.cooldownMs(now) == 0xffffffffu);
}

static void testWindowGap() {
  ego::pairing::Manager manager;
  CHECK(manager.cooldownMs(0) == 0);
  CHECK(manager.begin(0, testRandom));
  // A second window inside 30 s is refused: a stranger cannot keep a window
  // open by asking again, and an attacker cannot restart the attempt counter.
  CHECK(!manager.begin(1000, testRandom));
  CHECK(!manager.begin(ego::pairing::kMinWindowGapMs - 1, testRandom));
  CHECK(manager.cooldownMs(1000) == ego::pairing::kMinWindowGapMs - 1000);
  CHECK(manager.begin(ego::pairing::kMinWindowGapMs, testRandom));
}

static void testPairedDeviceRefusesToPairAgain() {
  ego::pairing::Manager manager;
  char code[ego::pairing::kCodeLength + 1];
  memcpy(code, openWindow(manager, 0), sizeof(code));
  char token[ego::pairing::kTokenCapacity];
  CHECK(manager.confirm(code, 0, testRandom, token, sizeof(token)) == ego::pairing::Result::OK);
  // No new window, and a confirm is refused as already paired.
  CHECK(!manager.begin(100000, testRandom));
  CHECK(manager.confirm(code, 100000, testRandom, token, sizeof(token)) ==
        ego::pairing::Result::ALREADY_PAIRED);
  // forget() is the serial-only reset; after it the device can pair again.
  manager.forget();
  CHECK(!manager.paired());
  CHECK(manager.begin(200000, testRandom));
}

static void testRestore() {
  ego::pairing::Manager manager;
  CHECK(!manager.restore(""));
  CHECK(!manager.restore("0123456789abcdef0123456789abcde"));     // 31
  CHECK(!manager.restore("0123456789abcdef0123456789abcdeg"));    // not hex
  CHECK(!manager.paired());
  CHECK(manager.restore("0123456789abcdef0123456789abcdef"));
  CHECK(manager.paired());
  CHECK(strcmp(manager.token(), "0123456789abcdef0123456789abcdef") == 0);
}

static void testBadInput() {
  ego::pairing::Manager manager;
  char code[ego::pairing::kCodeLength + 1];
  memcpy(code, openWindow(manager, 0), sizeof(code));
  char small[8];
  char token[ego::pairing::kTokenCapacity];
  // The output buffer must hold 32 characters plus a NUL.
  CHECK(manager.confirm(code, 0, testRandom, small, sizeof(small)) ==
        ego::pairing::Result::BAD_INPUT);
  CHECK(manager.confirm(code, 0, testRandom, nullptr, 0) == ego::pairing::Result::BAD_INPUT);
  // A short or long code is malformed, not a wrong guess: it does not count
  // against the three attempts.
  CHECK(manager.confirm("12345", 0, testRandom, token, sizeof(token)) ==
        ego::pairing::Result::BAD_INPUT);
  CHECK(manager.confirm("1234567", 0, testRandom, token, sizeof(token)) ==
        ego::pairing::Result::BAD_INPUT);
  CHECK(manager.state() == ego::pairing::State::AWAITING_CONFIRM);
  // The real code still works after those two malformed attempts.
  CHECK(manager.confirm(code, 0, testRandom, token, sizeof(token)) == ego::pairing::Result::OK);
}

static void testCancel() {
  ego::pairing::Manager manager;
  char code[ego::pairing::kCodeLength + 1];
  memcpy(code, openWindow(manager, 0), sizeof(code));
  manager.cancel();
  CHECK(manager.state() == ego::pairing::State::UNPAIRED);
  char token[ego::pairing::kTokenCapacity];
  CHECK(manager.confirm(code, 0, testRandom, token, sizeof(token)) ==
        ego::pairing::Result::NOT_WAITING);
}

int main() {
  testWindowShowsSixDigits();
  testWrongCodesCloseTheWindow();
  testExpiry();
  testCorrectCodePairs();
  testTokenComesFromTheDeviceRng();
  testCallerCannotChooseTheToken();
  testTooManyWindows();
  testWindowGap();
  testPairedDeviceRefusesToPairAgain();
  testRestore();
  testBadInput();
  testCancel();
  printf("pairing: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
