// ego_mqtt.cpp — see ego_mqtt.h.
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#include "ego_mqtt.h"

#include <string.h>

namespace ego {
namespace mqtt {
namespace {

bool readString(const uint8_t* data, size_t available, size_t& offset, char* out,
                size_t capacity, size_t& outLength) {
  if (offset + 2 > available) return false;
  const size_t length = ((size_t)data[offset] << 8) | data[offset + 1];
  offset += 2;
  if (offset + length > available) return false;
  if (length + 1 > capacity) return false;
  if (out != nullptr) {
    memcpy(out, data + offset, length);
    out[length] = '\0';
  }
  offset += length;
  outLength = length;
  return true;
}

}  // namespace

void bufferInit(Buffer& buffer, uint8_t* data, size_t capacity) {
  buffer.data = data;
  buffer.capacity = capacity;
  buffer.length = 0;
  buffer.overflow = false;
}

bool putByte(Buffer& buffer, uint8_t value) {
  if (buffer.length + 1 > buffer.capacity) {
    buffer.overflow = true;
    return false;
  }
  buffer.data[buffer.length++] = value;
  return true;
}

bool putU16(Buffer& buffer, uint16_t value) {
  return putByte(buffer, (uint8_t)(value >> 8)) && putByte(buffer, (uint8_t)(value & 0xff));
}

bool putBytes(Buffer& buffer, const uint8_t* data, size_t length) {
  if (data == nullptr) return false;
  if (buffer.length + length > buffer.capacity) {
    buffer.overflow = true;
    return false;
  }
  memcpy(buffer.data + buffer.length, data, length);
  buffer.length += length;
  return true;
}

bool putString(Buffer& buffer, const char* text) {
  if (text == nullptr) return false;
  const size_t length = strlen(text);
  if (length > 0xffff) return false;
  return putU16(buffer, (uint16_t)length) && putBytes(buffer, (const uint8_t*)text, length);
}

bool putRemainingLength(Buffer& buffer, size_t value) {
  if (value > 268435455u) return false;
  do {
    uint8_t byte = (uint8_t)(value % 128u);
    value /= 128u;
    if (value > 0) byte |= 0x80;
    if (!putByte(buffer, byte)) return false;
  } while (value > 0);
  return true;
}

bool readRemainingLength(const uint8_t* data, size_t available, size_t& value, size_t& consumed) {
  value = 0;
  consumed = 0;
  size_t multiplier = 1;
  for (size_t i = 0; i < 4; ++i) {
    if (i >= available) return false;
    const uint8_t byte = data[i];
    value += (size_t)(byte & 0x7f) * multiplier;
    ++consumed;
    if ((byte & 0x80) == 0) return true;
    multiplier *= 128;
  }
  return false;  // more than four length bytes is malformed
}

static size_t finishPacket(Buffer& body, uint8_t* out, size_t capacity, uint8_t header) {
  if (body.overflow) return 0;
  Buffer packet;
  bufferInit(packet, out, capacity);
  if (!putByte(packet, header)) return 0;
  if (!putRemainingLength(packet, body.length)) return 0;
  if (!putBytes(packet, body.data, body.length)) return 0;
  return packet.length;
}

size_t buildConnect(uint8_t* out, size_t capacity, const char* clientId, const char* user,
                    const char* password, uint16_t keepAliveSeconds) {
  if (out == nullptr || clientId == nullptr) return 0;
  uint8_t scratch[kMaxPacketLength];
  Buffer body;
  bufferInit(body, scratch, sizeof(scratch));
  if (!putString(body, "MQTT")) return 0;       // protocol name
  if (!putByte(body, 4)) return 0;              // protocol level 3.1.1
  uint8_t flags = 0x02;                         // clean session
  if (user != nullptr && *user != '\0') flags |= 0x80;
  if (password != nullptr && *password != '\0') flags |= 0x40;
  if (!putByte(body, flags)) return 0;
  if (!putU16(body, keepAliveSeconds)) return 0;
  if (!putString(body, clientId)) return 0;
  if ((flags & 0x80) && !putString(body, user)) return 0;
  if ((flags & 0x40) && !putString(body, password)) return 0;
  return finishPacket(body, out, capacity, (uint8_t)((uint8_t)PacketType::CONNECT << 4));
}

size_t buildPublish(uint8_t* out, size_t capacity, const char* topic, const char* payload,
                    bool retain) {
  if (out == nullptr || topic == nullptr || payload == nullptr) return 0;
  const size_t topicLength = strlen(topic);
  const size_t payloadLength = strlen(payload);
  if (topicLength == 0 || topicLength > kMaxTopicLength) return 0;
  if (payloadLength > kMaxPayloadLength) return 0;
  uint8_t scratch[kMaxPacketLength];
  Buffer body;
  bufferInit(body, scratch, sizeof(scratch));
  if (!putString(body, topic)) return 0;
  if (!putBytes(body, (const uint8_t*)payload, payloadLength)) return 0;
  const uint8_t header = (uint8_t)(((uint8_t)PacketType::PUBLISH << 4) | (retain ? 0x01 : 0x00));
  return finishPacket(body, out, capacity, header);
}

size_t buildSubscribe(uint8_t* out, size_t capacity, const char* topic, uint8_t packetId) {
  if (out == nullptr || topic == nullptr || packetId == 0) return 0;
  if (strlen(topic) == 0 || strlen(topic) > kMaxTopicLength) return 0;
  uint8_t scratch[kMaxPacketLength];
  Buffer body;
  bufferInit(body, scratch, sizeof(scratch));
  if (!putU16(body, packetId)) return 0;
  if (!putString(body, topic)) return 0;
  if (!putByte(body, 0x00)) return 0;  // requested QoS 0
  return finishPacket(body, out, capacity, (uint8_t)(((uint8_t)PacketType::SUBSCRIBE << 4) | 0x02));
}

size_t buildPingReq(uint8_t* out, size_t capacity) {
  if (out == nullptr || capacity < 2) return 0;
  out[0] = (uint8_t)((uint8_t)PacketType::PINGREQ << 4);
  out[1] = 0x00;
  return 2;
}

size_t buildDisconnect(uint8_t* out, size_t capacity) {
  if (out == nullptr || capacity < 2) return 0;
  out[0] = (uint8_t)((uint8_t)PacketType::DISCONNECT << 4);
  out[1] = 0x00;
  return 2;
}

bool decodePacket(const uint8_t* data, size_t available, PacketType& type, Publish& publish,
                  size_t& consumed, uint8_t& returnCode) {
  consumed = 0;
  returnCode = 0;
  publish.topic[0] = '\0';
  publish.payload[0] = '\0';
  publish.payloadLength = 0;
  if (data == nullptr || available < 2) return false;

  const uint8_t header = data[0];
  const uint8_t rawType = (uint8_t)(header >> 4);
  if (rawType < 1 || rawType > 14) return false;
  type = (PacketType)rawType;

  size_t lengthBytes = 0;
  size_t remaining = 0;
  if (!readRemainingLength(data + 1, available - 1, remaining, lengthBytes)) return false;
  const size_t bodyOffset = 1 + lengthBytes;
  if (bodyOffset + remaining > available) return false;  // truncated
  if (remaining > kMaxPacketLength) return false;        // oversized

  size_t offset = bodyOffset;
  const size_t end = bodyOffset + remaining;
  switch (type) {
    case PacketType::CONNACK: {
      if (remaining != 2) return false;
      returnCode = data[offset + 1];
      consumed = end;
      return true;
    }
    case PacketType::PUBLISH: {
      const uint8_t qos = (uint8_t)((header >> 1) & 0x03);
      if (qos != 0) return false;  // we only subscribe at QoS 0
      size_t topicLength = 0;
      if (!readString(data, end, offset, publish.topic, sizeof(publish.topic), topicLength)) {
        return false;
      }
      if (topicLength == 0) return false;
      const size_t payloadLength = end - offset;
      if (payloadLength + 1 > sizeof(publish.payload)) return false;
      memcpy(publish.payload, data + offset, payloadLength);
      publish.payload[payloadLength] = '\0';
      publish.payloadLength = payloadLength;
      consumed = end;
      return true;
    }
    case PacketType::SUBACK: {
      if (remaining < 2) return false;
      returnCode = data[end - 1];
      consumed = end;
      return true;
    }
    case PacketType::PINGRESP: {
      if (remaining != 0) return false;
      consumed = end;
      return true;
    }
    case PacketType::PUBACK: {
      if (remaining != 2) return false;
      consumed = end;
      return true;
    }
    default:
      consumed = end;  // known type we do not act on: drop it cleanly
      return true;
  }
}

Backoff::Backoff(uint32_t initialMs, uint32_t maxMs)
    : initialMs_(initialMs == 0 ? 1000 : initialMs), maxMs_(maxMs == 0 ? 60000 : maxMs),
      currentMs_(initialMs == 0 ? 1000 : initialMs), attempts_(0) {}

uint32_t Backoff::next() {
  const uint32_t value = currentMs_;
  if (attempts_ < 32) ++attempts_;
  const uint32_t doubled = currentMs_ > maxMs_ / 2 ? maxMs_ : currentMs_ * 2;
  currentMs_ = doubled;
  return value;
}

void Backoff::reset() {
  currentMs_ = initialMs_;
  attempts_ = 0;
}

}  // namespace mqtt
}  // namespace ego
