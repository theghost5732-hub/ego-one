/* ego_face.h - EGO One face core in portable C11.
 *
 * No Arduino, no U8g2, no allocation, no floating point dependency at the
 * boundary: a 128x64 1-bit framebuffer, the firmware's 50 expression presets, and
 * the same animation model, so this file can be built on a PC, tested there, and
 * dropped into the ESP32 firmware unchanged.
 *
 * The framebuffer uses the SSD1306 page layout (8 pages of 128 bytes), which is
 * exactly what u8g2's full-buffer driver hands to the display.
 */
#ifndef EGO_FACE_H
#define EGO_FACE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define EGO_WIDTH 128
#define EGO_HEIGHT 64
#define EGO_PAGES (EGO_HEIGHT / 8)
#define EGO_FB_BYTES (EGO_WIDTH * EGO_PAGES)

#define EGO_EXPRESSION_COUNT 50
#define EGO_BLINK_DURATION_MS 220u
#define EGO_WINK_DURATION_MS 950u
#define EGO_MANUAL_GAZE_HOLD_MS 2400u
#define EGO_GAZE_MIN_INTERVAL_MS 1800u
#define EGO_GAZE_MAX_INTERVAL_MS 4200u
#define EGO_DISPLAY_FPS_MS 33u

typedef struct {
    uint8_t pages[EGO_FB_BYTES];
} ego_fb_t;

typedef enum {
    EGO_MOUTH_NEUTRAL = 0,
    EGO_MOUTH_SMILE,
    EGO_MOUTH_FROWN,
    EGO_MOUTH_OPEN,
    EGO_MOUTH_GRIN,
    EGO_MOUTH_O_SHAPE,
    EGO_MOUTH_SMALL_SMILE,
    EGO_MOUTH_FLAT,
    EGO_MOUTH_WAVE
} ego_mouth_t;

typedef struct {
    const char *name;
    uint8_t openness;   /* 5..30 */
    uint8_t eye_width;  /* 17..29 */
    int8_t gaze_x;      /* -5..5 */
    int8_t gaze_y;      /* -4..4 */
    int8_t brow;        /* -4..4 */
    uint8_t asymmetry;  /* 0..7 */
    ego_mouth_t mouth;
    int8_t mouth_amount; /* -5..5 */
} ego_preset_t;

typedef struct {
    float openness;
    float eye_width;
    float gaze_x;
    float gaze_y;
    float brow;
    float asymmetry;
    float mouth_amount;
    ego_mouth_t mouth;
} ego_frame_t;

typedef enum {
    EGO_STATE_BOOTING = 0,
    EGO_STATE_IDLE,
    EGO_STATE_LISTENING,
    EGO_STATE_THINKING,
    EGO_STATE_SPEAKING,
    EGO_STATE_FOCUS,
    EGO_STATE_MUSIC,
    EGO_STATE_OFFLINE,
    EGO_STATE_ERROR
} ego_state_t;

/* --- framebuffer ------------------------------------------------------- */
void ego_fb_clear(ego_fb_t *fb);
void ego_fb_set(ego_fb_t *fb, int x, int y, bool on);
bool ego_fb_get(const ego_fb_t *fb, int x, int y);
int ego_fb_lit(const ego_fb_t *fb);
/* 64x32 characters, 2x2 pixel cells. Returns characters written (no NUL). */
size_t ego_fb_ascii(const ego_fb_t *fb, char *out, size_t cap);
/* 0 or 255 per pixel, row-major, caller frees. NULL when scale < 1. */
uint8_t *ego_fb_gray(const ego_fb_t *fb, int scale, int *out_w, int *out_h);

/* --- primitives -------------------------------------------------------- */
void ego_hline(ego_fb_t *fb, int x, int y, int len, bool on);
void ego_vline(ego_fb_t *fb, int x, int y, int len, bool on);
void ego_line(ego_fb_t *fb, int x0, int y0, int x1, int y1, bool on);
void ego_disc(ego_fb_t *fb, int cx, int cy, int r, bool on);
void ego_circle(ego_fb_t *fb, int cx, int cy, int r, bool on);
void ego_rect(ego_fb_t *fb, int x, int y, int w, int h, bool on);
void ego_rbox(ego_fb_t *fb, int x, int y, int w, int h, int radius, bool on);
void ego_half_ellipse(ego_fb_t *fb, int cx, int cy, int rx, int ry, bool upper, bool on);
int ego_isqrt(int n);

/* --- presets ----------------------------------------------------------- */
const ego_preset_t *ego_presets(void);
int ego_preset_find(const char *name); /* -1 when unknown */

/* --- pure renderer ----------------------------------------------------- */
void ego_face_draw(ego_fb_t *fb, const ego_preset_t *preset, const ego_frame_t *frame, bool blink);
void ego_face_render_preset(ego_fb_t *fb, const char *name); /* false-ish: unknown name leaves fb cleared */

/* --- animator ---------------------------------------------------------- */
typedef struct {
    ego_state_t state;
    int expression;
    uint8_t intensity;
    ego_frame_t current;
    ego_frame_t target;
    uint8_t speech_level;
    bool blink_active;
    float gaze_offset_x;
    float gaze_offset_y;
    float gaze_target_x;
    float gaze_target_y;
    uint32_t blink_started_ms;
    uint32_t next_blink_ms;
    uint32_t transition_started_ms;
    uint32_t expression_expires_ms;
    uint32_t speech_until_ms;
    uint32_t next_gaze_ms;
    uint32_t manual_gaze_until_ms;
    uint32_t last_ms;
    uint32_t rng;
} ego_face_t;

void ego_face_init(ego_face_t *face, uint32_t seed);
void ego_face_set_state(ego_face_t *face, ego_state_t state);
bool ego_face_set_expression(ego_face_t *face, int index);
bool ego_face_set_expression_by_name(ego_face_t *face, const char *name);
void ego_face_set_intensity(ego_face_t *face, int intensity);
void ego_face_set_gaze(ego_face_t *face, int x, int y);
void ego_face_set_level(ego_face_t *face, int level);
void ego_face_tick(ego_face_t *face, uint32_t now_ms);
void ego_face_render(ego_face_t *face, ego_fb_t *fb);
void ego_face_render_at(ego_face_t *face, ego_fb_t *fb, uint32_t now_ms);
/* Effective eye heights after asymmetry, wink and blink. */
void ego_face_eye_heights(const ego_face_t *face, int *left, int *right);

/* --- state helpers ----------------------------------------------------- */
const char *ego_state_wire(ego_state_t state);
const char *ego_state_expression(ego_state_t state);
uint8_t ego_state_intensity(ego_state_t state);
bool ego_state_parse(const char *text, ego_state_t *out);

/* --- output ------------------------------------------------------------ */
/* Writes an 8-bit grayscale PNG. Returns 0 on success, -1 on I/O error. */
int ego_png_write_gray(const char *path, int width, int height, const uint8_t *pixels);
int ego_png_write_frame(const char *path, const ego_fb_t *fb, int scale);
/* Draws 5x7 text into a framebuffer (labels for previews). */
void ego_text(ego_fb_t *fb, int x, int y, const char *text);

#endif /* EGO_FACE_H */
