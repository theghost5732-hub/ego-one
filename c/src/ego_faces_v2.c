/* ego_faces_v2.c - C11 port of the EGO One face engine v1.0.0. */
#include "ego_faces_v2.h"
#include "ego_faces_v2_presets.h"

#include <math.h>
#include <string.h>

#define SS 4
#define SSN 16
static const float SS_OFF[SS] = {0.125f, 0.375f, 0.625f, 0.875f};
static const uint8_t BAYER[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};

static uint16_t gCov[EF_W * EF_H];

static inline float clampf(float v, float lo, float hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}
static inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }
static inline float smooth01(float t) {
  t = clampf(t, 0.0f, 1.0f);
  return t * t * (3.0f - 2.0f * t);
}

static inline void cover_add(int x, int y, int n) {
  if (n <= 0) return;
  const int i = y * EF_W + x;
  const int v = (int)gCov[i] + n;
  gCov[i] = (uint16_t)(v > SSN ? SSN : v);
}
static inline void cover_sub(int x, int y, int n) {
  if (n <= 0) return;
  const int i = y * EF_W + x;
  const int v = (int)gCov[i] - n;
  gCov[i] = (uint16_t)(v < 0 ? 0 : v);
}

typedef enum { SHAPE_ELLIPSE, SHAPE_LENS, SHAPE_ROUND_RECT, SHAPE_POLYGON, SHAPE_CAPSULE, SHAPE_ARC } shape_t;

typedef struct {
  shape_t kind;
  float cx, cy, rx, ry;      /* ellipse / lens / arc */
  float upper, lower;        /* lens */
  float x, y, w, h, r;       /* round rect / capsule */
  float x1, y1;              /* capsule end */
  float a0, a1, thickness;   /* arc */
  const float* pts;          /* polygon */
  int count;
} shape_t_desc;

static bool inside(const shape_t_desc* s, float px, float py) {
  switch (s->kind) {
    case SHAPE_ELLIPSE: {
      const float dx = px - s->cx, dy = py - s->cy;
      return (dx * dx) / (s->rx * s->rx) + (dy * dy) / (s->ry * s->ry) <= 1.0f;
    }
    case SHAPE_LENS: {
      const float dx = px - s->cx, dy = py - s->cy;
      const float ry = (dy < 0.0f) ? s->upper : s->lower;
      return (dx * dx) / (s->rx * s->rx) + (dy * dy) / (ry * ry) <= 1.0f;
    }
    case SHAPE_ROUND_RECT: {
      if (px < s->x || px > s->x + s->w || py < s->y || py > s->y + s->h) return false;
      const float cx0 = s->x + s->r, cx1 = s->x + s->w - s->r;
      const float cy0 = s->y + s->r, cy1 = s->y + s->h - s->r;
      const float qx = px < cx0 ? (cx0 - px) : (px > cx1 ? (px - cx1) : 0.0f);
      const float qy = py < cy0 ? (cy0 - py) : (py > cy1 ? (py - cy1) : 0.0f);
      return qx * qx + qy * qy <= s->r * s->r;
    }
    case SHAPE_POLYGON: {
      bool in = false;
      for (int i = 0, j = s->count - 1; i < s->count; j = i++) {
        const float xi = s->pts[2 * i], yi = s->pts[2 * i + 1];
        const float xj = s->pts[2 * j], yj = s->pts[2 * j + 1];
        if (((yi > py) != (yj > py)) && (px < (xj - xi) * (py - yi) / (yj - yi) + xi)) in = !in;
      }
      return in;
    }
    case SHAPE_CAPSULE: {
      const float dx = s->x1 - s->x, dy = s->y1 - s->y;
      const float len2 = dx * dx + dy * dy;
      float t = 0.0f;
      if (len2 > 0.0001f) {
        t = ((px - s->x) * dx + (py - s->y) * dy) / len2;
        t = clampf(t, 0.0f, 1.0f);
      }
      const float qx = px - (s->x + dx * t);
      const float qy = py - (s->y + dy * t);
      return qx * qx + qy * qy <= s->r * s->r;
    }
    case SHAPE_ARC: {
      const float ux = (px - s->cx) / s->rx;
      const float uy = (py - s->cy) / s->ry;
      const float e = sqrtf(ux * ux + uy * uy);
      if (e < 1.0f - s->thickness || e > 1.0f + s->thickness) return false;
      float a = atan2f(uy, ux);
      if (a < 0.0f) a += 6.28318530718f;
      return a >= s->a0 && a <= s->a1;
    }
  }
  return false;
}

static void raster(const shape_t_desc* s, float x0, float y0, float x1, float y1, bool erase) {
  int ix0 = (int)floorf(x0), iy0 = (int)floorf(y0);
  int ix1 = (int)ceilf(x1), iy1 = (int)ceilf(y1);
  if (ix0 < 0) ix0 = 0;
  if (iy0 < 0) iy0 = 0;
  if (ix1 > EF_W - 1) ix1 = EF_W - 1;
  if (iy1 > EF_H - 1) iy1 = EF_H - 1;
  for (int y = iy0; y <= iy1; ++y) {
    for (int x = ix0; x <= ix1; ++x) {
      int hits = 0;
      for (int sy = 0; sy < SS; ++sy) {
        const float py = (float)y + SS_OFF[sy];
        for (int sx = 0; sx < SS; ++sx) {
          const float px = (float)x + SS_OFF[sx];
          if (inside(s, px, py)) ++hits;
        }
      }
      if (erase) cover_sub(x, y, hits); else cover_add(x, y, hits);
    }
  }
}

