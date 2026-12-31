// tests/test_ota.cpp — native tests for the signed-OTA logic (ego_ota.*).
//
//   g++ -std=c++11 -Wall -Wextra -fsanitize=address,undefined -o /tmp/test_ota \
//       tests/test_ota.cpp firmware/EGO_One_Alpha_v0_9_0/ego_ota.cpp \
//       firmware/EGO_One_Alpha_v0_9_0/ego_core.cpp && /tmp/test_ota
//
// The signature check uses a real RSA-2048 key made with openssl at test time,
// so a passing run means: manifest parsing, streaming SHA-256, size checks and
// the signature binding all work on real data. Only the mbedtls call that sits
// behind the same callback on the device is not exercised here.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>

#include "../firmware/EGO_One_Alpha_v0_9_0/ego_core.h"
#include "../firmware/EGO_One_Alpha_v0_9_0/ego_ota.h"

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond)                                                     \
  do {                                                                  \
    ++g_checks;                                                         \
    if (!(cond)) {                                                      \
      ++g_failures;                                                     \
      printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);            \
    }                                                                   \
  } while (0)

static std::string hexOf(const uint8_t* data, size_t length) {
  std::string out(length * 2, '0');
  ego::toHex(data, length, &out[0]);
  return out;
}

// Verifier used by the tests: the same contract the device's mbedtls call
// satisfies, implemented with openssl so the flow is checked end to end.
// Verifies RSA-2048 PKCS#1 v1.5 over the bound digest that Job::finish()
// computes: sha256( sha256(image) || version || device ).
static bool opensslVerify(const uint8_t digest[32], const uint8_t* signature,
                          size_t signatureLength, void* context) {
  (void)context;
  if (digest == nullptr || signatureLength != 256) return false;
  FILE* sigFile = fopen("/tmp/ego_test_sig.bin", "wb");
  if (!sigFile) return false;
  fwrite(signature, 1, signatureLength, sigFile);
  fclose(sigFile);
  FILE* digestFile = fopen("/tmp/ego_test_digest.bin", "wb");
  if (!digestFile) return false;
  fwrite(digest, 1, 32, digestFile);
  fclose(digestFile);
  return system("openssl dgst -sha256 -verify /tmp/ego_test_pub.pem -signature "
                "/tmp/ego_test_sig.bin /tmp/ego_test_digest.bin > /tmp/ego_test_verify.log 2>&1") == 0;
}

// Writes sha256( sha256(image) || version || device ) to `path` so openssl can
// sign exactly what the device will check.
static void writeBoundDigest(const std::string& image, const char* version, const char* device,
                             const char* path) {
  uint8_t imageDigest[32];
  ego::sha256(image.data(), image.size(), imageDigest);
  ego::Sha256 bound;
  bound.begin();
  bound.update(imageDigest, sizeof(imageDigest));
  bound.update(version, strlen(version));
  bound.update(device, strlen(device));
  uint8_t out[32];
  bound.finish(out);
  FILE* file = fopen(path, "wb");
  if (file) {
    fwrite(out, 1, sizeof(out), file);
    fclose(file);
  }
}

static bool opensslAvailable() {
  return system("openssl version > /dev/null 2>&1") == 0;
}

static void makeManifest(const std::string& image, const uint8_t* signature,
                         char* out, size_t capacity, const char* version = "1.2.0",
                         const char* device = "ego-test") {
  uint8_t digest[32];
  ego::sha256(image.data(), image.size(), digest);
  const std::string hex = hexOf(digest, 32);
  const std::string sigHex = hexOf(signature, 256);
  snprintf(out, capacity,
           "EGO-OTA 2\nversion=%s\nsize=%u\ndevice=%s\nsha256=%s\nsig=%s\n", version,
           (unsigned)image.size(), device, hex.c_str(), sigHex.c_str());
}

