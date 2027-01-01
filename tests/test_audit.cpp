// tests/test_audit.cpp — native tests for ego::audit (the tamper-evident event
// log).
//
//   g++ -std=c++11 -Wall -Wextra -fsanitize=address,undefined -o /tmp/test_audit
//       tests/test_audit.cpp firmware/EGO_One_Alpha_v0_9_0/ego_audit.cpp
//       firmware/EGO_One_Alpha_v0_9_0/ego_core.cpp && /tmp/test_audit
//
// What this proves, without a board:
//   * an event log cannot be written before a key (the pairing token) is set;
//   * the ring keeps the newest kMaxEntries and still counts everything;
//   * the chain verifies while untouched, and names the first entry that does
//     not add up after an edit, a swap, an inserted entry or a replay under
//     another key;
//   * a detail longer than the field is truncated instead of overflowing;
//   * the NVS blob round-trips, and a rolled-back or hand-written blob is
//     refused rather than half-loaded;
//   * a counter that disagrees with NVS is reported as a gap;
//   * the JSON render is valid and escapes a quote in the detail.
#include <stdio.h>
#include <string.h>

#include "../firmware/EGO_One_Alpha_v0_9_0/ego_audit.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                          \
  do {                                                       \
    ++g_checks;                                              \
    if (!(cond)) {                                           \
      printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
      ++g_failures;                                          \
    }                                                        \
  } while (0)

static const char* kToken = "0123456789abcdef0123456789abcdef";

static void testNamesCoverEveryEvent() {
  for (size_t i = 0; i < (size_t)ego::audit::Event::Count; ++i) {
    const ego::audit::Event event = (ego::audit::Event)i;
    const char* name = ego::audit::eventName(event);
    CHECK(name != nullptr && strcmp(name, "unknown") != 0);
    ego::audit::Event parsed = ego::audit::Event::Boot;
    CHECK(ego::audit::eventFromName(name, &parsed));
    CHECK(parsed == event);
  }
  ego::audit::Event parsed = ego::audit::Event::Boot;
  CHECK(!ego::audit::eventFromName("nope", &parsed));
  CHECK(!ego::audit::eventFromName(nullptr, &parsed));
  CHECK(strcmp(ego::audit::eventName((ego::audit::Event)200), "unknown") == 0);
}

static void testUnkeyedLogRefuses() {
  ego::audit::Log log;
  CHECK(!log.keyed());
  CHECK(!log.record(ego::audit::Event::Boot, 1, "no key"));
  CHECK(log.count() == 0);
  CHECK(log.recorded() == 0);
  CHECK(!log.tampered());
}

static void testAppendAndVerify() {
  ego::audit::Log log;
  log.setKey(kToken);
  CHECK(log.keyed());
  CHECK(log.record(ego::audit::Event::Boot, 3, "v1.5.2"));
  CHECK(log.record(ego::audit::Event::AuthFail, 9, "192.168.1.7"));
  CHECK(log.record(ego::audit::Event::AuthLockout, 11, "192.168.1.7"));
  CHECK(log.count() == 3);
  CHECK(log.recorded() == 3);
  CHECK(log.verify() == 3);
  CHECK(!log.tampered());

  const ego::audit::Entry* first = log.at(0);
  CHECK(first != nullptr && first->event == ego::audit::Event::Boot);
  CHECK(first != nullptr && first->ts == 3);
  CHECK(first != nullptr && strcmp(first->detail, "v1.5.2") == 0);
  CHECK(log.at(2) != nullptr && log.at(2)->event == ego::audit::Event::AuthLockout);
  CHECK(log.at(3) == nullptr);
}

static void testRingWrapKeepsNewest() {
  ego::audit::Log log;
  log.setKey(kToken);
  const int total = ego::audit::kMaxEntries + 6;
  for (int i = 0; i < total; ++i) {
    CHECK(log.record(ego::audit::Event::CommandReject, (uint32_t)i, "x"));
  }
  CHECK(log.count() == ego::audit::kMaxEntries);
  CHECK(log.recorded() == (uint32_t)total);
  CHECK(log.verify() == log.count());
  CHECK(!log.tampered());
  // Oldest held entry is number 6, newest is the last one written.
  CHECK(log.at(0)->ts == 6);
  CHECK(log.at((uint8_t)(log.count() - 1))->ts == (uint32_t)(total - 1));
}

static void testEditIsDetected() {
  ego::audit::Log log;
  log.setKey(kToken);
  for (int i = 0; i < 5; ++i) {
    log.record(ego::audit::Event::AuthFail, (uint32_t)i, "src");
  }
  CHECK(log.verify() == 5);

  // Someone with the blob but not the key changes an entry in place.
  uint8_t blob[ego::audit::kBlobSize];
  CHECK(log.save(blob, sizeof(blob)) == ego::audit::kBlobSize);
  const size_t entryOffset = ego::audit::kBlobHeaderBytes;
  const size_t detailOffset = entryOffset + 1 + 4;  // event + ts
  blob[detailOffset + 2] = (uint8_t)'Z';            // "src" -> "srZ"
  ego::audit::Log loaded;
  loaded.setKey(kToken);
  CHECK(loaded.load(blob, sizeof(blob)));
  CHECK(loaded.count() == 5);
  CHECK(loaded.verify() == 0);   // first entry is the edited one
  CHECK(loaded.tampered());
}

