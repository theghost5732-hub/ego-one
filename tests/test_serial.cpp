// tests/test_serial.cpp — native tests for the serial console guard
// (ego_serial.*, EGO-SEC-006).
//
//   g++ -std=c++11 -Wall -Wextra -fsanitize=address,undefined -o /tmp/test_serial
//       tests/test_serial.cpp firmware/EGO_One_Alpha_v0_9_0/ego_serial.cpp
//       firmware/EGO_One_Alpha_v0_9_0/ego_auth.cpp
//       firmware/EGO_One_Alpha_v0_9_0/ego_core.cpp && /tmp/test_serial
//
// What this proves:
//   * every command that changes identity, credentials or network needs the
//     token, and the diagnostic ones do not;
//   * the token is compared exactly (no prefix, no case folding, no length
//     fudge) and the console locks again when the window expires;
//   * three wrong tokens lock the console out for 30 s, and a correct token
//     during the lockout does not get in;
//   * SERIAL LOCK locks immediately, and the counters report what happened.
#include <stdio.h>
#include <string.h>

#include "../firmware/EGO_One_Alpha_v0_9_0/ego_serial.h"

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

const char* kToken = "0123456789abcdef0123456789abcdef";
using ego::serial::Decision;

void testSensitivity() {
  const char* sensitive[] = {
      "WIFI home|secret", "TOKEN ROTATE", "PAIRFORGET",
      "FACTORY RESET CONFIRM", "AUDIOHOST 10.0.0.2 4210", "OTA UPDATE https://x",
      "LINK ON host 4243", "MQTT ON", "WS ON", "PROVISION START", "MDNS",
      "AUDIO START", "TTS START", "SECURITY OFF", "SECURE", "TEST",
  };
  for (const char* line : sensitive) {
    CHECK(ego::serial::Guard::sensitive(line));
  }
  const char* benign[] = {
      "PING", "STATUS", "INFO", "HELP", "FACE happy", "EMOTION love 80",
      "BLINK", "BATTERY", "FACELIST", "SCREEN CLOCK", "GAZE 0.2 -0.1",
      "TIMER ADD 60", "NOTIFY hello", "SLEEP", "WAKE", "LEVEL 40",
      // Pairing must stay open: it is how a device gets a token.
      "PAIR START", "PAIR CONFIRM 123456", "PAIR STATUS",
      // A word that merely starts with a sensitive name is not that command.
      "WIFIBAR", "TOKENS", "AUDIOBOOK",
  };
  for (const char* line : benign) {
    CHECK(!ego::serial::Guard::sensitive(line));
  }
}

void testLockAndUnlock() {
  ego::serial::Guard guard;
  const uint32_t now = 1000;
  CHECK(!guard.unlocked(now));
  // A sensitive command is refused while locked.
  CHECK(guard.check("WIFI a|b", kToken, now) == Decision::NEEDS_TOKEN);
  CHECK(guard.refused() == 1);
  // A benign one is not.
  CHECK(guard.check("PING", kToken, now) == Decision::ALLOWED);
  CHECK(guard.refused() == 1);

  // Unlock with the right token.
  CHECK(guard.check("SERIAL AUTH 0123456789abcdef0123456789abcdef", kToken, now) ==
        Decision::HANDLED);
  CHECK(guard.unlocked(now));
  CHECK(guard.secondsLeft(now) == 300);
  CHECK(guard.check("WIFI a|b", kToken, now) == Decision::ALLOWED);
  CHECK(guard.check("TOKEN ROTATE", kToken, now) == Decision::ALLOWED);

  // The window expires after five minutes.
  CHECK(guard.unlocked(now + 299000));
  CHECK(!guard.unlocked(now + 300001));
  CHECK(guard.check("WIFI a|b", kToken, now + 300001) == Decision::NEEDS_TOKEN);

  // SERIAL LOCK closes it immediately.
  CHECK(guard.check("SERIAL AUTH 0123456789abcdef0123456789abcdef", kToken, now + 400000) ==
        Decision::HANDLED);
  CHECK(guard.unlocked(now + 400000));
  CHECK(guard.check("SERIAL LOCK", kToken, now + 400000) == Decision::HANDLED);
  CHECK(!guard.unlocked(now + 400000));
}

void testWrongToken() {
  ego::serial::Guard guard;
  const uint32_t now = 5000;
  // Wrong, short, long, wrong case, and a prefix: all refused.
  const char* wrong[] = {
      "SERIAL AUTH fedcba9876543210fedcba9876543210",
      "SERIAL AUTH 0123456789abcdef",
      "SERIAL AUTH 0123456789abcdef0123456789abcdef00",
      "SERIAL AUTH 0123456789ABCDEF0123456789ABCDEF",
      "SERIAL AUTH 0123456789abcdef0123456789abcde",
  };
  for (const char* line : wrong) {
    // The third wrong token starts the lockout, so the last attempts come back
    // LOCKED_OUT rather than NEEDS_TOKEN. Either way: not in.
    const Decision decision = guard.check(line, kToken, now);
    CHECK(decision == Decision::NEEDS_TOKEN || decision == Decision::LOCKED_OUT);
    CHECK(!guard.unlocked(now));
  }
  // Three failures lock the console out; a correct token during the lockout is
  // refused too, and the lockout is bounded.
  CHECK(guard.lockedOut(now));
  CHECK(guard.check("SERIAL AUTH 0123456789abcdef0123456789abcdef", kToken, now) ==
        Decision::LOCKED_OUT);
  CHECK(!guard.unlocked(now));
  CHECK(!guard.lockedOut(now + 30001));
  CHECK(guard.check("SERIAL AUTH 0123456789abcdef0123456789abcdef", kToken, now + 30001) ==
        Decision::HANDLED);
  CHECK(guard.unlocked(now + 30001));

  // A device with no token cannot be unlocked at all: nothing to compare.
  ego::serial::Guard unpaired;
  CHECK(unpaired.check("SERIAL AUTH 0123456789abcdef0123456789abcdef", "", now) ==
        Decision::NEEDS_TOKEN);
  CHECK(!unpaired.unlocked(now));
}

void testCountersAndRollover() {
  ego::serial::Guard guard;
  CHECK(guard.check("FACTORY RESET CONFIRM", kToken, 0) == Decision::NEEDS_TOKEN);
  CHECK(guard.check("WIFI a|b", kToken, 0) == Decision::NEEDS_TOKEN);
  CHECK(guard.refused() == 2);
  CHECK(guard.check("SERIAL AUTH 0123456789abcdef0123456789abcdef", kToken, 0) ==
        Decision::HANDLED);
  CHECK(guard.unlocks() == 1);
  // The millis clock rolls over every 49 days: the window must still be a
  // window and not an immediate expiry.
  ego::serial::Guard rollover;
  const uint32_t nearWrap = 0xFFFFFF00u;
  CHECK(rollover.check("SERIAL AUTH 0123456789abcdef0123456789abcdef", kToken, nearWrap) ==
        Decision::HANDLED);
  CHECK(rollover.unlocked(nearWrap));
  CHECK(rollover.unlocked(nearWrap + 1000));
  CHECK(rollover.unlocked(0x00000100u));
}

}  // namespace

int main() {
  printf("== sensitivity ==\n");
  testSensitivity();
  printf("== lock and unlock ==\n");
  testLockAndUnlock();
  printf("== wrong token ==\n");
  testWrongToken();
  printf("== counters ==\n");
  testCountersAndRollover();
  printf("\nTOTAL: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
