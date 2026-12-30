/* main.c - CLI over the portable C core: render faces to ASCII or PNG on a PC. */
#include "ego_face.h"
#include "ego_proto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static void usage(void) {
    printf("ego-face-c — EGO One face core (portable C11)\n\n"
           "USAGE:\n"
           "  ego-face-c list\n"
           "  ego-face-c render <expression> [--ascii] [--png PATH] [--scale N] [--intensity 0-100]\n"
           "  ego-face-c sheet --out PATH [--scale N]\n"
           "  ego-face-c demo --outdir DIR [--scale N]\n"
           "  ego-face-c parse \"<command>\"\n"
           "  ego-face-c bench [--frames N]\n");
}

static const char *flag_value(int argc, char **argv, const char *name) {
    for (int i = 0; i < argc - 1; ++i) {
        if (strcmp(argv[i], name) == 0) return argv[i + 1];
    }
    return NULL;
}

static int has_flag(int argc, char **argv, const char *name) {
    for (int i = 0; i < argc; ++i) {
        if (strcmp(argv[i], name) == 0) return 1;
    }
    return 0;
}

static int cmd_list(void) {
    const ego_preset_t *p = ego_presets();
    printf("%3s  %-15s %4s %4s %3s %3s %3s %2s %3s\n", "#", "name", "open", "widt", "gx", "gy",
           "brw", "as", "amt");
    for (int i = 0; i < EGO_EXPRESSION_COUNT; ++i) {
        printf("%3d  %-15s %4u %4u %3d %3d %3d %2u %3d\n", i, p[i].name, p[i].openness,
               p[i].eye_width, p[i].gaze_x, p[i].gaze_y, p[i].brow, p[i].asymmetry,
               p[i].mouth_amount);
    }
    printf("\n%d presets\n", EGO_EXPRESSION_COUNT);
    return 0;
}

static int cmd_render(int argc, char **argv) {
    if (argc < 1) return fprintf(stderr, "render needs an expression\n"), 1;
    const char *name = argv[0];
    if (ego_preset_find(name) < 0) {
        fprintf(stderr, "unknown expression: %s\n", name);
        return 1;
    }
    ego_face_t face;
    ego_face_init(&face, 1);
    const char *intensity = flag_value(argc, argv, "--intensity");
    if (intensity) ego_face_set_intensity(&face, atoi(intensity));
    if (!ego_face_set_expression_by_name(&face, name)) return 1;
    face.current = face.target;

    ego_fb_t fb;
    ego_fb_clear(&fb);
    ego_face_render(&face, &fb);

    if (has_flag(argc, argv, "--ascii") || !flag_value(argc, argv, "--png")) {
        char art[EGO_WIDTH / 2 * (EGO_HEIGHT / 2 + 1) + 8];
        ego_fb_ascii(&fb, art, sizeof(art));
        printf("%s", art);
    }
    printf("%s: %d lit pixels\n", name, ego_fb_lit(&fb));
    const char *png = flag_value(argc, argv, "--png");
    if (png) {
        const int scale = flag_value(argc, argv, "--scale") ? atoi(flag_value(argc, argv, "--scale")) : 1;
        if (ego_png_write_frame(png, &fb, scale) != 0) {
            fprintf(stderr, "could not write %s\n", png);
            return 1;
        }
        printf("wrote %s (%dx%d)\n", png, EGO_WIDTH * scale, EGO_HEIGHT * scale);
    }
    return 0;
}

/* Contact sheet: every preset in a labelled grid, so the C renderer can be
 * compared against the Rust and MicroPython ones pixel for pixel by eye. */
static int cmd_sheet(int argc, char **argv) {
    const char *out = flag_value(argc, argv, "--out");
    const int scale = flag_value(argc, argv, "--scale") ? atoi(flag_value(argc, argv, "--scale")) : 2;
    if (!out) return fprintf(stderr, "sheet needs --out PATH\n"), 1;
    const int cols = 5, cell_w = 132, cell_h = 78;
    const int rows = (EGO_EXPRESSION_COUNT + cols - 1) / cols;
    const int w = cols * cell_w + 4, h = rows * cell_h + 4;
    uint8_t *canvas = calloc((size_t)w * (size_t)h, 1);
    if (!canvas) return 1;

    for (int i = 0; i < EGO_EXPRESSION_COUNT; ++i) {
        ego_fb_t fb;
        ego_face_render_preset(&fb, ego_presets()[i].name);
        const int ox = (i % cols) * cell_w + 2, oy = (i / cols) * cell_h + 2;
        for (int y = 0; y < EGO_HEIGHT; ++y) {
            for (int x = 0; x < EGO_WIDTH; ++x) {
                if (ego_fb_get(&fb, x, y)) canvas[(size_t)(oy + y) * (size_t)w + (size_t)(ox + x)] = 255;
            }
        }
        /* Frame border. */
        for (int x = -1; x <= EGO_WIDTH; ++x) {
            canvas[(size_t)(oy - 1) * (size_t)w + (size_t)(ox + x)] = 255;
            canvas[(size_t)(oy + EGO_HEIGHT) * (size_t)w + (size_t)(ox + x)] = 255;
        }
        for (int y = -1; y <= EGO_HEIGHT; ++y) {
            canvas[(size_t)(oy + y) * (size_t)w + (size_t)(ox - 1)] = 255;
            canvas[(size_t)(oy + y) * (size_t)w + (size_t)(ox + EGO_WIDTH)] = 255;
        }
        /* Label: draw into a framebuffer, then copy the strip in. */
        ego_fb_t label;
        ego_fb_clear(&label);
        ego_text(&label, 0, 0, ego_presets()[i].name);
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < EGO_WIDTH; ++x) {
                if (ego_fb_get(&label, x, y)) {
                    canvas[(size_t)(oy + EGO_HEIGHT + 1 + y) * (size_t)w + (size_t)(ox + x)] = 255;
                }
            }
        }
    }

    int sw = 0, sh = 0;
    uint8_t *scaled = malloc((size_t)w * (size_t)h * (size_t)scale * (size_t)scale);
    if (!scaled) { free(canvas); return 1; }
    sw = w * scale;
    sh = h * scale;
    memset(scaled, 0, (size_t)sw * (size_t)sh);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            if (!canvas[(size_t)y * (size_t)w + (size_t)x]) continue;
            for (int sy = 0; sy < scale; ++sy) {
                for (int sx = 0; sx < scale; ++sx) {
                    scaled[(size_t)(y * scale + sy) * (size_t)sw + (size_t)(x * scale + sx)] = 255;
                }
            }
        }
    }
    const int rc = ego_png_write_gray(out, sw, sh, scaled);
    free(canvas);
    free(scaled);
    if (rc != 0) return fprintf(stderr, "could not write %s\n", out), 1;
    printf("wrote %s (%dx%d) with %d faces\n", out, sw, sh, EGO_EXPRESSION_COUNT);
    return 0;
}

