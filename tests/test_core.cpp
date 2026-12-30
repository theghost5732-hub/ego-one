// tests/test_core.cpp — native unit tests and fuzzing for ego_core.
//
// Build and run (no ESP32 toolchain needed):
//   g++ -std=c++11 -Wall -Wextra -fsanitize=address,undefined -o /tmp/test_core \
//       tests/test_core.cpp firmware/EGO_One_Alpha_v0_9_0/ego_core.cpp
//   /tmp/test_core
//
// The point of this file: the parser, crypto, router, timers and gesture
// classifier compiled for the ESP32 are the same sources compiled here, so a
// pass here means those code paths are exercised on real inputs.
#include <stdio.h>
#include <string.h>

#include <string>

#include "../firmware/EGO_One_Alpha_v0_9_0/ego_core.h"

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond)                                                          \
  do {                                                                       \
    ++g_checks;                                                              \
    if (!(cond)) {                                                           \
      ++g_failures;                                                          \
      printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);                 \
    }                                                                        \
  } while (0)

static void checkEqualHex(const char* label, const uint8_t* digest, const char* expected) {
  char hex[65];
  ego::toHex(digest, 32, hex);
  ++g_checks;
  if (strcmp(hex, expected) != 0) {
    ++g_failures;
    printf("FAIL %s\n  got      %s\n  expected %s\n", label, hex, expected);
  }
}

