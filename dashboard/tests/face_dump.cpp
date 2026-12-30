/*
  Deterministic frame dumper for the parity test.

  It drives the firmware's own face engine (firmware/.../src/ego_faces.cpp) through
  a fixed schedule and prints one line per frame: <label> <t_ms> <hex of 1024 bytes>.
  dashboard/tests/face_parity.mjs runs the same schedule through dashboard/web/face.js
  and compares the frames byte for byte, so the JS port cannot drift from the C++.

  Build (the test does this itself):
    g++ -std=c++11 -O2 -Ifirmware/EGO_One_Alpha_v0_9_0/src face_dump.cpp \
        firmware/EGO_One_Alpha_v0_9_0/src/ego_faces.cpp -o face_dump
*/
#include "ego_faces.h"

#include <cstdio>
#include <cstring>
#include <string>

using namespace ego::faces;

static void emit(const char* label, uint32_t t, const uint8_t* frame) {
  printf("%s %u ", label, (unsigned)t);
  for (int i = 0; i < (int)kFrameBytes; ++i) printf("%02x", frame[i]);
  printf("\n");
}

int main(int argc, char** argv) {
  const bool animation = (argc > 1 && strcmp(argv[1], "--animation") == 0);
  uint8_t frame[kFrameBytes];

  if (animation) {
    // One preset, driven through blinks and idle motion, sampled every 330 ms.
    reset(0, 11);
    setIntensity(100);
    setExpressionByName("happy");
    uint32_t t = 0;
    while (t < 4000) {
      t += 33;
      update(t);
      if (t % 330 == 0) {
        render(t, frame);
        char label[32];
        snprintf(label, sizeof(label), "anim%d", (int)(t / 330));
        emit(label, t, frame);
      }
    }
    return 0;
  }

  for (uint8_t i = 0; i < expressionCount(); ++i) {
    reset(0, 7);
    setIntensity(100);
    setExpression(i);
    uint32_t t = 0;
    while (t < 700) { t += 33; update(t); }
    for (int guard = 0; guard < 40 && snapshot().blinking; ++guard) { t += 33; update(t); }
    render(t, frame);
    emit(expressionName(i), t, frame);
  }
  return 0;
}
