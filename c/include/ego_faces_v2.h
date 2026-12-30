/* ego_faces_v2.h - C11 port of the EGO One face engine v1.0.0.
 *
 * Same 4x4 supersampled rasterizer, same 50 presets, same spring layer and the
 * same blink/saccade life as firmware/EGO_One_Alpha_v0_9_0/src/ego_faces.cpp.
 * Output is XBM, 128x64, page-major, LSB = topmost pixel: exactly the bytes the
 * C++ engine produces, which is what makes the parity test meaningful.
 */
#ifndef EGO_FACES_V2_H
#define EGO_FACES_V2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define EF_W 128
#define EF_H 64
#define EF_FRAME_BYTES (EF_W * EF_H / 8)

typedef enum {
  EF_BOOT = 0, EF_IDLE, EF_LISTENING, EF_THINKING, EF_SPEAKING, EF_FOCUS, EF_MUSIC,
  EF_OFFLINE, EF_ERROR
} ef_mood_t;

typedef struct {
  float lid_open, eye_width, gaze_x, gaze_y, brow_raise, brow_angle, squint;
  float upper_lid, pupil, mouth_curve, mouth_open, mouth_width, asym;
} ef_params_t;

typedef struct {
  uint8_t expression;
  uint8_t intensity;
  ef_mood_t mood;
  uint8_t speech_level;
  uint32_t speech_until;
  float manual_gaze_x, manual_gaze_y;
  uint32_t manual_gaze_until;
  bool wink_left, wink_right;
  uint32_t wink_until;
  uint32_t expression_expires_at;
  ef_params_t base, target, cur, vel;
  float squash, squash_vel, bob;
  float wander_x, wander_vel_x, wander_target_x;
  float wander_y, wander_vel_y, wander_target_y;
  float micro_x, micro_y;
  float squint_blip, squint_blip_vel, squint_blip_target;
  uint32_t squint_blip_until;
  float brow_blip, brow_blip_vel, brow_blip_target;
  uint32_t brow_blip_until;
  float breath_phase;
  bool blink_active;
  uint32_t blink_start, blink_duration;
  float blink_amount;
  bool blink_second;
  uint32_t blink_next;
  uint32_t last_update, next_wander_at, next_micro_at, next_squint_at, next_brow_at;
  uint8_t mouth_style;
  uint32_t style_changed_at;
  bool initialised;
  uint32_t rng;
} ef_engine_t;

typedef struct {
  const char* name;
  float lid_open, gaze_x, gaze_y, brow_raise, brow_angle, squint, upper_lid;
  float mouth_curve, mouth_open, mouth_width, squash, blink_amount;
  uint8_t mouth_style;
  bool blinking, winking_left, winking_right;
} ef_snapshot_t;

void ef_reset(ef_engine_t* e, uint32_t now_ms, uint32_t seed);
bool ef_set_expression(ef_engine_t* e, uint8_t index);
bool ef_set_expression_by_name(ef_engine_t* e, const char* name);
void ef_set_intensity(ef_engine_t* e, uint8_t value);
void ef_set_mood(ef_engine_t* e, ef_mood_t mood);
void ef_set_speech_level(ef_engine_t* e, uint8_t level);
void ef_set_gaze(ef_engine_t* e, int8_t x, int8_t y);
void ef_blink_now(ef_engine_t* e, bool double_blink);
void ef_wink(ef_engine_t* e, bool left_side);
void ef_update(ef_engine_t* e, uint32_t now_ms);
void ef_render(ef_engine_t* e, uint32_t now_ms, uint8_t* out /* EF_FRAME_BYTES */);
ef_snapshot_t ef_snapshot(const ef_engine_t* e);
int ef_find_expression(const char* name);
const char* ef_expression_name(uint8_t index);

#endif /* EGO_FACES_V2_H */
