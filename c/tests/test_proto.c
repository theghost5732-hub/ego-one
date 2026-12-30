/* Unit tests for the portable C protocol core. */
#include "ego_face.h"
#include "ego_proto.h"

#include <stdio.h>
#include <string.h>

static int checks = 0;
static int failures = 0;

#define CHECK(cond)                                                         \
    do {                                                                    \
        ++checks;                                                           \
        if (!(cond)) {                                                      \
            ++failures;                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                   \
    } while (0)

static void test_parsing(void) {
    ego_cmd_t cmd;
    CHECK(ego_parse_host_command("FACE happy", &cmd) == EGO_PARSE_OK);
    CHECK(cmd.kind == EGO_CMD_FACE);
    CHECK(strcmp(cmd.text, "happy") == 0);

    CHECK(ego_parse_host_command("EMOTION love 55", &cmd) == EGO_PARSE_OK);
    CHECK(cmd.kind == EGO_CMD_EMOTION && cmd.intensity == 55);
    CHECK(ego_parse_host_command("EMOTION love", &cmd) == EGO_PARSE_OK && cmd.intensity == 100);

    CHECK(ego_parse_host_command("INTENSITY 400", &cmd) == EGO_PARSE_OK && cmd.intensity == 100);
    CHECK(ego_parse_host_command("LEVEL -3", &cmd) == EGO_PARSE_OK && cmd.intensity == 0);

    CHECK(ego_parse_host_command("GAZE 12 -9", &cmd) == EGO_PARSE_OK);
    CHECK(cmd.x == 8 && cmd.y == -6);
    CHECK(ego_parse_host_command("GAZE 3", &cmd) == EGO_PARSE_BAD_ARGS);

    CHECK(ego_parse_host_command("STATE SPEAKING", &cmd) == EGO_PARSE_OK && cmd.kind == EGO_CMD_STATE);
    CHECK(ego_parse_host_command("STATE NAP", &cmd) == EGO_PARSE_BAD_ARGS);
    CHECK(ego_parse_host_command("SCREEN STATUS", &cmd) == EGO_PARSE_OK);
    CHECK(ego_parse_host_command("SCREEN NOPE", &cmd) == EGO_PARSE_BAD_ARGS);

    CHECK(ego_parse_host_command("AUDIOHOST 192.168.1.7 4210 s3cret", &cmd) == EGO_PARSE_OK);
    CHECK(strcmp(cmd.ip, "192.168.1.7") == 0 && cmd.port == 4210);
    CHECK(strcmp(cmd.token, "s3cret") == 0);
    CHECK(ego_parse_host_command("AUDIOHOST 192.168.1.7", &cmd) == EGO_PARSE_BAD_ARGS);
    CHECK(ego_parse_host_command("AUDIOHOST 300.1.1.1 4210", &cmd) == EGO_PARSE_BAD_ARGS);
    CHECK(ego_parse_host_command("AUDIOHOST RELEASE", &cmd) == EGO_PARSE_OK);

    CHECK(ego_parse_host_command("SECURITY THRESHOLD 9", &cmd) == EGO_PARSE_OK && cmd.intensity == 9);
    CHECK(ego_parse_host_command("SECURITY THRESHOLD 0", &cmd) == EGO_PARSE_BAD_ARGS);
    CHECK(ego_parse_host_command("DANCE", &cmd) == EGO_PARSE_UNKNOWN);
    CHECK(ego_parse_host_command("", &cmd) == EGO_PARSE_EMPTY);

    char longcmd[200];
    memset(longcmd, 'x', sizeof(longcmd) - 1);
    longcmd[sizeof(longcmd) - 1] = '\0';
    CHECK(ego_parse_host_command(longcmd, &cmd) == EGO_PARSE_TOO_LONG);

    CHECK(ego_parse_host_command("WIFI home|hunter22", &cmd) != EGO_PARSE_OK);
    CHECK(ego_parse_serial_command("WIFI home|hunter22", &cmd) == EGO_PARSE_OK);
    CHECK(strcmp(cmd.text, "home") == 0 && strcmp(cmd.password, "hunter22") == 0);
    CHECK(ego_parse_serial_command("WIFI home|short", &cmd) == EGO_PARSE_BAD_ARGS);
    CHECK(ego_parse_serial_command("WIFI CLEAR", &cmd) == EGO_PARSE_OK);

    char wire[128];
    CHECK(ego_parse_host_command("GAZE -4 3", &cmd) == EGO_PARSE_OK);
    CHECK(ego_cmd_format(&cmd, wire, sizeof(wire)) > 0);
    CHECK(strcmp(wire, "GAZE -4 3") == 0);
}

static void test_binding(void) {
    ego_binding_t b;
    ego_binding_init(&b);
    ego_cmd_t cmd;
    CHECK(ego_binding_authorize(&b, "10.0.0.9", "FACE happy", &cmd) == EGO_VERDICT_DELIVER);

    CHECK(ego_binding_claim(&b, "192.168.1.7", 4210, "s3cret", false) == EGO_CLAIM_OK);
    CHECK(b.paired && strcmp(b.ip, "192.168.1.7") == 0);
    CHECK(ego_binding_authorize(&b, "10.0.0.9", "TTS ABORT", &cmd) == EGO_VERDICT_UNPAIRED_SENDER);
    CHECK(ego_binding_authorize(&b, "10.0.0.9", "PING", &cmd) == EGO_VERDICT_DELIVER);
    CHECK(ego_binding_authorize(&b, "192.168.1.7", "FACE love", &cmd) == EGO_VERDICT_MISSING_AUTH);
    CHECK(ego_binding_authorize(&b, "192.168.1.7", "AUTH s3cret FACE love", &cmd) == EGO_VERDICT_DELIVER);
    CHECK(strcmp(cmd.text, "love") == 0);
    CHECK(ego_binding_authorize(&b, "192.168.1.7", "AUTH wrong FACE love", &cmd) == EGO_VERDICT_BAD_TOKEN);
    CHECK(ego_binding_authorize(&b, "192.168.1.7", "AUTH", &cmd) == EGO_VERDICT_MISSING_AUTH);
    CHECK(ego_binding_authorize(&b, "192.168.1.7", "AUTH s3cret STATE NAP", &cmd) == EGO_VERDICT_MALFORMED);

    CHECK(ego_binding_claim(&b, "192.168.1.8", 4210, "other", false) == EGO_CLAIM_TOKEN_MISMATCH);
    CHECK(ego_binding_claim(&b, "192.168.1.8", 5000, "s3cret", true) == EGO_CLAIM_SPEAKER_BUSY);
    CHECK(ego_binding_claim(&b, "192.168.1.8", 5000, "s3cret", false) == EGO_CLAIM_OK);
    CHECK(b.port == 5000);

    ego_binding_release(&b);
    CHECK(!b.paired);
    CHECK(ego_binding_authorize(&b, "10.0.0.9", "STATE IDLE", &cmd) == EGO_VERDICT_DELIVER);
}

static void test_packets(void) {
    ego_mic_packet_t mic;
    memset(&mic, 0, sizeof(mic));
    mic.sequence = 7;
    mic.count = EGO_MIC_SAMPLES_PER_PACKET;
    for (int i = 0; i < EGO_MIC_SAMPLES_PER_PACKET; ++i) mic.samples[i] = (int16_t)((i - 80) * 100);
    uint8_t buf[8 + EGO_MIC_SAMPLES_PER_PACKET * 2];
    const size_t n = ego_mic_encode(&mic, buf, sizeof(buf));
    CHECK(n == sizeof(buf));
    CHECK(memcmp(buf, "EGA1", 4) == 0);
    ego_mic_packet_t back;
    CHECK(ego_mic_decode(buf, n, &back) == EGO_PKT_OK);
    CHECK(back.sequence == 7 && back.count == EGO_MIC_SAMPLES_PER_PACKET);
    CHECK(memcmp(back.samples, mic.samples, sizeof(mic.samples)) == 0);

    CHECK(ego_mic_decode(buf, 8, &back) == EGO_PKT_TOO_SHORT);
    uint8_t bad[16];
    memcpy(bad, buf, 16);
    bad[0] = 'X';
    CHECK(ego_mic_decode(bad, 16, &back) == EGO_PKT_BAD_MAGIC);
    uint8_t shortcount[12];
    memcpy(shortcount, buf, 8);
    shortcount[6] = 9;
    CHECK(ego_mic_decode(shortcount, 12, &back) == EGO_PKT_LENGTH_MISMATCH);

    ego_speaker_packet_t spk;
    memset(&spk, 0, sizeof(spk));
    spk.sequence = 3;
    spk.count = 4;
    spk.samples[0] = 0;
    spk.samples[1] = 255;
    spk.samples[2] = 128;
    spk.samples[3] = 7;
    uint8_t sbuf[8 + 4];
    CHECK(ego_speaker_encode(&spk, sbuf, sizeof(sbuf)) == sizeof(sbuf));
    CHECK(memcmp(sbuf, "EGT1", 4) == 0);
    ego_speaker_packet_t sback;
    CHECK(ego_speaker_decode(sbuf, sizeof(sbuf), &sback) == EGO_PKT_OK);
    CHECK(sback.sequence == 3 && sback.count == 4);
    CHECK(memcmp(sback.samples, spk.samples, 4) == 0);
    CHECK(ego_speaker_decode(buf, n, &sback) == EGO_PKT_BAD_MAGIC);

    mic.count = 3;
    mic.samples[0] = 10;
    mic.samples[1] = -300;
    mic.samples[2] = 40;
    CHECK(ego_mic_peak(&mic) == 300);

    char pong[96];
    CHECK(ego_pong_format(pong, sizeof(pong), "192.168.1.7", true, false, true) > 0);
    CHECK(strcmp(pong, "PONG EGO_ONE 0.9.0 192.168.1.7 MIC=1 SPK=0 SEC=1") == 0);
}

static void test_state_table(void) {
    ego_state_t state;
    CHECK(ego_state_parse("THINKING", &state) && state == EGO_STATE_THINKING);
    CHECK(strcmp(ego_state_expression(EGO_STATE_THINKING), "thinking") == 0);
    CHECK(ego_state_intensity(EGO_STATE_IDLE) == 82);
    CHECK(!ego_state_parse("NAP", &state));
    for (int i = EGO_STATE_BOOTING; i <= EGO_STATE_ERROR; ++i) {
        CHECK(ego_preset_find(ego_state_expression((ego_state_t)i)) >= 0);
    }
}

int main(void) {
    test_parsing();
    test_binding();
    test_packets();
    test_state_table();
    printf("test_proto: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
