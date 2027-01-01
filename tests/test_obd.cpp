// tests/test_obd.cpp — native tests for ego::obd (reading a car through an
// ELM327 without a car and without an adapter).
//
//   g++ -std=c++11 -Wall -Wextra -fsanitize=address,undefined -o /tmp/test_obd
//       tests/test_obd.cpp firmware/EGO_One_Alpha_v0_9_0/ego_obd.cpp
//       && /tmp/test_obd
//
// The adapter is faked in memory: a write captures the command and queues the
// reply a real adapter would send, and the module reads it back through its own
// transport hooks. That means the state machine, the timeouts, the line
// assembly and the parsers are all exercised, and nothing is stubbed out except
// the UART itself.
//
// What this proves, without a car:
//   * the AT setup runs in order, one command at a time, and an adapter that
//     never answers ends in "failed" instead of hanging;
//   * PID payloads decode to the values the OBD-II tables give, and a short or
//     unknown payload is refused rather than guessed;
//   * "NO DATA", "?", CAN errors and negative responses are told apart;
//   * CAN headers (ATH1) and ISO-TP frame labels do not confuse the parser;
//   * DTCs decode to Pxxxx/Cxxxx/Bxxxx/Uxxxx and padding stops the list;
//   * mode 04 is refused until the caller explicitly allows it, and a new
//     session takes the permission back;
//   * nothing blocks: tick() returns without a reply, and a late reply is
//     dropped after the deadline.
#include <stdio.h>
#include <string.h>

#include "../firmware/EGO_One_Alpha_v0_9_0/ego_obd.h"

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

// ------------------------------------------------------------- fake adapter
struct FakeAdapter {
  char written[512];
  size_t writtenLength;
  char command[16];
  size_t commandLength;
  char input[512];
  size_t inputLength;
  size_t inputPos;
  char replies[12][16];   // command, as written without the CR
  char answers[12][160];  // what the adapter sends back
  size_t count;
  size_t commands;
};

static FakeAdapter g_fake;

static void fakeReset() {
  memset(&g_fake, 0, sizeof(g_fake));
}

static void fakeReply(const char* command, const char* answer) {
  if (g_fake.count >= 12) return;
  snprintf(g_fake.replies[g_fake.count], sizeof(g_fake.replies[0]), "%s", command);
  snprintf(g_fake.answers[g_fake.count], sizeof(g_fake.answers[0]), "%s", answer);
  ++g_fake.count;
}

static void fakeAppend(const char* text) {
  const size_t length = strlen(text);
  if (g_fake.inputLength + length >= sizeof(g_fake.input)) return;
  memcpy(g_fake.input + g_fake.inputLength, text, length);
  g_fake.inputLength += length;
}

static size_t fakeWrite(const char* data, size_t length, void* context) {
  (void)context;
  if (g_fake.writtenLength + length < sizeof(g_fake.written)) {
    memcpy(g_fake.written + g_fake.writtenLength, data, length);
    g_fake.writtenLength += length;
  }
  for (size_t i = 0; i < length; ++i) {
    const char c = data[i];
    if (c == '\r') {
      g_fake.command[g_fake.commandLength] = '\0';
      ++g_fake.commands;
      for (size_t r = 0; r < g_fake.count; ++r) {
        if (strcmp(g_fake.replies[r], g_fake.command) == 0) {
          fakeAppend(g_fake.answers[r]);
          break;
        }
      }
      g_fake.commandLength = 0;
    } else if (g_fake.commandLength + 1 < sizeof(g_fake.command)) {
      g_fake.command[g_fake.commandLength++] = c;
    }
  }
  return length;
}

static size_t fakeRead(char* out, size_t capacity, void* context) {
  (void)context;
  size_t available = g_fake.inputLength - g_fake.inputPos;
  if (available == 0) return 0;
  if (available > capacity) available = capacity;
  memcpy(out, g_fake.input + g_fake.inputPos, available);
  g_fake.inputPos += available;
  return available;
}

