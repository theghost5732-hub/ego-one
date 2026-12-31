// ego_ota.h — signed OTA manifest (version 2), streaming hash, rollback guard.
//
// Portable C++11 (no Arduino dependencies) so the same code that runs on the
// ESP32 is unit-tested on a PC: tests/test_ota.cpp.
//
// Wire format (text, one field per line, strict):
//
//   EGO-OTA 2
//   version=1.5.0
//   size=870085
//   device=ego-3f2a91        ("*" accepts any device)
//   sha256=<64 hex chars>
//   sig=<512 hex chars, RSA-2048 PKCS#1 v1.5 over the bound digest>
//
// The bound digest is sha256( sha256(image) || version || device ). Version 1
// signed only the image, which left the version string outside the signature:
// an attacker who could serve the manifest could label any old, correctly
// signed image as current, and the device would install it. Version 2 puts the
// version and the device id inside the signature, so a downgrade or a manifest
// meant for another robot fails verification.
//
// The image is not trusted until the size, the hash, the version floor, the
// device id and the signature all pass. A failure aborts before the image is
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
constexpr size_t kDeviceIdLength = 24;
constexpr const char* kMagic = "EGO-OTA 2";

struct Manifest {
  char version[kVersionLength];
  char device[kDeviceIdLength];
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
  VERSION_TOO_OLD,
  DEVICE_MISMATCH,
  SIGNATURE_INVALID,
  READY
};

const char* stateName(State state);

// Parses the manifest above. Returns false and fills `error` on any deviation:
// wrong magic, unknown field, duplicate field, bad hex, out-of-range size.
bool parseManifest(const char* text, size_t length, Manifest& out, char* error,
                   size_t errorCapacity);

// Numeric dotted-version comparison ("1.10.0" is newer than "1.9.9").
// Returns -1, 0 or 1; a malformed string compares as 0.0.0.
int compareVersions(const char* left, const char* right);
bool versionBelow(const char* candidate, const char* running);

// Signature check callback. On the device this is mbedtls RSA-2048 over the
// bound digest; in the tests it is openssl. Keeping it a callback means the
// surrounding logic is identical in both places.
typedef bool (*VerifyFn)(const uint8_t digest[32], const uint8_t* signature,
                         size_t signatureLength, void* context);

class Job {
 public:
  Job();
  // `runningVersion` is the firmware that is running now; `deviceId` is this
  // device's id. Both are checked before the signature so a wrong manifest is
  // rejected cheaply, and both are inside the signature so neither can be
  // rewritten in transit.
  void begin(const Manifest& manifest, const char* runningVersion, const char* deviceId);
  // Streams image bytes: updates the SHA-256 and the received size. Returns
  // false as soon as the byte count exceeds the manifest size.
  bool feed(const uint8_t* data, size_t length);
  // Ends the stream: checks size, hash, version floor, device id and signature
  // in that order. Only a READY result may be committed to flash.
  State finish(VerifyFn verify, void* context);
  State state() const { return state_; }
  uint32_t received() const { return received_; }
  const Manifest& manifest() const { return manifest_; }
  const uint8_t* digest() const { return digest_; }
  const uint8_t* boundDigest() const { return bound_; }

 private:
  Manifest manifest_;
  Sha256 hash_;
  uint8_t digest_[32];
  uint8_t bound_[32];
  char runningVersion_[kVersionLength];
  char deviceId_[kDeviceIdLength];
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