static void fill_ellipse(float cx, float cy, float rx, float ry, bool erase) {
  if (rx <= 0.0f || ry <= 0.0f) return;
  shape_t_desc s = {0};
  s.kind = SHAPE_ELLIPSE; s.cx = cx; s.cy = cy; s.rx = rx; s.ry = ry;
  raster(&s, cx - rx, cy - ry, cx + rx, cy + ry, erase);
}

static void fill_lens(float cx, float cy, float rx, float upper, float lower, bool erase) {
  if (rx <= 0.0f) return;
  shape_t_desc s = {0};
  s.kind = SHAPE_LENS; s.cx = cx; s.cy = cy; s.rx = rx;
  s.upper = upper > 0.01f ? upper : 0.01f;
  s.lower = lower > 0.01f ? lower : 0.01f;
  raster(&s, cx - rx, cy - s.upper, cx + rx, cy + s.lower, erase);
}

static void fill_circle(float cx, float cy, float r, bool erase) {
  fill_ellipse(cx, cy, r, r, erase);
}

static void fill_round_rect(float x, float y, float w, float h, float r, bool erase) {
  if (w <= 0.0f || h <= 0.0f) return;
  shape_t_desc s = {0};
  s.kind = SHAPE_ROUND_RECT; s.x = x; s.y = y; s.w = w; s.h = h;
  s.r = clampf(r, 0.0f, 0.5f * (w < h ? w : h));
  raster(&s, x, y, x + w, y + h, erase);
}

static void fill_polygon(const float* pts, int count, bool erase) {
  if (count < 3) return;
  float min_x = pts[0], max_x = pts[0], min_y = pts[1], max_y = pts[1];
  for (int i = 1; i < count; ++i) {
    const float px = pts[2 * i], py = pts[2 * i + 1];
    if (px < min_x) min_x = px;
    if (px > max_x) max_x = px;
    if (py < min_y) min_y = py;
    if (py > max_y) max_y = py;
  }
  shape_t_desc s = {0};
  s.kind = SHAPE_POLYGON; s.pts = pts; s.count = count;
  raster(&s, min_x, min_y, max_x, max_y, erase);
}

static void stroke_capsule(float x0, float y0, float x1, float y1, float r, bool erase) {
  if (r <= 0.0f) return;
  shape_t_desc s = {0};
  s.kind = SHAPE_CAPSULE; s.x = x0; s.y = y0; s.x1 = x1; s.y1 = y1; s.r = r;
  raster(&s, (x0 < x1 ? x0 : x1) - r, (y0 < y1 ? y0 : y1) - r,
         (x0 > x1 ? x0 : x1) + r, (y0 > y1 ? y0 : y1) + r, erase);
}

static void stroke_arc(float cx, float cy, float rx, float ry, float a0, float a1,
                       float thickness, bool erase) {
  if (rx <= 0.0f || ry <= 0.0f || thickness <= 0.0f) return;
  const float rmin = (rx < ry ? rx : ry);
  shape_t_desc s = {0};
  s.kind = SHAPE_ARC; s.cx = cx; s.cy = cy; s.rx = rx; s.ry = ry;
  s.thickness = thickness / rmin;
  s.a0 = (a0 < a1 ? a0 : a1);
  s.a1 = (a0 < a1 ? a1 : a0);
  const float ex = (rx > ry ? rx : ry) + thickness;
  raster(&s, cx - ex, cy - ex, cx + ex, cy + ex, erase);
}

static void fill_heart(float cx, float cy, float r, bool erase) {
  fill_circle(cx - r * 0.52f, cy - r * 0.34f, r * 0.60f, erase);
  fill_circle(cx + r * 0.52f, cy - r * 0.34f, r * 0.60f, erase);
  const float pts[6] = {cx - r * 1.02f, cy - r * 0.18f, cx + r * 1.02f, cy - r * 0.18f,
                        cx, cy + r * 1.05f};
  fill_polygon(pts, 3, erase);
}

static void compose_frame(uint8_t* out) {
  memset(out, 0, EF_FRAME_BYTES);
  for (int y = 0; y < EF_H; ++y) {
    const int page = (y >> 3) * EF_W;
    const uint8_t bit = (uint8_t)(1u << (y & 7));
    const int row = y * EF_W;
    const uint8_t* bayer = BAYER + (y & 3) * 4;
    for (int x = 0; x < EF_W; ++x) {
      const uint16_t c = gCov[row + x];
      bool on;
      if (c >= 15) on = true;
      else if (c <= 1) on = false;
      else on = (int)c > (int)bayer[x & 3];
      if (on) out[page + x] |= bit;
    }
  }
}

