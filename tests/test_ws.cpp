// tests/test_ws.cpp — native tests for the WebSocket handshake and frame codec.
//   g++ -std=c++11 -Wall -Wextra -fsanitize=address,undefined -o /tmp/test_ws \
//       tests/test_ws.cpp firmware/EGO_One_Alpha_v0_9_0/ego_ws.cpp \
//       firmware/EGO_One_Alpha_v0_9_0/ego_core.cpp && /tmp/test_ws
#include <stdio.h>
#include <string.h>

#include "../firmware/EGO_One_Alpha_v0_9_0/ego_core.h"
#include "../firmware/EGO_One_Alpha_v0_9_0/ego_ws.h"

static int g_failures = 0;
static int g_checks = 0;
#define CHECK(cond)                                                  \
  do {                                                               \
    ++g_checks;                                                      \
    if (!(cond)) {                                                   \
      ++g_failures;                                                  \
      printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);         \
    }                                                                \
  } while (0)

using namespace ego::ws;

static void testSha1() {
  uint8_t digest[20];
  char hex[41];
  sha1("abc", 3, digest);
  ego::toHex(digest, 20, hex);
  CHECK(strcmp(hex, "a9993e364706816aba3e25717850c26c9cd0d89d") == 0);
  sha1("", 0, digest);
  ego::toHex(digest, 20, hex);
  CHECK(strcmp(hex, "da39a3ee5e6b4b0d3255bfef95601890afd80709") == 0);
  sha1("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, digest);
  ego::toHex(digest, 20, hex);
  CHECK(strcmp(hex, "84983e441c3bd26ebaae4aa1f95129e5e54670f1") == 0);
}

static void testHandshake() {
  // RFC 6455 section 1.3 example.
  const char* key = "dGhlIHNhbXBsZSBub25jZQ==";
  CHECK(verifyAccept(key, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo="));
  CHECK(!verifyAccept(key, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo!"));

  const uint8_t randomBytes[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
  char generated[kKeyBase64Length + 1];
  CHECK(makeKey(randomBytes, generated));
  CHECK(strlen(generated) == kKeyBase64Length);
  CHECK(strcmp(generated, "AAECAwQFBgcICQoLDA0ODw==") == 0);
  CHECK(!verifyAccept(generated, ""));

  char request[256];
  const size_t length = buildHandshake(request, sizeof(request), "ego-one.local", "/robot", key, 443);
  CHECK(length > 100);
  CHECK(strstr(request, "GET /robot HTTP/1.1\r\n") != nullptr);
  CHECK(strstr(request, "Host: ego-one.local:443\r\n") != nullptr);
  CHECK(strstr(request, "Upgrade: websocket\r\n") != nullptr);
  CHECK(strstr(request, "Sec-WebSocket-Version: 13\r\n") != nullptr);
  // Bad inputs are refused, never emitted half-built.
  CHECK(buildHandshake(request, sizeof(request), "", "/robot", key, 443) == 0);
  CHECK(buildHandshake(request, sizeof(request), "host", "", key, 443) == 0);
  CHECK(buildHandshake(request, sizeof(request), "host", "/x", "short", 443) == 0);
  char tiny[16];
  CHECK(buildHandshake(tiny, sizeof(tiny), "host", "/x", key, 443) == 0);
}

static void testFrameRoundTrip() {
  uint8_t buffer[600];
  const char* text = "{\"cmd\":\"STATUS\"}";
  const size_t length = encodeFrame(buffer, sizeof(buffer), Opcode::TEXT, text, strlen(text),
                                    0xDEADBEEF);
  CHECK(length == strlen(text) + 2 + 4);
  CHECK((buffer[0] & 0x0f) == 0x1);
  CHECK((buffer[1] & 0x80) != 0);  // client frames are masked

  Frame frame;
  size_t consumed = 0;
  CHECK(decodeFrame(buffer, length, frame, consumed));
  CHECK(frame.opcode == Opcode::TEXT);
  CHECK(frame.final);
  CHECK(frame.masked);
  CHECK(strcmp(frame.payload, text) == 0);
  CHECK(consumed == length);

  // 126-byte payload uses the 16-bit length form.
  char big[200];
  memset(big, 'a', 150);
  big[150] = '\0';
  const size_t bigLength = encodeFrame(buffer, sizeof(buffer), Opcode::TEXT, big, 150, 1);
  CHECK(bigLength == 150 + 4 + 4);
  CHECK(decodeFrame(buffer, bigLength, frame, consumed));
  CHECK(frame.payloadLength == 150);

  // Oversized payload and control-frame limits are refused.
  char huge[kMaxFramePayload + 2];
  memset(huge, 'x', sizeof(huge) - 1);
  huge[sizeof(huge) - 1] = '\0';
  CHECK(encodeFrame(buffer, sizeof(buffer), Opcode::TEXT, huge, kMaxFramePayload + 1, 1) == 0);
  CHECK(encodeFrame(buffer, sizeof(buffer), Opcode::PING, big, 150, 1) == 0);

  // Pong and close frames round trip.
  CHECK(encodeFrame(buffer, sizeof(buffer), Opcode::PONG, "hi", 2, 7) > 0);
  CHECK(decodeFrame(buffer, 8, frame, consumed));
  CHECK(frame.opcode == Opcode::PONG);
  CHECK(strcmp(frame.payload, "hi") == 0);
}

static void testDecodeRejects() {
  Frame frame;
  size_t consumed = 0;
  // Truncated payload.
  const uint8_t truncated[] = {0x81, 0x05, 'a', 'b'};
  CHECK(!decodeFrame(truncated, sizeof(truncated), frame, consumed));
  // Reserved opcode.
  const uint8_t reserved[] = {0x83, 0x00};
  CHECK(!decodeFrame(reserved, sizeof(reserved), frame, consumed));
  // Fragmented (FIN=0).
  const uint8_t fragmented[] = {0x01, 0x01, 'a'};
  CHECK(!decodeFrame(fragmented, sizeof(fragmented), frame, consumed));
  // Control frame with FIN=0.
  const uint8_t badPing[] = {0x09, 0x00};
  CHECK(!decodeFrame(badPing, sizeof(badPing), frame, consumed));
  // 64-bit length far beyond the buffer.
  const uint8_t hugeLength[] = {0x81, 0x7F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  CHECK(!decodeFrame(hugeLength, sizeof(hugeLength), frame, consumed));
  // Server frame that claims to be masked but has no mask key.
  const uint8_t shortMask[] = {0x81, 0x81, 'a'};
  CHECK(!decodeFrame(shortMask, sizeof(shortMask), frame, consumed));
}

static void testFuzz() {
  uint32_t state = 0x1234abcd;
  uint8_t data[128];
  for (int iteration = 0; iteration < 200000; ++iteration) {
    state = state * 1664525u + 1013904223u;
    const size_t length = (state >> 16) % sizeof(data);
    for (size_t i = 0; i < length; ++i) {
      state = state * 1664525u + 1013904223u;
      data[i] = (uint8_t)(state >> 16);
    }
    Frame frame;
    size_t consumed = 0;
    if (decodeFrame(data, length, frame, consumed)) CHECK(consumed <= length);
  }
}

int main() {
  testSha1();
  testHandshake();
  testFrameRoundTrip();
  testDecodeRejects();
  testFuzz();
  printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
