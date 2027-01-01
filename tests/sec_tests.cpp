// tests/sec_tests.cpp — the security properties SECURITY.md claims, in one
// place, with the section names it cites (SEC-A, SEC-T, SEC-O).
//
//   g++ -std=c++11 -Wall -Wextra -fsanitize=address,undefined -o /tmp/sec_tests
//       tests/sec_tests.cpp firmware/EGO_One_Alpha_v0_9_0/ego_auth.cpp
//       firmware/EGO_One_Alpha_v0_9_0/ego_core.cpp
//       firmware/EGO_One_Alpha_v0_9_0/ego_ota.cpp && /tmp/sec_tests
//
// SEC-O needs `openssl` on PATH for the signature cases; without it those
// checks are skipped and the run says so, rather than passing quietly.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <string>
#include <vector>

#include "../firmware/EGO_One_Alpha_v0_9_0/ego_auth.h"
#include "../firmware/EGO_One_Alpha_v0_9_0/ego_core.h"
#include "../firmware/EGO_One_Alpha_v0_9_0/ego_ota.h"

static int g_checks = 0;
static int g_failures = 0;
static int g_skipped = 0;

#define CHECK(cond)                                          \
  do {                                                       \
    ++g_checks;                                              \
    if (!(cond)) {                                           \
      ++g_failures;                                          \
      printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
    }                                                        \
  } while (0)

static const char* kToken = "0123456789abcdef0123456789abcdef";

static std::string macFor(const char* client, const char* nonce,
                          const std::string& command) {
  ego::auth::LanAuth helper;
  helper.setToken(kToken);
  uint8_t mac[ego::auth::kMacLength];
  if (!helper.expectedMac(client, nonce, command.c_str(), mac)) return "";
  static const char kHex[] = "0123456789abcdef";
  std::string out;
  for (size_t i = 0; i < ego::auth::kMacLength; ++i) {
    out.push_back(kHex[mac[i] >> 4]);
    out.push_back(kHex[mac[i] & 0x0F]);
  }
  return out;
}

static std::string frame(const char* nonce, const std::string& command,
                         const char* client = "b1") {
  return "AUTH2 " + std::string(client) + " " + std::string(nonce) + " " +
         macFor(client, nonce, command) + " " + command;
}

// =============================================================== SEC-A: auth

// A bare claim pairs nothing and authorizes nothing: without the token there is
// no MAC that verifies, and no envelope at all is refused.
static void secA_bareClaim() {
  ego::auth::LanAuth auth;
  auth.setToken(kToken);
  const char* command = nullptr;

  CHECK(auth.authorizeLine("FACE HAPPY", 0, &command) ==
        ego::auth::Result::MISSING_TOKEN);
  CHECK(auth.authorizeLine("AUTH2 1", 0, &command) == ego::auth::Result::MALFORMED);
  CHECK(auth.authorizeLine("AUTH2 1  PING", 0, &command) ==
        ego::auth::Result::MALFORMED);
  // The v1.5.1 envelope, which carried the token in clear, is refused.
  CHECK(auth.authorizeLine((std::string("AUTH ") + kToken + " 1 PING").c_str(), 0,
                           &command) == ego::auth::Result::MISSING_TOKEN);
  CHECK(auth.nonceFloor() == 0);
  CHECK(!auth.haveNonce());
}

// 0 of 1000 replays accepted; the v1.5.1 behaviour was 1000 of 1000.
static void secA_replays() {
  ego::auth::LanAuth auth;
  auth.setToken(kToken);
  const std::string line = frame("900", "FACE HAPPY");
  const char* command = nullptr;
  CHECK(auth.authorizeLine(line.c_str(), 0, &command) == ego::auth::Result::OK);

  int accepted = 0;
  for (int i = 0; i < 1000; ++i) {
    ego::auth::LanAuth copy;             // fresh instance: no lockout help
    copy.setToken(kToken);
    copy.setClientFloor(0xb1, 900);
    const char* inner = nullptr;
    if (copy.authorizeLine(line.c_str(), 0, &inner) == ego::auth::Result::OK) ++accepted;
  }
  CHECK(accepted == 0);
}