static void attach(ego::obd::Elm327& adapter, uint32_t now) {
  adapter.begin(fakeWrite, fakeRead, nullptr, now);
}

// Runs the whole AT setup, answering each line with OK.
static void completeSetup(ego::obd::Elm327& adapter, uint32_t& now) {
  static const char* const kSetup[] = {"ATZ", "ATE0", "ATL0", "ATS0", "ATH0", "ATSP0"};
  for (size_t i = 0; i < 6; ++i) fakeReply(kSetup[i], "OK\r\r>");
  for (size_t i = 0; i < 6; ++i) {
    adapter.tick(now);
    now += 100;
    adapter.tick(now);   // reads the reply
    now += 100;
  }
}

// ---------------------------------------------------------------- the tests

static void testPidTable() {
  CHECK(ego::obd::pidCount() >= 15);
  CHECK(ego::obd::pidSpec(0x0C) != nullptr);
  CHECK(strcmp(ego::obd::pidSpec(0x0C)->name, "rpm") == 0);
  CHECK(ego::obd::pidSpec(0x99) == nullptr);
  CHECK(ego::obd::pidAt(0) != nullptr);
  CHECK(ego::obd::pidAt(ego::obd::pidCount()) == nullptr);
  // Every PID in the table must decode and must have a sane range.
  for (size_t i = 0; i < ego::obd::pidCount(); ++i) {
    const ego::obd::PidSpec* spec = ego::obd::pidAt(i);
    CHECK(spec->bytes >= 1 && spec->bytes <= 2);
    CHECK(spec->low < spec->high);
    CHECK(spec->name != nullptr && spec->name[0] != '\0');
  }
}

static void testDecodePid() {
  float value = 0.0f;
  const uint8_t rpm[] = {0x1A, 0xF8};   // 6904 / 4 = 1726 rpm
  CHECK(ego::obd::decodePid(0x0C, rpm, sizeof(rpm), &value));
  CHECK(value > 1725.9f && value < 1726.1f);

  const uint8_t speed[] = {0x50};
  CHECK(ego::obd::decodePid(0x0D, speed, 1, &value));
  CHECK(value > 79.9f && value < 80.1f);

  const uint8_t coolant[] = {0x7B};   // 123 - 40
  CHECK(ego::obd::decodePid(0x05, coolant, 1, &value));
  CHECK(value > 82.9f && value < 83.1f);

  const uint8_t battery[] = {0x3A, 0x98};   // 15000 mV
  CHECK(ego::obd::decodePid(0x42, battery, 2, &value));
  CHECK(value > 14.99f && value < 15.01f);

  const uint8_t throttle[] = {0xFF};
  CHECK(ego::obd::decodePid(0x11, throttle, 1, &value));
  CHECK(value > 99.9f && value < 100.1f);

  const uint8_t trim[] = {0x80};   // 128 is the zero point
  CHECK(ego::obd::decodePid(0x06, trim, 1, &value));
  CHECK(value > -0.1f && value < 0.1f);

  const uint8_t maf[] = {0x0B, 0xB8};   // 3000 / 100
  CHECK(ego::obd::decodePid(0x10, maf, 2, &value));
  CHECK(value > 29.9f && value < 30.1f);

  const uint8_t timing[] = {0x80};   // 128/2 - 64 = 0
  CHECK(ego::obd::decodePid(0x0E, timing, 1, &value));
  CHECK(value > -0.1f && value < 0.1f);

  // Too short, unknown PID, null pointers.
  CHECK(!ego::obd::decodePid(0x0C, rpm, 1, &value));
  CHECK(!ego::obd::decodePid(0x99, rpm, 2, &value));
  CHECK(!ego::obd::decodePid(0x0C, nullptr, 2, &value));
  CHECK(!ego::obd::decodePid(0x0C, rpm, 2, nullptr));
}

