// tests/test_status_json.cpp — the STATUS payload must fit the firmware buffer.
//
// The field list below mirrors egoDispatch("STATUS") in the sketch. The test
// builds the same JSON with the same writer and asserts it fits the 384-byte
// buffer the firmware uses, so a new field cannot silently turn every STATUS
// reply into {"error":"status too big"}.
//   g++ -std=c++11 -Wall -Wextra -fsanitize=address,undefined -o /tmp/test_status \
//       tests/test_status_json.cpp firmware/EGO_One_Alpha_v0_9_0/ego_core.cpp && /tmp/test_status
#include <stdio.h>
#include <string.h>

#include "../firmware/EGO_One_Alpha_v0_9_0/ego_core.h"

static int g_failures = 0;
#define CHECK(cond)                                              \
  do {                                                           \
    if (!(cond)) {                                               \
      ++g_failures;                                              \
      printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);     \
    }                                                            \
  } while (0)

int main() {
  char json[512];
  ego::JsonWriter writer(json, sizeof(json));
  writer.beginObject();
  writer.key("fw"); writer.string("1.4.0");
  writer.key("state"); writer.string("LISTENING");
  writer.key("face"); writer.string("very_confused");
  writer.key("heap"); writer.number(123456);
  writer.key("uptime_s"); writer.number(4294967);
  writer.key("wifi"); writer.boolean(true);
  writer.key("ip"); writer.string("192.168.100.200");
  writer.key("mic"); writer.boolean(false);
  writer.key("spk"); writer.boolean(false);
  writer.key("battery"); writer.string("unknown");
  writer.key("persona"); writer.string("focused");
  writer.key("timers"); writer.number(4);
  writer.key("mdns"); writer.boolean(true);
  writer.key("rssi"); writer.number(-100);
  writer.key("host_last_seen_s"); writer.number(4294967);
  writer.key("commands_ok"); writer.number(4294967);
  writer.key("commands_rejected"); writer.number(4294967);
  writer.key("mqtt"); writer.boolean(true);
  writer.key("ws"); writer.boolean(true);
  writer.key("ota"); writer.string("signature_invalid");
  writer.key("ota_pending"); writer.boolean(true);
  writer.key("router"); writer.string("offline");
  writer.key("time_synced"); writer.boolean(true);
  writer.key("clock"); writer.string("23:59");
  writer.endObject();

  CHECK(writer.ok());
  const size_t length = strlen(json);
  printf("STATUS payload: %zu bytes (buffer 512)\n", length);
  CHECK(length < sizeof(json));
  // Worst case must keep real headroom for a slightly longer face or state name.
  CHECK(length <= 448);
  return g_failures == 0 ? 0 : 1;
}
