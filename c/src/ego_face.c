/* ego_face.c - portable C11 face core (see include/ego_face.h). */
#include "ego_face.h"
#include "font_data.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------- framebuffer ---------------------------- */
void ego_fb_clear(ego_fb_t *fb) { memset(fb->pages, 0, sizeof(fb->pages)); }

void ego_fb_set(ego_fb_t *fb, int x, int y, bool on) {
    if (x < 0 || y < 0 || x >= EGO_WIDTH || y >= EGO_HEIGHT) return;
    const int idx = (y / 8) * EGO_WIDTH + x;
    const uint8_t bit = (uint8_t)(1u << (y % 8));
    if (on) fb->pages[idx] |= bit;
    else fb->pages[idx] &= (uint8_t)~bit;
}

bool ego_fb_get(const ego_fb_t *fb, int x, int y) {
    if (x < 0 || y < 0 || x >= EGO_WIDTH || y >= EGO_HEIGHT) return false;
    return (fb->pages[(y / 8) * EGO_WIDTH + x] & (uint8_t)(1u << (y % 8))) != 0;
}

int ego_fb_lit(const ego_fb_t *fb) {
    int total = 0;
    for (int i = 0; i < EGO_FB_BYTES; ++i) {
        uint8_t b = fb->pages[i];
        while (b) { total += b & 1u; b >>= 1; }
    }
    return total;
}

size_t ego_fb_ascii(const ego_fb_t *fb, char *out, size_t cap) {
    size_t n = 0;
    for (int y = 0; y < EGO_HEIGHT; y += 2) {
        for (int x = 0; x < EGO_WIDTH; x += 2) {
            const bool top = ego_fb_get(fb, x, y) || ego_fb_get(fb, x + 1, y);
            const bool bottom = ego_fb_get(fb, x, y + 1) || ego_fb_get(fb, x + 1, y + 1);
            /* ASCII-only output keeps the preview readable everywhere. */
            char c = ' ';
            if (top && bottom) c = '#';
            else if (top) c = '\'';
            else if (bottom) c = '.';
            if (n + 2 < cap) out[n++] = c;
        }
        if (n + 2 < cap) out[n++] = '\n';
    }
    if (cap) out[n < cap ? n : cap - 1] = '\0';
    return n;
}

uint8_t *ego_fb_gray(const ego_fb_t *fb, int scale, int *out_w, int *out_h) {
    if (scale < 1) return NULL;
    const int w = EGO_WIDTH * scale, h = EGO_HEIGHT * scale;
    uint8_t *data = calloc((size_t)w * (size_t)h, 1);
    if (!data) return NULL;
    for (int y = 0; y < EGO_HEIGHT; ++y) {
        for (int x = 0; x < EGO_WIDTH; ++x) {
            if (!ego_fb_get(fb, x, y)) continue;
            for (int sy = 0; sy < scale; ++sy) {
                for (int sx = 0; sx < scale; ++sx) {
                    data[(size_t)(y * scale + sy) * (size_t)w + (size_t)(x * scale + sx)] = 255;
                }
            }
        }
    }
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
    return data;
}

/* ---------------------------- primitives ---------------------------- */
void ego_hline(ego_fb_t *fb, int x, int y, int len, bool on) {
    for (int i = 0; i < len; ++i) ego_fb_set(fb, x + i, y, on);
}

void ego_vline(ego_fb_t *fb, int x, int y, int len, bool on) {
    for (int i = 0; i < len; ++i) ego_fb_set(fb, x, y + i, on);
}

