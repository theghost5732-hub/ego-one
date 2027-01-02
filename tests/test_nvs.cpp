// tests/test_nvs.cpp — native tests for the atomic nonce/epoch store
// (ego_nvs.*, EGO-SEC-008).
//
//   g++ -std=c++11 -Wall -Wextra -fsanitize=address,undefined -o /tmp/test_nvs
//       tests/test_nvs.cpp firmware/EGO_One_Alpha_v0_9_0/ego_nvs.cpp && /tmp/test_nvs
//
// What this proves, without a board:
//   * a record round-trips, and a single flipped bit anywhere in it is refused
//     by the CRC;
//   * the newest of the two slots wins;
//   * the power can be cut at EVERY byte of a save, and after recovery the
//     device is never behind the last value it acknowledged: it is either the
//     old value or the new one, never something in between and never garbage;
//   * after a torn write the next save still works, and the sequence keeps
//     going up (no reuse, no rollback);
//   * 2000 sequential saves with a power cut injected at a random offset each
//     time never lose an acknowledged floor.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../firmware/EGO_One_Alpha_v0_9_0/ego_nvs.h"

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

using ego::nvs::DualSlotStore;
using ego::nvs::Record;

// A flash-like pair of slots with a write that can be cut at a byte offset.
struct FakeFlash {
  uint8_t slot[2][ego::nvs::kRecordMax];
  size_t length[2];
  int cutAt;          // -1: no cut, otherwise die after this many bytes
  uint32_t writes;

  FakeFlash() : cutAt(-1), writes(0) {
    memset(slot, 0, sizeof(slot));
    length[0] = 0;
    length[1] = 0;
  }
};

bool writeToFlash(void* context, uint8_t slot, const uint8_t* data, size_t length) {
  FakeFlash* flash = (FakeFlash*)context;
  ++flash->writes;
  const size_t limit = (flash->cutAt < 0) ? length : (size_t)flash->cutAt;
  const size_t copied = (limit < length) ? limit : length;
  // The bytes before the cut land; the rest of the slot keeps whatever it had,
  // which is what a torn flash page looks like.
  memcpy(flash->slot[slot], data, copied);
  flash->length[slot] = length;
  if (copied < length) return false;
  return true;
}

void testRoundTripAndCorruption() {
  uint8_t buffer[ego::nvs::kRecordMax];
  const uint32_t sequence = 7;
  const char* payload = "b1:42,a1:9";
  const size_t length = strlen(payload);
  const size_t written = ego::nvs::encodeRecord(sequence, payload, length, buffer,
                                               sizeof(buffer));
  CHECK(written == ego::nvs::kRecordOverhead + length);

  Record record;
  CHECK(ego::nvs::decodeRecord(buffer, written, record));
  CHECK(record.valid);
  CHECK(record.sequence == sequence);
  CHECK(record.length == length);
  CHECK(memcmp(record.payload, payload, length) == 0);

  // Every single-bit flip is refused.
  for (size_t i = 0; i < written; ++i) {
    for (int bit = 0; bit < 8; ++bit) {
      uint8_t broken[ego::nvs::kRecordMax];
      memcpy(broken, buffer, written);
      broken[i] ^= (uint8_t)(1u << bit);
      Record scratch;
      CHECK(!ego::nvs::decodeRecord(broken, written, scratch));
    }
  }

  // A short read (a cut write) is refused, and so is a bad magic.
  CHECK(!ego::nvs::decodeRecord(buffer, written - 1, record));
  uint8_t bad[ego::nvs::kRecordMax];
  memcpy(bad, buffer, written);
  bad[0] = 'X';
  CHECK(!ego::nvs::decodeRecord(bad, written, record));

  // CRC-32 against the standard check value.
  CHECK(ego::nvs::crc32("123456789", 9) == 0xCBF43926u);
}

