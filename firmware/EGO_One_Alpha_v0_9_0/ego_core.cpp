// ego_core.cpp — portable core logic for EGO One. See ego_core.h.
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#include "ego_core.h"

#include <string.h>

namespace ego {
namespace {

bool isSpace(char c) { return c == ' ' || c == '\t'; }
bool isDigit(char c) { return c >= '0' && c <= '9'; }

int hexValue(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

void copyBounded(char* dst, size_t capacity, const char* src) {
  if (capacity == 0) return;
  size_t i = 0;
  if (src) {
    for (; src[i] != '\0' && i + 1 < capacity; ++i) dst[i] = src[i];
  }
  dst[i] = '\0';
}

uint32_t rotr(uint32_t value, uint32_t bits) {
  return (value >> bits) | (value << (32 - bits));
}

const uint32_t kSha256K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu,
    0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u,
    0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u,
    0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u,
    0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
    0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
    0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u,
    0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u, 0x1e376c08u,
    0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu,
    0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

}  // namespace

// -------------------------------------------------------------- parsing
bool parseCommand(char* line, size_t length, Command& out) {
  out.name[0] = '\0';
  out.argCount = 0;
  if (line == nullptr || length == 0 || length > kMaxCommandLen) return false;

  size_t i = 0;
  // Skip leading spaces; an all-space line is not a command. A NUL byte ends
  // the line even when the caller passed a longer length, so a buffer holding
  // "PING\0FACE happy" can never smuggle a second command.
  while (i < length && isSpace(line[i])) ++i;
  if (i >= length || line[i] == '\0') return false;

  size_t nameLen = 0;
  while (i < length && !isSpace(line[i]) && line[i] != '\0') {
    if (nameLen + 1 >= sizeof(out.name)) return false;  // name too long
    out.name[nameLen++] = line[i++];
  }
  out.name[nameLen] = '\0';
  if (nameLen == 0) return false;

  while (i < length) {
    while (i < length && isSpace(line[i])) {
      line[i] = '\0';
      ++i;
    }
    if (i >= length || line[i] == '\0') break;
    if (out.argCount >= kMaxArgs) return false;  // refuse, never truncate
    size_t start = i;
    while (i < length && !isSpace(line[i]) && line[i] != '\0') ++i;
    size_t argLen = i - start;
    if (argLen == 0 || argLen >= kMaxArgLen) return false;
    if (i < length) line[i] = '\0';
    out.args[out.argCount++] = line + start;
    ++i;
  }
  return true;
}

bool parseInt(const char* text, long minValue, long maxValue, long& out) {
  if (text == nullptr || *text == '\0') return false;
  size_t i = 0;
  bool negative = false;
  if (text[0] == '-') {
    negative = true;
    i = 1;
    if (text[1] == '\0') return false;
  }
  long value = 0;
  for (; text[i] != '\0'; ++i) {
    if (!isDigit(text[i])) return false;
    value = value * 10 + (text[i] - '0');
    if (value > 1000000000L) return false;  // hard ceiling, no overflow
  }
  if (negative) value = -value;
  if (value < minValue || value > maxValue) return false;
  out = value;
  return true;
}

bool parseUInt(const char* text, unsigned long maxValue, unsigned long& out) {
  long value = 0;
  if (!parseInt(text, 0, 1000000000L, value)) return false;
  if ((unsigned long)value > maxValue) return false;
  out = (unsigned long)value;
  return true;
}

bool parseMac(const char* text, uint8_t out[6]) {
  if (text == nullptr) return false;
  size_t len = strlen(text);
  size_t pos = 0;
  for (size_t index = 0; index < 6; ++index) {
    if (pos + 2 > len) return false;
    int high = hexValue(text[pos]);
    int low = hexValue(text[pos + 1]);
    if (high < 0 || low < 0) return false;
    out[index] = (uint8_t)((high << 4) | low);
    pos += 2;
    if (index < 5) {
      if (pos < len && text[pos] == ':') {
        ++pos;
      } else if (pos >= len) {
        return false;
      }
    }
  }
  return pos == len;
}

bool parseHex(const char* text, uint8_t* out, size_t outLen) {
  if (text == nullptr || out == nullptr) return false;
  if (strlen(text) != outLen * 2) return false;
  for (size_t i = 0; i < outLen; ++i) {
    int high = hexValue(text[i * 2]);
    int low = hexValue(text[i * 2 + 1]);
    if (high < 0 || low < 0) return false;
    out[i] = (uint8_t)((high << 4) | low);
  }
  return true;
}

bool isPrintableAscii(const char* text, size_t maxLen) {
  if (text == nullptr) return false;
  size_t i = 0;
  for (; text[i] != '\0'; ++i) {
    if (i >= maxLen) return false;
    const unsigned char c = (unsigned char)text[i];
    if (c < 0x20 || c > 0x7e) return false;
  }
  return true;
}

// ---------------------------------------------------------------- JSON out
JsonWriter::JsonWriter(char* buffer, size_t capacity)
    : buffer_(buffer), capacity_(capacity), length_(0), overflow_(false), depth_(0) {
  memset(needComma_, 0, sizeof(needComma_));
  reset();
}

void JsonWriter::reset() {
  length_ = 0;
  overflow_ = false;
  depth_ = 0;
  memset(needComma_, 0, sizeof(needComma_));
  if (buffer_ != nullptr && capacity_ > 0) buffer_[0] = '\0';
}

void JsonWriter::putChar(char c) {
  if (buffer_ == nullptr || capacity_ == 0) {
    overflow_ = true;
    return;
  }
  if (length_ + 1 >= capacity_) {
    overflow_ = true;
    return;
  }
  buffer_[length_++] = c;
  buffer_[length_] = '\0';
}

void JsonWriter::putText(const char* text) {
  if (text == nullptr) return;
  for (size_t i = 0; text[i] != '\0'; ++i) putChar(text[i]);
}

void JsonWriter::putEscaped(const char* text) {
  putChar('"');
  if (text != nullptr) {
    for (size_t i = 0; text[i] != '\0'; ++i) {
      const unsigned char c = (unsigned char)text[i];
      switch (c) {
        case '"': putText("\\\""); break;
        case '\\': putText("\\\\"); break;
        case '\n': putText("\\n"); break;
        case '\r': putText("\\r"); break;
        case '\t': putText("\\t"); break;
        default:
          if (c < 0x20 || c > 0x7e) {
            putText("?");
          } else {
            putChar((char)c);
          }
      }
    }
  }
  putChar('"');
}

void JsonWriter::maybeComma() {
  if (depth_ == 0) return;
  const uint8_t index = (uint8_t)(depth_ - 1);
  if (needComma_[index]) putChar(',');
  needComma_[index] = true;
}

void JsonWriter::openContainer(char c) {
  putChar(c);
  if (depth_ < sizeof(needComma_)) {
    needComma_[depth_] = false;
    ++depth_;
  } else {
    overflow_ = true;
  }
}

void JsonWriter::beginObject() { maybeComma(); openContainer('{'); }
void JsonWriter::endObject() {
  if (depth_ == 0) { overflow_ = true; return; }
  --depth_;
  putChar('}');
}
void JsonWriter::beginArray() { maybeComma(); openContainer('['); }
void JsonWriter::endArray() {
  if (depth_ == 0) { overflow_ = true; return; }
  --depth_;
  putChar(']');
}

void JsonWriter::key(const char* name) {
  maybeComma();
  putEscaped(name);
  putChar(':');
  if (depth_ > 0) needComma_[depth_ - 1] = false;
}

void JsonWriter::string(const char* value) {
  maybeComma();
  putEscaped(value);
}

void JsonWriter::number(long value) {
  maybeComma();
  char digits[16];
  size_t count = 0;
  bool negative = value < 0;
  unsigned long magnitude = negative ? (unsigned long)(-value) : (unsigned long)value;
  if (magnitude == 0) digits[count++] = '0';
  while (magnitude > 0 && count < sizeof(digits)) {
    digits[count++] = (char)('0' + (magnitude % 10));
    magnitude /= 10;
  }
  if (negative) putChar('-');
  while (count > 0) putChar(digits[--count]);
}

void JsonWriter::boolean(bool value) {
  maybeComma();
  putText(value ? "true" : "false");
}

void JsonWriter::raw(const char* value) {
  maybeComma();
  putText(value);
}

// --------------------------------------------------------------- hashing
Sha256::Sha256() { begin(); }

void Sha256::begin() {
  state_[0] = 0x6a09e667u;
  state_[1] = 0xbb67ae85u;
  state_[2] = 0x3c6ef372u;
  state_[3] = 0xa54ff53au;
  state_[4] = 0x510e527fu;
  state_[5] = 0x9b05688cu;
  state_[6] = 0x1f83d9abu;
  state_[7] = 0x5be0cd19u;
  bitLength_ = 0;
  bufferLength_ = 0;
}

void Sha256::transform(const uint8_t block[64]) {
  uint32_t w[64];
  for (size_t i = 0; i < 16; ++i) {
    w[i] = ((uint32_t)block[i * 4] << 24) | ((uint32_t)block[i * 4 + 1] << 16) |
           ((uint32_t)block[i * 4 + 2] << 8) | ((uint32_t)block[i * 4 + 3]);
  }
  for (size_t i = 16; i < 64; ++i) {
    const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
    const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3];
  uint32_t e = state_[4], f = state_[5], g = state_[6], h = state_[7];
  for (size_t i = 0; i < 64; ++i) {
    const uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
    const uint32_t ch = (e & f) ^ ((~e) & g);
    const uint32_t temp1 = h + s1 + ch + kSha256K[i] + w[i];
    const uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
    const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
    const uint32_t temp2 = s0 + maj;
    h = g; g = f; f = e; e = d + temp1;
    d = c; c = b; b = a; a = temp1 + temp2;
  }
  state_[0] += a; state_[1] += b; state_[2] += c; state_[3] += d;
  state_[4] += e; state_[5] += f; state_[6] += g; state_[7] += h;
}

void Sha256::update(const void* data, size_t length) {
  const uint8_t* bytes = (const uint8_t*)data;
  if (bytes == nullptr) return;
  bitLength_ += (uint64_t)length * 8u;
  for (size_t i = 0; i < length; ++i) {
    buffer_[bufferLength_++] = bytes[i];
    if (bufferLength_ == 64) {
      transform(buffer_);
      bufferLength_ = 0;
    }
  }
}

void Sha256::finish(uint8_t out[32]) {
  const uint64_t bits = bitLength_;
  buffer_[bufferLength_++] = 0x80;
  if (bufferLength_ > 56) {
    while (bufferLength_ < 64) buffer_[bufferLength_++] = 0x00;
    transform(buffer_);
    bufferLength_ = 0;
  }
  while (bufferLength_ < 56) buffer_[bufferLength_++] = 0x00;
  for (int i = 7; i >= 0; --i) buffer_[bufferLength_++] = (uint8_t)((bits >> (i * 8)) & 0xff);
  transform(buffer_);
  for (size_t i = 0; i < 8; ++i) {
    out[i * 4] = (uint8_t)(state_[i] >> 24);
    out[i * 4 + 1] = (uint8_t)(state_[i] >> 16);
    out[i * 4 + 2] = (uint8_t)(state_[i] >> 8);
    out[i * 4 + 3] = (uint8_t)(state_[i]);
  }
  begin();
}

void sha256(const void* data, size_t length, uint8_t out[32]) {
  Sha256 hash;
  hash.update(data, length);
  hash.finish(out);
}

void hmacSha256(const uint8_t* key, size_t keyLength, const void* data,
                size_t dataLength, uint8_t out[32]) {
  uint8_t normalized[64];
  memset(normalized, 0, sizeof(normalized));
  if (keyLength > 64) {
    sha256(key, keyLength, normalized);
  } else if (key != nullptr) {
    memcpy(normalized, key, keyLength);
  }
  uint8_t inner[64];
  uint8_t outer[64];
  for (size_t i = 0; i < 64; ++i) {
    inner[i] = (uint8_t)(normalized[i] ^ 0x36);
    outer[i] = (uint8_t)(normalized[i] ^ 0x5c);
  }
  uint8_t innerHash[32];
  Sha256 first;
  first.update(inner, sizeof(inner));
  first.update(data, dataLength);
  first.finish(innerHash);
  Sha256 second;
  second.update(outer, sizeof(outer));
  second.update(innerHash, sizeof(innerHash));
  second.finish(out);
}

bool constantTimeEqual(const void* a, const void* b, size_t length) {
  if (a == nullptr || b == nullptr) return false;
  const uint8_t* left = (const uint8_t*)a;
  const uint8_t* right = (const uint8_t*)b;
  uint8_t difference = 0;
  for (size_t i = 0; i < length; ++i) difference |= (uint8_t)(left[i] ^ right[i]);
  return difference == 0;
}

void toHex(const uint8_t* input, size_t length, char* out) {
  static const char* digits = "0123456789abcdef";
  for (size_t i = 0; i < length; ++i) {
    out[i * 2] = digits[input[i] >> 4];
    out[i * 2 + 1] = digits[input[i] & 0x0f];
  }
  out[length * 2] = '\0';
}

size_t base64Encode(const uint8_t* input, size_t length, char* out, size_t capacity) {
  static const char* alphabet =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  if (out == nullptr || capacity == 0) return 0;
  size_t written = 0;
  size_t i = 0;
  while (i + 2 < length) {
    if (written + 5 > capacity) break;
    const uint32_t triple = ((uint32_t)input[i] << 16) | ((uint32_t)input[i + 1] << 8) |
                            (uint32_t)input[i + 2];
    out[written++] = alphabet[(triple >> 18) & 0x3f];
    out[written++] = alphabet[(triple >> 12) & 0x3f];
    out[written++] = alphabet[(triple >> 6) & 0x3f];
    out[written++] = alphabet[triple & 0x3f];
    i += 3;
  }
  if (i < length && written + 5 <= capacity) {
    uint32_t triple = (uint32_t)input[i] << 16;
    const bool twoBytes = (i + 1 < length);
    if (twoBytes) triple |= (uint32_t)input[i + 1] << 8;
    out[written++] = alphabet[(triple >> 18) & 0x3f];
    out[written++] = alphabet[(triple >> 12) & 0x3f];
    out[written++] = twoBytes ? alphabet[(triple >> 6) & 0x3f] : '=';
    out[written++] = '=';
  }
  out[written] = '\0';
  return written;
}

// ---------------------------------------------------------------- buffers
TextRing::TextRing() { clear(); }

void TextRing::clear() {
  next_ = 0;
  count_ = 0;
  for (size_t i = 0; i < kMaxContextEntries; ++i) {
    roles_[i][0] = '\0';
    texts_[i][0] = '\0';
  }
}

bool TextRing::push(const char* role, const char* text) {
  if (text == nullptr || *text == '\0') return false;
  copyBounded(roles_[next_], sizeof(roles_[next_]), role);
  copyBounded(texts_[next_], sizeof(texts_[next_]), text);
  next_ = (next_ + 1) % kMaxContextEntries;
  if (count_ < kMaxContextEntries) ++count_;
  return true;
}

const char* TextRing::roleAt(size_t index) const {
  if (index >= count_) return "";
  const size_t start = (next_ + kMaxContextEntries - count_) % kMaxContextEntries;
  return roles_[(start + index) % kMaxContextEntries];
}

const char* TextRing::textAt(size_t index) const {
  if (index >= count_) return "";
  const size_t start = (next_ + kMaxContextEntries - count_) % kMaxContextEntries;
  return texts_[(start + index) % kMaxContextEntries];
}

size_t TextRing::render(char* out, size_t capacity) const {
  if (out == nullptr || capacity == 0) return 0;
  size_t written = 0;
  out[0] = '\0';
  for (size_t i = 0; i < count_; ++i) {
    const char* role = roleAt(i);
    const char* text = textAt(i);
    for (size_t j = 0; role[j] != '\0' && written + 1 < capacity; ++j) out[written++] = role[j];
    if (written + 1 < capacity) out[written++] = ':';
    if (written + 1 < capacity) out[written++] = ' ';
    for (size_t j = 0; text[j] != '\0' && written + 1 < capacity; ++j) out[written++] = text[j];
    if (written + 1 < capacity) out[written++] = '\n';
  }
  out[written] = '\0';
  return written;
}

// ---------------------------------------------------------------- router
RouterState::RouterState() { reset(); }

void RouterState::reset() {
  providerCount_ = 0;
  currentIndex_ = -1;
  status_ = RouterStatus::IDLE;
  startedAt_ = 0;
  timeoutMs_ = 20000;
  replyLength_ = 0;
  reply_[0] = '\0';
  lastError_[0] = '\0';
  requests_ = 0;
  failures_ = 0;
  fallbacks_ = 0;
  for (size_t i = 0; i < 6; ++i) {
    providers_[i].id[0] = '\0';
    providers_[i].label[0] = '\0';
    providers_[i].model[0] = '\0';
    providers_[i].requiresKey = false;
    providers_[i].available = false;
    contexts_[i].clear();
  }
}

bool RouterState::addProvider(const char* id, const char* label, const char* model,
                              bool requiresKey, bool available) {
  if (id == nullptr || *id == '\0' || providerCount_ >= 6) return false;
  if (indexOf(id) >= 0) return false;
  ProviderInfo& info = providers_[providerCount_];
  copyBounded(info.id, sizeof(info.id), id);
  copyBounded(info.label, sizeof(info.label), label);
  copyBounded(info.model, sizeof(info.model), model);
  info.requiresKey = requiresKey;
  info.available = available;
  if (currentIndex_ < 0 && available) currentIndex_ = (int)providerCount_;
  ++providerCount_;
  return true;
}

const ProviderInfo* RouterState::providerAt(size_t index) const {
  if (index >= providerCount_) return nullptr;
  return &providers_[index];
}

int RouterState::indexOf(const char* id) const {
  if (id == nullptr) return -1;
  for (size_t i = 0; i < providerCount_; ++i) {
    if (strcmp(providers_[i].id, id) == 0) return (int)i;
  }
  return -1;
}

bool RouterState::select(const char* idOrNull, const char* modelOrNull) {
  int index = currentIndex_;
  if (idOrNull != nullptr && *idOrNull != '\0') {
    index = indexOf(idOrNull);
    if (index < 0) {
      copyBounded(lastError_, sizeof(lastError_), "unknown provider");
      return false;
    }
  }
  if (index < 0) {
    copyBounded(lastError_, sizeof(lastError_), "no provider");
    return false;
  }
  if (!providers_[index].available) {
    copyBounded(lastError_, sizeof(lastError_), "provider unavailable");
    return false;
  }
  currentIndex_ = index;
  if (modelOrNull != nullptr && *modelOrNull != '\0') {
    copyBounded(providers_[index].model, sizeof(providers_[index].model), modelOrNull);
  }
  return true;
}

const ProviderInfo* RouterState::current() const {
  if (currentIndex_ < 0 || (size_t)currentIndex_ >= providerCount_) return nullptr;
  return &providers_[currentIndex_];
}

bool RouterState::beginRequest(uint32_t now, uint32_t timeoutMs) {
  if (current() == nullptr) {
    copyBounded(lastError_, sizeof(lastError_), "no provider selected");
    return false;
  }
  status_ = RouterStatus::BUSY;
  startedAt_ = now;
  timeoutMs_ = timeoutMs == 0 ? 20000 : timeoutMs;
  replyLength_ = 0;
  reply_[0] = '\0';
  lastError_[0] = '\0';
  ++requests_;
  return true;
}

bool RouterState::appendDelta(const char* text) {
  if (status_ != RouterStatus::BUSY || text == nullptr) return false;
  for (size_t i = 0; text[i] != '\0'; ++i) {
    if (replyLength_ + 1 >= sizeof(reply_)) {
      copyBounded(lastError_, sizeof(lastError_), "reply overflow");
      status_ = RouterStatus::ERROR;
      ++failures_;
      return false;
    }
    reply_[replyLength_++] = text[i];
  }
  reply_[replyLength_] = '\0';
  return true;
}

void RouterState::complete() {
  if (status_ != RouterStatus::BUSY) return;
  status_ = RouterStatus::IDLE;
  if (currentIndex_ >= 0) {
    contexts_[currentIndex_].push("user", reply_);
  }
}

void RouterState::fail(const char* reason) {
  status_ = RouterStatus::ERROR;
  copyBounded(lastError_, sizeof(lastError_), reason ? reason : "error");
  ++failures_;
}

bool RouterState::timedOut(uint32_t now) const {
  return status_ == RouterStatus::BUSY && (uint32_t)(now - startedAt_) >= timeoutMs_;
}

uint32_t RouterState::elapsedMs(uint32_t now) const {
  return status_ == RouterStatus::BUSY ? (uint32_t)(now - startedAt_) : 0;
}

bool RouterState::failover() {
  if (providerCount_ == 0) return false;
  for (size_t step = 1; step <= providerCount_; ++step) {
    const size_t candidate = ((size_t)(currentIndex_ < 0 ? 0 : currentIndex_) + step) % providerCount_;
    if (providers_[candidate].available) {
      currentIndex_ = (int)candidate;
      ++fallbacks_;
      status_ = RouterStatus::IDLE;
      copyBounded(lastError_, sizeof(lastError_), "failover");
      return true;
    }
  }
  copyBounded(lastError_, sizeof(lastError_), "no provider available");
  status_ = RouterStatus::OFFLINE;
  return false;
}

TextRing& RouterState::context(int providerIndex) {
  static TextRing empty;
  if (providerIndex < 0 || (size_t)providerIndex >= 6) return empty;
  return contexts_[providerIndex];
}

const TextRing& RouterState::context(int providerIndex) const {
  static TextRing empty;
  if (providerIndex < 0 || (size_t)providerIndex >= 6) return empty;
  return contexts_[providerIndex];
}

// ---------------------------------------------------------------- timers
TimerStore::TimerStore() { cancelAll(); }

bool TimerStore::add(TimerKind kind, uint32_t now, uint32_t durationMs, const char* label) {
  if (count_ >= 4 || durationMs == 0) return false;
  TimerSlot& slot = slots_[count_];
  slot.active = true;
  slot.kind = kind;
  slot.dueAt = now + durationMs;
  slot.durationMs = durationMs;
  copyBounded(slot.label, sizeof(slot.label), label);
  ++count_;
  return true;
}

bool TimerStore::cancel(size_t index) {
  if (index >= count_) return false;
  for (size_t i = index; i + 1 < count_; ++i) slots_[i] = slots_[i + 1];
  --count_;
  return true;
}

void TimerStore::cancelAll() {
  count_ = 0;
  for (size_t i = 0; i < 4; ++i) {
    slots_[i].active = false;
    slots_[i].kind = TimerKind::COUNTDOWN;
    slots_[i].dueAt = 0;
    slots_[i].durationMs = 0;
    slots_[i].label[0] = '\0';
  }
}

const TimerSlot* TimerStore::at(size_t index) const {
  if (index >= count_) return nullptr;
  return &slots_[index];
}

bool TimerStore::popDue(uint32_t now, TimerSlot& out) {
  for (size_t i = 0; i < count_; ++i) {
    if ((int32_t)(now - slots_[i].dueAt) >= 0) {
      out = slots_[i];
      cancel(i);
      return true;
    }
  }
  return false;
}

int32_t TimerStore::remainingMs(size_t index, uint32_t now) const {
  if (index >= count_) return 0;
  const int32_t remaining = (int32_t)(slots_[index].dueAt - now);
  return remaining < 0 ? 0 : remaining;
}

// ----------------------------------------------------------------- mood
MoodEngine::MoodEngine() : base_(0), impulse_(0), impulseUntil_(0), lastTick_(0) {}

void MoodEngine::setBase(int value) {
  if (value < -100) value = -100;
  if (value > 100) value = 100;
  base_ = value;
}

void MoodEngine::impulse(int delta, uint32_t now, uint32_t holdMs) {
  if (delta < -100) delta = -100;
  if (delta > 100) delta = 100;
  impulse_ = (int8_t)delta;
  impulseUntil_ = now + holdMs;
}

int8_t MoodEngine::transient(uint32_t now) const {
  return (int32_t)(now - impulseUntil_) >= 0 ? 0 : impulse_;
}

int8_t MoodEngine::value(uint32_t now) const {
  int16_t combined = (int16_t)base_ + (int16_t)transient(now);
  if (combined > 100) combined = 100;
  if (combined < -100) combined = -100;
  return (int8_t)combined;
}

void MoodEngine::tick(uint32_t now) {
  if (lastTick_ == 0) {
    lastTick_ = now;
    return;
  }
  const uint32_t elapsed = now - lastTick_;
  if (elapsed < 1000) return;
  lastTick_ = now;
  // The base mood drifts back towards neutral by one point per 2 s.
  const uint32_t steps = elapsed / 2000;
  if (steps == 0) return;
  for (uint32_t i = 0; i < steps; ++i) {
    if (base_ > 0) --base_;
    else if (base_ < 0) ++base_;
  }
}

// --------------------------------------------------------------- gestures
GestureDetector::GestureDetector()
    : debounceMs_(35), doubleMs_(330), longMs_(750), last_(false), changedAt_(0),
      pressedAt_(0), lastReleaseAt_(0), tapCount_(0), longSent_(false) {}

void GestureDetector::configure(uint32_t debounceMs, uint32_t doubleMs, uint32_t longMs) {
  debounceMs_ = debounceMs;
  doubleMs_ = doubleMs;
  longMs_ = longMs;
}

void GestureDetector::reset() {
  last_ = false;
  changedAt_ = 0;
  pressedAt_ = 0;
  lastReleaseAt_ = 0;
  tapCount_ = 0;
  longSent_ = false;
}

Gesture GestureDetector::update(bool pressed, uint32_t now) {
  if (pressed != last_) {
    last_ = pressed;
    changedAt_ = now;
    if (pressed) {
      pressedAt_ = now;
      longSent_ = false;
    }
    return Gesture::NONE;  // debounce window starts now
  }
  if ((uint32_t)(now - changedAt_) < debounceMs_) return Gesture::NONE;

  if (pressed) {
    if (pressedAt_ == 0) {
      pressedAt_ = now;
      longSent_ = false;
      return Gesture::NONE;
    }
    if (!longSent_ && (uint32_t)(now - pressedAt_) >= longMs_) {
      longSent_ = true;
      tapCount_ = 0;
      return Gesture::LONG_PRESS;
    }
    return Gesture::NONE;
  }

  // Released.
  if (pressedAt_ == 0) return Gesture::NONE;
  const uint32_t heldMs = now - pressedAt_;
  pressedAt_ = 0;
  if (longSent_) return Gesture::NONE;
  if (heldMs < debounceMs_) return Gesture::NONE;

  if (tapCount_ > 0 && (uint32_t)(now - lastReleaseAt_) > doubleMs_) tapCount_ = 0;
  ++tapCount_;
  lastReleaseAt_ = now;
  if (tapCount_ == 1) return Gesture::NONE;  // wait for a possible second tap
  if (tapCount_ == 2) return Gesture::NONE;  // wait for a possible third tap
  tapCount_ = 0;
  return Gesture::TRIPLE_TAP;
}

// ------------------------------------------------------------ auth helpers
bool sessionAllowed(const SessionState& session, uint32_t now) {
  return (int32_t)(now - session.lockUntil) >= 0;
}

void sessionFail(SessionState& session, uint32_t now, uint32_t lockMs) {
  if (session.failures < 0xffffffffu) ++session.failures;
  // Exponential lockout: 2 s, 4 s, 8 s ... capped at lockMs.
  uint32_t lock = 2000u << (session.failures > 5 ? 5 : session.failures - 1);
  if (session.failures == 0) lock = 2000u;
  if (lock > lockMs) lock = lockMs;
  session.lockUntil = now + lock;
  session.authenticated = false;
}

void sessionSuccess(SessionState& session, uint32_t now) {
  session.authenticated = true;
  session.authenticatedAt = now;
  session.lastSeenAt = now;
  session.failures = 0;
  session.lockUntil = 0;
}

void sessionTouch(SessionState& session, uint32_t now) { session.lastSeenAt = now; }

bool nonceAcceptable(const char* nonce, const char* lastNonce) {
  if (nonce == nullptr || lastNonce == nullptr) return false;
  return strcmp(nonce, lastNonce) != 0;
}

}  // namespace ego