/* ------------------------------- engine ---------------------------------- */
int ef_find_expression(const char* name) {
  if (!name) return -1;
  for (int i = 0; i < EGO_PRESET2_COUNT; ++i) {
    if (strcmp(kPresets2[i].name, name) == 0) return i;
  }
  return -1;
}

const char* ef_expression_name(uint8_t index) {
  if (index >= EGO_PRESET2_COUNT) return "unknown";
  return kPresets2[index].name;
}

static uint32_t rnd_next(ef_engine_t* e) {
  uint32_t x = e->rng;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  e->rng = x;
  return x;
}
static float rnd_unit(ef_engine_t* e) { return (float)(rnd_next(e) >> 8) * (1.0f / 16777216.0f); }
static float rnd_range(ef_engine_t* e, float a, float b) { return a + (b - a) * rnd_unit(e); }
static bool rnd_chance(ef_engine_t* e, float p) { return rnd_unit(e) < p; }

static void apply_preset(ef_engine_t* e) {
  const ego_preset2_t* p = &kPresets2[e->expression];
  const ego_preset2_t* n = &kPresets2[0];
  const float a = clampf((float)e->intensity / 100.0f, 0.0f, 1.0f);
  const float ai = smooth01(a);
#define MIX(pv, nv) ((float)(nv) + ((float)(pv) - (float)(nv)) * ai)
  e->base.lid_open = clampf(MIX(p->lid_open, n->lid_open) / 100.0f, 0.0f, 1.0f);
  e->base.eye_width = clampf(MIX(p->eye_width, n->eye_width), 14.0f, 32.0f);
  e->base.gaze_x = clampf(MIX(p->gaze_x, n->gaze_x) / 10.0f, -1.0f, 1.0f);
  e->base.gaze_y = clampf(MIX(p->gaze_y, n->gaze_y) / 10.0f, -1.0f, 1.0f);
  e->base.brow_raise = clampf(MIX(p->brow_raise, n->brow_raise) / 10.0f * 3.0f, -3.6f, 3.6f);
  e->base.brow_angle = clampf(MIX(p->brow_angle, n->brow_angle) / 10.0f, -1.0f, 1.0f);
  e->base.squint = clampf(MIX(p->squint, n->squint) / 10.0f, 0.0f, 1.0f);
  e->base.upper_lid = clampf(MIX(p->upper_lid, n->upper_lid) / 10.0f, 0.0f, 1.0f);
  e->base.pupil = clampf(1.0f + MIX(p->pupil, n->pupil) / 10.0f * 0.45f, 0.6f, 1.5f);
  e->base.mouth_curve = clampf(MIX(p->mouth_curve, n->mouth_curve) / 10.0f, -1.0f, 1.0f);
  e->base.mouth_open = clampf(MIX(p->mouth_open, n->mouth_open) / 10.0f, 0.0f, 1.0f);
  e->base.mouth_width = clampf(MIX(p->mouth_width, n->mouth_width), 9.0f, 26.0f);
  e->base.asym = clampf(MIX(p->asym, n->asym) / 10.0f, 0.0f, 1.0f);
#undef MIX
  if (ai > 0.15f) {
    if (p->flags & PF_WINK_LEFT) e->wink_left = true;
    if (p->flags & PF_WINK_RIGHT) e->wink_right = true;
  }
}

void ef_reset(ef_engine_t* e, uint32_t now_ms, uint32_t seed) {
  memset(e, 0, sizeof(*e));
  e->rng = seed ? seed : 0x9E3779B9u;
  e->intensity = 100;
  e->mood = EF_IDLE;
  e->squash = 1.0f;
  e->style_changed_at = now_ms;
  e->mouth_style = M_NEUTRAL;
  apply_preset(e);
  e->cur = e->base;
  e->target = e->base;
  memset(&e->vel, 0, sizeof(e->vel));
  e->last_update = now_ms;
  e->next_wander_at = now_ms + 900u;
  e->next_micro_at = now_ms + 500u;
  e->next_squint_at = now_ms + (uint32_t)rnd_range(e, 6000.0f, 12000.0f);
  e->next_brow_at = now_ms + (uint32_t)rnd_range(e, 9000.0f, 18000.0f);
  e->blink_next = now_ms + (uint32_t)rnd_range(e, 700.0f, 1800.0f);
  e->initialised = true;
}

bool ef_set_expression(ef_engine_t* e, uint8_t index) {
  if (index >= EGO_PRESET2_COUNT) return false;
  const bool changed = (index != e->expression);
  e->expression = index;
  e->expression_expires_at = 0;
  e->wink_left = e->wink_right = false;
  apply_preset(e);
  const uint8_t flags = kPresets2[index].flags;
  if (flags & PF_WINK_LEFT) e->wink_left = true;
  if (flags & PF_WINK_RIGHT) e->wink_right = true;
  if (e->wink_left || e->wink_right) {
    e->wink_until = e->last_update + 900u;
    e->expression_expires_at = e->wink_until;
  }
  if (changed) {
    e->squash_vel -= 0.9f;
    e->next_wander_at = e->last_update + (uint32_t)rnd_range(e, 900.0f, 2200.0f);
  }
  return true;
}

