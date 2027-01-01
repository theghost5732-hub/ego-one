// ego_aead.h — ChaCha20-Poly1305 (RFC 8439) and HKDF-SHA256 (RFC 5869),
// portable C++11 with no Arduino dependency.
//
// The audio channel needs confidentiality, not only a tag: before v1.7.0 the
// microphone stream was raw PCM on the LAN and anyone on the same Wi-Fi could
// record the room (SECURITY.md, "What is NOT protected"). The device and the
// host now share a session key derived from the pairing token, and every audio
// packet is sealed with an AEAD: one key, one nonce, one tag, no plaintext on
// the wire.
//
// Why ChaCha20-Poly1305 and not AES-GCM: the same code has to run on the ESP32
// (Xtensa LX6, no AES instructions reachable from a portable C++11 module) and
// in the native tests on a PC, and the host side has a pure-Python twin in
// dashboard/server/ego_aead.py. ChaCha20 is constant-time in software without
// a lookup table, and its cost is measurable in the tens of microseconds per
// 1 KB packet at 240 MHz. AES-GCM would need mbedTLS on the device, which would
// make the device code and the tested code two different programs. The measured
// cost is in docs/security-audio.md.
//
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#ifndef EGO_AEAD_H
#define EGO_AEAD_H

#include <stddef.h>
#include <stdint.h>

namespace ego {
namespace aead {

constexpr size_t kKeyLength = 32;    // 256-bit key
constexpr size_t kNonceLength = 12;  // 96-bit nonce, the RFC 8439 size
constexpr size_t kTagLength = 16;    // full Poly1305 tag, never truncated

// ChaCha20 block function, exposed for the tests and for the Poly1305 one-time
// key. `counter` is the block counter (RFC 8439 calls it the initial counter).
void chacha20Block(const uint8_t key[kKeyLength], uint32_t counter,
                   const uint8_t nonce[kNonceLength], uint8_t out[64]);

// XORs `length` bytes of the ChaCha20 keystream into `out`. `counter` is the
// first block counter used. Encryption and decryption are the same call.
void chacha20Xor(const uint8_t key[kKeyLength], uint32_t counter,
                 const uint8_t nonce[kNonceLength], const uint8_t* in,
                 size_t length, uint8_t* out);

// Poly1305 one-time authenticator (RFC 8439 section 2.5), streaming.
class Poly1305 {
 public:
  Poly1305();
  void begin(const uint8_t key[32]);
  void update(const void* data, size_t length);
  void finish(uint8_t tag[kTagLength]);

 private:
  void blocks(const uint8_t* m, size_t bytes, uint32_t hibit);

  uint32_t r_[5];
  uint32_t h_[5];
  uint32_t pad_[4];
  uint8_t buffer_[16];
  size_t leftover_;
};

// AEAD_CHACHA20_POLY1305 seal (RFC 8439 section 2.8). `out` may not overlap
// `plaintext`. Returns false on a null pointer or an output buffer that is not
// at least `length` bytes (the caller owns both buffers).
bool seal(const uint8_t key[kKeyLength], const uint8_t nonce[kNonceLength],
          const void* aad, size_t aadLength, const void* plaintext, size_t length,
          uint8_t* out, uint8_t tag[kTagLength]);

// AEAD_CHACHA20_POLY1305 open. The tag is verified before a single plaintext
// byte is written: on failure `out` is left untouched and the function returns
// false, so a caller cannot accidentally act on unauthenticated data.
bool open(const uint8_t key[kKeyLength], const uint8_t nonce[kNonceLength],
          const void* aad, size_t aadLength, const void* ciphertext, size_t length,
          const uint8_t tag[kTagLength], uint8_t* out);

// HKDF-SHA256 (RFC 5869): extract then expand. `outLength` must be at most
// 255 * 32 bytes. `salt` and `info` may be null with a zero length.
void hkdf(const void* salt, size_t saltLength, const void* ikm, size_t ikmLength,
          const void* info, size_t infoLength, uint8_t* out, size_t outLength);

}  // namespace aead
}  // namespace ego

#endif  // EGO_AEAD_H
