// ego_obd.h — reading a car through an ELM327, without touching anything we
// are not allowed to touch.
//
// The robot talks to the car over OBD-II: an ELM327-compatible adapter on a
// UART (and, where the board has one, a Bluetooth SPP link). This module owns
// three things and nothing else:
//
//   1. the ELM327 conversation: AT setup, one command in flight at a time,
//      timeouts, and the adapter's messy replies ("SEARCHING...", "NO DATA",
//      "?", CAN headers, ISO-TP continuation lines);
//   2. decoding: PID payloads into numbers, DTC payloads into Pxxxx/Cxxxx/
//      Bxxxx/Uxxxx codes, and a plain-language line for the common ones;
//   3. the safety rule. OBD sits on the car's bus, so this file can only ever
//      send an allow-listed command: AT setup lines, mode 01/02/03/07/09/0A
//      reads, and mode 04 (clear DTCs) only after the caller has explicitly
//      allowed it. Anything else is refused before a byte reaches the wire.
//
// Nothing here blocks: tick() is written to be called from loop(), it writes at
// most one command per turn, reads whatever bytes are waiting, and gives up on a
// reply after a deadline. A car that stops answering cannot freeze the face.
//
// Portable C++11, no Arduino dependency: tests/test_obd.cpp drives it against a
// fake adapter (an in-memory transport that replays canned replies).
//
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#ifndef EGO_OBD_H
#define EGO_OBD_H

#include <stddef.h>
#include <stdint.h>

namespace ego {
namespace obd {

constexpr size_t kMaxDtcs = 12;
constexpr size_t kDtcLength = 5;
constexpr size_t kDtcCapacity = kDtcLength + 1;
constexpr size_t kMaxLineLength = 96;
constexpr size_t kMaxReplyLength = 160;
constexpr uint32_t kDefaultTimeoutMs = 1500;   // a real adapter can be slow
constexpr uint32_t kBackoffMs = 250;           // after a timeout or a refusal
constexpr uint32_t kInitSpacingMs = 60;        // adapters dislike machine-gun AT

// ------------------------------------------------------------------ PIDs
// The live values this firmware asks for, with the range a healthy car sits in.
// The range is what the bridge uses to say "this sensor looks wrong"; it is
// deliberately wide, because a cold engine, a diesel and a hybrid all differ.
struct PidSpec {
  uint8_t pid;
  const char* name;
  const char* unit;
  uint8_t bytes;   // payload bytes the PID returns
  float low;       // below this is worth a look
  float high;      // above this is worth a look
};

const PidSpec* pidSpec(uint8_t pid);
size_t pidCount();
const PidSpec* pidAt(size_t index);

// Decodes one PID payload. False when the payload is too short or the PID is
// not one this firmware understands.
bool decodePid(uint8_t pid, const uint8_t* data, size_t length, float* out);

// "P0133" -> a short sentence, or nullptr when the code is not in the table.
const char* describeDtc(const char* dtc);

// ------------------------------------------------------------- parsing
// Pulls the data bytes for one mode/pid out of an ELM327 reply. Returns the
// number of payload bytes copied (0 when there is nothing usable).
//   noData  - the adapter said NO DATA / SEARCHING... and then nothing
//   isError - the adapter said ?, CAN ERROR, BUFFER FULL, or a negative response
size_t extractPidData(const char* reply, uint8_t mode, uint8_t pid,
                      uint8_t* out, size_t capacity, bool* noData, bool* isError);

// Pulls DTCs out of a mode 03 / 07 / 0A reply. Returns how many were written.
size_t parseDtcs(const char* reply, char (*out)[kDtcCapacity], size_t capacity,
                 bool* noData, bool* isError);

// The safety rule, in one place so the tests can hammer it: true only for the
// commands this firmware is allowed to put on the car's bus.
bool isAllowedCommand(const char* command);

// True for a hex OBD request ("010C", "03") and false for an AT line.
bool isDataRequest(const char* command);

const char* stateName(uint8_t state);

// ------------------------------------------------------------- transport
// The firmware passes UART reads and writes; the tests pass an in-memory pair.
typedef size_t (*WriteFn)(const char* data, size_t length, void* context);
typedef size_t (*ReadFn)(char* out, size_t capacity, void* context);

enum class State : uint8_t {
  Off = 0,        // begin() not called, or stop()
  Init,           // sending the AT setup lines
  Ready,          // adapter set up, no command in flight
  Awaiting,       // one command sent, waiting for the reply
  Backoff,        // after a timeout, before the next attempt
  Failed          // the adapter never answered the setup
};

struct Reading {
  uint8_t pid;
  float value;
  bool valid;
};

// What the device thinks of the car right now. The sketch maps this onto a face,
// but the decision itself lives here so it can be tested without a car, a display
// or an adapter.
enum class CarState : uint8_t {
  Unknown = 0,   // nothing read yet
  Ok,            // at least one fresh value, everything in range, no lamp
  Alert,         // a fresh value is outside its range
  Stale,         // the car stopped answering
  Mil            // the fault lamp is on
};

const char* carStateName(CarState state);

// One fresh-enough sample: the value and how old it is.
struct Sample {
  uint8_t pid;
  float value;
  uint32_t ageMs;
};

// `samples` holds the values the device has, `count` of them. A sample older
// than staleAfterMs does not count as fresh. The lamp wins over a range alert,
// and a stale car is reported as stale rather than "fine".
struct CarVerdict {
  CarState state;
  bool hasPid;   // true when `pid` names the reading that caused it
  uint8_t pid;
  float value;
};

CarVerdict evaluate(const Sample* samples, size_t count, bool milKnown, bool mil,
                    uint32_t staleAfterMs);

class Elm327 {
 public:
  Elm327();