bool ef_set_expression_by_name(ef_engine_t* e, const char* name) {
  const int index = ef_find_expression(name);
  if (index < 0) return false;
  return ef_set_expression(e, (uint8_t)index);
}

void ef_set_intensity(ef_engine_t* e, uint8_t value) {
  e->intensity = (uint8_t)clampf((float)value, 0.0f, 100.0f);
  apply_preset(e);
}

static uint32_t blink_base_interval(ef_mood_t mood) {
  switch (mood) {
    case EF_LISTENING: return 2900;
    case EF_THINKING: return 4300;
    case EF_SPEAKING: return 3200;
    case EF_FOCUS: return 5200;
    case EF_MUSIC: return 3100;
    case EF_OFFLINE: return 4200;
    case EF_ERROR: return 3000;
    case EF_BOOT: return 2600;
    default: return 3500;
  }
}

static const char* mood_expression_name(ef_mood_t mood) {
  switch (mood) {
    case EF_BOOT: return "curious";
    case EF_LISTENING: return "listening";
    case EF_THINKING: return "thinking";
    case EF_SPEAKING: return "speaking";
    case EF_FOCUS: return "focused";
    case EF_MUSIC: return "happy";
    case EF_OFFLINE: return "concerned";
    case EF_ERROR: return "worried";
    default: return "calm";
  }
}

static void schedule_next_blink(ef_engine_t* e, uint32_t now) {
  const uint32_t base = blink_base_interval(e->mood);
  const float sleepy = (e->target.lid_open < 0.42f) ? 1.8f : 1.0f;
  uint32_t interval = (uint32_t)((float)base * rnd_range(e, 0.55f, 1.65f) * sleepy);
  if (interval < 900u) interval = 900u;
  e->blink_next = now + interval;
}

static void start_blink(ef_engine_t* e, uint32_t now, uint32_t duration) {
  e->blink_active = true;
  e->blink_start = now;
  e->blink_duration = duration;
  e->squash_vel -= 0.45f;
}

static float blink_curve(float p) {
  if (p < 0.36f) return smooth01(p / 0.36f);
  if (p < 0.56f) return 1.0f;
  return 1.0f - smooth01((p - 0.56f) / 0.44f);
}

void ef_set_mood(ef_engine_t* e, ef_mood_t mood) {
  e->mood = mood;
  schedule_next_blink(e, e->last_update);
}

void ef_set_speech_level(ef_engine_t* e, uint8_t level) {
  e->speech_level = (uint8_t)clampf((float)level, 0.0f, 100.0f);
  e->speech_until = e->last_update + 150u;
}

void ef_set_gaze(ef_engine_t* e, int8_t x, int8_t y) {
  e->manual_gaze_x = clampf((float)x / 8.0f, -1.0f, 1.0f);
  e->manual_gaze_y = clampf((float)y / 6.0f, -1.0f, 1.0f);
  e->manual_gaze_until = e->last_update + 2400u;
}

void ef_blink_now(ef_engine_t* e, bool double_blink) {
  start_blink(e, e->last_update, 200);
  e->blink_second = double_blink;
  e->blink_next = e->last_update + 4000u;
}

void ef_wink(ef_engine_t* e, bool left_side) {
  if (left_side) e->wink_left = true; else e->wink_right = true;
  e->wink_until = e->last_update + 900u;
}

static inline void spring_to(float* v, float* vel, float target, float stiffness, float damping, float dt) {
  const float acc = (target - *v) * stiffness - *vel * damping;
  *vel += acc * dt;
  *v += *vel * dt;
}

static void spring_params(ef_engine_t* e, const ef_params_t* t, float dt, float k, float d) {
  spring_to(&e->cur.lid_open, &e->vel.lid_open, t->lid_open, k, d, dt);
  spring_to(&e->cur.eye_width, &e->vel.eye_width, t->eye_width, k, d, dt);
  spring_to(&e->cur.gaze_x, &e->vel.gaze_x, t->gaze_x, k * 1.35f, d * 1.15f, dt);
  spring_to(&e->cur.gaze_y, &e->vel.gaze_y, t->gaze_y, k * 1.35f, d * 1.15f, dt);
  spring_to(&e->cur.brow_raise, &e->vel.brow_raise, t->brow_raise, k, d, dt);
  spring_to(&e->cur.brow_angle, &e->vel.brow_angle, t->brow_angle, k, d, dt);
  spring_to(&e->cur.squint, &e->vel.squint, t->squint, k, d, dt);
  spring_to(&e->cur.upper_lid, &e->vel.upper_lid, t->upper_lid, k, d, dt);
  spring_to(&e->cur.pupil, &e->vel.pupil, t->pupil, k, d, dt);
  spring_to(&e->cur.mouth_curve, &e->vel.mouth_curve, t->mouth_curve, k, d, dt);
  spring_to(&e->cur.mouth_open, &e->vel.mouth_open, t->mouth_open, k, d, dt);
  spring_to(&e->cur.mouth_width, &e->vel.mouth_width, t->mouth_width, k, d, dt);
  spring_to(&e->cur.asym, &e->vel.asym, t->asym, k, d, dt);
}

