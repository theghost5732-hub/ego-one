// ego_link.h — the device-to-host control link, framed and rate-limited, so the
// transport can be TLS instead of plain UDP.
//
// Until v1.7.0 every command travelled in a plain UDP datagram (with an AUTH2
// MAC, but readable on the wire) or over MQTT/WebSocket to a broker. EGO-SEC-004
// asks for TLS on the device/host channel: commands and control over an
// encrypted, mutually authenticated connection.
//
// The transport lives in the sketch (WiFiClientSecure with a pinned CA and a
// client certificate, both from secrets.h); this module owns the parts that can
// be tested on a PC:
//
//   * Framer: splits the byte stream into newline-terminated lines with a hard
//     192-byte cap, so a peer cannot push a command in pieces or hide a second
//     command inside a long line;
//   * Backoff: exponential reconnect with a cap, so a host that is down does
//     not turn into a connect() loop that starves the display;
//   * Config: refuses a link that is not TLS or that names a placeholder host.
//
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#ifndef EGO_LINK_H
#define EGO_LINK_H

#include <stddef.h>
#include <stdint.h>

namespace ego {
namespace link {

constexpr size_t kMaxLine = 192;        // the same ceiling as the command parser
constexpr uint16_t kDefaultPort = 4243;

// Splits an incoming byte stream into lines. A line longer than kMaxLine is
// dropped whole and counted, never truncated into something that could parse as
// a valid command.
class Framer {
 public:
  typedef void (*LineSink)(const char* line, void* context);

  Framer();
  void reset();
  // Feeds bytes and calls `sink` once per complete line. Returns how many lines
  // were delivered.
  size_t feed(const uint8_t* data, size_t length, LineSink sink, void* context);
  uint32_t dropped() const { return dropped_; }
  size_t pending() const { return length_; }

 private:
  char buffer_[kMaxLine + 1];
  size_t length_;
  bool overflow_;
  uint32_t dropped_;
};

// Exponential backoff for reconnects: initial, doubling, capped.
class Backoff {
 public:
  Backoff();
  void configure(uint32_t initialMs, uint32_t maxMs);
  void reset();
  void recordFailure(uint32_t nowMs);
  void recordSuccess();
  bool ready(uint32_t nowMs) const;
  uint32_t nextDelayMs() const { return delayMs_; }
  uint32_t failures() const { return failures_; }

 private:
  uint32_t initialMs_;
  uint32_t maxMs_;
  uint32_t delayMs_;
  uint32_t failures_;
  uint32_t readyAtMs_;
};

// A link configuration is only usable when it is TLS and names a real host.
// `tls` is false for a plain socket, which the firmware refuses: there is no
// "temporary" plaintext mode.
bool configValid(bool tls, const char* host, uint16_t port);

}  // namespace link
}  // namespace ego

#endif  // EGO_LINK_H
