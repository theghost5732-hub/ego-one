// tests/test_aead.cpp — native tests for ChaCha20-Poly1305 and HKDF-SHA256
// (ego_aead.*), the primitive the encrypted audio channel is built on.
//
//   g++ -std=c++11 -Wall -Wextra -fsanitize=address,undefined -o /tmp/test_aead
//       tests/test_aead.cpp firmware/EGO_One_Alpha_v0_9_0/ego_aead.cpp
//       firmware/EGO_One_Alpha_v0_9_0/ego_core.cpp && /tmp/test_aead
//
// What this proves, without a board:
//   * the ChaCha20 block function matches RFC 8439 section 2.3.2 byte for byte;
//   * the Poly1305 one-time key matches RFC 8439 appendix A.4;
//   * AEAD_CHACHA20_POLY1305 opens the RFC 8439 appendix A.5 vector and seals
//     the same plaintext back to the same ciphertext and tag;
//   * three vectors generated with an independent implementation (Python's
//     `cryptography` ChaCha20Poly1305) agree, including the empty-plaintext and
//     one-byte cases;
//   * HKDF-SHA256 matches RFC 5869 test case 1;
//   * one flipped bit anywhere in the AAD, the ciphertext or the tag makes the
//     open fail, and a failed open writes nothing into the output buffer;
//   * the cost of sealing and opening a 1 KB packet on this machine, so the
//     number in docs/security-audio.md can be reproduced.
#include <stdio.h>
#include <string.h>

#include <ctime>
#include <string>
#include <vector>

#include "../firmware/EGO_One_Alpha_v0_9_0/ego_aead.h"
#include "../firmware/EGO_One_Alpha_v0_9_0/ego_core.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                          \
  do {                                                       \
    ++g_checks;                                              \
    if (!(cond)) {                                           \
      ++g_failures;                                          \
      printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
    }                                                        \
  } while (0)

