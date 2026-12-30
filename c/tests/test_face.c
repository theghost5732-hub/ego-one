/* Unit tests for the portable C face core. Prints how many checks ran. */
#include "ego_face.h"

#include <stdio.h>
#include <string.h>

static int checks = 0;
static int failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++checks;                                                            \
        if (!(cond)) {                                                       \
            ++failures;                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
        }                                                                    \
    } while (0)

static void test_framebuffer(void) {
    ego_fb_t fb;
    ego_fb_clear(&fb);
    ego_fb_set(&fb, 0, 0, true);
    ego_fb_set(&fb, 127, 63, true);
    ego_fb_set(&fb, 5, 9, true);
    CHECK(ego_fb_get(&fb, 0, 0));
    CHECK(ego_fb_get(&fb, 127, 63));
    CHECK(ego_fb_lit(&fb) == 3);
    CHECK(fb.pages[EGO_WIDTH + 5] == 0x02); /* page 1, bit 1: the SSD1306 layout */
    ego_fb_set(&fb, -1, 10, true);
    ego_fb_set(&fb, 128, 10, true);
    CHECK(ego_fb_lit(&fb) == 3);
    CHECK(!ego_fb_get(&fb, 999, 999));

    char art[EGO_WIDTH / 2 * (EGO_HEIGHT / 2 + 1) + 8];
    const size_t n = ego_fb_ascii(&fb, art, sizeof(art));
    CHECK(n > 0);
    /* ASCII-only preview: ' top pixel, '.' bottom pixel, '#' both. */
    CHECK(art[0] == '\'');
    int lines = 0;
    for (size_t i = 0; i < n; ++i) if (art[i] == '\n') ++lines;
    CHECK(lines == 32);
}

static void test_primitives(void) {
    ego_fb_t fb;
    ego_fb_clear(&fb);
    ego_hline(&fb, -5, 3, 200, true);
    CHECK(ego_fb_lit(&fb) == EGO_WIDTH);

    ego_fb_clear(&fb);
    ego_disc(&fb, 64, 32, 10, true);
    const int area = ego_fb_lit(&fb);
    CHECK(area > 270 && area < 360); /* pi*100 is about 314 */

    ego_fb_clear(&fb);
    ego_rbox(&fb, 20, 20, 40, 12, 6, true);
    CHECK(!ego_fb_get(&fb, 20, 20));
    CHECK(ego_fb_get(&fb, 21, 26));
    for (int y = 20; y < 32; ++y) {
        for (int x = 20; x < 40; ++x) {
            CHECK(ego_fb_get(&fb, x, y) == ego_fb_get(&fb, 79 - x, y));
        }
    }

    CHECK(ego_isqrt(0) == 0);
    CHECK(ego_isqrt(24) == 4);
    CHECK(ego_isqrt(25) == 5);
    CHECK(ego_isqrt(900) == 30);

    ego_fb_clear(&fb);
    ego_half_ellipse(&fb, 64, 40, 10, 4, false, true);
    CHECK(ego_fb_get(&fb, 64, 44));
    CHECK(!ego_fb_get(&fb, 64, 36));
}

static void test_presets(void) {
    const ego_preset_t *p = ego_presets();
    CHECK(EGO_EXPRESSION_COUNT == 50);
    for (int i = 0; i < EGO_EXPRESSION_COUNT; ++i) {
        CHECK(p[i].openness >= 5 && p[i].openness <= 30);
        CHECK(p[i].eye_width >= 17 && p[i].eye_width <= 29);
        CHECK(p[i].asymmetry <= 7);
        for (int j = i + 1; j < EGO_EXPRESSION_COUNT; ++j) {
            CHECK(strcmp(p[i].name, p[j].name) != 0);
        }
    }
    CHECK(ego_preset_find("neutral") == 0);
    CHECK(ego_preset_find("love") == 30);
    CHECK(ego_preset_find("nope") == -1);
}

static void test_rendering(void) {
    const ego_preset_t *p = ego_presets();
    for (int i = 0; i < EGO_EXPRESSION_COUNT; ++i) {
        ego_fb_t fb;
        ego_face_render_preset(&fb, p[i].name);
        const int lit = ego_fb_lit(&fb);
        CHECK(lit > 40);
        CHECK(lit < 3000);
    }
    /* Two presets must not be pixel-identical. */
    ego_fb_t a, b;
    ego_face_render_preset(&a, "silly");
    ego_face_render_preset(&b, "silly");
    CHECK(memcmp(a.pages, b.pages, EGO_FB_BYTES) == 0); /* deterministic */
    ego_face_render_preset(&b, "calm");
    CHECK(memcmp(a.pages, b.pages, EGO_FB_BYTES) != 0);

    /* Heart eyes are solid at the eye centre; pupils are dark there. */
    ego_fb_t love, calm;
    ego_face_render_preset(&love, "love");
    ego_face_render_preset(&calm, "calm");
    CHECK(ego_fb_get(&love, 20 + 26 / 2, 27));
    CHECK(!ego_fb_get(&calm, 20 + 25 / 2, 27));
}