void ego_line(ego_fb_t *fb, int x0, int y0, int x1, int y1, bool on) {
    int dx = abs(x1 - x0), dy = -abs(y1 - y0);
    int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        ego_fb_set(fb, x0, y0, on);
        if (x0 == x1 && y0 == y1) break;
        const int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

int ego_isqrt(int n) {
    if (n <= 0) return 0;
    int x = n, y = (x + 1) / 2;
    while (y < x) { x = y; y = (x + n / x) / 2; }
    return x;
}

void ego_disc(ego_fb_t *fb, int cx, int cy, int r, bool on) {
    if (r < 0) return;
    for (int dy = -r; dy <= r; ++dy) {
        const int span = ego_isqrt(r * r - dy * dy);
        ego_hline(fb, cx - span, cy + dy, 2 * span + 1, on);
    }
}

void ego_circle(ego_fb_t *fb, int cx, int cy, int r, bool on) {
    if (r < 0) return;
    int x = r, y = 0, err = 1 - r;
    while (x >= y) {
        const int pts[8][2] = {{x, y}, {y, x}, {-y, x}, {-x, y},
                               {-x, -y}, {-y, -x}, {y, -x}, {x, -y}};
        for (int i = 0; i < 8; ++i) ego_fb_set(fb, cx + pts[i][0], cy + pts[i][1], on);
        y += 1;
        if (err < 0) err += 2 * y + 1;
        else { x -= 1; err += 2 * (y - x) + 1; }
    }
}

void ego_rect(ego_fb_t *fb, int x, int y, int w, int h, bool on) {
    for (int row = 0; row < h; ++row) ego_hline(fb, x, y + row, w, on);
}

void ego_rbox(ego_fb_t *fb, int x, int y, int w, int h, int radius, bool on) {
    if (w <= 0 || h <= 0) return;
    int max_r = (w < h ? w : h) / 2;
    int r = radius < 0 ? 0 : (radius > max_r ? max_r : radius);
    for (int row = 0; row < h; ++row) {
        int dy = 0;
        if (row < r) dy = r - row;
        else if (row >= h - r) dy = row - (h - r) + 1;
        int inset = dy == 0 ? 0 : r - ego_isqrt(r * r - dy * dy > 0 ? r * r - dy * dy : 0);
        ego_hline(fb, x + inset, y + row, w - 2 * inset, on);
    }
}

void ego_half_ellipse(ego_fb_t *fb, int cx, int cy, int rx, int ry, bool upper, bool on) {
    if (rx <= 0 || ry <= 0) return;
    const int steps = 4 * (rx + ry) > 16 ? 4 * (rx + ry) : 16;
    int last_x = 0, last_y = 0;
    for (int i = 0; i <= steps; ++i) {
        const double t = 3.14159265358979 * (double)i / (double)steps;
        const int x = cx + (int)lround((double)rx * cos(t));
        const int dy = (int)lround((double)ry * sin(t));
        const int y = upper ? cy - dy : cy + dy;
        if (i > 0) ego_line(fb, last_x, last_y, x, y, on);
        last_x = x;
        last_y = y;
    }
}

/* ------------------------------ presets ------------------------------ */
static const ego_preset_t PRESETS[EGO_EXPRESSION_COUNT] = {
    {"neutral", 22, 24, 0, 0, 0, 0, EGO_MOUTH_NEUTRAL, 0},
    {"happy", 20, 27, 0, -1, 3, 0, EGO_MOUTH_SMILE, 5},
    {"very_happy", 16, 29, 0, -1, 4, 0, EGO_MOUTH_GRIN, 5},
    {"excited", 28, 27, 0, -2, 3, 0, EGO_MOUTH_OPEN, 4},
    {"delighted", 24, 26, 2, -1, 3, 2, EGO_MOUTH_GRIN, 4},
    {"curious", 25, 22, 4, -1, 2, 5, EGO_MOUTH_SMALL_SMILE, 2},
    {"very_curious", 29, 24, 5, -3, 3, 7, EGO_MOUTH_O_SHAPE, 3},
    {"thinking", 16, 22, 3, -4, -2, 0, EGO_MOUTH_FLAT, 0},
    {"deep_thinking", 12, 20, -3, -4, -3, 0, EGO_MOUTH_FLAT, -2},
    {"listening", 27, 26, 0, 0, 2, 0, EGO_MOUTH_NEUTRAL, 0},
    {"attentive", 26, 25, 2, -1, 3, 0, EGO_MOUTH_SMALL_SMILE, 2},
    {"speaking", 22, 24, 0, 0, 0, 0, EGO_MOUTH_OPEN, 3},
    {"whispering", 17, 21, 2, 1, -1, 0, EGO_MOUTH_O_SHAPE, 1},
    {"confused", 20, 23, -4, 0, 3, 7, EGO_MOUTH_WAVE, -3},
    {"very_confused", 14, 22, 4, 1, -4, 7, EGO_MOUTH_O_SHAPE, 2},
    {"surprised", 30, 26, 0, -1, 4, 0, EGO_MOUTH_O_SHAPE, 5},
    {"shocked", 30, 29, 0, 0, 4, 0, EGO_MOUTH_OPEN, 5},
    {"sad", 15, 24, 0, 3, -4, 0, EGO_MOUTH_FROWN, -4},
    {"very_sad", 9, 23, -1, 4, -4, 1, EGO_MOUTH_FROWN, -5},
    {"worried", 17, 22, 0, 2, 3, 3, EGO_MOUTH_FROWN, -3},
    {"concerned", 19, 23, -2, 1, 2, 2, EGO_MOUTH_WAVE, -2},
    {"sleepy", 8, 25, 0, 3, -1, 0, EGO_MOUTH_NEUTRAL, 0},
    {"very_sleepy", 5, 24, 0, 4, -2, 0, EGO_MOUTH_FLAT, -1},
    {"waking_up", 13, 24, 0, 2, 2, 0, EGO_MOUTH_O_SHAPE, 2},
    {"focused", 13, 28, 0, 0, -4, 0, EGO_MOUTH_FLAT, 0},
    {"determined", 15, 28, 0, -1, -4, 0, EGO_MOUTH_FLAT, 2},
    {"playful", 21, 25, 4, -1, 3, 7, EGO_MOUTH_SMILE, 4},
    {"mischievous", 14, 26, 5, 1, -2, 6, EGO_MOUTH_SMALL_SMILE, 5},
    {"shy", 13, 21, -4, 3, 1, 3, EGO_MOUTH_SMALL_SMILE, 2},
    {"proud", 18, 27, 0, -3, 4, 0, EGO_MOUTH_GRIN, 4},
    {"love", 24, 26, 0, 0, 2, 0, EGO_MOUTH_SMILE, 5},
    {"grateful", 20, 24, 0, 2, 2, 0, EGO_MOUTH_SMILE, 4},
    {"relieved", 18, 24, 0, 1, 1, 0, EGO_MOUTH_SMALL_SMILE, 3},
    {"bored", 9, 26, 3, 2, -1, 0, EGO_MOUTH_FLAT, 0},
    {"unimpressed", 10, 27, -3, 1, -3, 0, EGO_MOUTH_FLAT, -1},
    {"annoyed", 13, 25, 0, 0, -3, 0, EGO_MOUTH_FROWN, -2},
    {"angry", 12, 27, 0, 1, -4, 0, EGO_MOUTH_FROWN, -4},
    {"furious", 10, 29, 0, 1, -4, 1, EGO_MOUTH_OPEN, 5},
    {"suspicious", 12, 22, 5, 0, -2, 6, EGO_MOUTH_FLAT, -1},
    {"skeptical", 16, 24, 4, 0, 2, 7, EGO_MOUTH_WAVE, -1},
    {"embarrassed", 13, 22, -3, 3, 2, 5, EGO_MOUTH_SMALL_SMILE, 3},
    {"nervous", 16, 22, -4, -1, 3, 5, EGO_MOUTH_WAVE, -3},
    {"scared", 28, 24, 0, 2, 4, 2, EGO_MOUTH_O_SHAPE, 4},
    {"tired", 9, 24, 1, 3, -2, 0, EGO_MOUTH_FROWN, -1},
    {"calm", 20, 25, 0, 0, 0, 0, EGO_MOUTH_SMALL_SMILE, 2},
    {"serious", 17, 22, 0, 0, -2, 0, EGO_MOUTH_FLAT, 0},
    {"silly", 24, 24, -4, -2, 3, 7, EGO_MOUTH_O_SHAPE, 3},
    {"laughing", 8, 27, 0, 1, 3, 0, EGO_MOUTH_GRIN, 5},
    {"wink_left", 24, 26, 0, 0, 2, 0, EGO_MOUTH_SMILE, 3},
    {"wink_right", 24, 26, 0, 0, 2, 0, EGO_MOUTH_SMILE, 3},
};

const ego_preset_t *ego_presets(void) { return PRESETS; }

int ego_preset_find(const char *name) {
    if (!name) return -1;
    for (int i = 0; i < EGO_EXPRESSION_COUNT; ++i) {
        if (strcmp(PRESETS[i].name, name) == 0) return i;
    }
    return -1;
}

/* ------------------------------ drawing ------------------------------ */
static int iroundf(float v) { return (int)(v < 0 ? v - 0.5f : v + 0.5f); }

static int clamp_int(int v, int lo, int hi) {
    if (lo > hi) return hi; /* Arduino constrain(): the high bound wins */
    return v < lo ? lo : (v > hi ? hi : v);
}

static void draw_heart(ego_fb_t *fb, int cx, int cy, int r) {
    ego_disc(fb, cx - r, cy - r / 2, r, true);
    ego_disc(fb, cx + r, cy - r / 2, r, true);
    /* Filled triangle for the point of the heart. */
    for (int y = cy - r / 2; y <= cy + 2 * r; ++y) {
        const int t = y - (cy - r / 2);
        const int span = (int)((float)(2 * r) * (1.0f - (float)t / (float)(2 * r + r / 2)));
        if (span >= 0) ego_hline(fb, cx - span, y, 2 * span + 1, true);
    }
}

static void draw_eye(ego_fb_t *fb, int x, int y, int w, int h, int gx, int gy, int brow,
                     bool closed, const char *preset_name) {
    if (closed) {
        ego_hline(fb, x + 2, y + h / 2, w - 4, true);
        ego_hline(fb, x + 5, y + h / 2 + 2, w - 10, true);
        return;
    }
    if (strcmp(preset_name, "love") == 0) {
        draw_heart(fb, x + w / 2, y + h / 2, 5);
        if (brow != 0) ego_line(fb, x + 2, y - 3 + brow, x + w - 2, y - 3 - brow, true);
        return;
    }
    const int radius = (w < h ? w : h) / 2;
    ego_rbox(fb, x, y, w, h, radius, true);

    const int pupil_r = h < 13 ? 2 : 4;
    int px = x + w / 2 + gx;
    int py = y + h / 2 + gy;
    px = clamp_int(px, x + pupil_r + 2, x + w - pupil_r - 2);
    py = clamp_int(py, y + pupil_r + 1, y + h - pupil_r - 1);
    ego_disc(fb, px, py, pupil_r, false);

    if (brow != 0) ego_line(fb, x + 2, y - 3 + brow, x + w - 2, y - 3 - brow, true);
}

static void draw_mouth(ego_fb_t *fb, ego_mouth_t style, int amount) {
    const int cx = 64, cy = 54;
    const int width = 8 + (amount < 0 ? -amount : amount) * 2;
    switch (style) {
    case EGO_MOUTH_NEUTRAL:
        ego_hline(fb, cx - width / 2 + 2, cy, width - 4, true);
        break;
    case EGO_MOUTH_FLAT:
        ego_hline(fb, cx - width / 2 - 1, cy, width + 2, true);
        break;
    case EGO_MOUTH_SMILE: {
        const int rx = width / 2 + 1;
        const int ry = 2 + amount > 3 ? 2 + amount : 3;
        ego_half_ellipse(fb, cx, cy - 1, rx, ry, false, true);
        break;
    }
    case EGO_MOUTH_SMALL_SMILE: {
        const int rx = width / 2 - 1;
        const int ry = 1 + amount / 2 > 2 ? 1 + amount / 2 : 2;
        ego_half_ellipse(fb, cx, cy - 1, rx, ry, false, true);
        break;
    }
    case EGO_MOUTH_FROWN: {
        const int rx = width / 2 + 1;
        const int ry = (amount < 0 ? -amount : amount) > 2 ? (amount < 0 ? -amount : amount) : 2;
        ego_half_ellipse(fb, cx, cy + 2 + ry, rx, ry, true, true);
        break;
    }
    case EGO_MOUTH_OPEN: {
        const int rx = width / 3 > 3 ? width / 3 : 3;
        const int a = amount < 0 ? -amount : amount;
        const int ry = 2 + a > 3 ? 2 + a : 3;
        for (int dy = -ry; dy <= ry; ++dy) {
            const float k = 1.0f - (float)(dy * dy) / (float)(ry * ry);
            const int span = iroundf((float)rx * sqrtf(k > 0 ? k : 0));
            ego_hline(fb, cx - span, cy + dy, 2 * span + 1, true);
        }
        break;
    }
    case EGO_MOUTH_O_SHAPE: {
        const int a = amount < 0 ? -amount : amount;
        ego_circle(fb, cx, cy, 3 + a / 2 > 3 ? 3 + a / 2 : 3, true);
        break;
    }
    case EGO_MOUTH_GRIN:
        ego_rbox(fb, cx - width / 2, cy - 3, width, 7, 3, true);
        ego_hline(fb, cx - width / 2 + 2, cy - 1, width - 4, false);
        break;
    case EGO_MOUTH_WAVE: {
        const int rx = width / 4 > 3 ? width / 4 : 3;
        ego_half_ellipse(fb, cx - rx, cy + 2, rx, 2, true, true);
        ego_half_ellipse(fb, cx + rx, cy - 2, rx, 2, false, true);
        break;
    }
    }
}

void ego_face_draw(ego_fb_t *fb, const ego_preset_t *preset, const ego_frame_t *frame, bool blink) {
    int eye_h = clamp_int(iroundf(frame->openness), 5, 30);
    const int eye_w = clamp_int(iroundf(frame->eye_width), 17, 29);
    const int asym = iroundf(frame->asymmetry * 0.35f);
    int left_h = clamp_int(eye_h - asym, 5, 30);
    int right_h = clamp_int(eye_h + asym, 5, 30);
    if (strcmp(preset->name, "wink_left") == 0) left_h = 5;
    if (strcmp(preset->name, "wink_right") == 0) right_h = 5;
    if (blink) { left_h = left_h > 5 ? 5 : left_h; right_h = right_h > 5 ? 5 : right_h; }

    const int left_x = 20, right_x = EGO_WIDTH - 20 - eye_w;
    const int left_y = 27 - left_h / 2, right_y = 27 - right_h / 2;
    const int gx = iroundf(frame->gaze_x), gy = iroundf(frame->gaze_y);
    const int brow = iroundf(frame->brow);

    draw_eye(fb, left_x, left_y, eye_w, left_h, gx, gy, brow,
             (blink && left_h <= 5) || strcmp(preset->name, "wink_left") == 0, preset->name);
    draw_eye(fb, right_x, right_y, eye_w, right_h, gx, gy, -brow,
             (blink && right_h <= 5) || strcmp(preset->name, "wink_right") == 0, preset->name);
    draw_mouth(fb, frame->mouth, iroundf(frame->mouth_amount));
}

void ego_face_render_preset(ego_fb_t *fb, const char *name) {
    ego_fb_clear(fb);
    const int idx = ego_preset_find(name);
    if (idx < 0) return;
    const ego_preset_t *p = &PRESETS[idx];
    ego_frame_t frame = {(float)p->openness, (float)p->eye_width, (float)p->gaze_x,
                         (float)p->gaze_y, (float)p->brow, (float)p->asymmetry,
                         (float)p->mouth_amount, p->mouth};
    ego_face_draw(fb, p, &frame, false);
}

/* ------------------------------ animator ------------------------------ */
static uint32_t rng_next(ego_face_t *face) {
    uint32_t x = face->rng ? face->rng : 0x9E3779B9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    face->rng = x;
    return x;
}

static uint32_t rng_range(ego_face_t *face, uint32_t lo, uint32_t hi) {
    if (hi <= lo) return lo;
    return lo + rng_next(face) % (hi - lo);
}

static float smooth(float current, float target, float factor) {
    return current + (target - current) * factor;
}

static void apply_preset(ego_face_t *face) {
    const ego_preset_t *p = &PRESETS[face->expression];
    const ego_preset_t *n = &PRESETS[0];
    const float amount = (float)face->intensity / 100.0f;
    face->target.openness = (float)n->openness + ((float)p->openness - (float)n->openness) * amount;
    face->target.eye_width = (float)n->eye_width + ((float)p->eye_width - (float)n->eye_width) * amount;
    face->target.gaze_x = (float)p->gaze_x * amount;
    face->target.gaze_y = (float)p->gaze_y * amount;
    face->target.brow = (float)p->brow * amount;
    face->target.asymmetry = (float)p->asymmetry * amount;
    face->target.mouth = amount < 0.12f ? EGO_MOUTH_NEUTRAL : p->mouth;
    face->target.mouth_amount = (float)p->mouth_amount * amount;
}

void ego_face_init(ego_face_t *face, uint32_t seed) {
    memset(face, 0, sizeof(*face));
    face->rng = seed ? seed : 0x12345678u;
    face->intensity = 100;
    face->current.openness = 25.0f;
    face->current.eye_width = 25.0f;
    face->current.mouth = EGO_MOUTH_NEUTRAL;
    face->target = face->current;
    ego_face_set_state(face, EGO_STATE_BOOTING);
}

void ego_face_set_state(ego_face_t *face, ego_state_t state) {
    face->state = state;
    face->intensity = ego_state_intensity(state);
    const int idx = ego_preset_find(ego_state_expression(state));
    face->expression = idx < 0 ? 0 : idx;
    face->expression_expires_ms = 0;
    apply_preset(face);
    face->transition_started_ms = face->last_ms;
    face->next_blink_ms = face->last_ms + rng_range(face, 2600, 5200);
    face->next_gaze_ms = face->last_ms + rng_range(face, EGO_GAZE_MIN_INTERVAL_MS, EGO_GAZE_MAX_INTERVAL_MS + 1);
}

bool ego_face_set_expression(ego_face_t *face, int index) {
    if (index < 0 || index >= EGO_EXPRESSION_COUNT) return false;
    face->expression = index;
    apply_preset(face);
    face->transition_started_ms = face->last_ms;
    face->expression_expires_ms = 0;
    const char *name = PRESETS[index].name;
    if (strcmp(name, "wink_left") == 0 || strcmp(name, "wink_right") == 0) {
        face->expression_expires_ms = face->last_ms + EGO_WINK_DURATION_MS;
    }
    return true;
}

bool ego_face_set_expression_by_name(ego_face_t *face, const char *name) {
    return ego_face_set_expression(face, ego_preset_find(name));
}

void ego_face_set_intensity(ego_face_t *face, int intensity) {
    face->intensity = (uint8_t)clamp_int(intensity, 0, 100);
    apply_preset(face);
    face->transition_started_ms = face->last_ms;
}

void ego_face_set_gaze(ego_face_t *face, int x, int y) {
    face->gaze_target_x = (float)clamp_int(x, -8, 8);
    face->gaze_target_y = (float)clamp_int(y, -6, 6);
    face->manual_gaze_until_ms = face->last_ms + EGO_MANUAL_GAZE_HOLD_MS;
}

void ego_face_set_level(ego_face_t *face, int level) {
    face->speech_level = (uint8_t)clamp_int(level, 0, 100);
    face->speech_until_ms = face->last_ms + 220;
}

void ego_face_tick(ego_face_t *face, uint32_t now_ms) {
    uint32_t dt = now_ms - face->last_ms;
    face->last_ms = now_ms;
    if (dt == 0) dt = EGO_DISPLAY_FPS_MS;
    if (dt > 100) dt = 100;
    const float factor = 1.0f - expf(-(float)dt / 180.0f);

    face->current.openness = smooth(face->current.openness, face->target.openness, factor);
    face->current.eye_width = smooth(face->current.eye_width, face->target.eye_width, factor);
    face->current.gaze_x = smooth(face->current.gaze_x, face->target.gaze_x, factor);
    face->current.gaze_y = smooth(face->current.gaze_y, face->target.gaze_y, factor);
    face->current.brow = smooth(face->current.brow, face->target.brow, factor);
    face->current.asymmetry = smooth(face->current.asymmetry, face->target.asymmetry, factor);
    face->current.mouth_amount = smooth(face->current.mouth_amount, face->target.mouth_amount, factor);
    if (now_ms - face->transition_started_ms >= 105) face->current.mouth = face->target.mouth;

    if (face->expression_expires_ms != 0 && now_ms >= face->expression_expires_ms) {
        face->expression_expires_ms = 0;
        const char *restore = "calm";
        switch (face->state) {
        case EGO_STATE_LISTENING: restore = "listening"; break;
        case EGO_STATE_THINKING: restore = "thinking"; break;
        case EGO_STATE_SPEAKING: restore = "speaking"; break;
        case EGO_STATE_FOCUS: restore = "focused"; break;
        case EGO_STATE_MUSIC: restore = "happy"; break;
        default: break;
        }
        face->expression = ego_preset_find(restore);
        apply_preset(face);
        face->transition_started_ms = now_ms;
    }

    if (face->state == EGO_STATE_IDLE && now_ms >= face->manual_gaze_until_ms &&
        now_ms >= face->next_gaze_ms) {
        face->gaze_target_x = (float)rng_range(face, 0, 7) - 3.0f;
        face->gaze_target_y = (float)rng_range(face, 0, 5) - 2.0f;
        face->next_gaze_ms = now_ms + rng_range(face, EGO_GAZE_MIN_INTERVAL_MS, EGO_GAZE_MAX_INTERVAL_MS + 1);
    }
    if (now_ms >= face->manual_gaze_until_ms && face->state != EGO_STATE_IDLE) {
        face->gaze_target_x = 0.0f;
        face->gaze_target_y = 0.0f;
    }
    face->gaze_offset_x = smooth(face->gaze_offset_x, face->gaze_target_x, factor * 0.75f);
    face->gaze_offset_y = smooth(face->gaze_offset_y, face->gaze_target_y, factor * 0.75f);

    if (!face->blink_active && now_ms >= face->next_blink_ms) {
        face->blink_active = true;
        face->blink_started_ms = now_ms;
    }
    if (face->blink_active && now_ms - face->blink_started_ms >= EGO_BLINK_DURATION_MS) {
        face->blink_active = false;
        uint32_t next;
        switch (face->state) {
        case EGO_STATE_LISTENING: next = rng_range(face, 2100, 3900); break;
        case EGO_STATE_THINKING: next = rng_range(face, 3200, 5600); break;
        case EGO_STATE_FOCUS: next = rng_range(face, 3800, 6500); break;
        case EGO_STATE_SPEAKING: next = rng_range(face, 2600, 4700); break;
        case EGO_STATE_MUSIC: next = rng_range(face, 2400, 4300); break;
        case EGO_STATE_OFFLINE: next = rng_range(face, 3000, 5200); break;
        case EGO_STATE_ERROR: next = rng_range(face, 2200, 3900); break;
        default: next = rng_range(face, 2600, 5100); break;
        }
        face->next_blink_ms = now_ms + next;
    }
    if (face->speech_until_ms != 0 && now_ms >= face->speech_until_ms) face->speech_level = 0;
}

void ego_face_eye_heights(const ego_face_t *face, int *left, int *right) {
    const ego_preset_t *preset = &PRESETS[face->expression];
    const int eye_h = clamp_int(iroundf(face->current.openness), 5, 30);
    const int asym = iroundf(face->current.asymmetry * 0.35f);
    int l = clamp_int(eye_h - asym, 5, 30);
    int r = clamp_int(eye_h + asym, 5, 30);
    if (face->blink_active) {
        const uint32_t elapsed = face->last_ms - face->blink_started_ms;
        float phase = (float)elapsed / (float)EGO_BLINK_DURATION_MS;
        if (phase > 1.0f) phase = 1.0f;
        const float amount = phase < 0.5f ? phase * 2.0f : (1.0f - phase) * 2.0f;
        l = (int)((float)l - (float)l * amount);
        r = (int)((float)r - (float)r * amount);
        if (l < 3) l = 3;
        if (r < 3) r = 3;
    }
    if (strcmp(preset->name, "wink_left") == 0) l = 5;
    if (strcmp(preset->name, "wink_right") == 0) r = 5;
    if (left) *left = l;
    if (right) *right = r;
}

void ego_face_render(ego_face_t *face, ego_fb_t *fb) {
    const ego_preset_t *preset = &PRESETS[face->expression];
    ego_frame_t frame = face->current;
    frame.gaze_x += face->gaze_offset_x;
    frame.gaze_y += face->gaze_offset_y;
    if (face->state == EGO_STATE_SPEAKING && face->speech_level > 0) {
        int amount = iroundf(frame.mouth_amount) + face->speech_level / 22;
        amount = clamp_int(amount, -5, 9);
        frame.mouth_amount = (float)amount;
        if (face->speech_level > 62) frame.mouth = EGO_MOUTH_OPEN;
    }
    /* Render with the blink ramp already applied to the eye heights. */
    ego_frame_t eye_frame = frame;
    int lh = 0, rh = 0;
    ego_face_eye_heights(face, &lh, &rh);
    const int eye_w = clamp_int(iroundf(eye_frame.eye_width), 17, 29);
    const int left_x = 20, right_x = EGO_WIDTH - 20 - eye_w;
    const int left_y = 27 - lh / 2, right_y = 27 - rh / 2;
    const int gx = iroundf(eye_frame.gaze_x), gy = iroundf(eye_frame.gaze_y);
    const int brow = iroundf(eye_frame.brow);
    const bool wink_left = strcmp(preset->name, "wink_left") == 0;
    const bool wink_right = strcmp(preset->name, "wink_right") == 0;
    draw_eye(fb, left_x, left_y, eye_w, lh, gx, gy, brow, (face->blink_active && lh <= 5) || wink_left, preset->name);
    draw_eye(fb, right_x, right_y, eye_w, rh, gx, gy, -brow, (face->blink_active && rh <= 5) || wink_right, preset->name);
    draw_mouth(fb, frame.mouth, iroundf(frame.mouth_amount));
}

void ego_face_render_at(ego_face_t *face, ego_fb_t *fb, uint32_t now_ms) {
    ego_face_tick(face, now_ms);
    ego_fb_clear(fb);
    ego_face_render(face, fb);
}

/* --------------------------- state helpers --------------------------- */
const char *ego_state_wire(ego_state_t state) {
    switch (state) {
    case EGO_STATE_BOOTING: return "BOOTING";
    case EGO_STATE_IDLE: return "IDLE";
    case EGO_STATE_LISTENING: return "LISTENING";
    case EGO_STATE_THINKING: return "THINKING";
    case EGO_STATE_SPEAKING: return "SPEAKING";
    case EGO_STATE_FOCUS: return "FOCUS";
    case EGO_STATE_MUSIC: return "MUSIC";
    case EGO_STATE_OFFLINE: return "OFFLINE";
    case EGO_STATE_ERROR: return "ERROR";
    }
    return "IDLE";
}

const char *ego_state_expression(ego_state_t state) {
    switch (state) {
    case EGO_STATE_BOOTING: return "curious";
    case EGO_STATE_IDLE: return "calm";
    case EGO_STATE_LISTENING: return "listening";
    case EGO_STATE_THINKING: return "thinking";
    case EGO_STATE_SPEAKING: return "speaking";
    case EGO_STATE_FOCUS: return "focused";
    case EGO_STATE_MUSIC: return "happy";
    case EGO_STATE_OFFLINE: return "concerned";
    case EGO_STATE_ERROR: return "worried";
    }
    return "calm";
}

uint8_t ego_state_intensity(ego_state_t state) {
    switch (state) {
    case EGO_STATE_BOOTING: return 100;
    case EGO_STATE_IDLE: return 82;
    case EGO_STATE_LISTENING: return 92;
    case EGO_STATE_THINKING: return 92;
    case EGO_STATE_SPEAKING: return 100;
    case EGO_STATE_FOCUS: return 88;
    case EGO_STATE_MUSIC: return 100;
    case EGO_STATE_OFFLINE: return 90;
    case EGO_STATE_ERROR: return 100;
    }
    return 100;
}

bool ego_state_parse(const char *text, ego_state_t *out) {
    if (!text || !out) return false;
    static const struct { const char *name; ego_state_t state; } MAP[] = {
        {"BOOTING", EGO_STATE_BOOTING}, {"IDLE", EGO_STATE_IDLE},
        {"LISTENING", EGO_STATE_LISTENING}, {"THINKING", EGO_STATE_THINKING},
        {"SPEAKING", EGO_STATE_SPEAKING}, {"FOCUS", EGO_STATE_FOCUS},
        {"MUSIC", EGO_STATE_MUSIC}, {"OFFLINE", EGO_STATE_OFFLINE},
        {"ERROR", EGO_STATE_ERROR},
    };
    for (size_t i = 0; i < sizeof(MAP) / sizeof(MAP[0]); ++i) {
        if (strcmp(MAP[i].name, text) == 0) { *out = MAP[i].state; return true; }
    }
    return false;
}

/* ------------------------------- text -------------------------------- */
void ego_text(ego_fb_t *fb, int x, int y, const char *text) {
    int cx = x;
    for (const char *p = text; *p; ++p) {
        char ch = *p;
        if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
        for (size_t i = 0; i < EGO_FONT_COUNT; ++i) {
            if (EGO_FONT[i].c != ch) continue;
            for (int col = 0; col < 5; ++col) {
                for (int row = 0; row < 7; ++row) {
                    if (EGO_FONT[i].col[col] & (1u << row)) ego_fb_set(fb, cx + col, y + row, true);
                }
            }
            break;
        }
        cx += 6;
    }
}

/* ------------------------------- PNG --------------------------------- */
static uint32_t crc_table[256];
static bool crc_ready = false;

static void crc_init(void) {
    if (crc_ready) return;
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        crc_table[i] = c;
    }
    crc_ready = true;
}

