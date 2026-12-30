/* Parity harness for the C port of face engine v1.0.0.
 *
 *   harness_v2 presets   -> one line per preset, same format as the C++ harness
 *   harness_v2 anim      -> 240 animation frames
 *
 * The point is to diff these numbers against the C++ engine's own harness.
 */
#include "ego_faces_v2.h"
#include "ego_faces_v2_presets.h"

#include <stdio.h>
#include <string.h>

static uint32_t fnv1a(const uint8_t* data, size_t len) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < len; ++i) {
    h ^= data[i];
    h *= 16777619u;
  }
  return h;
}

int main(int argc, char** argv) {
  const int anim = (argc > 1 && strcmp(argv[1], "anim") == 0);
  uint8_t frame[EF_FRAME_BYTES];
  ef_engine_t engine;

  if (!anim) {
    for (uint8_t i = 0; i < 50; ++i) {
      ef_reset(&engine, 0, 1u);
      ef_set_expression(&engine, i);
      ef_set_intensity(&engine, 100);
      uint32_t t = 0;
      for (int f = 0; f < 180; ++f) {
        t += 33;
        ef_update(&engine, t);
      }
      ef_render(&engine, t, frame);
      const ef_snapshot_t s = ef_snapshot(&engine);
      printf("%02u %-15s %08x lid=%.4f gx=%.4f gy=%.4f brow=%.4f curve=%.4f open=%.4f width=%.4f\n",
             i, ef_expression_name(i), fnv1a(frame, EF_FRAME_BYTES), s.lid_open, s.gaze_x,
             s.gaze_y, s.brow_raise, s.mouth_curve, s.mouth_open, s.mouth_width);
    }
    return 0;
  }

  ef_reset(&engine, 0, 7u);
  ef_set_mood(&engine, EF_IDLE);
  uint32_t t = 0;
  for (int i = 0; i < 240; ++i) {
    t += 33;
    switch (i) {
      case 20: ef_blink_now(&engine, false); break;
      case 40: ef_blink_now(&engine, true); break;
      case 60: ef_set_gaze(&engine, 3, -2); break;
      case 80: ef_set_mood(&engine, EF_SPEAKING); break;
      case 90: ef_set_speech_level(&engine, 80); break;
      case 120: ef_set_mood(&engine, EF_THINKING); break;
      case 160: ef_wink(&engine, true); break;
      case 200: ef_set_mood(&engine, EF_IDLE); break;
      default: break;
    }
    ef_update(&engine, t);
    ef_render(&engine, t, frame);
    printf("f%03d %08x\n", i, fnv1a(frame, EF_FRAME_BYTES));
  }
  return 0;
}