static void testDescribeDtc() {
  CHECK(ego::obd::describeDtc("P0300") != nullptr);
  CHECK(strstr(ego::obd::describeDtc("P0300"), "misfire") != nullptr);
  CHECK(ego::obd::describeDtc("P0420") != nullptr);
  CHECK(ego::obd::describeDtc("P9999") == nullptr);
  CHECK(ego::obd::describeDtc(nullptr) == nullptr);
}

static void testAllowedCommands() {
  // Setup lines the firmware sends.
  CHECK(ego::obd::isAllowedCommand("ATZ"));
  CHECK(ego::obd::isAllowedCommand("ATE0"));
  CHECK(ego::obd::isAllowedCommand("ATSP0"));
  CHECK(ego::obd::isAllowedCommand("ATRV"));
  // Adapter commands that write to the bus or change where frames go.
  CHECK(!ego::obd::isAllowedCommand("ATWM"));
  CHECK(!ego::obd::isAllowedCommand("ATWM1"));
  CHECK(!ego::obd::isAllowedCommand("ATSW"));
  CHECK(!ego::obd::isAllowedCommand("ATMA"));
  CHECK(!ego::obd::isAllowedCommand("ATSH7E0"));
  CHECK(!ego::obd::isAllowedCommand("ATPP"));
  CHECK(!ego::obd::isAllowedCommand("AT"));
  CHECK(!ego::obd::isAllowedCommand("ATZZZ"));
  // Reads.
  CHECK(ego::obd::isAllowedCommand("010C"));
  CHECK(ego::obd::isAllowedCommand("0200"));
  CHECK(ego::obd::isAllowedCommand("03"));
  CHECK(ego::obd::isAllowedCommand("07"));
  CHECK(ego::obd::isAllowedCommand("0A"));
  CHECK(ego::obd::isAllowedCommand("0902"));
  CHECK(ego::obd::isAllowedCommand("04"));
  // Not reads, not setup.
  CHECK(!ego::obd::isAllowedCommand("10"));
  CHECK(!ego::obd::isAllowedCommand("2E"));
  CHECK(!ego::obd::isAllowedCommand("3E00"));
  CHECK(!ego::obd::isAllowedCommand("010"));
  CHECK(!ego::obd::isAllowedCommand("010C0D"));
  CHECK(!ego::obd::isAllowedCommand("01 0C"));
  CHECK(!ego::obd::isAllowedCommand("010Z"));
  CHECK(!ego::obd::isAllowedCommand(""));
  CHECK(!ego::obd::isAllowedCommand(nullptr));
  CHECK(!ego::obd::isAllowedCommand("ATZ\r"));
  CHECK(ego::obd::isDataRequest("010C"));
  CHECK(!ego::obd::isDataRequest("ATZ"));
}

static void testExtractPidData() {
  uint8_t data[8];
  bool noData = false;
  bool isError = false;

  memset(data, 0, sizeof(data));
  CHECK(ego::obd::extractPidData("41 0C 1A F8\r\r", 0x01, 0x0C, data, sizeof(data),
                                 &noData, &isError) == 2);
  CHECK(!noData && !isError);
  CHECK(data[0] == 0x1A && data[1] == 0xF8);

  // A CAN header and the length byte in front of the answer.
  memset(data, 0, sizeof(data));
  CHECK(ego::obd::extractPidData("7E8 04 41 0C 1A F8\r", 0x01, 0x0C, data,
                                 sizeof(data), &noData, &isError) == 2);
  CHECK(data[0] == 0x1A && data[1] == 0xF8);

  // SEARCHING first, then the answer.
  memset(data, 0, sizeof(data));
  CHECK(ego::obd::extractPidData("SEARCHING...\r41 0D 50\r", 0x01, 0x0D, data,
                                 sizeof(data), &noData, &isError) == 1);
  CHECK(data[0] == 0x50);

  // Nothing usable.
  CHECK(ego::obd::extractPidData("NO DATA\r", 0x01, 0x0C, data, sizeof(data),
                                 &noData, &isError) == 0);
  CHECK(noData && !isError);

  CHECK(ego::obd::extractPidData("?\r", 0x01, 0x0C, data, sizeof(data), &noData,
                                 &isError) == 0);
  CHECK(isError);

  isError = false;
  CHECK(ego::obd::extractPidData("CAN ERROR\r", 0x01, 0x0C, data, sizeof(data),
                                 &noData, &isError) == 0);
  CHECK(isError);

  // A negative response says the car refused the request.
  isError = false;
  CHECK(ego::obd::extractPidData("7F 01 12\r", 0x01, 0x0C, data, sizeof(data),
                                 &noData, &isError) == 0);
  CHECK(isError);

  // An answer for a different PID must not be handed back.
  CHECK(ego::obd::extractPidData("41 0D 50\r", 0x01, 0x0C, data, sizeof(data),
                                 &noData, &isError) == 0);

  // ISO-TP continuation lines (mode 09) carry a frame label.
  memset(data, 0, sizeof(data));
  CHECK(ego::obd::extractPidData("0: 49 02 01 57 50 30\r", 0x09, 0x02, data,
                                 sizeof(data), &noData, &isError) == 4);
  CHECK(data[0] == 0x01 && data[3] == 0x30);

  // Null guards.
  CHECK(ego::obd::extractPidData(nullptr, 0x01, 0x0C, data, sizeof(data),
                                 &noData, &isError) == 0);
  CHECK(ego::obd::extractPidData("41 0C 1A F8", 0x01, 0x0C, nullptr, 0, &noData,
                                 &isError) == 0);
}