static int cmd_demo(int argc, char **argv) {
    const char *dir = flag_value(argc, argv, "--outdir");
    const int scale = flag_value(argc, argv, "--scale") ? atoi(flag_value(argc, argv, "--scale")) : 1;
    if (!dir) return fprintf(stderr, "demo needs --outdir DIR\n"), 1;
    mkdir(dir, 0755);
    static const struct { const char *label; ego_state_t state; } STEPS[] = {
        {"booting", EGO_STATE_BOOTING}, {"idle", EGO_STATE_IDLE},
        {"listening", EGO_STATE_LISTENING}, {"thinking", EGO_STATE_THINKING},
        {"speaking", EGO_STATE_SPEAKING}, {"focus", EGO_STATE_FOCUS},
        {"music", EGO_STATE_MUSIC}, {"offline", EGO_STATE_OFFLINE},
        {"error", EGO_STATE_ERROR},
    };
    ego_face_t face;
    ego_face_init(&face, 5);
    uint32_t t = 0;
    for (size_t i = 0; i < sizeof(STEPS) / sizeof(STEPS[0]); ++i) {
        ego_face_set_state(&face, STEPS[i].state);
        ego_fb_t fb;
        for (int f = 0; f < 8; ++f) {
            t += 33;
            ego_face_render_at(&face, &fb, t);
        }
        char path[512];
        snprintf(path, sizeof(path), "%s/%s.png", dir, STEPS[i].label);
        if (ego_png_write_frame(path, &fb, scale) != 0) return 1;
        printf("wrote %s (%s, %d lit)\n", path, ego_state_expression(STEPS[i].state), ego_fb_lit(&fb));
    }
    return 0;
}

static int cmd_parse(int argc, char **argv) {
    if (argc < 1) return fprintf(stderr, "parse needs a command string\n"), 1;
    ego_cmd_t cmd;
    const ego_parse_result_t result = ego_parse_host_command(argv[0], &cmd);
    if (result != EGO_PARSE_OK) {
        printf("rejected (result=%d): %s\n", (int)result, cmd.error ? cmd.error : "unknown");
        return 1;
    }
    char wire[128];
    ego_cmd_format(&cmd, wire, sizeof(wire));
    printf("kind=%d wire=\"%s\"\n", (int)cmd.kind, wire);
    return 0;
}

static int cmd_bench(int argc, char **argv) {
    const int frames = flag_value(argc, argv, "--frames") ? atoi(flag_value(argc, argv, "--frames")) : 2000;
    ego_face_t face;
    ego_face_init(&face, 11);
    ego_face_set_state(&face, EGO_STATE_IDLE);
    ego_fb_t fb;
    for (int i = 0; i < frames; ++i) ego_face_render_at(&face, &fb, (uint32_t)i * 33);
    printf("%d frames rendered, last frame %d lit pixels\n", frames, ego_fb_lit(&fb));
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) { usage(); return 0; }
    const char *cmd = argv[1];
    if (!strcmp(cmd, "list")) return cmd_list();
    if (!strcmp(cmd, "render")) return cmd_render(argc - 2, argv + 2);
    if (!strcmp(cmd, "sheet")) return cmd_sheet(argc - 2, argv + 2);
    if (!strcmp(cmd, "demo")) return cmd_demo(argc - 2, argv + 2);
    if (!strcmp(cmd, "parse")) return cmd_parse(argc - 2, argv + 2);
    if (!strcmp(cmd, "bench")) return cmd_bench(argc - 2, argv + 2);
    if (!strcmp(cmd, "-h") || !strcmp(cmd, "--help")) { usage(); return 0; }
    usage();
    return 1;
}