void testNewestSlotWins() {
  FakeFlash flash;
  DualSlotStore store;
  CHECK(!store.recover(flash.slot[0], flash.length[0], flash.slot[1], flash.length[1]));
  CHECK(store.save(writeToFlash, &flash, "one", 3));
  CHECK(store.save(writeToFlash, &flash, "two", 3));

  DualSlotStore reloaded;
  CHECK(reloaded.recover(flash.slot[0], flash.length[0], flash.slot[1], flash.length[1]));
  CHECK(reloaded.recovered());
  CHECK(reloaded.record().length == 3);
  CHECK(memcmp(reloaded.record().payload, "two", 3) == 0);

  // Only the first slot is valid: the second one is garbage.
  FakeFlash half;
  memcpy(half.slot[0], flash.slot[0], flash.length[0]);
  half.length[0] = flash.length[0];
  memset(half.slot[1], 0xAA, sizeof(half.slot[1]));
  half.length[1] = sizeof(half.slot[1]);
  DualSlotStore oneValid;
  CHECK(oneValid.recover(half.slot[0], half.length[0], half.slot[1], half.length[1]));
  CHECK(oneValid.record().valid);
}

void testPowerCutAtEveryByte() {
  // For each cut point inside a save, the recovered floor must be either the old
  // value or the new one, and never below the last acknowledged one.
  const size_t recordBytes = ego::nvs::kRecordOverhead + 3;
  // cut == recordBytes is a complete write, so the interesting range is below it.
  for (size_t cut = 0; cut < recordBytes; ++cut) {
    FakeFlash flash;
    DualSlotStore store;
    store.recover(flash.slot[0], flash.length[0], flash.slot[1], flash.length[1]);
    CHECK(store.save(writeToFlash, &flash, "aaa", 3));   // acknowledged
    const uint32_t before = store.sequence();

    flash.cutAt = (int)cut;
    const bool ok = store.save(writeToFlash, &flash, "bbb", 3);
    flash.cutAt = -1;
    CHECK(!ok);   // the cut happened inside this write

    DualSlotStore reloaded;
    reloaded.recover(flash.slot[0], flash.length[0], flash.slot[1], flash.length[1]);
    CHECK(reloaded.recovered());
    const bool isOld = (reloaded.record().length == 3 &&
                        memcmp(reloaded.record().payload, "aaa", 3) == 0);
    const bool isNew = (reloaded.record().length == 3 &&
                        memcmp(reloaded.record().payload, "bbb", 3) == 0);
    CHECK(isOld || isNew);
    // The floor never goes backwards: the sequence after recovery is at least
    // the one that was acknowledged before the cut.
    CHECK(reloaded.sequence() >= before);

    // And the next save works: the store retries the damaged slot.
    CHECK(store.save(writeToFlash, &flash, "ccc", 3));
    DualSlotStore again;
    again.recover(flash.slot[0], flash.length[0], flash.slot[1], flash.length[1]);
    CHECK(again.recovered());
    CHECK(memcmp(again.record().payload, "ccc", 3) == 0);
  }
}

void testManySavesWithRandomCuts() {
  FakeFlash flash;
  DualSlotStore store;
  store.recover(flash.slot[0], flash.length[0], flash.slot[1], flash.length[1]);
  uint32_t acknowledged = 0;
  unsigned seed = 12345;
  for (int i = 0; i < 2000; ++i) {
    seed = seed * 1103515245u + 12345u;
    const bool cut = (seed % 5) == 0;
    flash.cutAt = cut ? (int)(seed % (ego::nvs::kRecordMax)) : -1;
    char payload[16];
    snprintf(payload, sizeof(payload), "%u", (unsigned)i);
    const uint32_t before = store.sequence();
    const bool ok = store.save(writeToFlash, &flash, payload, strlen(payload));
    flash.cutAt = -1;
    if (ok) {
      acknowledged = store.sequence();
    } else {
      // A failed write must not have promoted anything.
      CHECK(store.sequence() == before);
    }
    // Recover from flash after every save: the durable state never falls below
    // the last acknowledged sequence.
    DualSlotStore reloaded;
    reloaded.recover(flash.slot[0], flash.length[0], flash.slot[1], flash.length[1]);
    CHECK(reloaded.recovered());
    CHECK(reloaded.sequence() >= acknowledged);
  }
  printf("  2000 saves with random power cuts, %u torn writes\n",
         (unsigned)store.tornWrites());
}

}  // namespace

int main() {
  printf("== round trip and corruption ==\n");
  testRoundTripAndCorruption();
  printf("== newest slot wins ==\n");
  testNewestSlotWins();
  printf("== power cut at every byte ==\n");
  testPowerCutAtEveryByte();
  printf("== 2000 saves, random cuts ==\n");
  testManySavesWithRandomCuts();
  printf("\nTOTAL: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