void ef_update(ef_engine_t* e, uint32_t now_ms) {
  if (!e->initialised) ef_reset(e, now_ms, 0x9E3779B9u);
  float dt = (float)(now_ms - e->last_update) * 0.001f;
  if (dt > 0.09f) dt = 0.09f;
  if (dt < 0.001f) dt = 0.001f;
  e->last_update = now_ms;

  if (e->speech_level != 0 && (int32_t)(now_ms - e->speech_until) >= 0) e->speech_level = 0;
  if (e->expression_expires_at != 0 && (int32_t)(now_ms - e->expression_expires_at) >= 0) {
    e->expression_expires_at = 0;
    e->wink_left = e->wink_right = false;
    ef_set_expression_by_name(e, mood_expression_name(e->mood));
  }
  if ((e->wink_left || e->wink_right) && (int32_t)(now_ms - e->wink_until) >= 0) {
    e->wink_left = e->wink_right = false;
  }

  if (!e->blink_active && (int32_t)(now_ms - e->blink_next) >= 0) {
    uint32_t duration = 220u;
    if (e->target.lid_open < 0.42f && rnd_chance(e, 0.35f)) duration = 420u;
    else if (rnd_chance(e, 0.06f)) duration = 360u;
    start_blink(e, now_ms, duration);
    e->blink_second = rnd_chance(e, 0.08f);
  }
  if (e->blink_active) {
    const uint32_t elapsed = now_ms - e->blink_start;
    if (elapsed >= e->blink_duration) {
      e->blink_active = false;
      e->blink_amount = 0.0f;
      if (e->blink_second) {
        e->blink_second = false;
        e->blink_next = now_ms + (uint32_t)rnd_range(e, 130.0f, 240.0f);
      } else {
        schedule_next_blink(e, now_ms);
      }
    } else {
      e->blink_amount = blink_curve((float)elapsed / (float)e->blink_duration);
    }
  }

  if ((int32_t)(now_ms - e->next_wander_at) >= 0) {
    const bool lively = (e->mood == EF_IDLE || e->mood == EF_MUSIC || e->mood == EF_LISTENING);
    if (lively) {
      if (rnd_chance(e, 0.16f)) {
        e->wander_target_x = rnd_range(e, -0.62f, 0.62f);
        e->wander_target_y = rnd_range(e, -0.32f, 0.36f);
      } else {
        e->wander_target_x = rnd_range(e, -0.26f, 0.26f);
        e->wander_target_y = rnd_range(e, -0.18f, 0.20f);
      }
    } else {
      e->wander_target_x = 0.0f;
      e->wander_target_y = 0.0f;
    }
    e->next_wander_at = now_ms + (uint32_t)rnd_range(e, 1600.0f, 3900.0f);
  }
  if ((int32_t)(now_ms - e->next_micro_at) >= 0) {
    e->micro_x = rnd_range(e, -0.045f, 0.045f);
    e->micro_y = rnd_range(e, -0.03f, 0.03f);
    e->next_micro_at = now_ms + (uint32_t)rnd_range(e, 650.0f, 1750.0f);
  }
  if ((int32_t)(now_ms - e->next_squint_at) >= 0) {
    e->squint_blip_target = rnd_range(e, 0.12f, 0.3f);
    e->squint_blip_until = now_ms + 240u;
    e->next_squint_at = now_ms + (uint32_t)rnd_range(e, 7000.0f, 16000.0f);
  }
  if (e->squint_blip_until != 0 && (int32_t)(now_ms - e->squint_blip_until) >= 0) {
    e->squint_blip_target = 0.0f;
    e->squint_blip_until = 0;
  }
  if ((int32_t)(now_ms - e->next_brow_at) >= 0) {
    e->brow_blip_target = rnd_range(e, 0.5f, 1.6f);
    e->brow_blip_until = now_ms + 300u;
    e->next_brow_at = now_ms + (uint32_t)rnd_range(e, 9000.0f, 20000.0f);
  }
  if (e->brow_blip_until != 0 && (int32_t)(now_ms - e->brow_blip_until) >= 0) {
    e->brow_blip_target = 0.0f;
    e->brow_blip_until = 0;
  }

  e->breath_phase += dt;
  const float breath = sinf(e->breath_phase * 6.28318530718f / 4.6f);
  e->bob = 0.55f * breath;

  ef_params_t t = e->base;
  const bool manual = (e->manual_gaze_until != 0) && ((int32_t)(e->manual_gaze_until - now_ms) > 0);
  if (manual) {
    t.gaze_x = e->manual_gaze_x;
    t.gaze_y = e->manual_gaze_y;
    e->wander_target_x = 0.0f;
    e->wander_target_y = 0.0f;
  } else {
    t.gaze_x = clampf(e->base.gaze_x + e->wander_x + e->micro_x, -1.0f, 1.0f);
    t.gaze_y = clampf(e->base.gaze_y + e->wander_y + e->micro_y, -1.0f, 1.0f);
  }
  t.squint = clampf(e->base.squint + e->squint_blip, 0.0f, 1.0f);
  t.brow_raise = clampf(e->base.brow_raise + e->brow_blip, -4.5f, 4.5f);
  if (e->mood == EF_SPEAKING && e->speech_level > 0) {
    const float s = (float)e->speech_level / 100.0f;
    t.mouth_open = clampf(e->base.mouth_open + s * 0.95f, 0.0f, 1.0f);
    t.mouth_curve = clampf(e->base.mouth_curve + s * 0.15f, -1.0f, 1.0f);
    t.eye_width = clampf(e->base.eye_width + s * 1.5f, 14.0f, 32.0f);
  }
  e->target = t;

  int steps = (int)ceilf(dt / 0.016f);
  if (steps < 1) steps = 1;
  if (steps > 6) steps = 6;
  const float h = dt / (float)steps;
  for (int i = 0; i < steps; ++i) {
    spring_params(e, &t, h, 330.0f, 34.0f);
    spring_to(&e->wander_x, &e->wander_vel_x, e->wander_target_x, 900.0f, 52.0f, h);
    spring_to(&e->wander_y, &e->wander_vel_y, e->wander_target_y, 900.0f, 52.0f, h);
    spring_to(&e->squint_blip, &e->squint_blip_vel, e->squint_blip_target, 300.0f, 32.0f, h);
    spring_to(&e->brow_blip, &e->brow_blip_vel, e->brow_blip_target, 260.0f, 30.0f, h);
    spring_to(&e->squash, &e->squash_vel, 1.0f, 250.0f, 24.0f, h);
  }

  e->cur.lid_open = clampf(e->cur.lid_open, 0.0f, 1.0f);
  e->cur.gaze_x = clampf(e->cur.gaze_x, -1.05f, 1.05f);
  e->cur.gaze_y = clampf(e->cur.gaze_y, -1.05f, 1.05f);
  e->cur.squint = clampf(e->cur.squint, 0.0f, 1.0f);
  e->cur.upper_lid = clampf(e->cur.upper_lid, 0.0f, 1.0f);
  e->cur.brow_angle = clampf(e->cur.brow_angle, -1.1f, 1.1f);
  e->cur.pupil = clampf(e->cur.pupil, 0.55f, 1.55f);
  e->cur.mouth_curve = clampf(e->cur.mouth_curve, -1.0f, 1.0f);
  e->cur.mouth_open = clampf(e->cur.mouth_open, 0.0f, 1.0f);
  e->cur.mouth_width = clampf(e->cur.mouth_width, 8.0f, 27.0f);
  e->cur.eye_width = clampf(e->cur.eye_width, 13.0f, 33.0f);
  e->cur.asym = clampf(e->cur.asym, 0.0f, 1.0f);
  e->cur.lid_open = clampf(e->cur.lid_open * (1.0f - e->blink_amount), 0.0f, 1.0f);

  uint8_t style = kPresets2[e->expression].mouth;
  if (e->mood == EF_SPEAKING && e->speech_level > 55) style = M_OPEN;
  if (style != e->mouth_style && (uint32_t)(now_ms - e->style_changed_at) >= 110u) {
    e->mouth_style = style;
    e->style_changed_at = now_ms;
  }
}

