// tests/test_link.cpp — native tests for the framing and reconnect policy of the
// TLS control link (ego_link.*).
//
//   g++ -std=c++11 -Wall -Wextra -fsanitize=address,undefined -o /tmp/test_link
//       tests/test_link.cpp firmware/EGO_One_Alpha_v0_9_0/ego_link.cpp && /tmp/test_link
//
// The TLS transport itself is tested end to end from Python
// (dashboard/tests/test_link_tls.py), which starts the real server with real
// certificates. What can be tested without a socket is here:
//
//   * a byte stream is split into lines, CRLF tolerated, empty lines ignored;
//   * a line longer than the 192-byte ceiling is dropped whole, never truncated
//     into something that could parse as a command, and the next line still
//     arrives intact;
//   * NUL bytes and control characters do not break framing;
//   * a byte-at-a-time stream (a TLS record split across reads) frames the same
//     as one big write;
//   * backoff doubles, caps, resets, and refuses a plaintext configuration.
#include <stdio.h>
#include <string.h>

#include <string>
#include <vector>

#include "../firmware/EGO_One_Alpha_v0_9_0/ego_link.h"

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

std::vector<std::string> g_lines;

void collect(const char* line, void* context) {
  (void)context;
  g_lines.push_back(std::string(line));
}

void feedString(ego::link::Framer& framer, const char* text) {
  framer.feed((const uint8_t*)text, strlen(text), collect, nullptr);
}

void testFraming() {
  ego::link::Framer framer;
  g_lines.clear();
  feedString(framer, "PING\nAUTH2 b1 1 aa PING\n");
  CHECK(g_lines.size() == 2);
  CHECK(g_lines[0] == "PING");
  CHECK(g_lines[1] == "AUTH2 b1 1 aa PING");

  // CRLF, empty lines and a trailing line without a newline.
  g_lines.clear();
  framer.reset();
  feedString(framer, "ONE\r\n\r\nTWO\nTHREE");
  CHECK(g_lines.size() == 2);
  CHECK(g_lines[0] == "ONE");
  CHECK(g_lines[1] == "TWO");
  CHECK(framer.pending() == 5);   // "THREE" is still waiting for its newline
  feedString(framer, "\n");
  CHECK(g_lines.size() == 3);
  CHECK(g_lines[2] == "THREE");

  // A line split across reads frames exactly like one write.
  g_lines.clear();
  framer.reset();
  for (const char* piece : {"AU", "TH2 b1 ", "42 abc", "def STATUS\n"}) {
    feedString(framer, piece);
  }
  CHECK(g_lines.size() == 1);
  CHECK(g_lines[0] == "AUTH2 b1 42 abcdef STATUS");
}

void testOverlongLine() {
  ego::link::Framer framer;
  g_lines.clear();
  std::string longLine(ego::link::kMaxLine + 40, 'A');
  feedString(framer, longLine.c_str());
  feedString(framer, "\nPING\n");
  // The long line is gone; the next line is intact.
  CHECK(g_lines.size() == 1);
  CHECK(g_lines[0] == "PING");
  CHECK(framer.dropped() == 1);

  // A line of exactly the ceiling is accepted.
  g_lines.clear();
  framer.reset();
  std::string exact(ego::link::kMaxLine, 'B');
  feedString(framer, exact.c_str());
  feedString(framer, "\n");
  CHECK(g_lines.size() == 1);
  CHECK(g_lines[0].size() == ego::link::kMaxLine);

  // A long line followed immediately by another line in the same read: the
  // second one is not swallowed by the overflow.
  g_lines.clear();
  framer.reset();
  std::string burst = longLine + "\nSECURE\n";
  feedString(framer, burst.c_str());
  CHECK(g_lines.size() == 1);
  CHECK(g_lines[0] == "SECURE");
}

void testBinaryNoise() {
  ego::link::Framer framer;
  g_lines.clear();
  uint8_t noise[256];
  for (size_t i = 0; i < sizeof(noise); ++i) noise[i] = (uint8_t)(i * 7 + 1);
  framer.feed(noise, sizeof(noise), collect, nullptr);   // must not crash
  CHECK(framer.pending() <= ego::link::kMaxLine);

  // A NUL inside a line drops that line: nothing can be smuggled past the
  // parser by truncating it, and the next line is unaffected.
  g_lines.clear();
  framer.reset();
  const uint8_t withNul[] = {'A', 0x00, 'B', '\n', 'P', 'I', 'N', 'G', '\n'};
  framer.feed(withNul, sizeof(withNul), collect, nullptr);
  CHECK(g_lines.size() == 1);
  CHECK(g_lines[0] == "PING");
  CHECK(framer.dropped() >= 1);
}

void testBackoff() {
  ego::link::Backoff backoff;
  backoff.configure(1000, 8000);
  CHECK(backoff.ready(0));
  backoff.recordFailure(0);
  CHECK(backoff.nextDelayMs() == 1000);
  CHECK(!backoff.ready(999));
  CHECK(backoff.ready(1000));
  backoff.recordFailure(1000);
  CHECK(backoff.nextDelayMs() == 2000);
  for (int i = 0; i < 10; ++i) backoff.recordFailure(1000);
  CHECK(backoff.nextDelayMs() == 8000);   // capped, not 1024 s
  backoff.recordSuccess();
  CHECK(backoff.nextDelayMs() == 0);
  CHECK(backoff.ready(0));

  // Wrap-safe: the millis clock rolls over every 49 days.
  ego::link::Backoff rollover;
  rollover.configure(2000, 60000);
  rollover.recordFailure(0xFFFFFF00u);
  CHECK(!rollover.ready(0xFFFFFF00u));
  CHECK(rollover.ready(0x00000700u));
}

void testConfig() {
  CHECK(!ego::link::configValid(false, "bridge.local", 4243));   // never plaintext
  CHECK(!ego::link::configValid(true, nullptr, 4243));
  CHECK(!ego::link::configValid(true, "", 4243));
  CHECK(!ego::link::configValid(true, "bridge.local", 0));
  CHECK(!ego::link::configValid(true, "0.0.0.0", 4243));
  CHECK(!ego::link::configValid(true, "example.com", 4243));
  CHECK(!ego::link::configValid(true, "abc", 4243));
  CHECK(ego::link::configValid(true, "bridge.local", 4243));
  CHECK(ego::link::configValid(true, "192.168.1.20", 4243));
}

}  // namespace

int main() {
  printf("== framing ==\n");
  testFraming();
  printf("== overlong lines ==\n");
  testOverlongLine();
  printf("== binary noise ==\n");
  testBinaryNoise();
  printf("== backoff ==\n");
  testBackoff();
  printf("== config ==\n");
  testConfig();
  printf("\nTOTAL: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