static void testSwapIsDetected() {
  ego::audit::Log log;
  log.setKey(kToken);
  log.record(ego::audit::Event::Boot, 1, "a");
  log.record(ego::audit::Event::OtaOk, 2, "b");

  uint8_t blob[ego::audit::kBlobSize];
  CHECK(log.save(blob, sizeof(blob)) == ego::audit::kBlobSize);
  // Swap the two stored entries.
  uint8_t first[ego::audit::kEntryBytes];
  memcpy(first, blob + ego::audit::kBlobHeaderBytes, sizeof(first));
  memcpy(blob + ego::audit::kBlobHeaderBytes,
         blob + ego::audit::kBlobHeaderBytes + ego::audit::kEntryBytes,
         ego::audit::kEntryBytes);
  memcpy(blob + 11 + ego::audit::kEntryBytes, first, ego::audit::kEntryBytes);

  ego::audit::Log loaded;
  loaded.setKey(kToken);
  CHECK(loaded.load(blob, sizeof(blob)));
  CHECK(loaded.verify() == 0);
  CHECK(loaded.tampered());
}

static void testForgedEntryIsDetected() {
  ego::audit::Log honest;
  honest.setKey(kToken);
  honest.record(ego::audit::Event::AuthFail, 4, "attacker");
  honest.record(ego::audit::Event::FactoryReset, 5, "hidden");

  // The attacker writes their own chain with a key they chose.
  ego::audit::Log forged;
  forged.setKey("ffffffffffffffffffffffffffffffff");
  forged.record(ego::audit::Event::AuthFail, 4, "attacker");
  forged.record(ego::audit::Event::Boot, 5, "clean");
  uint8_t blob[ego::audit::kBlobSize];
  CHECK(forged.save(blob, sizeof(blob)) == ego::audit::kBlobSize);

  ego::audit::Log loaded;
  loaded.setKey(kToken);
  CHECK(loaded.load(blob, sizeof(blob)));
  CHECK(loaded.verify() == 0);
  CHECK(loaded.tampered());
}

static void testLongDetailIsTruncated() {
  ego::audit::Log log;
  log.setKey(kToken);
  char detail[300];
  memset(detail, 'A', sizeof(detail) - 1);
  detail[sizeof(detail) - 1] = '\0';
  CHECK(log.record(ego::audit::Event::CommandReject, 1, detail));
  const ego::audit::Entry* entry = log.at(0);
  CHECK(entry != nullptr);
  CHECK(entry != nullptr && strlen(entry->detail) == ego::audit::kDetailLength);
  CHECK(entry != nullptr && entry->detail[ego::audit::kDetailLength] == '\0');
  CHECK(log.verify() == 1);

  // A null detail is allowed and gives an empty string.
  CHECK(log.record(ego::audit::Event::Boot, 2, nullptr));
  CHECK(log.at(1) != nullptr && log.at(1)->detail[0] == '\0');
  CHECK(log.verify() == 2);
}

static void testBlobRoundTrip() {
  ego::audit::Log log;
  log.setKey(kToken);
  for (int i = 0; i < ego::audit::kMaxEntries + 2; ++i) {
    log.record(ego::audit::Event::OtaStart, (uint32_t)(100 + i), "1.5.3");
  }
  uint8_t blob[ego::audit::kBlobSize];
  CHECK(log.save(blob, sizeof(blob)) == ego::audit::kBlobSize);
  CHECK(log.save(blob, ego::audit::kBlobSize - 1) == 0);

  ego::audit::Log loaded;
  loaded.setKey(kToken);
  CHECK(loaded.load(blob, sizeof(blob)));
  CHECK(loaded.count() == log.count());
  CHECK(loaded.recorded() == log.recorded());
  CHECK(loaded.verify() == loaded.count());
  CHECK(!loaded.tampered());
  for (uint8_t i = 0; i < loaded.count(); ++i) {
    CHECK(loaded.at(i)->ts == log.at(i)->ts);
    CHECK(strcmp(loaded.at(i)->detail, log.at(i)->detail) == 0);
    CHECK(loaded.at(i)->event == log.at(i)->event);
  }
}