/* ------------------------------- drawing --------------------------------- */
#define PIVOT_X 64.0f
#define PIVOT_Y 34.0f
#define EYE_CY 26.0f
#define EYE_DX 21.0f
#define MOUTH_CY 52.0f
#define EYE_FULL_H 24.0f

typedef struct { float sx, sy, bob; } xf_t;
static inline float xf_x(const xf_t* xf, float v) { return PIVOT_X + (v - PIVOT_X) * xf->sx; }
static inline float xf_y(const xf_t* xf, float v) { return PIVOT_Y + (v - PIVOT_Y) * xf->sy + xf->bob; }
static inline float xf_w(const xf_t* xf, float v) { return v * xf->sx; }
static inline float xf_h(const xf_t* xf, float v) { return v * xf->sy; }

static void draw_one_eye(const xf_t* xf, bool left_side, float openness, float half_w,
                         float pupil_scale, float gx, float gy, float squint, float upper_lid,
                         float lid_slant, bool closed_happy, bool heart) {
  const float cxw = PIVOT_X + (left_side ? -EYE_DX : EYE_DX);
  const float cx = xf_x(xf, cxw);
  const float cy = xf_y(xf, EYE_CY);
  const float rx = xf_w(xf, half_w);
  const float full = xf_h(xf, EYE_FULL_H * 0.5f);
  const float upper = full * openness * (1.0f - 0.55f * upper_lid);
  const float lower = full * openness * (1.0f - 0.55f * squint);

  if (closed_happy) {
    stroke_capsule(cx - rx * 0.95f, cy + xf_h(xf, 2.6f), cx, cy - xf_h(xf, 3.4f), 1.8f, false);
    stroke_capsule(cx, cy - xf_h(xf, 3.4f), cx + rx * 0.95f, cy + xf_h(xf, 2.6f), 1.8f, false);
    return;
  }
  if (openness <= 0.09f) {
    stroke_arc(cx, cy - xf_h(xf, 1.0f), rx * 0.92f, xf_h(xf, 2.6f), 0.30f, 2.84f, 1.85f, false);
    return;
  }
  if (heart) {
    fill_heart(cx, cy, rx * 0.80f, false);
    return;
  }
  fill_lens(cx, cy, rx, upper, lower, false);

  if (fabsf(lid_slant) > 1.3f && upper > xf_h(xf, 3.2f)) {
    const float inner_x = cx + (left_side ? rx : -rx);
    const float outer_x = cx + (left_side ? -rx : rx);
    const float base_y = cy - upper * 0.58f;
    const float limit = upper * 0.55f;
    const float slant = clampf(lid_slant, -limit, limit);
    const float inner_y = base_y + slant;
    const float outer_y = base_y - slant * 0.35f;
    float pts[14];
    for (int i = 0; i < 5; ++i) {
      const float t = (float)i / 4.0f;
      pts[2 * i] = lerpf(outer_x - 2.0f, inner_x + 2.0f, t);
      pts[2 * i + 1] = lerpf(outer_y, inner_y, t) - sinf(t * 3.14159265f) * upper * 0.16f;
    }
    pts[10] = inner_x + 2.0f; pts[11] = inner_y - 26.0f;
    pts[12] = outer_x - 2.0f; pts[13] = outer_y - 26.0f;
    fill_polygon(pts, 7, true);
  }

  const float max_pupil = (upper < lower ? upper : lower);
  float pr = xf_h(xf, 4.0f) * pupil_scale;
  if (pr > max_pupil * 0.80f) pr = max_pupil * 0.80f;
  if (pr > 1.15f) {
    const float room_x = rx - pr - xf_w(xf, 1.6f);
    const float room_y = max_pupil - pr - xf_h(xf, 1.0f);
    const float px = cx + clampf(gx, -1.0f, 1.0f) * (room_x > 0.0f ? room_x : 0.0f);
    const float py = cy + clampf(gy, -1.0f, 1.0f) * (room_y > 0.0f ? room_y : 0.0f);
    fill_circle(px, py, pr, true);
    fill_circle(px - pr * 0.30f, py - pr * 0.34f, (pr * 0.26f > 0.62f ? pr * 0.26f : 0.62f), false);
  }
}