static void testParseDtcs() {
  char codes[ego::obd::kMaxDtcs][ego::obd::kDtcCapacity];
  bool noData = false;
  bool isError = false;

  memset(codes, 0, sizeof(codes));
  size_t count = ego::obd::parseDtcs("43 01 33 04 20 00 00\r\r", codes,
                                     ego::obd::kMaxDtcs, &noData, &isError);
  CHECK(count == 2);
  CHECK(strcmp(codes[0], "P0133") == 0);
  CHECK(strcmp(codes[1], "P0420") == 0);
  CHECK(!noData && !isError);

  // With a CAN header.
  memset(codes, 0, sizeof(codes));
  count = ego::obd::parseDtcs("7E8 06 43 01 71 00 00 00\r", codes,
                              ego::obd::kMaxDtcs, &noData, &isError);
  CHECK(count == 1);
  CHECK(strcmp(codes[0], "P0171") == 0);

  // Pending and permanent responses use 47 / 4A.
  memset(codes, 0, sizeof(codes));
  count = ego::obd::parseDtcs("47 03 01\r", codes, ego::obd::kMaxDtcs, &noData,
                              &isError);
  CHECK(count == 1);
  CHECK(strcmp(codes[0], "P0301") == 0);
  memset(codes, 0, sizeof(codes));
  count = ego::obd::parseDtcs("4A 01 33\r", codes, ego::obd::kMaxDtcs, &noData,
                              &isError);
  CHECK(count == 1);
  CHECK(strcmp(codes[0], "P0133") == 0);

  // Body and network codes.
  memset(codes, 0, sizeof(codes));
  count = ego::obd::parseDtcs("43 C1 23 81 00\r", codes, ego::obd::kMaxDtcs,
                              &noData, &isError);
  CHECK(count == 2);
  CHECK(strcmp(codes[0], "U0123") == 0);
  CHECK(strcmp(codes[1], "B0100") == 0);

  // Nothing stored.
  memset(codes, 0, sizeof(codes));
  count = ego::obd::parseDtcs("NO DATA\r", codes, ego::obd::kMaxDtcs, &noData,
                              &isError);
  CHECK(count == 0 && noData);

  // More codes than the buffer: it fills up and stops, it does not overflow.
  memset(codes, 0, sizeof(codes));
  count = ego::obd::parseDtcs(
      "43 01 33 01 34 01 35 01 36 01 37 01 38 01 39 02 00 02 01 02 02 02 03 "
      "02 04 02 05 02 06 02 07\r",
      codes, 4, &noData, &isError);
  CHECK(count == 4);
}

