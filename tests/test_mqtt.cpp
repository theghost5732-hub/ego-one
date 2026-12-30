// tests/test_mqtt.cpp — native tests for the MQTT 3.1.1 packet codec and backoff.
//   g++ -std=c++11 -Wall -Wextra -fsanitize=address,undefined \
//       -o /tmp/test_mqtt tests/test_mqtt.cpp \
//       firmware/EGO_One_Alpha_v0_9_0/ego_mqtt.cpp && /tmp/test_mqtt
#include <stdio.h>
#include <string.h>

#include "../firmware/EGO_One_Alpha_v0_9_0/ego_mqtt.h"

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

using namespace ego::mqtt;

static void testConnect() {
  uint8_t packet[128];
  const size_t length = buildConnect(packet, sizeof(packet), "ego-one", nullptr, nullptr, 30);
  CHECK(length > 12);
  CHECK((packet[0] >> 4) == (uint8_t)PacketType::CONNECT);
  // Remaining length must match the body that follows.
  size_t value = 0, consumed = 0;
  CHECK(readRemainingLength(packet + 1, length - 1, value, consumed));
  CHECK(consumed + 1 + value == length);
  // Protocol name "MQTT" and level 4 appear at the start of the body.
  CHECK(memcmp(packet + 1 + consumed, "\x00\x04MQTT\x04", 7) == 0);

  // With credentials the flags and both strings are present.
  const size_t withAuth = buildConnect(packet, sizeof(packet), "ego-one", "user", "pass", 60);
  CHECK(withAuth > length);
  CHECK((packet[1 + consumed + 7] & 0xC0) == 0xC0);

  // A client id that cannot fit is refused instead of truncated.
  char huge[400];
  memset(huge, 'a', sizeof(huge) - 1);
  huge[sizeof(huge) - 1] = '\0';
  CHECK(buildConnect(packet, sizeof(packet), huge, nullptr, nullptr, 30) == 0);
  // A too-small output buffer is refused.
  uint8_t tiny[4];
  CHECK(buildConnect(tiny, sizeof(tiny), "ego-one", nullptr, nullptr, 30) == 0);
}

static void testPublishRoundTrip() {
  uint8_t packet[512];
  const size_t length = buildPublish(packet, sizeof(packet), "ego/status", "{\"heap\":42}", true);
  CHECK(length > 10);
  CHECK((packet[0] >> 4) == (uint8_t)PacketType::PUBLISH);
  CHECK((packet[0] & 0x01) == 1);  // retain

  PacketType type;
  Publish publish;
  size_t consumed = 0;
  uint8_t code = 0;
  CHECK(decodePacket(packet, length, type, publish, consumed, code));
  CHECK(type == PacketType::PUBLISH);
  CHECK(strcmp(publish.topic, "ego/status") == 0);
  CHECK(strcmp(publish.payload, "{\"heap\":42}") == 0);
  CHECK(consumed == length);

  // Topic and payload limits are enforced, never silently cut.
  char longTopic[kMaxTopicLength + 2];
  memset(longTopic, 't', sizeof(longTopic) - 1);
  longTopic[sizeof(longTopic) - 1] = '\0';
  CHECK(buildPublish(packet, sizeof(packet), longTopic, "x", false) == 0);
  char longPayload[kMaxPayloadLength + 2];
  memset(longPayload, 'p', sizeof(longPayload) - 1);
  longPayload[sizeof(longPayload) - 1] = '\0';
  CHECK(buildPublish(packet, sizeof(packet), "t", longPayload, false) == 0);
  CHECK(buildPublish(packet, sizeof(packet), "", "x", false) == 0);
}

