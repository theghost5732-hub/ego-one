// ego_nvs.h — the replay floor and the boot epoch survive a power cut, and a
// power cut in the middle of writing them cannot roll either one backwards.
//
// Until v1.7.0 the sketch wrote the highest accepted nonce to NVS once every 64
// commands or 30 seconds. A frame captured inside that window could be replayed
// after a reboot, and the single-key write had no protection against losing
// power mid-write: a torn Preferences write could leave the floor lower than the
// commands the device had already answered.
//
// EGO-SEC-008 changes both:
//
//   * every accepted command is saved (not every 64th), so the window is one
//     command wide instead of 64;
//   * the record is written to two alternating slots, each carrying a sequence
//     number and a CRC-32, so the reader takes the newest record that verifies.
//     A torn write damages one slot; the other still holds the previous floor.
//   * a boot epoch counter lives in the same record. It goes up once per boot,
//     is advertised in PONG/STATUS, and is the value the AUTH2 MAC binds to
//     (see docs/protocol-changes.md), so a command captured before a reboot
//     does not verify after it.
//
// Portable C++11 with no Arduino dependency: the sketch supplies a write
// function backed by Preferences, the tests supply one that can be cut at any
// byte. tests/test_nvs.cpp cuts it at every offset.
//
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#ifndef EGO_NVS_H
#define EGO_NVS_H

#include <stddef.h>
#include <stdint.h>

namespace ego {
namespace nvs {

constexpr size_t kPayloadMax = 96;          // "<epoch>|<floors text>"
constexpr size_t kRecordOverhead = 12;      // magic(4) + sequence(4) + crc(4)
constexpr size_t kRecordMax = kRecordOverhead + kPayloadMax;

// CRC-32 (IEEE 802.3, the same polynomial zlib uses).
uint32_t crc32(const void* data, size_t length);

struct Record {
  uint32_t sequence;
  uint8_t payload[kPayloadMax];
  size_t length;
  bool valid;
  Record() : sequence(0), length(0), valid(false) { for (size_t i = 0; i < kPayloadMax; ++i) payload[i] = 0; }
};

// Encodes a record into `out`. Returns the bytes written, or 0 when the payload
// does not fit.
size_t encodeRecord(uint32_t sequence, const void* payload, size_t length,
                    uint8_t* out, size_t capacity);

// Decodes a record. Returns false when the magic, the length or the CRC does not
// match, which is what a torn write looks like.
bool decodeRecord(const uint8_t* in, size_t length, Record& out);

// Writes one slot. Returning false means "the power went out": the caller must
// assume the slot is garbage and keep the other one.
typedef bool (*WriteFn)(void* context, uint8_t slot, const uint8_t* data, size_t length);

// Two alternating slots. recover() picks the newest record that verifies;
// save() writes the older slot first, so the newest verified record is never
// the one being overwritten.
class DualSlotStore {
 public:
  DualSlotStore();

  // Loads the best of the two slots. Returns true when a valid record was found.
  bool recover(const uint8_t* slotA, size_t aLength, const uint8_t* slotB,
               size_t bLength);
  bool recovered() const { return recovered_; }
  const Record& record() const { return record_; }
  uint32_t sequence() const { return record_.valid ? record_.sequence : 0; }
  uint8_t nextSlot() const { return nextSlot_; }

  // Writes the payload to the next slot and swaps. Returns false when the write
  // failed (power cut); the previous record is still the best one.
  bool save(WriteFn write, void* context, const void* payload, size_t length);

  uint32_t tornWrites() const { return tornWrites_; }

 private:
  Record record_;
  bool recovered_;
  uint8_t nextSlot_;
  uint32_t tornWrites_;
};

}  // namespace nvs
}  // namespace ego

#endif  // EGO_NVS_H