static uint32_t crc32_buf(const uint8_t *data, size_t len) {
    crc_init();
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) c = crc_table[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

static uint32_t adler32_buf(const uint8_t *data, size_t len) {
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < len; ++i) {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

static void put_u32(uint8_t *out, uint32_t v) {
    out[0] = (uint8_t)(v >> 24); out[1] = (uint8_t)(v >> 16);
    out[2] = (uint8_t)(v >> 8); out[3] = (uint8_t)v;
}

static size_t chunk_write(uint8_t *out, size_t pos, const char *kind, const uint8_t *data, size_t len) {
    put_u32(out + pos, (uint32_t)len);
    memcpy(out + pos + 4, kind, 4);
    if (len) memcpy(out + pos + 8, data, len);
    const uint32_t crc = crc32_buf(out + pos + 4, len + 4);
    put_u32(out + pos + 8 + len, crc);
    return pos + 12 + len;
}

int ego_png_write_gray(const char *path, int width, int height, const uint8_t *pixels) {
    if (width <= 0 || height <= 0 || !pixels) return -1;
    const size_t raw_len = (size_t)height * ((size_t)width + 1);
    uint8_t *raw = malloc(raw_len);
    if (!raw) return -1;
    for (int row = 0; row < height; ++row) {
        raw[(size_t)row * ((size_t)width + 1)] = 0; /* filter: none */
        memcpy(raw + (size_t)row * ((size_t)width + 1) + 1, pixels + (size_t)row * (size_t)width, (size_t)width);
    }
    const size_t blocks = (raw_len + 65534) / 65535;
    const size_t idat_len = raw_len + blocks * 5 + 2 + 4;
    uint8_t *idat = malloc(idat_len);
    if (!idat) { free(raw); return -1; }
    size_t p = 0;
    idat[p++] = 0x78; idat[p++] = 0x01;
    size_t offset = 0;
    while (offset < raw_len) {
        size_t take = raw_len - offset;
        if (take > 65535) take = 65535;
        const bool last = offset + take >= raw_len;
        idat[p++] = last ? 1 : 0;
        idat[p++] = (uint8_t)(take & 0xFF);
        idat[p++] = (uint8_t)(take >> 8);
        idat[p++] = (uint8_t)(~take & 0xFF);
        idat[p++] = (uint8_t)((~take >> 8) & 0xFF);
        memcpy(idat + p, raw + offset, take);
        p += take;
        offset += take;
    }
    put_u32(idat + p, adler32_buf(raw, raw_len));
    p += 4;

    const size_t total = 8 + 25 + (12 + p) + 12;
    uint8_t *out = malloc(total);
    if (!out) { free(raw); free(idat); return -1; }
    static const uint8_t SIG[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    memcpy(out, SIG, 8);
    uint8_t ihdr[13];
    put_u32(ihdr, (uint32_t)width);
    put_u32(ihdr + 4, (uint32_t)height);
    ihdr[8] = 8; ihdr[9] = 0; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
    size_t pos = chunk_write(out, 8, "IHDR", ihdr, sizeof(ihdr));
    pos = chunk_write(out, pos, "IDAT", idat, p);
    pos = chunk_write(out, pos, "IEND", NULL, 0);

    FILE *f = fopen(path, "wb");
    if (!f) { free(raw); free(idat); free(out); return -1; }
    const size_t wrote = fwrite(out, 1, pos, f);
    fclose(f);
    free(raw);
    free(idat);
    free(out);
    return wrote == pos ? 0 : -1;
}

int ego_png_write_frame(const char *path, const ego_fb_t *fb, int scale) {
    int w = 0, h = 0;
    uint8_t *gray = ego_fb_gray(fb, scale, &w, &h);
    if (!gray) return -1;
    const int rc = ego_png_write_gray(path, w, h, gray);
    free(gray);
    return rc;
}
