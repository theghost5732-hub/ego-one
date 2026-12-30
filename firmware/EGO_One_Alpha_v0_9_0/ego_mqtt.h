// ego_mqtt.h — minimal MQTT 3.1.1 client packets + reconnect backoff.
//
// Portable C++11: the encoder, the strict decoder and the backoff are unit
// tested on a PC (tests/test_mqtt.cpp) and used unchanged on the ESP32, where
// the socket is a TLS connection (WiFiClientSecure with a pinned root CA).
//
// Only QoS 0 is used: status telemetry and commands on a home LAN do not need
// redelivery, and QoS 1/2 would add state the firmware does not need.
//
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#ifndef EGO_MQTT_H
#define EGO_MQTT_H

#include <stddef.h>
#include <stdint.h>

namespace ego {
namespace mqtt {

constexpr size_t kMaxTopicLength = 96;
constexpr size_t kMaxPayloadLength = 384;
constexpr size_t kMaxPacketLength = kMaxTopicLength + kMaxPayloadLength + 8;

enum class PacketType : uint8_t {
  CONNECT = 1,
  CONNACK = 2,
  PUBLISH = 3,
  PUBACK = 4,
  SUBSCRIBE = 8,
  SUBACK = 9,
  PINGREQ = 12,
  PINGRESP = 13,
  DISCONNECT = 14
};

struct Buffer {
  uint8_t* data;
  size_t capacity;
  size_t length;
  bool overflow;
};

void bufferInit(Buffer& buffer, uint8_t* data, size_t capacity);
bool putByte(Buffer& buffer, uint8_t value);
bool putU16(Buffer& buffer, uint16_t value);
bool putBytes(Buffer& buffer, const uint8_t* data, size_t length);
bool putString(Buffer& buffer, const char* text);
// MQTT "remaining length" varint (1..4 bytes).
bool putRemainingLength(Buffer& buffer, size_t value);
bool readRemainingLength(const uint8_t* data, size_t available, size_t& value, size_t& consumed);

// Packet builders. Return the packet length, or 0 when the input does not fit.
size_t buildConnect(uint8_t* out, size_t capacity, const char* clientId, const char* user,
                    const char* password, uint16_t keepAliveSeconds);
size_t buildPublish(uint8_t* out, size_t capacity, const char* topic, const char* payload,
                    bool retain);
size_t buildSubscribe(uint8_t* out, size_t capacity, const char* topic, uint8_t packetId);
size_t buildPingReq(uint8_t* out, size_t capacity);
size_t buildDisconnect(uint8_t* out, size_t capacity);

struct Publish {
  char topic[kMaxTopicLength + 1];
  char payload[kMaxPayloadLength + 1];
  size_t payloadLength;
};

// Decodes one incoming packet. Returns false on a malformed packet: wrong type,
// truncated body, oversized topic or payload, or a remaining length that does
// not match the bytes present. `consumed` is the number of bytes to drop from
// the stream.
bool decodePacket(const uint8_t* data, size_t available, PacketType& type, Publish& publish,
                  size_t& consumed, uint8_t& returnCode);

// Deterministic exponential backoff with a cap, so reconnect storms are bounded.
class Backoff {
 public:
  Backoff(uint32_t initialMs, uint32_t maxMs);
  uint32_t next();     // current delay, then grows
  void reset();
  uint32_t current() const { return currentMs_; }
  uint8_t attempts() const { return attempts_; }

 private:
  uint32_t initialMs_;
  uint32_t maxMs_;
  uint32_t currentMs_;
  uint8_t attempts_;
};

}  // namespace mqtt
}  // namespace ego

#endif  // EGO_MQTT_H