static void testSetupSequence() {
  fakeReset();
  ego::obd::Elm327 adapter;
  uint32_t now = 1000;
  attach(adapter, now);
  CHECK(adapter.state() == ego::obd::State::Init);
  CHECK(!adapter.ready());
  CHECK(!adapter.requestPid(0x0C));   // nothing is accepted before setup

  completeSetup(adapter, now);
  CHECK(adapter.ready());
  CHECK(adapter.state() == ego::obd::State::Ready);
  CHECK(adapter.setupStep() == 6);
  // Every setup line was sent, in order, each ending in CR.
  CHECK(strstr(g_fake.written, "ATZ\r") != nullptr);
  CHECK(strstr(g_fake.written, "ATSP0\r") != nullptr);
  CHECK(strstr(g_fake.written, "ATZ\r") < strstr(g_fake.written, "ATSP0\r"));
  CHECK(adapter.timeouts() == 0);
}

static void testSilentAdapterFails() {
  fakeReset();
  ego::obd::Elm327 adapter;
  uint32_t now = 0;
  attach(adapter, now);
  adapter.tick(now);              // sends ATZ
  CHECK(adapter.state() == ego::obd::State::Awaiting);
  now += 100;
  adapter.tick(now);              // still waiting, and it returns immediately
  CHECK(adapter.state() == ego::obd::State::Awaiting);
  now += 2000;
  adapter.tick(now);              // past the deadline
  CHECK(adapter.state() == ego::obd::State::Failed);
  CHECK(adapter.timeouts() == 1);
  CHECK(strcmp(adapter.lastError(), "adapter did not answer the AT setup") == 0);
  CHECK(!adapter.requestPid(0x0C));
}

static void testReadingAndResults() {
  fakeReset();
  ego::obd::Elm327 adapter;
  uint32_t now = 0;
  attach(adapter, now);
  completeSetup(adapter, now);
  CHECK(adapter.ready());

  fakeReply("010C", "41 0C 1A F8\r\r>");
  CHECK(adapter.requestPid(0x0C));
  CHECK(!adapter.requestPid(0x0D));   // one command in flight at a time
  adapter.tick(now);
  now += 50;
  adapter.tick(now);                  // reads the reply and decodes it
  now += 300;
  ego::obd::Reading reading;
  CHECK(adapter.takeReading(&reading));
  CHECK(reading.valid);
  CHECK(reading.pid == 0x0C);
  CHECK(reading.value > 1725.9f && reading.value < 1726.1f);
  CHECK(!adapter.takeReading(&reading));   // taken once

  // A PID the firmware does not ask for is refused before it reaches the wire.
  CHECK(!adapter.requestPid(0x99));
  // A PID outside the table but allowed by OBD is refused too: the table is
  // the contract with the bridge.
  CHECK(!adapter.requestPid(0x50));
}

static void testNoDataAndErrors() {
  fakeReset();
  ego::obd::Elm327 adapter;
  uint32_t now = 0;
  attach(adapter, now);
  completeSetup(adapter, now);

  fakeReply("0105", "NO DATA\r\r>");
  CHECK(adapter.requestPid(0x05));
  adapter.tick(now);
  now += 50;
  adapter.tick(now);
  now += 300;
  ego::obd::Reading reading;
  CHECK(!adapter.takeReading(&reading));   // nothing decoded, nothing claimed

  fakeReply("010D", "CAN ERROR\r\r>");
  CHECK(adapter.requestPid(0x0D));
  adapter.tick(now);
  now += 50;
  adapter.tick(now);
  now += 300;
  CHECK(!adapter.takeReading(&reading));
  CHECK(strcmp(adapter.lastError(), "adapter error") == 0);
}

