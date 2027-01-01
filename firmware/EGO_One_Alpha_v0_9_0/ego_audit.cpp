// ego_audit.cpp — see ego_audit.h for the model and for what the chain does
// not prove.
//
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#include "ego_audit.h"

#include <string.h>

#include "ego_core.h"

namespace ego {
namespace audit {
namespace {

const uint8_t kMagic[4] = {'E', 'A', 'U', '1'};
constexpr uint8_t kBlobVersion = 1;
const char kAnchorLabel[] = "ego-audit-anchor-v1";

const char* const kEventNames[] = {
    "boot",      "auth_fail", "auth_lockout",  "pairing_open", "pairing_fail",
    "pairing_ok", "token_rotate", "ota_start",  "ota_ok",       "ota_fail",
    "command_reject", "wifi_change", "factory_reset", "obd_clear", "tamper"};
constexpr size_t kEventNameCount = sizeof(kEventNames) / sizeof(kEventNames[0]);
static_assert(kEventNameCount == (size_t)Event::Count,
              "every audit event needs a name");

void putU32(uint8_t* out, uint32_t value) {
  out[0] = (uint8_t)(value & 0xFFu);
  out[1] = (uint8_t)((value >> 8) & 0xFFu);
  out[2] = (uint8_t)((value >> 16) & 0xFFu);
  out[3] = (uint8_t)((value >> 24) & 0xFFu);
}

uint32_t getU32(const uint8_t* in) {
  return (uint32_t)in[0] | ((uint32_t)in[1] << 8) | ((uint32_t)in[2] << 16) |
         ((uint32_t)in[3] << 24);
}

}  // namespace

const char* eventName(Event event) {
  const size_t index = (size_t)event;
  if (index >= kEventNameCount) return "unknown";
  return kEventNames[index];
}

bool eventFromName(const char* name, Event* out) {
  if (name == nullptr || out == nullptr) return false;
  for (size_t i = 0; i < kEventNameCount; ++i) {
    if (strcmp(name, kEventNames[i]) == 0) {
      *out = (Event)i;
      return true;
    }
  }
  return false;
}

Log::Log() : count_(0), next_(0), recorded_(0), keyLength_(0), keyed_(false), gap_(false) {
  memset(entries_, 0, sizeof(entries_));
  memset(anchor_, 0, sizeof(anchor_));
  memset(head_, 0, sizeof(head_));
  memset(key_, 0, sizeof(key_));
}

void Log::clear() {
  memset(entries_, 0, sizeof(entries_));
  count_ = 0;
  next_ = 0;
  recorded_ = 0;
  gap_ = false;
  // With an empty ring the chain starts at the anchor again.
  memcpy(head_, anchor_, kLinkLength);
}

void Log::anchor(uint8_t* out) const {
  uint8_t mac[32];
  hmacSha256((const uint8_t*)key_, keyLength_, kAnchorLabel,
             sizeof(kAnchorLabel) - 1, mac);
  memcpy(out, mac, kLinkLength);
}

void Log::setKey(const char* key) {
  memset(key_, 0, sizeof(key_));
  keyLength_ = 0;
  keyed_ = false;
  memset(anchor_, 0, sizeof(anchor_));
  clear();
  if (key == nullptr || *key == '\0') return;
  size_t length = strlen(key);
  if (length > sizeof(key_) - 1) length = sizeof(key_) - 1;
  memcpy(key_, key, length);
  keyLength_ = length;
  keyed_ = true;
  anchor(anchor_);
  memcpy(head_, anchor_, kLinkLength);
}

const Entry* Log::previousEntry(uint8_t index) const {
  if (count_ == 0) return nullptr;
  const uint8_t slot = (uint8_t)((index + kMaxEntries - 1) % kMaxEntries);
  return &entries_[slot];
}

const Entry* Log::at(uint8_t index) const {
  if (index >= count_) return nullptr;
  const uint8_t oldest = (count_ == kMaxEntries) ? next_ : 0;
  return &entries_[(uint8_t)((oldest + index) % kMaxEntries)];
}

void Log::computeLink(const uint8_t* previous, Entry* entry) const {
  uint8_t message[kLinkLength + 1 + 4 + kDetailLength];
  size_t length = 0;
  memcpy(message, previous, kLinkLength);
  length += kLinkLength;
  message[length++] = (uint8_t)entry->event;
  putU32(message + length, entry->ts);
  length += 4;
  const size_t detailLength = strlen(entry->detail);
  memcpy(message + length, entry->detail, detailLength);
  length += detailLength;

  uint8_t mac[32];
  hmacSha256((const uint8_t*)key_, keyLength_, message, length, mac);
  memcpy(entry->link, mac, kLinkLength);
}

bool Log::record(Event event, uint32_t ts, const char* detail) {
  if (!keyed_) return false;
  if ((size_t)event >= kEventNameCount) return false;

  Entry* slot = &entries_[next_];
  // A full ring drops its oldest entry; that entry's link becomes the new head
  // so the entries still held stay verifiable from it.
  const bool dropping = (count_ == kMaxEntries);
  uint8_t dropped[kLinkLength];
  if (dropping) memcpy(dropped, slot->link, kLinkLength);

  slot->event = event;
  slot->ts = ts;
  memset(slot->detail, 0, sizeof(slot->detail));
  if (detail != nullptr) {
    size_t length = strlen(detail);
    if (length > kDetailLength) length = kDetailLength;
    memcpy(slot->detail, detail, length);
  }

  uint8_t previous[kLinkLength];
  const Entry* before = previousEntry(next_);
  if (before != nullptr) {
    if (dropping) memcpy(head_, dropped, kLinkLength);
    memcpy(previous, before->link, kLinkLength);
  } else {
    memcpy(previous, head_, kLinkLength);
  }
  computeLink(previous, slot);

  next_ = (uint8_t)((next_ + 1) % kMaxEntries);
  if (count_ < kMaxEntries) ++count_;
  ++recorded_;
  return true;
}

uint8_t Log::verify() const {
  uint8_t previous[kLinkLength];
  memcpy(previous, head_, kLinkLength);
  for (uint8_t i = 0; i < count_; ++i) {
    const Entry* stored = at(i);
    Entry recomputed = *stored;
    computeLink(previous, &recomputed);
    if (memcmp(recomputed.link, stored->link, kLinkLength) != 0) return i;
    memcpy(previous, stored->link, kLinkLength);
  }
  return count_;
}

bool Log::tampered() const {
  if (gap_) return true;
  if (count_ == 0) return false;
  if (!keyed_) return true;
  return verify() < count_;
}

void Log::setExpectedRecorded(uint32_t total) {
  gap_ = (total != kNoCounter && total != recorded_);
}

bool Log::render(char* out, size_t capacity) const {
  if (out == nullptr || capacity == 0) return false;
  JsonWriter writer(out, capacity);
  writer.beginObject();
  writer.key("entries");
  writer.number((long)count_);
  writer.key("recorded");
  writer.number((long)recorded_);
  writer.key("keyed");
  writer.boolean(keyed_);
  writer.key("tampered");
  writer.boolean(tampered());
  writer.key("events");
  writer.beginArray();
  for (uint8_t i = 0; i < count_; ++i) {
    const Entry* entry = at(i);
    writer.beginObject();
    writer.key("e");
    writer.string(eventName(entry->event));
    writer.key("t");
    writer.number((long)entry->ts);
    writer.key("d");
    writer.string(entry->detail);
    writer.endObject();
  }
  writer.endArray();
  writer.endObject();
  return writer.ok();
}

size_t Log::save(uint8_t* out, size_t capacity) const {
  if (out == nullptr || capacity < kBlobSize) return 0;
  size_t offset = 0;
  memcpy(out + offset, kMagic, sizeof(kMagic));
  offset += sizeof(kMagic);
  out[offset++] = kBlobVersion;
  out[offset++] = count_;
  out[offset++] = next_;
  putU32(out + offset, recorded_);
  offset += 4;
  memcpy(out + offset, head_, kLinkLength);
  offset += kLinkLength;
  for (size_t i = 0; i < kMaxEntries; ++i) {
    const Entry& entry = entries_[i];
    out[offset++] = (uint8_t)entry.event;
    putU32(out + offset, entry.ts);
    offset += 4;
    memcpy(out + offset, entry.detail, kDetailCapacity);
    offset += kDetailCapacity;
    memcpy(out + offset, entry.link, kLinkLength);
    offset += kLinkLength;
  }
  return offset;
}

bool Log::load(const uint8_t* data, size_t length) {
  if (data == nullptr || length != kBlobSize) return false;
  if (memcmp(data, kMagic, sizeof(kMagic)) != 0) return false;
  if (data[4] != kBlobVersion) return false;
  const uint8_t count = data[5];
  const uint8_t next = data[6];
  if (count > kMaxEntries || next >= kMaxEntries) return false;
  const uint32_t recorded = getU32(data + 7);
  if (recorded < count) return false;

  size_t offset = 4 + 1 + 1 + 1 + 4;
  uint8_t head[kLinkLength];
  memcpy(head, data + offset, kLinkLength);
  offset += kLinkLength;
  Entry loaded[kMaxEntries];
  memset(loaded, 0, sizeof(loaded));
  for (size_t i = 0; i < kMaxEntries; ++i) {
    const uint8_t event = data[offset++];
    if (event >= (uint8_t)kEventNameCount) return false;
    loaded[i].event = (Event)event;
    loaded[i].ts = getU32(data + offset);
    offset += 4;
    memcpy(loaded[i].detail, data + offset, kDetailCapacity);
    loaded[i].detail[kDetailLength] = '\0';  // never trust a stored terminator
    offset += kDetailCapacity;
    memcpy(loaded[i].link, data + offset, kLinkLength);
    offset += kLinkLength;
  }

  memcpy(entries_, loaded, sizeof(entries_));
  memcpy(head_, head, kLinkLength);
  count_ = count;
  next_ = next;
  recorded_ = recorded;
  gap_ = false;
  return true;
}

}  // namespace audit
}  // namespace ego