static void testSha256() {
  uint8_t digest[32];
  ego::sha256("", 0, digest);
  checkEqualHex("sha256(empty)", digest,
                "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  ego::sha256("abc", 3, digest);
  checkEqualHex("sha256(abc)", digest,
                "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  ego::sha256("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, digest);
  checkEqualHex("sha256(56 bytes)", digest,
                "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
  // Multi-block input with a partial tail exercises the buffering path.
  std::string longInput(1000, 'a');
  ego::sha256(longInput.data(), longInput.size(), digest);
  checkEqualHex("sha256(1000 x a)", digest,
                "41edece42d63e8d9bf515a9ba6932e1c20cbc9f5a5d134645adb5db1b9737ea3");
}

static void testHmac() {
  uint8_t mac[32];
  ego::hmacSha256((const uint8_t*)"key", 3, "The quick brown fox jumps over the lazy dog", 43, mac);
  checkEqualHex("hmac-sha256(rfc4231 case 1)", mac,
                "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8");
  // Long key (>64 bytes) must be hashed first; compare against the digest of
  // the same construction computed with the block size rule.
  uint8_t longKey[100];
  memset(longKey, 0xaa, sizeof(longKey));
  ego::hmacSha256(longKey, sizeof(longKey), "data", 4, mac);
  uint8_t expected[32];
  uint8_t hashedKey[32];
  ego::sha256(longKey, sizeof(longKey), hashedKey);
  ego::hmacSha256(hashedKey, sizeof(hashedKey), "data", 4, expected);
  CHECK(memcmp(mac, expected, 32) == 0);
}

static void testConstantTimeEqual() {
  const uint8_t a[4] = {1, 2, 3, 4};
  const uint8_t b[4] = {1, 2, 3, 4};
  const uint8_t c[4] = {1, 2, 3, 5};
  CHECK(ego::constantTimeEqual(a, b, 4));
  CHECK(!ego::constantTimeEqual(a, c, 4));
  CHECK(!ego::constantTimeEqual(nullptr, b, 4));
}

static void testBase64() {
  char out[64];
  ego::base64Encode((const uint8_t*)"", 0, out, sizeof(out));
  CHECK(strcmp(out, "") == 0);
  ego::base64Encode((const uint8_t*)"f", 1, out, sizeof(out));
  CHECK(strcmp(out, "Zg==") == 0);
  ego::base64Encode((const uint8_t*)"fo", 2, out, sizeof(out));
  CHECK(strcmp(out, "Zm8=") == 0);
  ego::base64Encode((const uint8_t*)"foo", 3, out, sizeof(out));
  CHECK(strcmp(out, "Zm9v") == 0);
  ego::base64Encode((const uint8_t*)"foobar", 6, out, sizeof(out));
  CHECK(strcmp(out, "Zm9vYmFy") == 0);
  // Never overruns a small buffer.
  char tiny[5];
  const size_t written = ego::base64Encode((const uint8_t*)"foobar", 6, tiny, sizeof(tiny));
  CHECK(written < sizeof(tiny));
  CHECK(tiny[written] == '\0');
}

static void testParseCommand() {
  ego::Command command;
  char line[] = "  ROUTER  ASK   claude   \"hi\"  ";
  CHECK(ego::parseCommand(line, strlen(line), command));
  CHECK(strcmp(command.name, "ROUTER") == 0);
  CHECK(command.argCount == 3);
  CHECK(strcmp(command.args[0], "ASK") == 0);
  CHECK(strcmp(command.args[1], "claude") == 0);

  char empty[] = "   ";
  CHECK(!ego::parseCommand(empty, strlen(empty), command));

  char tooMany[] = "A 1 2 3 4 5 6 7 8 9";
  CHECK(!ego::parseCommand(tooMany, strlen(tooMany), command));

  char longName[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ012345";
  CHECK(!ego::parseCommand(longName, strlen(longName), command));

  // Oversized line is refused before any parsing work happens.
  std::string huge(ego::kMaxCommandLen + 1, 'x');
  CHECK(!ego::parseCommand(&huge[0], huge.size(), command));

  // Embedded NUL cannot hide a second command.
  char embedded[] = "PING\0FACE happy";
  CHECK(ego::parseCommand(embedded, sizeof(embedded) - 1, command));
  CHECK(strcmp(command.name, "PING") == 0);
  CHECK(command.argCount == 0);
}

static void testParseNumbers() {
  long value = 0;
  CHECK(ego::parseInt("42", 0, 100, value) && value == 42);
  CHECK(ego::parseInt("-7", -10, 10, value) && value == -7);
  CHECK(!ego::parseInt("101", 0, 100, value));
  CHECK(!ego::parseInt("", 0, 100, value));
  CHECK(!ego::parseInt("12abc", 0, 100, value));
  CHECK(!ego::parseInt(" 12", 0, 100, value));
  CHECK(!ego::parseInt("999999999999999999999", 0, 1000000000L, value));
  CHECK(!ego::parseInt("-", 0, 100, value));
  CHECK(!ego::parseInt("+5", 0, 100, value));

  unsigned long uvalue = 0;
  CHECK(ego::parseUInt("65535", 65535, uvalue) && uvalue == 65535);
  CHECK(!ego::parseUInt("65536", 65535, uvalue));
  CHECK(!ego::parseUInt("-1", 65535, uvalue));
}

static void testParseMacAndHex() {
  uint8_t mac[6];
  CHECK(ego::parseMac("aa:bb:cc:dd:ee:ff", mac));
  CHECK(mac[0] == 0xaa && mac[5] == 0xff);
  CHECK(ego::parseMac("AABBCCDDEEFF", mac));
  CHECK(!ego::parseMac("aa:bb:cc:dd:ee", mac));
  CHECK(!ego::parseMac("zz:bb:cc:dd:ee:ff", mac));

  uint8_t bytes[4];
  CHECK(ego::parseHex("00ff10ab", bytes, 4));
  CHECK(bytes[0] == 0x00 && bytes[1] == 0xff && bytes[2] == 0x10 && bytes[3] == 0xab);
  CHECK(!ego::parseHex("00ff10", bytes, 4));
  CHECK(!ego::parseHex("00ff10zz", bytes, 4));
}

static void testJsonWriter() {
  char buffer[128];
  ego::JsonWriter writer(buffer, sizeof(buffer));
  writer.beginObject();
  writer.key("v");
  writer.string("1.0.0");
  writer.key("ok");
  writer.boolean(true);
  writer.key("n");
  writer.number(-42);
  writer.key("quote");
  writer.string("a\"b\\c");
  writer.endObject();
  CHECK(writer.ok());
  CHECK(strcmp(buffer, "{\"v\":\"1.0.0\",\"ok\":true,\"n\":-42,\"quote\":\"a\\\"b\\\\c\"}") == 0);

  // Overflow must be reported, never silently truncated mid-token.
  char small[12];
  ego::JsonWriter tiny(small, sizeof(small));
  tiny.beginObject();
  tiny.key("long");
  tiny.string("0123456789abcdef");
  tiny.endObject();
  CHECK(!tiny.ok());
  CHECK(strlen(small) < sizeof(small));
}

static void testRouter() {
  ego::RouterState router;
  CHECK(router.providerCount() == 0);
  CHECK(!router.beginRequest(1000, 5000));

  CHECK(router.addProvider("web", "Web bridge", "claude-web", false, true));
  CHECK(router.addProvider("api", "API key", "gpt", true, false));
  CHECK(!router.addProvider("web", "dup", "dup", false, true));
  CHECK(router.providerCount() == 2);
  CHECK(router.currentIndex() == 0);
  CHECK(!router.select("missing", nullptr));
  CHECK(!router.select("api", nullptr));  // unavailable provider is refused
  CHECK(router.select("web", "claude-web-2"));
  CHECK(strcmp(router.current()->model, "claude-web-2") == 0);

  CHECK(router.beginRequest(1000, 5000));
  CHECK(router.status() == ego::RouterStatus::BUSY);
  CHECK(!router.timedOut(5999));
  CHECK(router.timedOut(6000));
  CHECK(router.appendDelta("hello "));
  CHECK(router.appendDelta("world"));
  CHECK(strcmp(router.reply(), "hello world") == 0);
  router.complete();
  CHECK(router.status() == ego::RouterStatus::IDLE);
  CHECK(router.context(0).count() == 1);
  CHECK(strcmp(router.context(0).textAt(0), "hello world") == 0);

  // Reply overflow is a hard error, not a truncated answer.
  CHECK(router.beginRequest(7000, 5000));
  std::string flood(400, 'x');
  CHECK(!router.appendDelta(flood.c_str()));
  CHECK(router.status() == ego::RouterStatus::ERROR);

  // Failover skips unavailable providers and wraps around.
  router.reset();
  router.addProvider("a", "A", "m", false, false);
  router.addProvider("b", "B", "m", false, true);
  router.addProvider("c", "C", "m", false, true);
  CHECK(router.select("b", nullptr));
  CHECK(router.failover());
  CHECK(strcmp(router.current()->id, "c") == 0);
  CHECK(router.failover());
  CHECK(strcmp(router.current()->id, "b") == 0);
  CHECK(router.fallbacks() == 2);

  // Context memory is per provider and bounded.
  for (int i = 0; i < 10; ++i) {
    char text[16];
    snprintf(text, sizeof(text), "msg%d", i);
    router.context(1).push("user", text);
  }
  CHECK(router.context(1).count() == ego::kMaxContextEntries);
  CHECK(strcmp(router.context(1).textAt(ego::kMaxContextEntries - 1), "msg9") == 0);
  CHECK(router.context(2).count() == 0);
}

static void testTimers() {
  ego::TimerStore timers;
  CHECK(timers.add(ego::TimerKind::COUNTDOWN, 1000, 5000, "tea"));
  CHECK(timers.add(ego::TimerKind::REMINDER, 1000, 60000, "call"));
  CHECK(timers.count() == 2);
  CHECK(timers.remainingMs(0, 3000) == 3000);
  ego::TimerSlot fired;
  CHECK(!timers.popDue(5999, fired));
  CHECK(timers.popDue(6000, fired));
  CHECK(strcmp(fired.label, "tea") == 0);
  CHECK(timers.count() == 1);
  CHECK(timers.cancel(0));
  CHECK(timers.count() == 0);
  CHECK(!timers.cancel(0));
  CHECK(!timers.add(ego::TimerKind::COUNTDOWN, 0, 0, "zero"));
  for (int i = 0; i < 6; ++i) {
    char label[8];
    snprintf(label, sizeof(label), "t%d", i);
    timers.add(ego::TimerKind::COUNTDOWN, 0, 1000, label);
  }
  CHECK(timers.count() == 4);  // capacity is enforced
}

static void testMood() {
  ego::MoodEngine mood;
  CHECK(mood.value(1000) == 0);
  mood.setBase(40);
  CHECK(mood.value(1000) == 40);
  mood.impulse(30, 1000, 500);
  CHECK(mood.value(1200) == 70);
  CHECK(mood.value(1600) == 40);
  mood.setBase(200);
  CHECK(mood.base() == 100);
  mood.setBase(-100);
  mood.impulse(-50, 0, 100);
  CHECK(mood.value(50) == -100);  // clamped
}

static void testGestures() {
  ego::GestureDetector detector;
  detector.configure(30, 300, 700);
  // Single tap: press, release, then the window expires without a second tap.
  CHECK(detector.update(true, 100) == ego::Gesture::NONE);
  CHECK(detector.update(true, 140) == ego::Gesture::NONE);
  CHECK(detector.update(false, 200) == ego::Gesture::NONE);
  CHECK(detector.update(false, 240) == ego::Gesture::NONE);

  // Triple tap.
  detector.reset();
  detector.update(true, 1000);
  detector.update(true, 1040);
  detector.update(false, 1100);
  detector.update(false, 1140);
  detector.update(true, 1200);
  detector.update(true, 1240);
  detector.update(false, 1300);
  detector.update(false, 1340);
  CHECK(detector.update(true, 1400) == ego::Gesture::NONE);
  CHECK(detector.update(true, 1440) == ego::Gesture::NONE);
  CHECK(detector.update(false, 1500) == ego::Gesture::NONE);
  CHECK(detector.update(false, 1540) == ego::Gesture::TRIPLE_TAP);

  // Long press fires once.
  detector.reset();
  CHECK(detector.update(true, 2000) == ego::Gesture::NONE);
  CHECK(detector.update(true, 2700) == ego::Gesture::LONG_PRESS);
  CHECK(detector.update(true, 2800) == ego::Gesture::NONE);
  CHECK(detector.update(true, 3000) == ego::Gesture::NONE);
  CHECK(detector.update(false, 3100) == ego::Gesture::NONE);
}

static void testSessions() {
  ego::SessionState session;
  memset(&session, 0, sizeof(session));
  CHECK(ego::sessionAllowed(session, 0));
  ego::sessionFail(session, 1000, 60000);
  CHECK(session.failures == 1);
  CHECK(!ego::sessionAllowed(session, 1500));   // locked for 2 s
  CHECK(ego::sessionAllowed(session, 4000));
  for (int i = 0; i < 8; ++i) ego::sessionFail(session, 5000, 60000);
  CHECK(!ego::sessionAllowed(session, 30000));  // exponential, capped at 60 s
  ego::sessionSuccess(session, 70000);
  CHECK(session.authenticated);
  CHECK(session.failures == 0);
  CHECK(ego::sessionAllowed(session, 70000));
  CHECK(!ego::nonceAcceptable("abc", "abc"));
  CHECK(ego::nonceAcceptable("abd", "abc"));
}

// Deterministic fuzzing of the parser: random bytes, random lengths, plus
// adversarial shapes. Success means no crash, no out-of-bounds read, and any
// accepted command keeps every argument inside the original buffer.
static void testParserFuzz() {
  uint32_t state = 0x12345678u;
  char line[ego::kMaxCommandLen + 8];
  for (int iteration = 0; iteration < 200000; ++iteration) {
    state = state * 1103515245u + 12345u;
    const size_t length = (state >> 16) % sizeof(line);
    for (size_t i = 0; i < length; ++i) {
      state = state * 1103515245u + 12345u;
      const uint8_t byte = (uint8_t)(state >> 16);
      // Bias towards separators and digits so the tokenizer is exercised.
      line[i] = (byte % 7 == 0) ? ' ' : (byte % 11 == 0 ? '\t' : (char)(byte % 128));
    }
    ego::Command command;
    const bool parsed = ego::parseCommand(line, length, command);
    if (!parsed) continue;
    for (size_t a = 0; a < command.argCount; ++a) {
      CHECK(command.args[a] >= line);
      CHECK(command.args[a] < line + length + 1);
    }
  }
  // Adversarial shapes.
  const char* shapes[] = {
      "", " ", "\t\t", "A", "A ", " A", "A 1", "A   1   2", "A\t1\t2\t",
      "A 1 2 3 4 5 6 7 8", "A 1 2 3 4 5 6 7 8 9", "PING", "ROUTER ASK"};
  for (size_t i = 0; i < sizeof(shapes) / sizeof(shapes[0]); ++i) {
    char copy[ego::kMaxCommandLen + 1];
    const size_t length = strlen(shapes[i]);
    memcpy(copy, shapes[i], length);
    ego::Command command;
    ego::parseCommand(copy, length, command);  // result is not the point; safety is
  }
}

int main() {
  testSha256();
  testHmac();
  testConstantTimeEqual();
  testBase64();
  testParseCommand();
  testParseNumbers();
  testParseMacAndHex();
  testJsonWriter();
  testRouter();
  testTimers();
  testMood();
  testGestures();
  testSessions();
  testParserFuzz();
  printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
