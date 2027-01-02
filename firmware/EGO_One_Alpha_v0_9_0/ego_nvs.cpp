// ego_nvs.cpp — see ego_nvs.h.
//
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#include "ego_nvs.h"

#include <string.h>

namespace ego {
namespace nvs {
namespace {

const uint8_t kMagic[4] = {'E', 'G', 'N', '1'};

void putU32(uint8_t* out, uint32_t value) {
  out[0] = (uint8_t)value;
  out[1] = (uint8_t)(value >> 8);
  out[2] = (uint8_t)(value >> 16);
  out[3] = (uint8_t)(value >> 24);
}

uint32_t readU32(const uint8_t* in) {
  return (uint32_t)in[0] | ((uint32_t)in[1] << 8) | ((uint32_t)in[2] << 16) |
         ((uint32_t)in[3] << 24);
}

}  // namespace

uint32_t crc32(const void* data, size_t length) {
  static uint32_t table[256];
  static bool ready = false;
  if (!ready) {
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t value = i;
      for (int bit = 0; bit < 8; ++bit) {
        value = (value & 1) ? (0xEDB88320u ^ (value >> 1)) : (value >> 1);
      }
      table[i] = value;
    }
    ready = true;
  }
  uint32_t crc = 0xFFFFFFFFu;
  const uint8_t* bytes = (const uint8_t*)data;
  for (size_t i = 0; i < length; ++i) {
    crc = table[(crc ^ bytes[i]) & 0xFF] ^ (crc >> 8);
  }
  return crc ^ 0xFFFFFFFFu;
}

size_t encodeRecord(uint32_t sequence, const void* payload, size_t length,
                    uint8_t* out, size_t capacity) {
  if (out == nullptr || length > kPayloadMax) return 0;
  if (capacity < kRecordOverhead + length) return 0;
  memcpy(out, kMagic, 4);
  putU32(out + 4, sequence);
  memcpy(out + 8, payload, length);
  // The CRC covers the sequence and the payload, so a torn write that leaves a
  // plausible sequence with half a payload is still refused.
  const uint32_t crc = crc32(out + 4, 4 + length);
  putU32(out + 8 + length, crc);
  return kRecordOverhead + length;
}

bool decodeRecord(const uint8_t* in, size_t length, Record& out) {
  out.valid = false;
  if (in == nullptr || length < kRecordOverhead + 1) return false;
  if (memcmp(in, kMagic, 4) != 0) return false;
  const size_t payloadLength = length - kRecordOverhead;
  if (payloadLength > kPayloadMax) return false;
  const uint32_t sequence = readU32(in + 4);
  const uint32_t expected = readU32(in + 8 + payloadLength);
  if (crc32(in + 4, 4 + payloadLength) != expected) return false;
  out.sequence = sequence;
  out.length = payloadLength;
  memcpy(out.payload, in + 8, payloadLength);
  out.valid = true;
  return true;
}

DualSlotStore::DualSlotStore() : recovered_(false), nextSlot_(0), tornWrites_(0) {}

bool DualSlotStore::recover(const uint8_t* slotA, size_t aLength, const uint8_t* slotB,
                            size_t bLength) {
  Record a;
  Record b;
  const bool aOk = decodeRecord(slotA, aLength, a);
  const bool bOk = decodeRecord(slotB, bLength, b);
  if (aOk && bOk) {
    // The higher sequence wins; a tie means the same record, so either is fine.
    record_ = (a.sequence >= b.sequence) ? a : b;
    // Overwrite the older slot next: the newest verified record must survive the
    // next save even if the power goes out during it.
    nextSlot_ = (record_.sequence == a.sequence) ? 1 : 0;
  } else if (aOk) {
    record_ = a;
    nextSlot_ = 1;
  } else if (bOk) {
    record_ = b;
    nextSlot_ = 0;
  } else {
    record_ = Record();
    nextSlot_ = 0;
    recovered_ = false;
    return false;
  }
  recovered_ = true;
  return true;
}

bool DualSlotStore::save(WriteFn write, void* context, const void* payload,
                         size_t length) {
  if (write == nullptr || length > kPayloadMax) return false;
  uint8_t buffer[kRecordMax];
  const uint32_t sequence = (record_.valid ? record_.sequence : 0) + 1;
  const size_t written = encodeRecord(sequence, payload, length, buffer, sizeof(buffer));
  if (written == 0) return false;
  const uint8_t slot = nextSlot_;
  if (!write(context, slot, buffer, written)) {
    ++tornWrites_;
    // The record is not promoted: the slot we just wrote may be garbage, so the
    // next attempt goes to the same slot again and the other one still holds the
    // last good record.
    return false;
  }
  record_.sequence = sequence;
  record_.length = length;
  memcpy(record_.payload, payload, length);
  record_.valid = true;
  recovered_ = true;
  nextSlot_ = (uint8_t)(1 - slot);
  return true;
}

}  // namespace nvs
}  // namespace ego