// Five failures lock the channel; the lock doubles and caps.
static void secA_lockout() {
  ego::auth::LanAuth auth;
  auth.setToken(kToken);
  const char* command = nullptr;
  const std::string bad = "AUTH2 b1 1 " + std::string(64, 'b') + " PING";
  for (int i = 0; i < 5; ++i) auth.authorizeLine(bad.c_str(), 0, &command);
  CHECK(auth.locked(0));
  CHECK(auth.authorizeLine(frame("2", "PING").c_str(), 0, &command) ==
        ego::auth::Result::LOCKED);
  CHECK(auth.authorizeLine(frame("2", "PING").c_str(), 2001, &command) ==
        ego::auth::Result::OK);
}

// ========================================================= SEC-T: comparison

static void secT_constantTimeEqual() {
  uint8_t a[32];
  uint8_t b[32];
  for (size_t i = 0; i < 32; ++i) a[i] = (uint8_t)(i * 7 + 1);
  memcpy(b, a, sizeof(a));
  CHECK(ego::constantTimeEqual(a, b, sizeof(a)));
  // A difference at any position, first to last, is found.
  for (size_t i = 0; i < 32; ++i) {
    memcpy(b, a, sizeof(a));
    b[i] ^= 0x01;
    CHECK(!ego::constantTimeEqual(a, b, sizeof(a)));
  }
  // Two differences in one word are not XORed away.
  memcpy(b, a, sizeof(a));
  b[3] ^= 0x10;
  b[4] ^= 0x10;
  CHECK(!ego::constantTimeEqual(a, b, sizeof(a)));
}

// A timing smoke test: a comparison that bails out at the first wrong byte
// would be measurably faster for "wrong at byte 0" than "wrong at byte 31".
// The bound is deliberately loose (4x) so a loaded CI machine cannot make it
// flaky; the strict proof is the source check in tests/test_sec_static.py.
static double medianNs(const uint8_t* a, const uint8_t* b, int rounds) {
  std::vector<double> samples;
  samples.reserve((size_t)rounds);
  for (int r = 0; r < rounds; ++r) {
    const clock_t start = clock();
    for (int i = 0; i < 2000; ++i) {
      volatile bool result = ego::constantTimeEqual(a, b, 32);
      (void)result;
    }
    samples.push_back((double)(clock() - start));
  }
  for (size_t i = 1; i < samples.size(); ++i) {
    double value = samples[i];
    size_t j = i;
    while (j > 0 && samples[j - 1] > value) {
      samples[j] = samples[j - 1];
      --j;
    }
    samples[j] = value;
  }
  return samples[samples.size() / 2];
}

static void secT_timing() {
  uint8_t a[32];
  uint8_t first[32];
  uint8_t last[32];
  for (size_t i = 0; i < 32; ++i) a[i] = (uint8_t)(i + 1);
  memcpy(first, a, sizeof(a));
  memcpy(last, a, sizeof(a));
  first[0] ^= 0xFF;
  last[31] ^= 0xFF;
  const double tFirst = medianNs(a, first, 9);
  const double tLast = medianNs(a, last, 9);
  const double ratio = (tFirst > tLast) ? tFirst / tLast : tLast / tFirst;
  printf("SEC-T timing: differ-at-first %.0f ticks, differ-at-last %.0f ticks, "
         "ratio %.2f\n", tFirst, tLast, ratio);
  CHECK(ratio < 4.0);
}

// ================================================================= SEC-O: OTA

static std::string hexOf(const uint8_t* data, size_t length) {
  std::string out(length * 2, '0');
  ego::toHex(data, length, &out[0]);
  return out;
}

static bool opensslAvailable() {
  return system("openssl version > /dev/null 2>&1") == 0;
}