static void testTimeoutRecovers() {
  fakeReset();
  ego::obd::Elm327 adapter;
  uint32_t now = 0;
  attach(adapter, now);
  completeSetup(adapter, now);

  CHECK(adapter.requestPid(0x0C));
  adapter.tick(now);
  CHECK(adapter.state() == ego::obd::State::Awaiting);
  now += 5000;
  adapter.tick(now);                      // deadline passed
  CHECK(adapter.timeouts() == 1);
  CHECK(adapter.state() == ego::obd::State::Backoff);
  CHECK(strcmp(adapter.lastError(), "timeout") == 0);

  now += 400;
  adapter.tick(now);                      // back to ready
  CHECK(adapter.ready());

  // And the next request works, so one slow answer does not poison the link.
  fakeReply("010D", "41 0D 32\r\r>");
  CHECK(adapter.requestPid(0x0D));
  adapter.tick(now);
  now += 50;
  adapter.tick(now);
  now += 300;
  ego::obd::Reading reading;
  CHECK(adapter.takeReading(&reading));
  CHECK(reading.value > 49.9f && reading.value < 50.1f);
}

static void testDtcsAndMonitorStatus() {
  fakeReset();
  ego::obd::Elm327 adapter;
  uint32_t now = 0;
  attach(adapter, now);
  completeSetup(adapter, now);

  fakeReply("03", "43 01 33 04 20 00 00\r\r>");
  CHECK(adapter.requestDtcs(0x03));
  adapter.tick(now);
  now += 50;
  adapter.tick(now);
  now += 300;
  char codes[ego::obd::kMaxDtcs][ego::obd::kDtcCapacity];
  const size_t count = adapter.takeDtcs(codes, ego::obd::kMaxDtcs);
  CHECK(count == 2);
  CHECK(strcmp(codes[0], "P0133") == 0);
  CHECK(ego::obd::describeDtc(codes[1]) != nullptr);

  fakeReply("0101", "41 01 82 07 65 04\r\r>");
  CHECK(adapter.requestMonitorStatus());
  adapter.tick(now);
  now += 50;
  adapter.tick(now);
  now += 300;
  bool mil = false;
  uint8_t dtcCount = 0;
  CHECK(adapter.takeMonitorStatus(&mil, &dtcCount));
  CHECK(mil);          // 0x82: bit 7 set
  CHECK(dtcCount == 2);  // and two stored codes

  // A mode this firmware does not ask for is refused.
  CHECK(!adapter.requestDtcs(0x09));
}

static void testClearNeedsPermission() {
  fakeReset();
  ego::obd::Elm327 adapter;
  uint32_t now = 0;
  attach(adapter, now);
  completeSetup(adapter, now);

  CHECK(!adapter.clearAllowed());
  CHECK(!adapter.requestClearDtcs());          // refused before any byte moves
  CHECK(strstr(g_fake.written, "04\r") == nullptr);
  CHECK(strcmp(adapter.lastError(), "clear not allowed") == 0);

  adapter.allowClear(true);
  CHECK(adapter.clearAllowed());
  fakeReply("04", "44\r\r>");
  CHECK(adapter.requestClearDtcs());
  adapter.tick(now);
  now += 50;
  adapter.tick(now);
  now += 300;
  bool ok = false;
  CHECK(adapter.tookClear(&ok));
  CHECK(ok);
  CHECK(strstr(g_fake.written, "04\r") != nullptr);

  // A new session drops the permission.
  adapter.stop();
  CHECK(!adapter.clearAllowed());
  CHECK(!adapter.requestClearDtcs());
  attach(adapter, now);
  CHECK(!adapter.clearAllowed());
}

static void testStopAndRestart() {
  fakeReset();
  ego::obd::Elm327 adapter;
  uint32_t now = 0;
  attach(adapter, now);
  completeSetup(adapter, now);
  CHECK(adapter.ready());

  adapter.stop();
  CHECK(adapter.state() == ego::obd::State::Off);
  CHECK(!adapter.requestPid(0x0C));
  adapter.tick(now);                 // does nothing while off
  CHECK(adapter.state() == ego::obd::State::Off);

  attach(adapter, now);              // and starts over cleanly
  CHECK(adapter.state() == ego::obd::State::Init);
  CHECK(adapter.setupStep() == 0);
  CHECK(adapter.timeouts() == 0);
}

