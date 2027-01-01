// ego_audit.h — a tamper-evident record of what happened to this robot.
//
// Until now the device could tell you its current state (STATUS) but not how it
// got there. After a failed login storm, an OTA that did not take, or a token
// rotation, the evidence lived only in a serial console nobody was watching.
//
// This module keeps a small ring of security-relevant events in RAM, each one
// chained to the one before it with a truncated HMAC-SHA256 keyed by the pairing
// token:
//
//   link[i] = HMAC(token, link[i-1] || event || ts || detail)[0..8]
//
// The chain is anchored on a value derived from the token, so anyone can read
// the log (it holds no secrets) but only a holder of the token can produce a
// log that verifies. Editing, reordering or inserting an entry breaks the chain
// from that entry onwards, and verify() names the first entry that does not add
// up.
//
// What the chain does NOT prove, stated plainly so nobody trusts it too far:
//   * deleting entries from the end leaves a shorter chain that still verifies.
//     The separate NVS counter check (setExpectedRecorded) catches that on the
//     next boot, but not while the device is running;
//   * a token rotation starts a new chain, because the old links cannot be
//     recomputed without the old token;
//   * ts is seconds since boot, not wall-clock time. There is no RTC.
//
// Portable C++11, no Arduino dependency: tests/test_audit.cpp runs this file.
//
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#ifndef EGO_AUDIT_H
#define EGO_AUDIT_H

#include <stddef.h>
#include <stdint.h>

namespace ego {
namespace audit {

constexpr uint8_t kMaxEntries = 24;         // ring size, oldest dropped first
constexpr size_t kDetailLength = 24;        // characters kept per entry
constexpr size_t kDetailCapacity = kDetailLength + 1;
constexpr size_t kLinkLength = 8;           // truncated HMAC link
constexpr size_t kEntryBytes = 1 + 4 + kDetailCapacity + kLinkLength;
constexpr size_t kBlobHeaderBytes = 4 + 1 + 1 + 1 + 4 + kLinkLength;
constexpr size_t kBlobSize = kBlobHeaderBytes + kMaxEntries * kEntryBytes;
constexpr uint32_t kNoCounter = 0xFFFFFFFFu;  // "the caller has no counter"

enum class Event : uint8_t {
  Boot = 0,
  AuthFail,
  AuthLockout,
  PairingOpen,
  PairingFail,
  PairingOk,
  TokenRotate,
  OtaStart,
  OtaOk,
  OtaFail,
  CommandReject,
  WifiChange,
  FactoryReset,
  ObdClear,
  Tamper,
  Count
};

const char* eventName(Event event);
bool eventFromName(const char* name, Event* out);

struct Entry {
  Event event;
  uint32_t ts;                        // seconds since boot
  char detail[kDetailCapacity];       // free text, truncated, never a secret
  uint8_t link[kLinkLength];
};

class Log {
 public:
  Log();

  // Drops every entry and the recorded counter. Keeps the key.
  void clear();

  // Sets the chain key (the pairing token) and starts a new chain. The log is
  // empty afterwards: links made under another key cannot be checked.
  void setKey(const char* key);
  bool keyed() const { return keyed_; }

  // Appends an event. False when no key has been set, or when detail would be
  // truncated to nothing. detail may be nullptr.
  bool record(Event event, uint32_t ts, const char* detail);

  uint8_t count() const { return count_; }
  const Entry* at(uint8_t index) const;   // 0 = oldest still held
  uint32_t recorded() const { return recorded_; }  // total ever recorded

  // Index of the first entry whose link does not check out, or count() when the
  // whole chain is intact.
  uint8_t verify() const;
  // A broken link, or a recorded counter that disagrees with NVS.
  bool tampered() const;

  // The caller reads its own counter from NVS and passes it here. A mismatch
  // means entries were removed or the blob was rolled back.
  void setExpectedRecorded(uint32_t total);

  // {"entries":n,"recorded":r,"keyed":bool,"tampered":bool,
  //  "events":[{"e":"auth_fail","t":12,"d":"..."}]}
  bool render(char* out, size_t capacity) const;

  // Fixed-size blob for NVS. save() returns bytes written (0 on failure);
  // load() rejects a blob of the wrong size, magic or contents.
  size_t save(uint8_t* out, size_t capacity) const;
  bool load(const uint8_t* data, size_t length);

 private:
  void computeLink(const uint8_t* previous, Entry* entry) const;
  void anchor(uint8_t* out) const;
  const Entry* previousEntry(uint8_t index) const;

  Entry entries_[kMaxEntries];
  uint8_t count_;
  uint8_t next_;          // slot the next entry overwrites
  uint32_t recorded_;
  uint8_t anchor_[kLinkLength];  // link before the first entry ever written
  uint8_t head_[kLinkLength];    // link before the oldest entry still held
  char key_[65];          // the chain key (the pairing token), never serialised
  size_t keyLength_;
  bool keyed_;
  bool gap_;
};

}  // namespace audit
}  // namespace ego

#endif  // EGO_AUDIT_H