// A verifier that accepts everything. Used to prove the cheap checks (size,
// hash, version, device) happen before the signature: with this callback a
// manifest meant for another robot must still be refused.
static bool alwaysVerify(const uint8_t*, const uint8_t*, size_t, void*) { return true; }

static void makeManifest(const std::string& image, const uint8_t* signature,
                         char* out, size_t capacity, const char* version,
                         const char* device) {
  uint8_t digest[32];
  ego::sha256(image.data(), image.size(), digest);
  const std::string sigHex = signature ? hexOf(signature, 256) : std::string(512, '0');
  snprintf(out, capacity,
           "EGO-OTA 2\nversion=%s\nsize=%u\ndevice=%s\nsha256=%s\nsig=%s\n", version,
           (unsigned)image.size(), device, hexOf(digest, 32).c_str(), sigHex.c_str());
}

static ego::ota::State runJob(const std::string& image, const char* version,
                              const char* device, const char* runningVersion,
                              const char* runningDevice, ego::ota::VerifyFn verify) {
  char text[ego::ota::kMaxManifestBytes];
  makeManifest(image, nullptr, text, sizeof(text), version, device);
  ego::ota::Manifest manifest;
  char error[64];
  if (!ego::ota::parseManifest(text, strlen(text), manifest, error, sizeof(error))) {
    return ego::ota::State::SIGNATURE_INVALID;   // parse failure: nothing installs
  }
  ego::ota::Job job;
  job.begin(manifest, runningVersion, runningDevice);
  if (!job.feed((const uint8_t*)image.data(), image.size())) {
    return ego::ota::State::SIZE_MISMATCH;
  }
  return job.finish(verify, nullptr);
}

static void secO_cheapRefusals() {
  const std::string image(4096, 'A');
  // Downgrade: 1.0.0 offered over 1.5.2.
  CHECK(runJob(image, "1.0.0", "ego-test", "1.5.2", "ego-test", alwaysVerify) ==
        ego::ota::State::VERSION_TOO_OLD);
  // Same version is not a downgrade: a re-flash of the running build is
  // allowed (that is how a corrupt-but-booting image is repaired), and the
  // signature still has to verify.
  CHECK(runJob(image, "1.5.2", "ego-test", "1.5.2", "ego-test", alwaysVerify) ==
        ego::ota::State::READY);
  // Manifest for another robot.
  CHECK(runJob(image, "1.6.0", "ego-other", "1.5.2", "ego-test", alwaysVerify) ==
        ego::ota::State::DEVICE_MISMATCH);
  // A wildcard device is accepted (that is the documented "*" behaviour) and
  // then falls through to the signature check, which this verifier waves on.
  CHECK(runJob(image, "1.6.0", "*", "1.5.2", "ego-test", alwaysVerify) ==
        ego::ota::State::READY);
}

static void secO_hostileManifests() {
  // Twelve shapes that must not parse. Each is a real string a hostile server
  // could send.
  const char* hostile[] = {
      "",
      "EGO-OTA 1\nversion=1.0.0\nsize=10\ndevice=*\nsha256=00\nsig=00\n",   // v1 format
      "EGO-OTA 2\nversion=1.0.0\nsize=10\ndevice=*\nsha256=00\n",           // no sig
      "EGO-OTA 2\nversion=1.0.0\nsize=10\ndevice=*\nsig=00\n",              // no sha
      "EGO-OTA 2\nsize=10\ndevice=*\nsha256=00\nsig=00\n",                  // no version
      "EGO-OTA 2\nversion=1.0.0\nsize=-1\ndevice=*\nsha256=00\nsig=00\n",   // negative size
      "EGO-OTA 2\nversion=1.0.0\nsize=999999999\ndevice=*\nsha256=00\nsig=00\n",  // too big
      "EGO-OTA 2\nversion=1.0.0\nsize=10\ndevice=*\nsha256=zz\nsig=00\n",   // bad hex
      "EGO-OTA 2\nversion=1.0.0\nsize=10\nsize=20\ndevice=*\nsha256=00\nsig=00\n",  // duplicate
      "EGO-OTA 2\nversion=1.0.0\nsize=10\ndevice=*\nextra=1\nsha256=00\nsig=00\n",  // unknown
      "EGO-OTA 2\r\nversion=1.0.0\r\nsize=10\r\ndevice=*\r\nsha256=00\r\nsig=00\r\n",  // bare CR
      "EGO-OTA 2\nversion=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\nsize=10\ndevice=*\n"
      "sha256=00\nsig=00\n",                                                // version too long
  };
  int refused = 0;
  for (size_t i = 0; i < sizeof(hostile) / sizeof(hostile[0]); ++i) {
    ego::ota::Manifest manifest;
    char error[64];
    const bool parsed = ego::ota::parseManifest(hostile[i], strlen(hostile[i]),
                                                manifest, error, sizeof(error));
    if (!parsed) ++refused;
  }
  printf("SEC-O: %d of 12 hostile manifests refused\n", refused);
  CHECK(refused == 12);
}