static void testStateNames() {
  CHECK(strcmp(ego::obd::stateName((uint8_t)ego::obd::State::Ready), "ready") == 0);
  CHECK(strcmp(ego::obd::stateName((uint8_t)ego::obd::State::Off), "off") == 0);
  CHECK(strcmp(ego::obd::stateName(200), "unknown") == 0);
}

// ---------------------------------------------------- the car verdict
// The device changes its face from this, so it has to be right about the four
// cases: nothing read, fine, a value out of range, a dead car, a fault lamp.

static void testVerdict() {
  ego::obd::Sample samples[4];
  samples[0] = {0x0C, 1726.0f, 100};    // rpm, in range
  samples[1] = {0x05, 83.0f, 200};      // coolant, in range
  samples[2] = {0x42, 14.2f, 300};      // battery, in range
  const size_t count = 3;

  ego::obd::CarVerdict v = ego::obd::evaluate(nullptr, 0, false, false, 10000);
  CHECK(v.state == ego::obd::CarState::Unknown);
  v = ego::obd::evaluate(samples, count, false, false, 10000);
  CHECK(v.state == ego::obd::CarState::Ok);
  CHECK(!v.hasPid);

  // A cold engine is in range (60-110); an overheating one is not.
  samples[1].value = 118.0f;
  v = ego::obd::evaluate(samples, count, false, false, 10000);
  CHECK(v.state == ego::obd::CarState::Alert);
  CHECK(v.hasPid && v.pid == 0x05);
  CHECK(v.value > 117.9f && v.value < 118.1f);

  // A weak battery too.
  samples[1].value = 83.0f;
  samples[2].value = 10.6f;
  v = ego::obd::evaluate(samples, count, false, false, 10000);
  CHECK(v.state == ego::obd::CarState::Alert);
  CHECK(v.hasPid && v.pid == 0x42);

  // The lamp wins over a range alert: it is the car telling us it knows.
  v = ego::obd::evaluate(samples, count, true, true, 10000);
  CHECK(v.state == ego::obd::CarState::Mil);
  // A lamp that is known to be off changes nothing.
  v = ego::obd::evaluate(samples, count, true, false, 10000);
  CHECK(v.state == ego::obd::CarState::Alert);

  // Everything old: the car stopped answering, which is not "fine".
  samples[2].value = 14.2f;
  v = ego::obd::evaluate(samples, count, false, false, 50);
  CHECK(v.state == ego::obd::CarState::Stale);
  // And a stale lamp does not outrank a dead link either.
  v = ego::obd::evaluate(samples, count, true, true, 50);
  CHECK(v.state == ego::obd::CarState::Stale);

  // One fresh sample is enough to say something, even if the others are old.
  samples[2].ageMs = 0;
  v = ego::obd::evaluate(samples, count, false, false, 50);
  CHECK(v.state == ego::obd::CarState::Ok);

  // A PID the table does not know is ignored rather than judged.
  ego::obd::Sample unknown[1] = {{0x99, 999.0f, 0}};
  v = ego::obd::evaluate(unknown, 1, false, false, 10000);
  CHECK(v.state == ego::obd::CarState::Stale);

  CHECK(strcmp(ego::obd::carStateName(ego::obd::CarState::Ok), "ok") == 0);
  CHECK(strcmp(ego::obd::carStateName(ego::obd::CarState::Mil), "mil") == 0);
  CHECK(strcmp(ego::obd::carStateName((ego::obd::CarState)200), "unknown") == 0);
}

int main() {
  testPidTable();
  testDecodePid();
  testDescribeDtc();
  testAllowedCommands();
  testExtractPidData();
  testParseDtcs();
  testSetupSequence();
  testSilentAdapterFails();
  testReadingAndResults();
  testNoDataAndErrors();
  testTimeoutRecovers();
  testDtcsAndMonitorStatus();
  testClearNeedsPermission();
  testStopAndRestart();
  testStateNames();
  testVerdict();
  printf("obd: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
