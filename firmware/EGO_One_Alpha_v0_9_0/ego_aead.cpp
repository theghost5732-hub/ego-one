// ego_aead.cpp — see ego_aead.h for why this is ChaCha20-Poly1305.
//
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#include "ego_aead.h"

#include <string.h>

#include "ego_core.h"

namespace ego {
namespace aead {
namespace {

inline uint32_t rotl32(uint32_t value, int bits) {
  return (value << bits) | (value >> (32 - bits));
}

inline uint32_t load32le(const uint8_t* p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

inline void store32le(uint8_t* p, uint32_t value) {
  p[0] = (uint8_t)value;
  p[1] = (uint8_t)(value >> 8);
  p[2] = (uint8_t)(value >> 16);
  p[3] = (uint8_t)(value >> 24);
}

inline void quarterRound(uint32_t& a, uint32_t& b, uint32_t& c, uint32_t& d) {
  a += b; d ^= a; d = rotl32(d, 16);
  c += d; b ^= c; b = rotl32(b, 12);
  a += b; d ^= a; d = rotl32(d, 8);
  c += d; b ^= c; b = rotl32(b, 7);
}

}  // namespace

void chacha20Block(const uint8_t key[kKeyLength], uint32_t counter,
                   const uint8_t nonce[kNonceLength], uint8_t out[64]) {
  uint32_t state[16];
  state[0] = 0x61707865u;  // "expa"
  state[1] = 0x3320646eu;  // "nd 3"
  state[2] = 0x79622d32u;  // "2-by"
  state[3] = 0x6b206574u;  // "te k"
  for (int i = 0; i < 8; ++i) state[4 + i] = load32le(key + 4 * i);
  state[12] = counter;
  for (int i = 0; i < 3; ++i) state[13 + i] = load32le(nonce + 4 * i);

  uint32_t x[16];
  memcpy(x, state, sizeof(x));
  for (int round = 0; round < 10; ++round) {
    quarterRound(x[0], x[4], x[8], x[12]);
    quarterRound(x[1], x[5], x[9], x[13]);
    quarterRound(x[2], x[6], x[10], x[14]);
    quarterRound(x[3], x[7], x[11], x[15]);
    quarterRound(x[0], x[5], x[10], x[15]);
    quarterRound(x[1], x[6], x[11], x[12]);
    quarterRound(x[2], x[7], x[8], x[13]);
    quarterRound(x[3], x[4], x[9], x[14]);
  }
  for (int i = 0; i < 16; ++i) store32le(out + 4 * i, x[i] + state[i]);
}

void chacha20Xor(const uint8_t key[kKeyLength], uint32_t counter,
                 const uint8_t nonce[kNonceLength], const uint8_t* in,
                 size_t length, uint8_t* out) {
  uint8_t block[64];
  size_t offset = 0;
  while (offset < length) {
    chacha20Block(key, counter, nonce, block);
    const size_t take = (length - offset < 64) ? (length - offset) : 64;
    for (size_t i = 0; i < take; ++i) {
      out[offset + i] = (uint8_t)((in ? in[offset + i] : 0) ^ block[i]);
    }
    memset(block, 0, sizeof(block));
    ++counter;
    offset += take;
  }
}

Poly1305::Poly1305() { begin(nullptr); }

void Poly1305::begin(const uint8_t key[32]) {
  memset(r_, 0, sizeof(r_));
  memset(h_, 0, sizeof(h_));
  memset(pad_, 0, sizeof(pad_));
  memset(buffer_, 0, sizeof(buffer_));
  leftover_ = 0;
  if (key == nullptr) return;
  // r is clamped: the top four bits of each 32-bit word are cleared in a way
  // that also clears the bits the polynomial reduction cannot use.
  r_[0] = load32le(key + 0) & 0x3ffffffu;
  r_[1] = (load32le(key + 3) >> 2) & 0x3ffff03u;
  r_[2] = (load32le(key + 6) >> 4) & 0x3ffc0ffu;
  r_[3] = (load32le(key + 9) >> 6) & 0x3f03fffu;
  r_[4] = (load32le(key + 12) >> 8) & 0x00fffffu;
  pad_[0] = load32le(key + 16);
  pad_[1] = load32le(key + 20);
  pad_[2] = load32le(key + 24);
  pad_[3] = load32le(key + 28);
}

void Poly1305::blocks(const uint8_t* m, size_t bytes, uint32_t hibit) {
  const uint32_t r0 = r_[0], r1 = r_[1], r2 = r_[2], r3 = r_[3], r4 = r_[4];
  const uint32_t s1 = r1 * 5, s2 = r2 * 5, s3 = r3 * 5, s4 = r4 * 5;
  uint32_t h0 = h_[0], h1 = h_[1], h2 = h_[2], h3 = h_[3], h4 = h_[4];

  while (bytes >= 16) {
    h0 += load32le(m + 0) & 0x3ffffffu;
    h1 += (load32le(m + 3) >> 2) & 0x3ffffffu;
    h2 += (load32le(m + 6) >> 4) & 0x3ffffffu;
    h3 += (load32le(m + 9) >> 6) & 0x3ffffffu;
    h4 += (load32le(m + 12) >> 8) | hibit;

    uint64_t d0 = (uint64_t)h0 * r0 + (uint64_t)h1 * s4 + (uint64_t)h2 * s3 +
                  (uint64_t)h3 * s2 + (uint64_t)h4 * s1;
    uint64_t d1 = (uint64_t)h0 * r1 + (uint64_t)h1 * r0 + (uint64_t)h2 * s4 +
                  (uint64_t)h3 * s3 + (uint64_t)h4 * s2;
    uint64_t d2 = (uint64_t)h0 * r2 + (uint64_t)h1 * r1 + (uint64_t)h2 * r0 +
                  (uint64_t)h3 * s4 + (uint64_t)h4 * s3;
    uint64_t d3 = (uint64_t)h0 * r3 + (uint64_t)h1 * r2 + (uint64_t)h2 * r1 +
                  (uint64_t)h3 * r0 + (uint64_t)h4 * s4;
    uint64_t d4 = (uint64_t)h0 * r4 + (uint64_t)h1 * r3 + (uint64_t)h2 * r2 +
                  (uint64_t)h3 * r1 + (uint64_t)h4 * r0;

    uint32_t carry = (uint32_t)(d0 >> 26);
    h0 = (uint32_t)d0 & 0x3ffffffu;
    d1 += carry;
    carry = (uint32_t)(d1 >> 26);
    h1 = (uint32_t)d1 & 0x3ffffffu;
    d2 += carry;
    carry = (uint32_t)(d2 >> 26);
    h2 = (uint32_t)d2 & 0x3ffffffu;
    d3 += carry;
    carry = (uint32_t)(d3 >> 26);
    h3 = (uint32_t)d3 & 0x3ffffffu;
    d4 += carry;
    carry = (uint32_t)(d4 >> 26);
    h4 = (uint32_t)d4 & 0x3ffffffu;
    h0 += carry * 5;
    carry = h0 >> 26;
    h0 &= 0x3ffffffu;
    h1 += carry;

    m += 16;
    bytes -= 16;
  }

  h_[0] = h0;
  h_[1] = h1;
  h_[2] = h2;
  h_[3] = h3;
  h_[4] = h4;
}

void Poly1305::update(const void* data, size_t length) {
  if (data == nullptr || length == 0) return;
  const uint8_t* m = (const uint8_t*)data;
  if (leftover_ > 0) {
    const size_t need = 16 - leftover_;
    if (length < need) {
      memcpy(buffer_ + leftover_, m, length);
      leftover_ += length;
      return;
    }
    memcpy(buffer_ + leftover_, m, need);
    blocks(buffer_, 16, (uint32_t)1 << 24);
    m += need;
    length -= need;
    leftover_ = 0;
  }
  if (length >= 16) {
    const size_t whole = length & ~(size_t)15;
    blocks(m, whole, (uint32_t)1 << 24);
    m += whole;
    length -= whole;
  }
  if (length > 0) {
    memcpy(buffer_, m, length);
    leftover_ = length;
  }
}

void Poly1305::finish(uint8_t tag[kTagLength]) {
  if (leftover_ > 0) {
    buffer_[leftover_] = 1;
    memset(buffer_ + leftover_ + 1, 0, 16 - leftover_ - 1);
    blocks(buffer_, 16, 0);
    leftover_ = 0;
  }

  uint32_t h0 = h_[0], h1 = h_[1], h2 = h_[2], h3 = h_[3], h4 = h_[4];
  uint32_t carry;
  carry = h1 >> 26; h1 &= 0x3ffffffu; h2 += carry;
  carry = h2 >> 26; h2 &= 0x3ffffffu; h3 += carry;
  carry = h3 >> 26; h3 &= 0x3ffffffu; h4 += carry;
  carry = h4 >> 26; h4 &= 0x3ffffffu; h0 += carry * 5;
  carry = h0 >> 26; h0 &= 0x3ffffffu; h1 += carry;

  // Compute h - p and keep it if it did not go negative, i.e. if h >= p.
  uint32_t g0 = h0 + 5;
  carry = g0 >> 26; g0 &= 0x3ffffffu;
  uint32_t g1 = h1 + carry;
  carry = g1 >> 26; g1 &= 0x3ffffffu;
  uint32_t g2 = h2 + carry;
  carry = g2 >> 26; g2 &= 0x3ffffffu;
  uint32_t g3 = h3 + carry;
  carry = g3 >> 26; g3 &= 0x3ffffffu;
  uint32_t g4 = h4 + carry - ((uint32_t)1 << 26);
  // g4 is a signed value in the reference code; a borrow means h < p.
  const uint32_t mask = (g4 >> 31) - 1;  // 0xffffffff when h >= p, else 0
  g0 &= mask; g1 &= mask; g2 &= mask; g3 &= mask; g4 &= mask;
  const uint32_t notMask = ~mask;
  h0 = (h0 & notMask) | g0;
  h1 = (h1 & notMask) | g1;
  h2 = (h2 & notMask) | g2;
  h3 = (h3 & notMask) | g3;
  h4 = (h4 & notMask) | g4;

  // h = h % 2^128, then add the pad (s).
  uint32_t f0 = (h0 | (h1 << 26));
  uint32_t f1 = ((h1 >> 6) | (h2 << 20));
  uint32_t f2 = ((h2 >> 12) | (h3 << 14));
  uint32_t f3 = ((h3 >> 18) | (h4 << 8));

  uint64_t sum = (uint64_t)f0 + pad_[0];
  store32le(tag + 0, (uint32_t)sum);
  sum = (uint64_t)f1 + pad_[1] + (sum >> 32);
  store32le(tag + 4, (uint32_t)sum);
  sum = (uint64_t)f2 + pad_[2] + (sum >> 32);
  store32le(tag + 8, (uint32_t)sum);
  sum = (uint64_t)f3 + pad_[3] + (sum >> 32);
  store32le(tag + 12, (uint32_t)sum);
}

namespace {

// The Poly1305 input for AEAD: AAD, zero padding to a 16-byte boundary, the
// ciphertext, zero padding, then the two lengths as little-endian 64-bit.
void macBlock(Poly1305& mac, const uint8_t* aad, size_t aadLength,
              const uint8_t* ciphertext, size_t length) {
  static const uint8_t zeros[16] = {0};
  if (aadLength > 0) mac.update(aad, aadLength);
  const size_t aadPad = (16 - (aadLength % 16)) % 16;
  if (aadPad) mac.update(zeros, aadPad);
  if (length > 0) mac.update(ciphertext, length);
  const size_t textPad = (16 - (length % 16)) % 16;
  if (textPad) mac.update(zeros, textPad);
  // RFC 8439 section 2.8: both lengths are in bytes, little-endian 64-bit. The
  // appendix A.5 dump shows 0c (12) for a 12-byte AAD and 0109 (265) for a
  // 265-byte ciphertext, not the bit counts.
  uint8_t lengths[16];
  const uint64_t aadBytes = (uint64_t)aadLength;
  const uint64_t textBytes = (uint64_t)length;
  for (int i = 0; i < 8; ++i) {
    lengths[i] = (uint8_t)(aadBytes >> (8 * i));
    lengths[8 + i] = (uint8_t)(textBytes >> (8 * i));
  }
  mac.update(lengths, sizeof(lengths));
}

}  // namespace

bool seal(const uint8_t key[kKeyLength], const uint8_t nonce[kNonceLength],
          const void* aad, size_t aadLength, const void* plaintext, size_t length,
          uint8_t* out, uint8_t tag[kTagLength]) {
  if (key == nullptr || nonce == nullptr || out == nullptr || tag == nullptr) return false;
  if (length > 0 && plaintext == nullptr) return false;

  uint8_t oneTimeKey[64];
  chacha20Block(key, 0, nonce, oneTimeKey);
  chacha20Xor(key, 1, nonce, (const uint8_t*)plaintext, length, out);

  Poly1305 mac;
  mac.begin(oneTimeKey);
  macBlock(mac, (const uint8_t*)aad, aadLength, out, length);
  mac.finish(tag);

  memset(oneTimeKey, 0, sizeof(oneTimeKey));
  return true;
}

bool open(const uint8_t key[kKeyLength], const uint8_t nonce[kNonceLength],
          const void* aad, size_t aadLength, const void* ciphertext, size_t length,
          const uint8_t tag[kTagLength], uint8_t* out) {
  if (key == nullptr || nonce == nullptr || tag == nullptr || out == nullptr) return false;
  if (length > 0 && ciphertext == nullptr) return false;

  uint8_t oneTimeKey[64];
  chacha20Block(key, 0, nonce, oneTimeKey);

  uint8_t expected[kTagLength];
  Poly1305 mac;
  mac.begin(oneTimeKey);
  macBlock(mac, (const uint8_t*)aad, aadLength, (const uint8_t*)ciphertext, length);
  mac.finish(expected);
  const bool ok = ego::constantTimeEqual(expected, tag, kTagLength);
  memset(oneTimeKey, 0, sizeof(oneTimeKey));
  memset(expected, 0, sizeof(expected));
  if (!ok) return false;

  chacha20Xor(key, 1, nonce, (const uint8_t*)ciphertext, length, out);
  return true;
}

void hkdf(const void* salt, size_t saltLength, const void* ikm, size_t ikmLength,
          const void* info, size_t infoLength, uint8_t* out, size_t outLength) {
  if (out == nullptr || outLength == 0) return;
  // Extract: PRK = HMAC(salt, ikm). An empty salt is 32 zero bytes (RFC 5869).
  uint8_t zeroSalt[32] = {0};
  const uint8_t* saltBytes = (const uint8_t*)salt;
  if (saltBytes == nullptr || saltLength == 0) {
    saltBytes = zeroSalt;
    saltLength = sizeof(zeroSalt);
  }
  uint8_t prk[32];
  ego::hmacSha256(saltBytes, saltLength, ikm, ikmLength, prk);

  // Expand: T(n) = HMAC(PRK, T(n-1) || info || n), one byte of counter.
  uint8_t previous[32];
  size_t previousLength = 0;
  size_t written = 0;
  uint8_t counter = 1;
  while (written < outLength) {
    uint8_t message[32 + 64 + 1];
    size_t messageLength = 0;
    if (previousLength > 0) {
      memcpy(message, previous, previousLength);
      messageLength = previousLength;
    }
    const uint8_t* infoBytes = (const uint8_t*)info;
    size_t copy = infoLength;
    if (copy > sizeof(message) - messageLength - 1) {
      copy = sizeof(message) - messageLength - 1;
    }
    if (copy > 0 && infoBytes != nullptr) {
      memcpy(message + messageLength, infoBytes, copy);
      messageLength += copy;
    }
    message[messageLength++] = counter;
    ego::hmacSha256(prk, sizeof(prk), message, messageLength, previous);
    previousLength = sizeof(previous);
    const size_t take = (outLength - written < 32) ? (outLength - written) : 32;
    memcpy(out + written, previous, take);
    written += take;
    ++counter;
    if (counter == 0) break;  // 255 blocks is the RFC limit
  }
  memset(prk, 0, sizeof(prk));
  memset(previous, 0, sizeof(previous));
}

}  // namespace aead
}  // namespace ego