// A real RSA-2048 signature made at test time: a manifest signed with a foreign
// key, and a manifest whose version was rewritten after signing, must both fail.
static void secO_foreignKeyAndForgedVersion() {
  if (!opensslAvailable()) {
    printf("SEC-O: openssl not found, skipping the signature cases\n");
    ++g_skipped;
    return;
  }
  const std::string image(2048, 'B');
  const std::string version = "1.6.0";
  const std::string device = "ego-test";
  uint8_t imageDigest[32];
  ego::sha256(image.data(), image.size(), imageDigest);
  ego::Sha256 bound;
  bound.begin();
  bound.update(imageDigest, sizeof(imageDigest));
  bound.update(version.data(), version.size());
  bound.update(device.data(), device.size());
  uint8_t digest[32];
  bound.finish(digest);
  FILE* file = fopen("/tmp/sec_tests_digest.bin", "wb");
  CHECK(file != nullptr);
  if (file == nullptr) return;
  fwrite(digest, 1, sizeof(digest), file);
  fclose(file);
  const int generated = system(
      "openssl genrsa -out /tmp/sec_tests_key.pem 2048 > /dev/null 2>&1 && "
      "openssl rsa -in /tmp/sec_tests_key.pem -pubout -out /tmp/sec_tests_pub.pem "
      "> /dev/null 2>&1 && "
      "openssl dgst -sha256 -sign /tmp/sec_tests_key.pem -out /tmp/sec_tests_sig.bin "
      "/tmp/sec_tests_digest.bin > /dev/null 2>&1");
  CHECK(generated == 0);
  if (generated != 0) return;
  uint8_t signature[256] = {0};
  file = fopen("/tmp/sec_tests_sig.bin", "rb");
  CHECK(file != nullptr);
  if (file == nullptr) return;
  const size_t read = fread(signature, 1, sizeof(signature), file);
  fclose(file);
  CHECK(read == 256);

  // The device's verifier, implemented with openssl: RSA-2048 PKCS#1 v1.5 over
  // the bound digest, exactly as mbedtls does on the board.
  struct Ctx { const char* pub; };
  Ctx ctx{"/tmp/sec_tests_pub.pem"};
  ego::ota::VerifyFn verify = [](const uint8_t* d, const uint8_t* sig, size_t length,
                                 void* context) -> bool {
    if (d == nullptr || length != 256) return false;
    const Ctx* c = (const Ctx*)context;
    FILE* df = fopen("/tmp/sec_tests_check_digest.bin", "wb");
    if (!df) return false;
    fwrite(d, 1, 32, df);
    fclose(df);
    FILE* sf = fopen("/tmp/sec_tests_check_sig.bin", "wb");
    if (!sf) return false;
    fwrite(sig, 1, length, sf);
    fclose(sf);
    char command[512];
    snprintf(command, sizeof(command),
             "openssl dgst -sha256 -verify %s -signature /tmp/sec_tests_check_sig.bin "
             "/tmp/sec_tests_check_digest.bin > /dev/null 2>&1", c->pub);
    return system(command) == 0;
  };

  // 1. Correctly signed, correct device and version: READY.
  {
    char text[ego::ota::kMaxManifestBytes];
    makeManifest(image, signature, text, sizeof(text), version.c_str(), device.c_str());
    ego::ota::Manifest manifest;
    char error[64];
    CHECK(ego::ota::parseManifest(text, strlen(text), manifest, error, sizeof(error)));
    ego::ota::Job job;
    job.begin(manifest, "1.5.2", device.c_str());
    CHECK(job.feed((const uint8_t*)image.data(), image.size()));
    CHECK(job.finish(verify, &ctx) == ego::ota::State::READY);
  }

  // 2. Version rewritten after signing (1.6.0 -> 9.9.9): the bound digest
  //    changes, so the signature no longer verifies.
  {
    char text[ego::ota::kMaxManifestBytes];
    makeManifest(image, signature, text, sizeof(text), "9.9.9", device.c_str());
    ego::ota::Manifest manifest;
    char error[64];
    CHECK(ego::ota::parseManifest(text, strlen(text), manifest, error, sizeof(error)));
    ego::ota::Job job;
    job.begin(manifest, "1.5.2", device.c_str());
    CHECK(job.feed((const uint8_t*)image.data(), image.size()));
    CHECK(job.finish(verify, &ctx) == ego::ota::State::SIGNATURE_INVALID);
  }

  // 3. A signature from another key: refused.
  {
    CHECK(system("openssl genrsa -out /tmp/sec_tests_other.pem 2048 > /dev/null 2>&1 && "
                 "openssl dgst -sha256 -sign /tmp/sec_tests_other.pem -out "
                 "/tmp/sec_tests_other_sig.bin /tmp/sec_tests_digest.bin "
                 "> /dev/null 2>&1") == 0);
    uint8_t foreign[256] = {0};
    FILE* f = fopen("/tmp/sec_tests_other_sig.bin", "rb");
    CHECK(f != nullptr);
    if (f == nullptr) return;
    const size_t got = fread(foreign, 1, sizeof(foreign), f);
    fclose(f);
    CHECK(got == 256);
    char text[ego::ota::kMaxManifestBytes];
    makeManifest(image, foreign, text, sizeof(text), version.c_str(), device.c_str());
    ego::ota::Manifest manifest;
    char error[64];
    CHECK(ego::ota::parseManifest(text, strlen(text), manifest, error, sizeof(error)));
    ego::ota::Job job;
    job.begin(manifest, "1.5.2", device.c_str());
    CHECK(job.feed((const uint8_t*)image.data(), image.size()));
    CHECK(job.finish(verify, &ctx) == ego::ota::State::SIGNATURE_INVALID);
  }

  // 4. Image bytes that do not match the signed hash: refused before the
  //    signature is even consulted.
  {
    char text[ego::ota::kMaxManifestBytes];
    makeManifest(image, signature, text, sizeof(text), version.c_str(), device.c_str());
    ego::ota::Manifest manifest;
    char error[64];
    CHECK(ego::ota::parseManifest(text, strlen(text), manifest, error, sizeof(error)));
    ego::ota::Job job;
    job.begin(manifest, "1.5.2", device.c_str());
    std::string tampered = image;
    tampered[100] ^= 0x01;
    CHECK(job.feed((const uint8_t*)tampered.data(), tampered.size()));
    CHECK(job.finish(verify, &ctx) == ego::ota::State::HASH_MISMATCH);
  }
}

// ------------------------------------------------------------------- main

int main() {
  secA_bareClaim();
  secA_replays();
  secA_lockout();
  secT_constantTimeEqual();
  secT_timing();
  secO_cheapRefusals();
  secO_hostileManifests();
  secO_foreignKeyAndForgedVersion();

  printf("SEC-A/SEC-T/SEC-O: %d checks, %d failures, %d skipped\n", g_checks,
         g_failures, g_skipped);
  return g_failures == 0 ? 0 : 1;
}