static void draw_brow(const xf_t* xf, bool left_side, float half_w, float eye_upper,
                      float brow_raise, float brow_angle) {
  const float cxw = PIVOT_X + (left_side ? -EYE_DX : EYE_DX);
  const float cx = xf_x(xf, cxw);
  const float eye_top = xf_y(xf, EYE_CY) - eye_upper;
  float base_y = eye_top - xf_h(xf, 5.2f) - xf_h(xf, brow_raise);
  const float min_y = eye_top - xf_h(xf, 2.6f);
  if (base_y > min_y) base_y = min_y;
  const float half_brow = xf_w(xf, half_w * 0.80f);
  const float tilt = brow_angle * xf_h(xf, 3.4f);
  const float inner_x = cx + (left_side ? half_brow : -half_brow);
  const float outer_x = cx + (left_side ? -half_brow : half_brow);
  const float inner_y = base_y - tilt;
  const float outer_y = base_y + tilt * 0.42f;
  const float mid_x = (outer_x + inner_x) * 0.5f;
  const float mid_y = (outer_y + inner_y) * 0.5f - xf_h(xf, 0.4f);
  stroke_capsule(outer_x, outer_y, mid_x, mid_y, xf_h(xf, 1.6f), false);
  stroke_capsule(mid_x, mid_y, inner_x, inner_y, xf_h(xf, 1.3f), false);
}

