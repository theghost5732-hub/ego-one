/* Generated from rust/ego-faces/src/presets.rs (itself transcribed from the
 * C++ kPresets[]) so the three ports cannot drift on the expression table. */
#ifndef EGO_FACES_V2_PRESETS_H
#define EGO_FACES_V2_PRESETS_H

typedef struct {
  const char* name;
  int8_t lid_open, eye_width, gaze_x, gaze_y, brow_raise, brow_angle;
  int8_t squint, upper_lid, pupil, mouth_curve, mouth_open, mouth_width, asym;
  uint8_t flags;
  uint8_t mouth;
} ego_preset2_t;

enum { PF_HEART = 0x01, PF_CLOSED_HAPPY = 0x02, PF_WINK_LEFT = 0x04, PF_WINK_RIGHT = 0x08 };
enum { M_NEUTRAL = 0, M_FLAT, M_SMILE, M_SMALL_SMILE, M_FROWN, M_OPEN, M_GRIN, M_O_SHAPE, M_WAVE, M_SMIRK };

static const ego_preset2_t kPresets2[50] = {
  {"neutral", 84, 26, 0, 0, 0, 0, 0, 0, 0, 0, 0, 16, 0, 0, M_NEUTRAL},
  {"happy", 74, 28, 0, -1, 4, 1, 2, 0, 2, 6, 1, 19, 0, 0, M_SMILE},
  {"very_happy", 62, 30, 0, -1, 6, 2, 3, 0, 3, 8, 2, 21, 1, 0, M_GRIN},
  {"excited", 100, 28, 0, -2, 7, 2, 0, 0, 5, 7, 3, 19, 1, 0, M_OPEN},
  {"delighted", 84, 28, 3, -1, 6, 2, 2, 0, 3, 7, 2, 19, 3, 0, M_GRIN},
  {"curious", 94, 24, 5, -1, 5, 3, 1, 0, 2, 4, 0, 16, 4, 0, M_SMALL_SMILE},
  {"very_curious", 100, 26, 7, -3, 7, 4, 0, 0, 4, 0, 3, 13, 5, 0, M_O_SHAPE},
  {"thinking", 62, 23, 4, -4, 2, -2, 2, 1, 0, 0, 0, 15, 2, 0, M_FLAT},
  {"deep_thinking", 46, 21, -4, -4, -1, -3, 4, 2, -2, -2, 0, 14, 1, 0, M_FLAT},
  {"listening", 98, 27, 0, 0, 4, 0, 0, 0, 3, 1, 0, 16, 0, 0, M_NEUTRAL},
  {"attentive", 96, 26, 2, -1, 5, 1, 1, 0, 2, 3, 0, 16, 1, 0, M_SMALL_SMILE},
  {"speaking", 84, 26, 0, 0, 1, 0, 0, 0, 0, 3, 3, 15, 0, 0, M_OPEN},
  {"whispering", 58, 22, 2, 1, 0, -1, 2, 1, -1, 2, 1, 12, 1, 0, M_O_SHAPE},
  {"confused", 74, 24, -5, 0, 6, 4, 1, 0, 0, -3, 0, 16, 6, 0, M_WAVE},
  {"very_confused", 54, 23, 5, 1, -3, -4, 4, 2, 2, 0, 2, 13, 7, 0, M_O_SHAPE},
  {"surprised", 100, 28, 0, -1, 8, 3, 0, 0, 6, 2, 3, 14, 0, 0, M_O_SHAPE},
  {"shocked", 100, 31, 0, 0, 9, 4, 0, 0, 7, 0, 4, 16, 0, 0, M_OPEN},
  {"sad", 58, 25, 0, 3, -6, -3, 3, 2, -2, -6, 0, 16, 1, 0, M_FROWN},
  {"very_sad", 40, 24, -1, 4, -8, -4, 5, 3, -3, -8, 0, 16, 2, 0, M_FROWN},
  {"worried", 66, 23, 0, 2, 4, 3, 3, 1, -1, -4, 0, 14, 2, 0, M_FROWN},
  {"concerned", 74, 24, -2, 1, 3, 2, 2, 1, -1, -3, 0, 15, 2, 0, M_WAVE},
  {"sleepy", 24, 26, 0, 3, -2, -1, 6, 4, -2, 0, 0, 13, 0, 0, M_NEUTRAL},
  {"very_sleepy", 8, 25, 0, 4, -4, -2, 8, 6, -2, -1, 0, 13, 0, 0, M_FLAT},
  {"waking_up", 48, 25, 0, 2, 3, 1, 3, 2, 2, 0, 2, 13, 0, 0, M_O_SHAPE},
  {"focused", 56, 29, 0, 0, -6, -5, 3, 2, 2, 0, 0, 14, 0, 0, M_FLAT},
  {"determined", 64, 29, 0, -1, -6, -6, 2, 1, 2, 2, 0, 16, 0, 0, M_FLAT},
  {"playful", 80, 26, 5, -1, 5, 2, 1, 0, 3, 6, 1, 17, 4, 0, M_SMILE},
  {"mischievous", 52, 27, 6, 1, -2, 3, 4, 2, 2, 5, 1, 16, 6, 0, M_SMIRK},
  {"shy", 48, 22, -5, 3, 2, 2, 3, 1, 0, 4, 0, 13, 3, 0, M_SMALL_SMILE},
  {"proud", 72, 28, 0, -3, 6, 1, 1, 0, 3, 7, 2, 19, 0, 0, M_GRIN},
  {"love", 84, 27, 0, 0, 4, 1, 1, 0, 4, 7, 1, 19, 0, PF_HEART, M_SMILE},
  {"grateful", 76, 25, 0, 2, 3, 1, 2, 0, 1, 6, 1, 16, 0, 0, M_SMILE},
  {"relieved", 66, 25, 0, 1, 2, 1, 3, 1, 1, 5, 0, 16, 0, 0, M_SMALL_SMILE},
  {"bored", 38, 27, 3, 2, -2, -1, 5, 3, -1, 0, 0, 14, 0, 0, M_FLAT},
  {"unimpressed", 46, 28, -3, 1, -4, -5, 4, 3, 0, -1, 0, 16, 0, 0, M_FLAT},
  {"annoyed", 58, 26, 0, 0, -5, -6, 3, 2, 1, -3, 0, 14, 0, 0, M_FROWN},
  {"angry", 62, 28, 0, 1, -8, -8, 3, 2, 2, -4, 0, 14, 0, 0, M_FROWN},
  {"furious", 54, 31, 0, 1, -9, -9, 3, 3, 3, 0, 4, 15, 1, 0, M_OPEN},
  {"suspicious", 50, 23, 6, 0, -3, 2, 4, 2, 1, 0, 0, 13, 5, 0, M_FLAT},
  {"skeptical", 52, 25, 5, 0, 3, 3, 3, 1, 1, -1, 0, 14, 7, 0, M_WAVE},
  {"embarrassed", 44, 23, -4, 3, 3, 2, 3, 1, 0, 4, 1, 14, 5, 0, M_SMALL_SMILE},
  {"nervous", 56, 23, -5, -1, 4, 2, 3, 1, 1, -2, 1, 14, 5, 0, M_WAVE},
  {"scared", 98, 25, 0, 2, 7, 4, 0, 0, 6, 2, 3, 13, 2, 0, M_O_SHAPE},
  {"tired", 36, 25, 1, 3, -3, -1, 6, 4, -2, -2, 0, 14, 1, 0, M_FROWN},
  {"calm", 86, 26, 0, 0, 1, 0, 1, 0, 0, 2, 0, 15, 0, 0, M_SMALL_SMILE},
  {"serious", 66, 23, 0, 0, -3, -4, 2, 1, 0, 0, 0, 14, 0, 0, M_FLAT},
  {"silly", 92, 25, -5, -2, 5, 3, 1, 0, 3, 5, 2, 14, 6, 0, M_O_SHAPE},
  {"laughing", 26, 28, 0, 1, 6, 2, 0, 0, 3, 8, 4, 22, 0, PF_CLOSED_HAPPY, M_GRIN},
  {"wink_left", 78, 27, 0, 0, 4, 1, 1, 0, 2, 6, 1, 16, 0, PF_WINK_LEFT, M_SMILE},
  {"wink_right", 78, 27, 0, 0, 4, 1, 1, 0, 2, 6, 1, 16, 0, PF_WINK_RIGHT, M_SMILE},
};

#define EGO_PRESET2_COUNT 50

#endif
