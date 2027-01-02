// ego_serial.h — the USB serial console is a privileged channel, and saying so
// out loud is not enough.
//
// Until v1.7.0 the sketch treated serial as "physical access, therefore
// trusted": WIFI <ssid>|<password>, TOKEN ROTATE, PAIRFORGET, FACTORY RESET and
// AUDIOHOST ran on the first newline that arrived on the port. That is true for
// a laptop plugged into the robot. It is not true for a robot on a bench with a
// USB cable shared over a KVM, a serial-over-IP bridge, a CI rig, or a phone's
// USB tether to a terminal app — and a serial port is exactly what a curious
// visitor finds.
//
// EGO-SEC-006 makes the sensitive half of the console need the pairing token:
//
//   SERIAL AUTH <32 hex token>     unlock for kWindowMs (default 5 minutes)
//   SERIAL LOCK                    lock immediately
//   SERIAL STATUS                  locked/unlocked, failures, seconds left
//
// Everything else (PING, STATUS, INFO, FACE, HELP, ...) keeps working without
// the token, so a device that cannot be unlocked is still diagnosable. Three
// wrong tokens start a 30-second lockout, and the failure count is reported so
// the audit log can record it.
//
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#ifndef EGO_SERIAL_H
#define EGO_SERIAL_H

#include <stddef.h>
#include <stdint.h>

namespace ego {
namespace serial {

constexpr uint32_t kWindowMs = 300000;      // 5 minutes after SERIAL AUTH
constexpr uint32_t kLockoutMs = 30000;      // after kMaxFailures wrong tokens
constexpr uint32_t kMaxFailures = 3;

enum class Decision : uint8_t {
  ALLOWED,     // not sensitive, or the console is unlocked
  NEEDS_TOKEN, // sensitive and locked
  LOCKED_OUT,  // too many wrong tokens, still inside the lockout
  HANDLED      // the line was SERIAL AUTH / LOCK / STATUS and has been consumed
};

class Guard {
 public:
  Guard();

  // True when this command needs an unlocked console. The first word decides.
  static bool sensitive(const char* line);

  // Decides what to do with a line. `token` is the device's pairing token (32
  // hex characters, or empty when unpaired). When the line is SERIAL AUTH the
  // guard consumes it and returns HANDLED.
  Decision check(const char* line, const char* token, uint32_t nowMs);

  bool unlocked(uint32_t nowMs) const;
  uint32_t secondsLeft(uint32_t nowMs) const;
  uint32_t failures() const { return failures_; }
  bool lockedOut(uint32_t nowMs) const;
  void lock();

  // Counters for STATUS/INFO.
  uint32_t refused() const { return refused_; }
  uint32_t unlocks() const { return unlocks_; }

 private:
  // Both timestamps are "when it happened", not "when it expires": a window
  // that crosses the millis() rollover (every 49 days) still works, because the
  // comparison is on the signed elapsed time.
  bool unlocked_;
  uint32_t unlockedAt_;
  uint32_t failures_;
  bool lockoutActive_;
  uint32_t lockoutAt_;
  uint32_t refused_;
  uint32_t unlocks_;
};

}  // namespace serial
}  // namespace ego

#endif  // EGO_SERIAL_H