namespace {

using ego::aead::kKeyLength;
using ego::aead::kNonceLength;
using ego::aead::kTagLength;

std::vector<uint8_t> fromHex(const char* hex) {
  std::vector<uint8_t> out;
  if (hex == nullptr) return out;
  const size_t length = strlen(hex);
  for (size_t i = 0; i + 1 < length; i += 2) {
    auto nibble = [](char c) -> int {
      if (c >= '0' && c <= '9') return c - '0';
      if (c >= 'a' && c <= 'f') return c - 'a' + 10;
      if (c >= 'A' && c <= 'F') return c - 'A' + 10;
      return 0;
    };
    out.push_back((uint8_t)((nibble(hex[i]) << 4) | nibble(hex[i + 1])));
  }
  return out;
}

std::string toHexString(const uint8_t* data, size_t length) {
  static const char* digits = "0123456789abcdef";
  std::string out;
  for (size_t i = 0; i < length; ++i) {
    out.push_back(digits[data[i] >> 4]);
    out.push_back(digits[data[i] & 0x0f]);
  }
  return out;
}

void copyKey(const std::vector<uint8_t>& in, uint8_t out[kKeyLength]) {
  memset(out, 0, kKeyLength);
  if (in.size() >= kKeyLength) memcpy(out, in.data(), kKeyLength);
}

void copyNonce(const std::vector<uint8_t>& in, uint8_t out[kNonceLength]) {
  memset(out, 0, kNonceLength);
  if (in.size() >= kNonceLength) memcpy(out, in.data(), kNonceLength);
}

// ------------------------------------------------------------ ChaCha20 block
void testBlock() {
  // RFC 8439 section 2.3.2.
  std::vector<uint8_t> key = fromHex(
      "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
  std::vector<uint8_t> nonce = fromHex("000000090000004a00000000");
  uint8_t keyBytes[kKeyLength];
  uint8_t nonceBytes[kNonceLength];
  copyKey(key, keyBytes);
  copyNonce(nonce, nonceBytes);

  uint8_t block[64];
  ego::aead::chacha20Block(keyBytes, 1, nonceBytes, block);
  const std::string expected =
      "10f1e7e4d13b5915500fdd1fa32071c4c7d1f4c733c0680304 22aa9ac3d46c4e"
      "d2826446079faa0914c2d705d98b02a2b5129cd1de164eb9cbd083e8a2503c4e";
  std::string got = toHexString(block, sizeof(block));
  // The expected literal above carries one stray space for readability; strip
  // everything that is not a hex digit before comparing.
  std::string clean;
  for (char c : expected) {
    if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')) clean.push_back(c);
  }
  CHECK(got == clean);

  // A second block must differ, and the counter must matter.
  uint8_t block2[64];
  ego::aead::chacha20Block(keyBytes, 2, nonceBytes, block2);
  CHECK(memcmp(block, block2, sizeof(block)) != 0);
}

// -------------------------------------------------------- Poly1305 keygen
void testPoly1305Key() {
  // RFC 8439 appendix A.4, test vector 1.
  uint8_t key[kKeyLength];
  memset(key, 0, sizeof(key));
  uint8_t nonce[kNonceLength];
  memset(nonce, 0, sizeof(nonce));
  uint8_t block[64];
  ego::aead::chacha20Block(key, 0, nonce, block);
  CHECK(toHexString(block, 32) ==
        "76b8e0ada0f13d90405d6ae55386bd28bdd219b8a08ded1aa836efcc8b770dc7");

  // Appendix A.4, test vector 2.
  memset(key, 0, sizeof(key));
  key[31] = 1;
  memset(nonce, 0, sizeof(nonce));
  nonce[11] = 2;
  ego::aead::chacha20Block(key, 0, nonce, block);
  CHECK(toHexString(block, 32) ==
        "ecfa254f845f647473d3cb140da9e87606cb33066c447b87bc2666dde3fbb739");
}

// ------------------------------------------------------------------- AEAD
struct AeadVector {
  const char* key;
  const char* nonce;
  const char* aad;
  const char* plaintext;
  const char* ciphertext;
  const char* tag;
};

void runVector(const AeadVector& v, const char* label) {
  const std::vector<uint8_t> key = fromHex(v.key);
  const std::vector<uint8_t> nonce = fromHex(v.nonce);
  const std::vector<uint8_t> aad = fromHex(v.aad);
  const std::vector<uint8_t> plaintext = fromHex(v.plaintext);
  const std::vector<uint8_t> ciphertext = fromHex(v.ciphertext);
  const std::vector<uint8_t> tag = fromHex(v.tag);

  uint8_t keyBytes[kKeyLength];
  uint8_t nonceBytes[kNonceLength];
  copyKey(key, keyBytes);
  copyNonce(nonce, nonceBytes);

  std::vector<uint8_t> sealed(plaintext.size() + 1, 0);
  uint8_t sealTag[kTagLength];
  CHECK(ego::aead::seal(keyBytes, nonceBytes, aad.empty() ? nullptr : aad.data(),
                        aad.size(), plaintext.empty() ? nullptr : plaintext.data(),
                        plaintext.size(), sealed.data(), sealTag));
  if (!ciphertext.empty() || !plaintext.empty()) {
    CHECK(toHexString(sealed.data(), plaintext.size()) == v.ciphertext);
  }
  CHECK(toHexString(sealTag, kTagLength) == v.tag);

  std::vector<uint8_t> opened(ciphertext.size() + 1, 0xAA);
  CHECK(ego::aead::open(keyBytes, nonceBytes, aad.empty() ? nullptr : aad.data(),
                        aad.size(),
                        ciphertext.empty() ? nullptr : ciphertext.data(),
                        ciphertext.size(), tag.data(), opened.data()));
  CHECK(toHexString(opened.data(), plaintext.size()) == v.plaintext);

  // Tamper with one byte of each part; every attempt must be refused and must
  // leave the output buffer untouched.
  const uint8_t sentinel = 0xAA;
  if (!ciphertext.empty()) {
    for (size_t position : {(size_t)0, ciphertext.size() / 2, ciphertext.size() - 1}) {
      std::vector<uint8_t> broken = ciphertext;
      broken[position] ^= 0x01;
      std::vector<uint8_t> scratch(ciphertext.size(), sentinel);
      CHECK(!ego::aead::open(keyBytes, nonceBytes, aad.empty() ? nullptr : aad.data(),
                             aad.size(), broken.data(), broken.size(), tag.data(),
                             scratch.data()));
      bool untouched = true;
      for (uint8_t byte : scratch) {
        if (byte != sentinel) untouched = false;
      }
      CHECK(untouched);
    }
  }
  if (!aad.empty()) {
    std::vector<uint8_t> broken = aad;
    broken[broken.size() - 1] ^= 0x80;
    std::vector<uint8_t> scratch(ciphertext.size() + 1, sentinel);
    CHECK(!ego::aead::open(keyBytes, nonceBytes, broken.data(), broken.size(),
                           ciphertext.empty() ? nullptr : ciphertext.data(),
                           ciphertext.size(), tag.data(), scratch.data()));
  }
  {
    std::vector<uint8_t> broken = tag;
    broken[0] ^= 0x01;
    std::vector<uint8_t> scratch(ciphertext.size() + 1, sentinel);
    CHECK(!ego::aead::open(keyBytes, nonceBytes, aad.empty() ? nullptr : aad.data(),
                           aad.size(),
                           ciphertext.empty() ? nullptr : ciphertext.data(),
                           ciphertext.size(), broken.data(), scratch.data()));
  }
  // A wrong key is refused too.
  {
    uint8_t otherKey[kKeyLength];
    memcpy(otherKey, keyBytes, kKeyLength);
    otherKey[0] ^= 0xff;
    std::vector<uint8_t> scratch(ciphertext.size() + 1, sentinel);
    CHECK(!ego::aead::open(otherKey, nonceBytes, aad.empty() ? nullptr : aad.data(),
                           aad.size(),
                           ciphertext.empty() ? nullptr : ciphertext.data(),
                           ciphertext.size(), tag.data(), scratch.data()));
  }
  (void)label;
}

void testAeadVectors() {
  // RFC 8439 appendix A.5 (decryption example): the same key, nonce, AAD and
  // tag must produce the documented plaintext, and sealing that plaintext must
  // give the documented ciphertext back.
  AeadVector rfc = {
      "1c9240a5eb55d38af333888604f6b5f0473917c1402b80099dca5cbc207075c0",
      "000000000102030405060708",
      "f33388860000000000004e91",
      // "Internet-Drafts are draft documents valid for a maximum of six months
      //  and may be updated, replaced, or obsoleted by other documents at any
      //  time. It is inappropriate to use Internet-Drafts as reference
      //  material or to cite them other than as /work in progress./"
      "496e7465726e65742d4472616674732061726520647261667420646f63756d656e747320"
      "76616c696420666f722061206d6178696d756d206f6620736978206d6f6e74687320616e"
      "64206d617920626520757064617465642c207265706c616365642c206f72206f62736f6c"
      "65746564206279206f7468657220646f63756d656e747320617420616e792074696d652e"
      "20497420697320696e617070726f70726961746520746f2075736520496e7465726e6574"
      "2d447261667473206173207265666572656e6365206d6174657269616c206f7220746f20"
      "63697465207468656d206f74686572207468616e206173202fe2809c776f726b20696e20"
      "70726f67726573732e2fe2809d",
      "64a0861575861af460f062c79be643bd5e805cfd345cf389f108670ac76c8cb24c6cfc18"
      "755d43eea09ee94e382d26b0bdb7b73c321b0100d4f03b7f355894cf332f830e710b97ce"
      "98c8a84abd0b948114ad176e008d33bd60f982b1ff37c8559797a06ef4f0ef61c186324e"
      "2b3506383606907b6a7c02b0f9f6157b53c867e4b9166c767b804d46a59b5216cde7a4e9"
      "9040c5a40433225ee282a1b0a06c523eaf4534d7f83fa1155b0047718cbc546a0d072b04"
      "b3564eea1b422273f548271a0bb2316053fa76991955ebd63159434ecebb4e466dae5a10"
      "73a6727627097a1049e617d91d361094fa68f0ff77987130305beaba2eda04df997b714d"
      "6c6f2c29a6ad5cb4022b02709b",
      "eead9d67890cbb22392336fea1851f38",
  };
  runVector(rfc, "rfc8439-a5");

  // Generated with Python's cryptography.hazmat ChaCha20Poly1305, an
  // implementation independent of this one.
  static const AeadVector generated[] = {
      {"000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f",
       "000102030405060708090a0b", "da91b4df9054274fce", "", "",
       "eccfa484227d9cba97736054bf8b3ffa"},
      {"c62e0925a73c0cd8ad7f887348e3fae23a3eef8ae583f1a85c5a0a6f993558c0",
       "6363cae8e18866bc50efc743", "5615906815a9ae8ef3d2fe9077c50e9a", "fa", "50",
       "fa4ce162fca98b4986f6bcbe88b4f28c"},
      {"c01d8a6c765e71c54996e53c91731826c2771a7c44b52f7bd0a72c556f06b1c9",
       "85a475a12eeda029dbe66e17",
       "c37004fbd37f4833dd7037c8566863d70da0d45a56fea2",
       "6f1c9d223ae921c1d1d2e2793b1f74f2d8cf9cbf6f231627b98cfa154d33de5ebcb864"
       "20034c359c7c5045573564c50e161a5e2c32f7f87d425038074d97a323",
       "d071fa1df65bc03a1fdd8dd80ef570e6c0ab5926e808e226c119074ffc20a3d8e17bff7d"
       "6552525a3fc4c4378d121584cc0a1fcab1112b81ea975d5e20bd465a",
       "e617b078355060454496c8c3a4a8d207"},
  };
  for (const AeadVector& vector : generated) runVector(vector, "generated");

  // AAD is optional: the same plaintext with no AAD and with an empty AAD must
  // produce the same tag (both mean "no associated data").
  uint8_t key[kKeyLength];
  uint8_t nonce[kNonceLength];
  memset(key, 7, sizeof(key));
  memset(nonce, 9, sizeof(nonce));
  const uint8_t plaintext[32] = {0};
  uint8_t out1[32];
  uint8_t out2[32];
  uint8_t tag1[kTagLength];
  uint8_t tag2[kTagLength];
  CHECK(ego::aead::seal(key, nonce, nullptr, 0, plaintext, sizeof(plaintext), out1, tag1));
  CHECK(ego::aead::seal(key, nonce, "", 0, plaintext, sizeof(plaintext), out2, tag2));
  CHECK(memcmp(tag1, tag2, kTagLength) == 0);
  CHECK(memcmp(out1, out2, sizeof(out1)) == 0);

  // The same plaintext under a different nonce must not produce the same
  // ciphertext: that is the whole point of the nonce.
  uint8_t nonce2[kNonceLength];
  memcpy(nonce2, nonce, sizeof(nonce2));
  nonce2[0] ^= 1;
  uint8_t out3[32];
  uint8_t tag3[kTagLength];
  CHECK(ego::aead::seal(key, nonce2, nullptr, 0, plaintext, sizeof(plaintext), out3, tag3));
  CHECK(memcmp(out1, out3, sizeof(out1)) != 0);

  // Null pointers are refused rather than dereferenced.
  CHECK(!ego::aead::seal(nullptr, nonce, nullptr, 0, plaintext, 4, out1, tag1));
  CHECK(!ego::aead::open(key, nonce, nullptr, 0, plaintext, 4, nullptr, out1));
}

// -------------------------------------------------------------------- HKDF
void testHkdf() {
  // RFC 5869 test case 1: IKM 0x0b x 22, salt 000102030405060708090a0b0c,
  // info f0..f9, L = 42.
  uint8_t ikm[22];
  memset(ikm, 0x0b, sizeof(ikm));
  const std::vector<uint8_t> salt = fromHex("000102030405060708090a0b0c");
  const std::vector<uint8_t> info = fromHex("f0f1f2f3f4f5f6f7f8f9");
  uint8_t okm[42];
  ego::aead::hkdf(salt.data(), salt.size(), ikm, sizeof(ikm), info.data(), info.size(),
                  okm, sizeof(okm));
  CHECK(toHexString(okm, sizeof(okm)) ==
        "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208"
        "d5b887185865");

  // RFC 5869 test case 3 (zero-length salt and info).
  uint8_t ikm3[22];
  memset(ikm3, 0x0b, sizeof(ikm3));
  uint8_t okm3[42];
  ego::aead::hkdf(nullptr, 0, ikm3, sizeof(ikm3), nullptr, 0, okm3, sizeof(okm3));
  CHECK(toHexString(okm3, sizeof(okm3)) ==
        "8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d9d201395"
        "faa4b61a96c8");

  // Different info, different output; the same inputs agree.
  uint8_t a[32];
  uint8_t b[32];
  ego::aead::hkdf(salt.data(), salt.size(), ikm, sizeof(ikm), "mic", 3, a, sizeof(a));
  ego::aead::hkdf(salt.data(), salt.size(), ikm, sizeof(ikm), "spk", 3, b, sizeof(b));
  CHECK(memcmp(a, b, sizeof(a)) != 0);
  uint8_t c[32];
  ego::aead::hkdf(salt.data(), salt.size(), ikm, sizeof(ikm), "mic", 3, c, sizeof(c));
  CHECK(memcmp(a, c, sizeof(a)) == 0);
}

// ------------------------------------------------------------------ timing
void testTiming() {
  uint8_t key[kKeyLength];
  uint8_t nonce[kNonceLength];
  memset(key, 0x5a, sizeof(key));
  memset(nonce, 0x33, sizeof(nonce));
  std::vector<uint8_t> payload(1024, 0x11);
  std::vector<uint8_t> sealed(1024, 0);
  std::vector<uint8_t> opened(1024, 0);
  uint8_t tag[kTagLength];

  const int rounds = 2000;
  const clock_t start = clock();
  for (int i = 0; i < rounds; ++i) {
    nonce[0] = (uint8_t)i;
    ego::aead::seal(key, nonce, nullptr, 0, payload.data(), payload.size(),
                    sealed.data(), tag);
  }
  const clock_t middle = clock();
  for (int i = 0; i < rounds; ++i) {
    nonce[0] = (uint8_t)i;
    ego::aead::open(key, nonce, nullptr, 0, sealed.data(), sealed.size(), tag,
                    opened.data());
  }
  const clock_t end = clock();
  const double sealUs = 1e6 * (double)(middle - start) / CLOCKS_PER_SEC / rounds;
  const double openUs = 1e6 * (double)(end - middle) / CLOCKS_PER_SEC / rounds;
  printf("  1 KB packet: seal %.2f us, open %.2f us (this machine)\n", sealUs, openUs);
  CHECK(memcmp(payload.data(), opened.data(), payload.size()) == 0);
}

}  // namespace

int main() {
  printf("== chacha20 block ==\n");
  testBlock();
  printf("== poly1305 keygen ==\n");
  testPoly1305Key();
  printf("== aead vectors ==\n");
  testAeadVectors();
  printf("== hkdf ==\n");
  testHkdf();
  printf("== timing ==\n");
  testTiming();
  printf("\nTOTAL: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