  void begin(WriteFn write, ReadFn read, void* context, uint32_t nowMs);
  void stop();

  // Call from loop(). Never blocks.
  void tick(uint32_t nowMs);

  State state() const { return state_; }
  bool ready() const { return state_ == State::Ready; }
  const char* lastError() const { return lastError_; }
  uint32_t timeouts() const { return timeouts_; }
  uint32_t answers() const { return answers_; }
  uint8_t setupStep() const { return setupStep_; }

  // Queues one PID request. False when a request is already in flight or the
  // PID is not one this firmware asks for.
  bool requestPid(uint8_t pid);
  bool requestDtcs(uint8_t mode);      // 3 (stored), 7 (pending), 0x0A (permanent)
  bool requestMonitorStatus();         // mode 01 PID 01: MIL and DTC count
  bool requestClearDtcs();             // refused unless allowClear(true)

  // Mode 04 writes to the car. It stays refused until the owner says so out
  // loud, and it is refused again by stop() and by a new begin().
  void allowClear(bool allowed);
  bool clearAllowed() const { return clearAllowed_; }

  // Results. Each returns false when there is nothing new.
  bool takeReading(Reading* out);
  size_t takeDtcs(char (*out)[kDtcCapacity], size_t capacity);
  bool takeMonitorStatus(bool* milOn, uint8_t* dtcCount);
  bool tookClear(bool* ok);

  // The last reply, for the serial console and for the bridge's log.
  const char* lastReply() const { return lastReply_; }

 private:
  void send(const char* command, uint32_t nowMs);
  void feed(char byte, uint32_t nowMs);
  void finish(uint32_t nowMs);
  void startNext(uint32_t nowMs);
  void fail(const char* reason);

  WriteFn write_;
  ReadFn read_;
  void* context_;
  State state_;
  uint8_t setupStep_;
  uint32_t nextActionAt_;
  uint32_t deadlineAt_;
  char command_[16];
  char reply_[kMaxReplyLength];
  size_t replyLength_;
  char lastReply_[kMaxReplyLength];
  const char* lastError_;
  uint32_t timeouts_;
  uint32_t answers_;
  bool clearAllowed_;
  bool pending_;

  // Results of the last completed exchange.
  Reading reading_;
  bool hasReading_;
  char dtcs_[kMaxDtcs][kDtcCapacity];
  size_t dtcCount_;
  bool hasDtcs_;
  bool monitorMil_;
  uint8_t monitorCount_;
  bool hasMonitor_;
  bool clearOk_;
  bool hasClear_;
};

}  // namespace obd
}  // namespace ego

#endif  // EGO_OBD_H
