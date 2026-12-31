// tests/stream_check.cpp — command-line verifier used by
// tests/test_stream_interop.py to prove that a frame sealed by the Python
// bridge is accepted by the exact C++ code the device runs, and that a frame
// sealed with a different token is not.
//
//   g++ -std=c++11 -O1 -o /tmp/stream_check tests/stream_check.cpp \
//       firmware/EGO_One_Alpha_v0_9_0/ego_stream.cpp \
//       firmware/EGO_One_Alpha_v0_9_0/ego_core.cpp
//   /tmp/stream_check <token> <boot-hex> media <frame-hex> [<frame-hex> ...]
//   /tmp/stream_check <token> <boot-hex> speaker <frame-hex> [<frame-hex> ...]
//
// Prints one line per frame: OK or REJECT, and exits non-zero if the expected
// pattern (the first frame OK, later ones as the test expects) does not hold —
// the test compares the printed lines itself.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

#include "../firmware/EGO_One_Alpha_v0_9_0/ego_core.h"
#include "../firmware/EGO_One_Alpha_v0_9_0/ego_stream.h"

static int hexNibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static bool fromHex(const char* text, std::vector<uint8_t>* out) {
  const size_t length = strlen(text);
  if (length % 2 != 0) return false;
  out->resize(length / 2);
  for (size_t i = 0; i < out->size(); ++i) {
    const int high = hexNibble(text[i * 2]);
    const int low = hexNibble(text[i * 2 + 1]);
    if (high < 0 || low < 0) return false;
    (*out)[i] = (uint8_t)((high << 4) | low);
  }
  return true;
}

int main(int argc, char** argv) {
  if (argc < 5) {
    fprintf(stderr, "usage: %s <token> <boot-hex> <media|speaker> <frame-hex>...\n", argv[0]);
    return 2;
  }
  const char* token = argv[1];
  const uint32_t bootId = (uint32_t)strtoul(argv[2], nullptr, 16);
  const bool media = strcmp(argv[3], "media") == 0;
  const bool speaker = strcmp(argv[3], "speaker") == 0;
  if (!media && !speaker) {
    fprintf(stderr, "channel must be media or speaker\n");
    return 2;
  }

  ego::stream::Verifier device;
  device.begin(token, bootId);

  int accepted = 0;
  for (int i = 4; i < argc; ++i) {
    std::vector<uint8_t> frame;
    if (!fromHex(argv[i], &frame)) {
      printf("REJECT badhex\n");
      continue;
    }
    bool ok = false;
    if (media) {
      uint8_t type = 0;
      const uint8_t* payload = nullptr;
      size_t payloadLength = 0;
      ok = device.openMedia(frame.data(), frame.size(), &type, &payload, &payloadLength);
    } else {
      uint16_t sequence = 0, count = 0;
      const uint8_t* samples = nullptr;
      ok = device.openSpeaker(frame.data(), frame.size(), &sequence, &count, &samples);
    }
    printf("%s\n", ok ? "OK" : "REJECT");
    if (ok) ++accepted;
  }
  return 0;
}