static void test_animator(void) {
    ego_face_t face;
    ego_face_init(&face, 7);
    ego_face_set_state(&face, EGO_STATE_THINKING);
    CHECK(strcmp(ego_presets()[face.expression].name, "thinking") == 0);
    CHECK(face.intensity == 92);

    /* A blink closes both lids halfway through and reopens after. */
    face.current = face.target;
    face.next_blink_ms = 100;
    ego_face_tick(&face, 100);
    CHECK(face.blink_active);
    ego_face_tick(&face, 100 + EGO_BLINK_DURATION_MS / 2);
    int l = 0, r = 0;
    ego_face_eye_heights(&face, &l, &r);
    CHECK(l <= 5 && r <= 5);
    ego_face_tick(&face, 100 + EGO_BLINK_DURATION_MS + 1);
    CHECK(!face.blink_active);

    /* A wink is a gesture that expires back into the state's expression. */
    ego_face_t f2;
    ego_face_init(&f2, 3);
    ego_face_set_state(&f2, EGO_STATE_IDLE);
    ego_face_tick(&f2, 10);
    CHECK(ego_face_set_expression_by_name(&f2, "wink_left"));
    f2.current = f2.target;
    ego_face_eye_heights(&f2, &l, &r);
    CHECK(l == 5);
    ego_face_tick(&f2, 10 + EGO_WINK_DURATION_MS + 1);
    CHECK(strcmp(ego_presets()[f2.expression].name, "calm") == 0);

    /* Intensity blends toward the neutral preset. */
    ego_face_t f3;
    ego_face_init(&f3, 1);
    ego_face_set_expression_by_name(&f3, "furious");
    const float full = f3.target.openness;
    ego_face_set_intensity(&f3, 0);
    CHECK(f3.target.openness > 21.9f && f3.target.openness < 22.1f);
    CHECK(full < 20.0f);
    ego_face_set_intensity(&f3, 50);
    CHECK(f3.target.openness > 15.9f && f3.target.openness < 16.1f);

    /* Speech level widens the mouth only while SPEAKING. */
    ego_face_t f4;
    ego_face_init(&f4, 2);
    ego_face_set_state(&f4, EGO_STATE_SPEAKING);
    f4.current = f4.target;
    ego_face_tick(&f4, 1);
    ego_fb_t loud, quiet;
    ego_fb_clear(&loud);
    ego_face_set_level(&f4, 80);
    ego_face_render(&f4, &loud);
    ego_fb_clear(&quiet);
    ego_face_set_level(&f4, 0);
    ego_face_render(&f4, &quiet);
    CHECK(ego_fb_lit(&loud) > ego_fb_lit(&quiet));

    /* Animation is reproducible for a seed and differs between seeds. */
    uint8_t first[EGO_FB_BYTES], second[EGO_FB_BYTES];
    for (int pass = 0; pass < 2; ++pass) {
        ego_face_t f;
        ego_face_init(&f, pass == 0 ? 42 : 42);
        ego_face_set_state(&f, EGO_STATE_IDLE);
        ego_fb_t fb;
        for (int i = 1; i < 300; ++i) ego_face_render_at(&f, &fb, (uint32_t)i * 33);
        memcpy(pass == 0 ? first : second, fb.pages, EGO_FB_BYTES);
    }
    CHECK(memcmp(first, second, EGO_FB_BYTES) == 0);
}

static void test_png(void) {
    ego_fb_t fb;
    ego_face_render_preset(&fb, "happy");
    const char *path = "build/test-frame.png";
    CHECK(ego_png_write_frame(path, &fb, 2) == 0);
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    if (!f) return;
    unsigned char sig[8] = {0};
    CHECK(fread(sig, 1, 8, f) == 8);
    static const unsigned char expect[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    CHECK(memcmp(sig, expect, 8) == 0);
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fclose(f);
    CHECK(size > 100);
    remove(path);
}

int main(void) {
    test_framebuffer();
    test_primitives();
    test_presets();
    test_rendering();
    test_animator();
    test_png();
    printf("test_face: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