static void testManifestParsing() {
  char manifest[1400];
  uint8_t signature[256];
  memset(signature, 0xAB, sizeof(signature));
  makeManifest("hello", signature, manifest, sizeof(manifest));

  ego::ota::Manifest parsed;
  char error[64];
  CHECK(ego::ota::parseManifest(manifest, strlen(manifest), parsed, error, sizeof(error)));
  CHECK(parsed.valid);
  CHECK(strcmp(parsed.version, "1.2.0") == 0);
  CHECK(parsed.size == 5);

  // Malformed inputs must be refused with an error, never half-accepted.
  const char* bad[] = {
      "",
      "EGO-OTA 2\nversion=1\nsize=1\n",
      "EGO-OTA 1\nversion=1.2.0\nsize=0\ndevice=*\nsha256=00\nsig=00\n",
      "EGO-OTA 2\nversion=1.2.0\nsize=5\ndevice=*\nsha256=zz\nsig=00\n",
      "EGO-OTA 2\nversion=1.2.0\nsize=5\ndevice=*\nsha256=00\n",
      "EGO-OTA 2\nversion=1.2.0\nsize=5\nsize=6\ndevice=*\nsha256=00\nsig=00\n",
      "EGO-OTA 2\nversion=\nsize=5\ndevice=*\n",
      "EGO-OTA 2\nversion=1.2.0\nsize=5\ndevice=*\nunknown=1\n",
      "EGO-OTA 2\nversion=this-version-is-far-too-long\nsize=5\ndevice=*\n",
      "EGO-OTA 2\nversion=1.2.0\nsize=5\ndevice=*\ndevice=*\nsha256=00\nsig=00\n",
      "EGO-OTA 2\nversion=1.2.0\nsize=5\ndevice=bad device\nsha256=00\nsig=00\n",
      "EGO-OTA 2\nversion=1.2.0\nsize=5\nsha256=00\nsig=00\n",
  };
  int refusedCount = 0;
  for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
    ego::ota::Manifest candidate;
    char localError[64];
    const bool accepted = ego::ota::parseManifest(bad[i], strlen(bad[i]), candidate,
                                                  localError, sizeof(localError));
    CHECK(!accepted);
    CHECK(localError[0] != '\0');
    if (!accepted) ++refusedCount;
  }
  CHECK(refusedCount == (int)(sizeof(bad) / sizeof(bad[0])));

  // Oversized manifest is refused before parsing.
  std::string huge(ego::ota::kMaxManifestBytes + 1, 'x');
  ego::ota::Manifest candidate;
  CHECK(!ego::ota::parseManifest(huge.c_str(), huge.size(), candidate, error, sizeof(error)));

  // Image size above the flash ceiling is refused.
  char tooBig[900];
  snprintf(tooBig, sizeof(tooBig), "EGO-OTA 2\nversion=1.0.0\nsize=99999999\ndevice=*\nsha256=%s\nsig=%s\n",
           "0000000000000000000000000000000000000000000000000000000000000000",
           "0000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000");
  CHECK(!ego::ota::parseManifest(tooBig, strlen(tooBig), candidate, error, sizeof(error)));
}

static void testHashAndSizeChecks() {
  char manifest[1400];
  uint8_t signature[256];
  memset(signature, 0x11, sizeof(signature));
  const std::string image = "firmware image bytes";
  makeManifest(image, signature, manifest, sizeof(manifest));

  ego::ota::Manifest parsed;
  char error[64];
  CHECK(ego::ota::parseManifest(manifest, strlen(manifest), parsed, error, sizeof(error)));

  // Correct stream but a verifier that always says no: signature_invalid.
  ego::ota::Job job;
  job.begin(parsed, "1.2.0", "ego-test");
  CHECK(job.feed((const uint8_t*)image.data(), image.size()));
  ego::ota::State state = job.finish(nullptr, nullptr);
  CHECK(state == ego::ota::State::SIGNATURE_INVALID);
  CHECK(strcmp(ego::ota::stateName(state), "signature_invalid") == 0);

  // A verifier that always says yes: READY (proves the hash matched).
  auto alwaysYes = [](const uint8_t*, const uint8_t*, size_t, void*) { return true; };
  ego::ota::Job accepted;
  accepted.begin(parsed, "1.2.0", "ego-test");
  CHECK(accepted.feed((const uint8_t*)image.data(), image.size()));
  CHECK(accepted.finish(alwaysYes, nullptr) == ego::ota::State::READY);
  CHECK(accepted.received() == image.size());

  // Tampered image: same length, different bytes -> hash mismatch.
  std::string tampered = image;
  tampered[3] = (char)(tampered[3] ^ 0x01);
  ego::ota::Job bad;
  bad.begin(parsed, "1.2.0", "ego-test");
  CHECK(bad.feed((const uint8_t*)tampered.data(), tampered.size()));
  CHECK(bad.finish(alwaysYes, nullptr) == ego::ota::State::HASH_MISMATCH);

  // Truncated image -> size mismatch.
  ego::ota::Job truncated;
  truncated.begin(parsed, "1.2.0", "ego-test");
  CHECK(truncated.feed((const uint8_t*)image.data(), image.size() - 1));
  CHECK(truncated.finish(alwaysYes, nullptr) == ego::ota::State::SIZE_MISMATCH);

  // Oversized stream is refused mid-flight and cannot be rescued.
  ego::ota::Job oversize;
  oversize.begin(parsed, "1.2.0", "ego-test");
  CHECK(oversize.feed((const uint8_t*)image.data(), image.size()));
  CHECK(!oversize.feed((const uint8_t*)"x", 1));
  CHECK(oversize.state() == ego::ota::State::SIZE_MISMATCH);
  CHECK(oversize.finish(alwaysYes, nullptr) == ego::ota::State::SIZE_MISMATCH);

  // Feeding before begin(), or with no data, does nothing.
  ego::ota::Job idle;
  CHECK(!idle.feed((const uint8_t*)"x", 1));
  CHECK(idle.finish(alwaysYes, nullptr) == ego::ota::State::IDLE);
}