static void testDecodeRejects() {
  PacketType type;
  Publish publish;
  size_t consumed = 0;
  uint8_t code = 0;

  // Truncated body: claims 10 bytes, only 3 present.
  const uint8_t truncated[] = {0x30, 0x0A, 0x00, 0x01, 'a'};
  CHECK(!decodePacket(truncated, sizeof(truncated), type, publish, consumed, code));

  // Remaining length with the continuation bit set forever.
  const uint8_t badLength[] = {0x30, 0x80, 0x80, 0x80, 0x80, 0x01};
  CHECK(!decodePacket(badLength, sizeof(badLength), type, publish, consumed, code));

  // Unknown packet type 0.
  const uint8_t zeroType[] = {0x00, 0x00};
  CHECK(!decodePacket(zeroType, sizeof(zeroType), type, publish, consumed, code));

  // Publish with QoS 1 is refused (we only speak QoS 0).
  const uint8_t qos1[] = {0x32, 0x05, 0x00, 0x01, 'a', 'h', 'i'};
  CHECK(!decodePacket(qos1, sizeof(qos1), type, publish, consumed, code));

  // Publish whose topic length runs past the packet end.
  const uint8_t badTopic[] = {0x30, 0x04, 0x00, 0x09, 'a', 'b'};
  CHECK(!decodePacket(badTopic, sizeof(badTopic), type, publish, consumed, code));

  // Empty topic is invalid.
  const uint8_t emptyTopic[] = {0x30, 0x02, 0x00, 0x00};
  CHECK(!decodePacket(emptyTopic, sizeof(emptyTopic), type, publish, consumed, code));

  // Payload longer than the firmware buffer is refused, not truncated.
  uint8_t big[600];
  big[0] = 0x30;
  size_t offset = 1;
  Buffer buffer;
  bufferInit(buffer, big + 1, sizeof(big) - 1);
  putRemainingLength(buffer, 2 + 1 + (kMaxPayloadLength + 10));
  putU16(buffer, 1);
  putByte(buffer, 'a');
  for (size_t i = 0; i < kMaxPayloadLength + 10; ++i) putByte(buffer, 'x');
  offset = 1 + buffer.length;
  CHECK(!decodePacket(big, offset, type, publish, consumed, code));
}

static void testConnAckAndPing() {
  PacketType type;
  Publish publish;
  size_t consumed = 0;
  uint8_t code = 0;
  const uint8_t connack[] = {0x20, 0x02, 0x00, 0x00};
  CHECK(decodePacket(connack, sizeof(connack), type, publish, consumed, code));
  CHECK(type == PacketType::CONNACK);
  CHECK(code == 0);
  CHECK(consumed == sizeof(connack));

  const uint8_t rejected[] = {0x20, 0x02, 0x00, 0x05};
  CHECK(decodePacket(rejected, sizeof(rejected), type, publish, consumed, code));
  CHECK(code == 5);  // not authorised

  const uint8_t pingresp[] = {0xD0, 0x00};
  CHECK(decodePacket(pingresp, sizeof(pingresp), type, publish, consumed, code));
  CHECK(type == PacketType::PINGRESP);

  // CONNACK with a wrong length is malformed.
  const uint8_t badConnack[] = {0x20, 0x03, 0x00, 0x00, 0x00};
  CHECK(!decodePacket(badConnack, sizeof(badConnack), type, publish, consumed, code));

  uint8_t packet[8];
  CHECK(buildPingReq(packet, sizeof(packet)) == 2);
  CHECK(packet[0] == 0xC0);
  CHECK(buildDisconnect(packet, sizeof(packet)) == 2);
  CHECK(packet[0] == 0xE0);
  CHECK(buildSubscribe(packet, sizeof(packet), "ego/cmd", 7) == 0);  // too small
  const size_t sub = buildSubscribe(packet, sizeof(packet), "ego/cmd", 7);
  CHECK(sub == 0);
  uint8_t big[64];
  const size_t subscribe = buildSubscribe(big, sizeof(big), "ego/cmd", 7);
  CHECK(subscribe > 8);
  CHECK((big[0] >> 4) == (uint8_t)PacketType::SUBSCRIBE);
  CHECK((big[0] & 0x0f) == 0x02);  // required reserved bits
}

static void testBackoff() {
  Backoff backoff(1000, 8000);
  CHECK(backoff.next() == 1000);
  CHECK(backoff.next() == 2000);
  CHECK(backoff.next() == 4000);
  CHECK(backoff.next() == 8000);
  CHECK(backoff.next() == 8000);  // capped
  CHECK(backoff.attempts() == 5);
  backoff.reset();
  CHECK(backoff.next() == 1000);
  CHECK(backoff.attempts() == 1);

  Backoff tiny(0, 0);  // defaults, never zero delays
  CHECK(tiny.next() >= 1000);
}

// Fuzz the decoder: random bytes must never crash or over-read.
static void testDecodeFuzz() {
  uint32_t state = 0xdeadbeef;
  uint8_t data[64];
  for (int iteration = 0; iteration < 200000; ++iteration) {
    state = state * 1664525u + 1013904223u;
    const size_t length = (state >> 16) % sizeof(data);
    for (size_t i = 0; i < length; ++i) {
      state = state * 1664525u + 1013904223u;
      data[i] = (uint8_t)(state >> 16);
    }
    PacketType type;
    Publish publish;
    size_t consumed = 0;
    uint8_t code = 0;
    if (decodePacket(data, length, type, publish, consumed, code)) {
      CHECK(consumed <= length);
    }
  }
}

int main() {
  testConnect();
  testPublishRoundTrip();
  testDecodeRejects();
  testConnAckAndPing();
  testBackoff();
  testDecodeFuzz();
  printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