static void draw_mouth(const xf_t* xf, uint8_t style, float curve, float open, float width_px) {
  const float cx = xf_x(xf, PIVOT_X);
  const float cy = xf_y(xf, MOUTH_CY);
  const float half_w = xf_w(xf, width_px * 0.62f);
  const float c = fabsf(curve);
  switch (style) {
    case M_NEUTRAL:
      stroke_capsule(cx - half_w * 0.62f, cy, cx + half_w * 0.62f, cy, xf_h(xf, 1.35f), false);
      break;
    case M_FLAT:
      stroke_capsule(cx - half_w * 0.82f, cy, cx + half_w * 0.82f, cy, xf_h(xf, 1.20f), false);
      break;
    case M_SMILE: {
      const float ry = xf_h(xf, 1.6f + 4.6f * c);
      stroke_arc(cx, cy - xf_h(xf, 1.0f), half_w, ry, 0.30f, 2.84f, xf_h(xf, 1.55f), false);
      break;
    }
    case M_SMALL_SMILE: {
      const float ry = xf_h(xf, 1.0f + 2.2f * c);
      stroke_arc(cx, cy - xf_h(xf, 0.4f), half_w * 0.70f, ry, 0.45f, 2.69f, xf_h(xf, 1.40f), false);
      break;
    }
    case M_FROWN: {
      const float ry = xf_h(xf, 1.4f + 3.8f * c);
      stroke_arc(cx, cy + ry, half_w * 0.86f, ry, 3.50f, 5.93f, xf_h(xf, 1.50f), false);
      break;
    }
    case M_OPEN: {
      const float ry = xf_h(xf, 1.8f + 5.4f * open);
      fill_ellipse(cx, cy, half_w * 0.60f, ry, false);
      break;
    }
    case M_GRIN: {
      const float h = xf_h(xf, 3.4f + 3.6f * open);
      fill_round_rect(cx - half_w, cy - h * 0.5f, half_w * 2.0f, h, xf_h(xf, 2.2f), false);
      stroke_capsule(cx - half_w * 0.66f, cy - h * 0.16f, cx + half_w * 0.66f, cy - h * 0.16f,
                     xf_h(xf, 0.85f), true);
      break;
    }
    case M_O_SHAPE: {
      const float ry = xf_h(xf, 2.7f + 3.2f * open);
      const float rx = half_w * 0.34f;
      fill_ellipse(cx, cy, rx, ry, false);
      fill_ellipse(cx, cy, rx - xf_w(xf, 1.5f), ry - xf_h(xf, 1.5f), true);
      break;
    }
    case M_WAVE: {
      const float rx = half_w * 0.46f;
      stroke_arc(cx - rx * 0.95f, cy + xf_h(xf, 1.3f), rx, xf_h(xf, 1.7f), 3.45f, 5.98f,
                 xf_h(xf, 1.30f), false);
      stroke_arc(cx + rx * 0.95f, cy - xf_h(xf, 1.3f), rx, xf_h(xf, 1.7f), 0.35f, 2.79f,
                 xf_h(xf, 1.30f), false);
      break;
    }
    case M_SMIRK:
      stroke_arc(cx + half_w * 0.12f, cy - xf_h(xf, 1.0f), half_w * 0.78f,
                 xf_h(xf, 1.4f + 3.4f * c), 0.22f, 2.05f, xf_h(xf, 1.55f), false);
      break;
    default:
      break;
  }
}

void ef_render(ef_engine_t* e, uint32_t now_ms, uint8_t* out) {
  if (!out) return;
  if (!e->initialised) ef_update(e, now_ms);
  memset(gCov, 0, sizeof(gCov));

  const float breath = e->bob / 0.55f;
  const float squash = clampf(e->squash, 0.86f, 1.14f) * (1.0f + 0.010f * breath);
  xf_t xf;
  xf.sy = squash;
  xf.sx = 1.0f / sqrtf(squash);
  xf.bob = e->bob;

  const ego_preset2_t* p = &kPresets2[e->expression];
  const bool strong = (e->intensity > 15);
  const bool heart = strong && (p->flags & PF_HEART);
  const bool closed_happy = strong && (p->flags & PF_CLOSED_HAPPY);

  float open_l = e->cur.lid_open;
  float open_r = e->cur.lid_open;
  if (e->cur.asym > 0.01f) {
    open_l *= (1.0f - 0.22f * e->cur.asym);
    open_r *= (1.0f + 0.10f * e->cur.asym);
  }
  if (e->wink_left) open_l = 0.0f;
  if (e->wink_right) open_r = 0.0f;

  const float half_w = e->cur.eye_width * 0.5f;
  const float full_half = EYE_FULL_H * 0.5f;
  const float upper_l = full_half * open_l * (1.0f - 0.55f * e->cur.upper_lid);
  const float upper_r = full_half * open_r * (1.0f - 0.55f * e->cur.upper_lid);
  const float slant = -e->cur.brow_angle * xf_h(&xf, 3.2f);

  draw_one_eye(&xf, true, open_l, half_w, e->cur.pupil, e->cur.gaze_x, e->cur.gaze_y,
               e->cur.squint, e->cur.upper_lid, slant, closed_happy, heart);
  draw_one_eye(&xf, false, open_r, half_w, e->cur.pupil, e->cur.gaze_x, e->cur.gaze_y,
               e->cur.squint, e->cur.upper_lid, slant, closed_happy, heart);
  draw_brow(&xf, true, half_w, xf_h(&xf, upper_l), e->cur.brow_raise, e->cur.brow_angle);
  draw_brow(&xf, false, half_w, xf_h(&xf, upper_r), e->cur.brow_raise, e->cur.brow_angle);
  draw_mouth(&xf, e->mouth_style, e->cur.mouth_curve, e->cur.mouth_open, e->cur.mouth_width);

  compose_frame(out);
}

ef_snapshot_t ef_snapshot(const ef_engine_t* e) {
  ef_snapshot_t s;
  memset(&s, 0, sizeof(s));
  s.name = ef_expression_name(e->expression);
  s.lid_open = e->cur.lid_open;
  s.gaze_x = e->cur.gaze_x;
  s.gaze_y = e->cur.gaze_y;
  s.brow_raise = e->cur.brow_raise;
  s.brow_angle = e->cur.brow_angle;
  s.squint = e->cur.squint;
  s.upper_lid = e->cur.upper_lid;
  s.mouth_curve = e->cur.mouth_curve;
  s.mouth_open = e->cur.mouth_open;
  s.mouth_width = e->cur.mouth_width;
  s.squash = e->squash;
  s.blink_amount = e->blink_amount;
  s.mouth_style = e->mouth_style;
  s.blinking = e->blink_active;
  s.winking_left = e->wink_left;
  s.winking_right = e->wink_right;
  return s;
}