static void testSignatureWithOpenssl() {
  if (!opensslAvailable()) {
    printf("SKIP signature test: openssl not available\n");
    return;
  }
  // 2048-bit key, image, detached signature over sha256(image).
  const std::string imagePath = "/tmp/ego_test_image.bin";
  std::string image(4096, '\0');
  for (size_t i = 0; i < image.size(); ++i) image[i] = (char)(i * 31 + 7);
  FILE* file = fopen(imagePath.c_str(), "wb");
  CHECK(file != nullptr);
  if (file) {
    fwrite(image.data(), 1, image.size(), file);
    fclose(file);
  }
  CHECK(system("openssl genrsa -out /tmp/ego_test_key.pem 2048 > /dev/null 2>&1") == 0);
  CHECK(system("openssl rsa -in /tmp/ego_test_key.pem -pubout -out /tmp/ego_test_pub.pem > /dev/null 2>&1") == 0);
  writeBoundDigest(image, "1.3.0", "ego-test", "/tmp/ego_test_bound.bin");
  CHECK(system("openssl dgst -sha256 -sign /tmp/ego_test_key.pem -out /tmp/ego_test_sig_good.bin "
               "/tmp/ego_test_bound.bin > /dev/null 2>&1") == 0);

  uint8_t signature[256];
  FILE* sig = fopen("/tmp/ego_test_sig_good.bin", "rb");
  CHECK(sig != nullptr);
  size_t read = 0;
  if (sig) {
    read = fread(signature, 1, sizeof(signature), sig);
    fclose(sig);
  }
  CHECK(read == 256);

  char manifest[1400];
  makeManifest(image, signature, manifest, sizeof(manifest), "1.3.0");
  ego::ota::Manifest parsed;
  char error[64];
  CHECK(ego::ota::parseManifest(manifest, strlen(manifest), parsed, error, sizeof(error)));

  // Real signature, real image -> READY.
  ego::ota::Job good;
  good.begin(parsed, "1.2.0", "ego-test");
  CHECK(good.feed((const uint8_t*)image.data(), image.size()));
  std::string path = imagePath;
  CHECK(good.finish(opensslVerify, &path) == ego::ota::State::READY);

  // One flipped signature byte -> SIGNATURE_INVALID.
  ego::ota::Manifest tamperedManifest = parsed;
  tamperedManifest.signature[17] ^= 0x40;
  ego::ota::Job badSig;
  badSig.begin(tamperedManifest, "1.2.0", "ego-test");
  CHECK(badSig.feed((const uint8_t*)image.data(), image.size()));
  CHECK(badSig.finish(opensslVerify, &path) == ego::ota::State::SIGNATURE_INVALID);

  // Signature from a different key -> SIGNATURE_INVALID.
  CHECK(system("openssl genrsa -out /tmp/ego_test_other.pem 2048 > /dev/null 2>&1") == 0);
  CHECK(system("openssl dgst -sha256 -sign /tmp/ego_test_other.pem -out /tmp/ego_test_sig_other.bin "
               "/tmp/ego_test_bound.bin > /dev/null 2>&1") == 0);
  uint8_t otherSignature[256];
  FILE* other = fopen("/tmp/ego_test_sig_other.bin", "rb");
  if (other) {
    const size_t otherRead = fread(otherSignature, 1, sizeof(otherSignature), other);
    fclose(other);
    CHECK(otherRead == sizeof(otherSignature));
  }
  ego::ota::Manifest foreign = parsed;
  memcpy(foreign.signature, otherSignature, sizeof(otherSignature));
  ego::ota::Job foreignJob;
  foreignJob.begin(foreign, "1.2.0", "ego-test");
  CHECK(foreignJob.feed((const uint8_t*)image.data(), image.size()));
  CHECK(foreignJob.finish(opensslVerify, &path) == ego::ota::State::SIGNATURE_INVALID);

  // Same signature, different image -> hash mismatch before any signature work.
  std::string changed = image;
  changed[100] = (char)(changed[100] ^ 0xff);
  ego::ota::Job changedJob;
  changedJob.begin(parsed, "1.2.0", "ego-test");
  CHECK(changedJob.feed((const uint8_t*)changed.data(), changed.size()));
  CHECK(changedJob.finish(opensslVerify, &path) == ego::ota::State::HASH_MISMATCH);
}

