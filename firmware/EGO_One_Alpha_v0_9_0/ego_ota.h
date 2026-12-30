// ego_ota.h — signed OTA manifest, streaming hash check and rollback guard.
//
// Portable C++11 (no Arduino dependencies) so the same code that runs on the
// ESP32 is unit-tested on a PC: tests/test_ota.cpp.
//
// Wire format (text, one field per line, strict):
//
//   EGO-OTA 1
//   version=1.2.0
//   size=870085
//   sha256=<64 hex chars>
//   sig=<512 hex chars, RSA-2048 PKCS#1 v1.5 over sha256(image)>
//
// The image itself is not trusted until its hash matches the manifest and the
// manifest's signature verifies against the public key compiled into the
// firmware. A failed check must abort the flash write before the new image is
// made bootable.
//
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#ifndef EGO_OTA_H
#define EGO_OTA_H

#include <stddef.h>
#include <stdint.h>

#include "ego_core.h"

namespace ego {
namespace ota {

constexpr size_t kMaxManifestBytes = 1024;
constexpr size_t kSignatureBytes = 256;  // RSA-2048
constexpr size_t kMaxImageBytes = 4u * 1024u * 1024u;
constexpr size_t kVersionLength = 16;

struct Manifest {
  char version[kVersionLength];
  uint32_t size;
  uint8_t sha256[32];
  uint8_t signature[kSignatureBytes];
  bool valid;
};

enum class State : uint8_t {
  IDLE,
  RECEIVING,
  SIZE_MISMATCH,
  HASH_MISMATCH,
  SIGNATURE_INVALID,
  READY
};

const char* stateName(State state);

// Parses the manifest above. Returns false and fills `error` on any deviation:
// wrong magic, unknown field, duplicate field, bad hex, out-of-range size.
bool parseManifest(const char* text, size_t length, Manifest& out, char* error,
                   size_t errorCapacity);

// Signature check callback. On the device this is mbedtls RSA-2048; in the
// tests it is openssl. Keeping it a callback means the surrounding logic is
// identical in both places.
typedef bool (*VerifyFn)(const uint8_t digest[32], const uint8_t* signature,
                         size_t signatureLength, void* context);

class Job {
 public:
  Job();
  void begin(const Manifest& manifest);
  // Streams image bytes: updates the SHA-256 and the received size. Returns
  // false as soon as the byte count exceeds the manifest size.
  bool feed(const uint8_t* data, size_t length);
  // Ends the stream: checks size, hash and signature in that order. Only a
  // READY result may be committed to flash.
  State finish(VerifyFn verify, void* context);
  State state() const { return state_; }
  uint32_t received() const { return received_; }
  const Manifest& manifest() const { return manifest_; }
  const uint8_t* digest() const { return digest_; }

 private:
  Manifest manifest_;
  Sha256 hash_;
  uint8_t digest_[32];
  uint32_t received_;
  State state_;
};

// Rollback guard: after a successful update the new image must confirm itself
// healthy before the deadline, otherwise the bootloader target is switched
// back to the previous partition and the device reboots.
struct RollbackGuard {
  bool pending;
  bool confirmed;
  uint32_t bootAt;
  uint32_t deadlineMs;
};

void rollbackBegin(RollbackGuard& guard, uint32_t now, uint32_t deadlineMs);
void rollbackConfirm(RollbackGuard& guard);
bool rollbackDue(const RollbackGuard& guard, uint32_t now);
uint32_t rollbackRemainingMs(const RollbackGuard& guard, uint32_t now);

}  // namespace ota
}  // namespace ego

#endif  // EGO_OTA_H