static void testBadBlobsAreRefused() {
  ego::audit::Log log;
  log.setKey(kToken);
  log.record(ego::audit::Event::Boot, 1, "a");
  log.record(ego::audit::Event::OtaOk, 2, "b");
  uint8_t blob[ego::audit::kBlobSize];
  CHECK(log.save(blob, sizeof(blob)) == ego::audit::kBlobSize);

  ego::audit::Log target;
  target.setKey(kToken);
  target.record(ego::audit::Event::Boot, 7, "keep me");
  const uint8_t countBefore = target.count();

  CHECK(!target.load(nullptr, ego::audit::kBlobSize));
  CHECK(!target.load(blob, sizeof(blob) - 1));

  uint8_t bad[ego::audit::kBlobSize];
  memcpy(bad, blob, sizeof(bad));
  bad[0] = (uint8_t)'X';
  CHECK(!target.load(bad, sizeof(bad)));

  memcpy(bad, blob, sizeof(bad));
  bad[4] = 99;  // version
  CHECK(!target.load(bad, sizeof(bad)));

  memcpy(bad, blob, sizeof(bad));
  bad[5] = (uint8_t)(ego::audit::kMaxEntries + 1);  // count
  CHECK(!target.load(bad, sizeof(bad)));

  memcpy(bad, blob, sizeof(bad));
  bad[6] = (uint8_t)ego::audit::kMaxEntries;  // next out of range
  CHECK(!target.load(bad, sizeof(bad)));

  memcpy(bad, blob, sizeof(bad));
  bad[ego::audit::kBlobHeaderBytes] = 200;  // event id that does not exist
  CHECK(!target.load(bad, sizeof(bad)));

  // Editing the chain head is not a load failure: it is tampering, and the
  // chain says so from its first entry.
  memcpy(bad, blob, sizeof(bad));
  bad[4 + 1 + 1 + 1 + 4] ^= 0xFFu;  // first byte of the head link
  ego::audit::Log headEdited;
  headEdited.setKey(kToken);
  CHECK(headEdited.load(bad, sizeof(bad)));
  CHECK(headEdited.tampered());

  // A refused blob leaves the log as it was.
  CHECK(target.count() == countBefore);
  CHECK(target.at(0) != nullptr && strcmp(target.at(0)->detail, "keep me") == 0);
}

static void testCounterGapIsReported() {
  ego::audit::Log log;
  log.setKey(kToken);
  log.record(ego::audit::Event::Boot, 1, "a");
  log.record(ego::audit::Event::AuthFail, 2, "b");

  log.setExpectedRecorded(2);
  CHECK(!log.tampered());
  log.setExpectedRecorded(5);  // NVS says five events were written
  CHECK(log.tampered());
  log.setExpectedRecorded(ego::audit::kNoCounter);  // caller has no counter
  CHECK(!log.tampered());
  log.setExpectedRecorded(0);
  CHECK(log.tampered());
}

static void testKeyRotationStartsANewChain() {
  ego::audit::Log log;
  log.setKey(kToken);
  log.record(ego::audit::Event::Boot, 1, "a");
  log.record(ego::audit::Event::TokenRotate, 2, "old token");
  uint8_t oldBlob[ego::audit::kBlobSize];
  CHECK(log.save(oldBlob, sizeof(oldBlob)) == ego::audit::kBlobSize);

  log.setKey("ffffffffffffffffffffffffffffffff");
  CHECK(log.count() == 0);
  CHECK(log.recorded() == 0);
  CHECK(!log.tampered());
  CHECK(log.record(ego::audit::Event::TokenRotate, 3, "new token"));
  CHECK(log.verify() == 1);

  // The old blob does not verify under the new key: that is the point.
  ego::audit::Log reloaded;
  reloaded.setKey("ffffffffffffffffffffffffffffffff");
  CHECK(reloaded.load(oldBlob, sizeof(oldBlob)));
  CHECK(reloaded.tampered());
}

static void testClear() {
  ego::audit::Log log;
  log.setKey(kToken);
  log.record(ego::audit::Event::Boot, 1, "a");
  log.setExpectedRecorded(9);
  CHECK(log.tampered());
  log.clear();
  CHECK(log.count() == 0);
  CHECK(log.recorded() == 0);
  CHECK(log.keyed());
  CHECK(!log.tampered());
  CHECK(log.record(ego::audit::Event::Boot, 2, "b"));
  CHECK(log.verify() == 1);
}

static void testRender() {
  ego::audit::Log log;
  log.setKey(kToken);
  log.record(ego::audit::Event::AuthFail, 12, "say \"hi\"");
  char json[512];
  CHECK(log.render(json, sizeof(json)));
  CHECK(strstr(json, "\"entries\":1") != nullptr);
  CHECK(strstr(json, "\"recorded\":1") != nullptr);
  CHECK(strstr(json, "\"keyed\":true") != nullptr);
  CHECK(strstr(json, "\"tampered\":false") != nullptr);
  CHECK(strstr(json, "\"e\":\"auth_fail\"") != nullptr);
  CHECK(strstr(json, "\"t\":12") != nullptr);
  CHECK(strstr(json, "say \\\"hi\\\"") != nullptr);  // escaped, so the JSON holds

  // Too small a buffer is reported, not truncated silently.
  char tiny[16];
  CHECK(!log.render(tiny, sizeof(tiny)));
  CHECK(!log.render(nullptr, 0));
}

int main() {
  testNamesCoverEveryEvent();
  testUnkeyedLogRefuses();
  testAppendAndVerify();
  testRingWrapKeepsNewest();
  testEditIsDetected();
  testSwapIsDetected();
  testForgedEntryIsDetected();
  testLongDetailIsTruncated();
  testBlobRoundTrip();
  testBadBlobsAreRefused();
  testCounterGapIsReported();
  testKeyRotationStartsANewChain();
  testClear();
  testRender();
  printf("audit: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