static void testVersionFloorAndDeviceBinding() {
  // The manifest is signed over image hash + version + device, so a version
  // that the device must refuse is refused before any signature work.
  std::string image(512, 'i');
  uint8_t signature[256];
  memset(signature, 0x5a, sizeof(signature));
  char manifest[1400];
  makeManifest(image, signature, manifest, sizeof(manifest), "1.2.0", "ego-test");

  ego::ota::Manifest parsed;
  char error[64];
  CHECK(ego::ota::parseManifest(manifest, strlen(manifest), parsed, error, sizeof(error)));
  CHECK(strcmp(parsed.device, "ego-test") == 0);

  auto alwaysYes = [](const uint8_t*, const uint8_t*, size_t, void*) { return true; };

  // Older than the running firmware -> VERSION_TOO_OLD, even with a good hash.
  {
    ego::ota::Job job;
    job.begin(parsed, "1.4.0", "ego-test");
    CHECK(job.feed((const uint8_t*)image.data(), image.size()));
    CHECK(job.finish(alwaysYes, nullptr) == ego::ota::State::VERSION_TOO_OLD);
  }
  // Same version is allowed (a re-flash of the running build).
  {
    ego::ota::Job job;
    job.begin(parsed, "1.2.0", "ego-test");
    CHECK(job.feed((const uint8_t*)image.data(), image.size()));
    CHECK(job.finish(alwaysYes, nullptr) == ego::ota::State::READY);
  }
  // A manifest for another robot is refused.
  {
    ego::ota::Job job;
    job.begin(parsed, "1.0.0", "ego-other");
    CHECK(job.feed((const uint8_t*)image.data(), image.size()));
    CHECK(job.finish(alwaysYes, nullptr) == ego::ota::State::DEVICE_MISMATCH);
  }
  // "*" is the explicit "any device" escape hatch.
  {
    char anyManifest[1400];
    makeManifest(image, signature, anyManifest, sizeof(anyManifest), "9.9.9", "*");
    ego::ota::Manifest anyParsed;
    CHECK(ego::ota::parseManifest(anyManifest, strlen(anyManifest), anyParsed, error,
                                  sizeof(error)));
    ego::ota::Job job;
    job.begin(anyParsed, "1.0.0", "ego-whatever");
    CHECK(job.feed((const uint8_t*)image.data(), image.size()));
    CHECK(job.finish(alwaysYes, nullptr) == ego::ota::State::READY);
  }
  // Version strings compare numerically, not lexicographically.
  CHECK(ego::ota::compareVersions("1.10.0", "1.9.9") > 0);
  CHECK(ego::ota::compareVersions("1.4.0", "1.4.0") == 0);
  CHECK(ego::ota::compareVersions("0.9.9", "1.0.0") < 0);
  CHECK(ego::ota::versionBelow("1.3.9", "1.4.0"));
  CHECK(!ego::ota::versionBelow("1.4.0", "1.4.0"));
}

static void testRollback() {
  ego::ota::RollbackGuard guard;
  memset(&guard, 0, sizeof(guard));
  CHECK(!ego::ota::rollbackDue(guard, 0));

  ego::ota::rollbackBegin(guard, 1000, 90000);
  CHECK(guard.pending);
  CHECK(!ego::ota::rollbackDue(guard, 1000));
  CHECK(!ego::ota::rollbackDue(guard, 91000 - 1));
  CHECK(ego::ota::rollbackDue(guard, 91000));
  CHECK(ego::ota::rollbackRemainingMs(guard, 1000) == 90000);
  CHECK(ego::ota::rollbackRemainingMs(guard, 91000) == 0);

  // Confirming cancels the rollback, even after the deadline.
  ego::ota::rollbackConfirm(guard);
  CHECK(!guard.pending);
  CHECK(guard.confirmed);
  CHECK(!ego::ota::rollbackDue(guard, 999999));

  // A millis() wrap must not look like a timeout.
  ego::ota::RollbackGuard wrap;
  memset(&wrap, 0, sizeof(wrap));
  ego::ota::rollbackBegin(wrap, 0xfffffff0u, 90000);
  CHECK(!ego::ota::rollbackDue(wrap, 0x00000010u));
}

int main() {
  testManifestParsing();
  testHashAndSizeChecks();
  testSignatureWithOpenssl();
  testVersionFloorAndDeviceBinding();
  testRollback();
  printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
