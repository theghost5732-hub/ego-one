// ego_ws.h — minimal RFC 6455 WebSocket client (text frames, TLS transport).
//
// Portable C++11 so the handshake math and the frame codec are unit-tested on
// a PC (tests/test_ws.cpp) and used unchanged on the ESP32, where the socket is
// WiFiClientSecure. Only what a robot needs: text frames, ping/pong, close, no
// extensions, no fragmentation (a fragmented frame is refused, not reassembled).
//
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#ifndef EGO_WS_H
#define EGO_WS_H

#include <stddef.h>
#include <stdint.h>

namespace ego {
namespace ws {

constexpr size_t kKeyBytes = 16;
constexpr size_t kKeyBase64Length = 24;   // 16 bytes -> 24 chars with padding
constexpr size_t kAcceptLength = 28;
constexpr size_t kMaxFramePayload = 384;  // matches the MQTT payload ceiling

// SHA-1 (FIPS 180-1), needed only for the handshake accept value.
class Sha1 {
 public:
  Sha1();
  void begin();
  void update(const void* data, size_t length);
  void finish(uint8_t out[20]);

 private:
  void transform(const uint8_t block[64]);
  uint32_t state_[5];
  uint64_t bitLength_;
  uint8_t buffer_[64];
  size_t bufferLength_;
};

void sha1(const void* data, size_t length, uint8_t out[20]);

// Builds the HTTP upgrade request. Returns the request length, or 0 when the
// host/path/key do not fit or are invalid.
size_t buildHandshake(char* out, size_t capacity, const char* host, const char* path,
                      const char* keyBase64, uint16_t port);
// base64 of 16 random bytes, NUL-terminated (24 chars + NUL).
bool makeKey(const uint8_t randomBytes[kKeyBytes], char out[kKeyBase64Length + 1]);
// True when the server's Sec-WebSocket-Accept matches the key we sent.
bool verifyAccept(const char* keyBase64, const char* acceptHeaderValue);

enum class Opcode : uint8_t {
  CONTINUATION = 0x0,
  TEXT = 0x1,
  BINARY = 0x2,
  CLOSE = 0x8,
  PING = 0x9,
  PONG = 0xA
};

struct Frame {
  Opcode opcode;
  bool final;
  bool masked;
  char payload[kMaxFramePayload + 1];
  size_t payloadLength;
};

// Encodes one client frame (always masked, as RFC 6455 requires for clients).
size_t encodeFrame(uint8_t* out, size_t capacity, Opcode opcode, const char* payload,
                   size_t payloadLength, uint32_t mask);
// Decodes one frame. Returns false for: truncated frames, unmasked server
// frames, reserved opcodes, control frames with a payload over 125 bytes,
// control frames with FIN=0, or a payload over kMaxFramePayload.
// `consumed` is how many bytes the caller may drop.
bool decodeFrame(const uint8_t* data, size_t available, Frame& frame, size_t& consumed);

}  // namespace ws
}  // namespace ego

#endif  // EGO_WS_H
