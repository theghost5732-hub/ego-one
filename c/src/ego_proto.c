/* ego_proto.c - the EGO One wire protocol in portable C11 (see include/ego_proto.h). */
#include "ego_proto.h"
#include "ego_face.h" /* ego_state_t and the state<->expression table */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void copy_str(char *dst, size_t cap, const char *src) {
    if (cap == 0) return;
    size_t i = 0;
    for (; src && src[i] && i + 1 < cap; ++i) dst[i] = src[i];
    dst[i] = '\0';
}

static bool parse_two_ints(const char *text, int *a, int *b) {
    char *end = NULL;
    long first = strtol(text, &end, 10);
    if (end == text || *end != ' ') return false;
    while (*end == ' ') ++end;
    char *end2 = NULL;
    long second = strtol(end, &end2, 10);
    if (end2 == end || *end2 != '\0') return false;
    *a = (int)(first < -8 ? -8 : (first > 8 ? 8 : first));
    *b = (int)(second < -6 ? -6 : (second > 6 ? 6 : second));
    return true;
}

static bool looks_like_ipv4(const char *text) {
    int parts = 0;
    const char *p = text;
    while (*p) {
        int digits = 0;
        long value = 0;
        while (*p >= '0' && *p <= '9') { value = value * 10 + (*p - '0'); ++p; ++digits; }
        if (digits == 0 || digits > 3 || value > 255) return false;
        ++parts;
        if (*p == '.') { ++p; if (!*p) return false; }
        else if (*p) return false;
    }
    return parts == 4;
}

static ego_parse_result_t set_error(ego_cmd_t *out, const char *message) {
    out->kind = EGO_CMD_UNKNOWN;
    out->error = message;
    return EGO_PARSE_BAD_ARGS;
}

ego_parse_result_t ego_parse_host_command(const char *text, ego_cmd_t *out) {
    if (!out) return EGO_PARSE_BAD_ARGS;
    memset(out, 0, sizeof(*out));
    out->kind = EGO_CMD_NONE;
    if (!text || !*text) return EGO_PARSE_EMPTY;
    const size_t len = strlen(text);
    if (len > EGO_MAX_COMMAND_LEN) return EGO_PARSE_TOO_LONG;

    struct { const char *text; ego_cmd_kind_t kind; } exact[] = {
        {"AUDIOHOST RELEASE", EGO_CMD_AUDIOHOST_RELEASE},
        {"AUDIO START", EGO_CMD_AUDIO_START},
        {"AUDIO STOP", EGO_CMD_AUDIO_STOP},
        {"TTS START", EGO_CMD_TTS_START},
        {"TTS END", EGO_CMD_TTS_END},
        {"TTS ABORT", EGO_CMD_TTS_ABORT},
        {"SECURITY ON", EGO_CMD_SECURITY_ON},
        {"SECURITY OFF", EGO_CMD_SECURITY_OFF},
        {"SECURITY STATUS", EGO_CMD_SECURITY_STATUS},
        {"SECURITY RESET", EGO_CMD_SECURITY_RESET},
        {"PING", EGO_CMD_PING},
        {"INFO", EGO_CMD_INFO},
        {"HELP", EGO_CMD_HELP},
    };
    for (size_t i = 0; i < sizeof(exact) / sizeof(exact[0]); ++i) {
        if (strcmp(text, exact[i].text) == 0) { out->kind = exact[i].kind; return EGO_PARSE_OK; }
    }

    if (strncmp(text, "FACE ", 5) == 0) {
        out->kind = EGO_CMD_FACE;
        copy_str(out->text, sizeof(out->text), text + 5);
        return EGO_PARSE_OK;
    }
    if (strncmp(text, "EMOTION ", 8) == 0) {
        char name[40] = {0};
        int intensity = 100;
        const int fields = sscanf(text + 8, "%39s %d", name, &intensity);
        if (fields < 1) return set_error(out, "ERR unknown emotion");
        out->kind = EGO_CMD_EMOTION;
        copy_str(out->text, sizeof(out->text), name);
        out->intensity = fields >= 2 ? (intensity < 0 ? 0 : (intensity > 100 ? 100 : intensity)) : 100;
        return EGO_PARSE_OK;
    }
    if (strncmp(text, "INTENSITY ", 10) == 0) {
        char *end = NULL;
        const long v = strtol(text + 10, &end, 10);
        if (end == text + 10) return set_error(out, "ERR use INTENSITY <0-100>");
        out->kind = EGO_CMD_INTENSITY;
        out->intensity = (int)(v < 0 ? 0 : (v > 100 ? 100 : v));
        return EGO_PARSE_OK;
    }
    if (strncmp(text, "GAZE ", 5) == 0) {
        int x = 0, y = 0;
        if (!parse_two_ints(text + 5, &x, &y)) return set_error(out, "ERR use GAZE <x -8..8> <y -6..6>");
        out->kind = EGO_CMD_GAZE;
        out->x = x;
        out->y = y;
        return EGO_PARSE_OK;
    }
    if (strncmp(text, "LEVEL ", 6) == 0) {
        char *end = NULL;
        const long v = strtol(text + 6, &end, 10);
        if (end == text + 6) return set_error(out, "ERR use LEVEL <0-100>");
        out->kind = EGO_CMD_LEVEL;
        out->intensity = (int)(v < 0 ? 0 : (v > 100 ? 100 : v));
        return EGO_PARSE_OK;
    }
    if (strncmp(text, "STATE ", 6) == 0) {
        ego_state_t state;
        if (!ego_state_parse(text + 6, &state)) return set_error(out, "ERR unknown state");
        out->kind = EGO_CMD_STATE;
        copy_str(out->text, sizeof(out->text), ego_state_wire(state));
        return EGO_PARSE_OK;
    }
    if (strncmp(text, "SCREEN ", 7) == 0) {
        const char *name = text + 7;
        if (strcmp(name, "FACE") && strcmp(name, "CLOCK") && strcmp(name, "STATUS") &&
            strcmp(name, "MEDIA")) {
            return set_error(out, "ERR unknown screen");
        }
        out->kind = EGO_CMD_SCREEN;
        copy_str(out->text, sizeof(out->text), name);
        return EGO_PARSE_OK;
    }
    if (strncmp(text, "AUDIOHOST ", 10) == 0) {
        char ip[16] = {0}, token[24] = {0};
        int port = EGO_UDP_PORT;
        const int fields = sscanf(text + 10, "%15s %d %23s", ip, &port, token);
        if (fields < 2 || port < 1 || port > 65535 || !looks_like_ipv4(ip)) {
            return set_error(out, "ERR use AUDIOHOST <IPv4> <port> [token]");
        }
        out->kind = EGO_CMD_AUDIOHOST;
        copy_str(out->ip, sizeof(out->ip), ip);
        out->port = port;
        copy_str(out->token, sizeof(out->token), token);
        return EGO_PARSE_OK;
    }
    if (strncmp(text, "SECURITY THRESHOLD ", 19) == 0) {
        char *end = NULL;
        const long v = strtol(text + 19, &end, 10);
        if (end == text + 19 || v < 1 || v > 100) return set_error(out, "ERR threshold range is 1..100");
        out->kind = EGO_CMD_SECURITY_THRESHOLD;
        out->intensity = (int)v;
        return EGO_PARSE_OK;
    }
    out->kind = EGO_CMD_UNKNOWN;
    copy_str(out->text, sizeof(out->text), text);
    return EGO_PARSE_UNKNOWN;
}

ego_parse_result_t ego_parse_serial_command(const char *text, ego_cmd_t *out) {
    if (!out) return EGO_PARSE_BAD_ARGS;
    if (text && strncmp(text, "WIFI ", 5) == 0) {
        const char *rest = text + 5;
        memset(out, 0, sizeof(*out));
        if (strcmp(rest, "CLEAR") == 0) { out->kind = EGO_CMD_WIFI_CLEAR; return EGO_PARSE_OK; }
        const char *bar = strchr(rest, '|');
        if (!bar || bar == rest || strlen(bar + 1) < 8) {
            return set_error(out, "ERR use WIFI <ssid>|<password> (password min 8 chars)");
        }
        out->kind = EGO_CMD_WIFI;
        const size_t ssid_len = (size_t)(bar - rest);
        size_t i = 0;
        for (; i < ssid_len && i + 1 < sizeof(out->text); ++i) out->text[i] = rest[i];
        out->text[i] = '\0';
        copy_str(out->password, sizeof(out->password), bar + 1);
        return EGO_PARSE_OK;
    }
    return ego_parse_host_command(text, out);
}

int ego_cmd_format(const ego_cmd_t *cmd, char *out, size_t cap) {
    if (!cmd || !out || cap == 0) return -1;
    int n = -1;
    switch (cmd->kind) {
    case EGO_CMD_FACE: n = snprintf(out, cap, "FACE %s", cmd->text); break;
    case EGO_CMD_EMOTION: n = snprintf(out, cap, "EMOTION %s %d", cmd->text, cmd->intensity); break;
    case EGO_CMD_INTENSITY: n = snprintf(out, cap, "INTENSITY %d", cmd->intensity); break;
    case EGO_CMD_GAZE: n = snprintf(out, cap, "GAZE %d %d", cmd->x, cmd->y); break;
    case EGO_CMD_LEVEL: n = snprintf(out, cap, "LEVEL %d", cmd->intensity); break;
    case EGO_CMD_STATE: n = snprintf(out, cap, "STATE %s", cmd->text); break;
    case EGO_CMD_SCREEN: n = snprintf(out, cap, "SCREEN %s", cmd->text); break;
    case EGO_CMD_AUDIOHOST:
        n = cmd->token[0] ? snprintf(out, cap, "AUDIOHOST %s %d %s", cmd->ip, cmd->port, cmd->token)
                          : snprintf(out, cap, "AUDIOHOST %s %d", cmd->ip, cmd->port);
        break;
    case EGO_CMD_AUDIOHOST_RELEASE: n = snprintf(out, cap, "AUDIOHOST RELEASE"); break;
    case EGO_CMD_AUDIO_START: n = snprintf(out, cap, "AUDIO START"); break;
    case EGO_CMD_AUDIO_STOP: n = snprintf(out, cap, "AUDIO STOP"); break;
    case EGO_CMD_TTS_START: n = snprintf(out, cap, "TTS START"); break;
    case EGO_CMD_TTS_END: n = snprintf(out, cap, "TTS END"); break;
    case EGO_CMD_TTS_ABORT: n = snprintf(out, cap, "TTS ABORT"); break;
    case EGO_CMD_SECURITY_ON: n = snprintf(out, cap, "SECURITY ON"); break;
    case EGO_CMD_SECURITY_OFF: n = snprintf(out, cap, "SECURITY OFF"); break;
    case EGO_CMD_SECURITY_STATUS: n = snprintf(out, cap, "SECURITY STATUS"); break;
    case EGO_CMD_SECURITY_RESET: n = snprintf(out, cap, "SECURITY RESET"); break;
    case EGO_CMD_SECURITY_THRESHOLD: n = snprintf(out, cap, "SECURITY THRESHOLD %d", cmd->intensity); break;
    case EGO_CMD_WIFI: n = snprintf(out, cap, "WIFI %s|%s", cmd->text, cmd->password); break;
    case EGO_CMD_WIFI_CLEAR: n = snprintf(out, cap, "WIFI CLEAR"); break;
    case EGO_CMD_PING: n = snprintf(out, cap, "PING"); break;
    case EGO_CMD_INFO: n = snprintf(out, cap, "INFO"); break;
    case EGO_CMD_HELP: n = snprintf(out, cap, "HELP"); break;
    default: return -1;
    }
    if (n < 0 || (size_t)n >= cap) return -1;
    return n;
}

/* ------------------------------ pairing ------------------------------ */
void ego_binding_init(ego_binding_t *b) {
    memset(b, 0, sizeof(*b));
    b->port = EGO_UDP_PORT;
}

static bool binding_has_token(const ego_binding_t *b) { return b->has_token && b->token[0]; }

ego_verdict_t ego_binding_authorize(const ego_binding_t *b, const char *source_ip,
                                    const char *text, ego_cmd_t *out) {
    if (!b || !text) return EGO_VERDICT_MALFORMED;
    if (b->paired && strcmp(b->ip, source_ip) != 0 && strcmp(text, "PING") != 0) {
        return EGO_VERDICT_UNPAIRED_SENDER;
    }
    const char *command = text;
    if (binding_has_token(b)) {
        if (strncmp(text, "AUTH ", 5) == 0) {
            const char *token = text + 5;
            const char *space = strchr(token, ' ');
            if (!space) return EGO_VERDICT_BAD_TOKEN;
            const size_t token_len = (size_t)(space - token);
            if (token_len != strlen(b->token) || strncmp(token, b->token, token_len) != 0) {
                return EGO_VERDICT_BAD_TOKEN;
            }
            command = space + 1;
        } else if (strncmp(text, "AUDIOHOST ", 10) == 0 || strcmp(text, "PING") == 0) {
            command = text;
        } else {
            return EGO_VERDICT_MISSING_AUTH;
        }
    }
    ego_cmd_t parsed;
    const ego_parse_result_t result = ego_parse_host_command(command, &parsed);
    if (result != EGO_PARSE_OK) return EGO_VERDICT_MALFORMED;
    if (out) *out = parsed;
    return EGO_VERDICT_DELIVER;
}

ego_claim_result_t ego_binding_claim(ego_binding_t *b, const char *ip, int port,
                                     const char *token, bool speaker_active) {
    if (!b || !ip) return EGO_CLAIM_MALFORMED;
    if (speaker_active) return EGO_CLAIM_SPEAKER_BUSY;
    const char *presented = token ? token : "";
    if (binding_has_token(b) && strcmp(presented, b->token) != 0) return EGO_CLAIM_TOKEN_MISMATCH;
    if (port < 1 || port > 65535 || !looks_like_ipv4(ip)) return EGO_CLAIM_MALFORMED;
    b->paired = true;
    copy_str(b->ip, sizeof(b->ip), ip);
    b->port = port;
    b->has_token = presented[0] != '\0';
    copy_str(b->token, sizeof(b->token), presented);
    return EGO_CLAIM_OK;
}

void ego_binding_release(ego_binding_t *b) {
    memset(b, 0, sizeof(*b));
    b->port = EGO_UDP_PORT;
}

/* ------------------------------ packets ------------------------------ */
size_t ego_mic_encode(const ego_mic_packet_t *pkt, uint8_t *out, size_t cap) {
    if (!pkt || !out) return 0;
    const size_t need = 8 + (size_t)pkt->count * 2;
    if (cap < need) return 0;
    out[0] = 'E'; out[1] = 'G'; out[2] = 'A'; out[3] = '1';
    out[4] = (uint8_t)(pkt->sequence & 0xFF);
    out[5] = (uint8_t)(pkt->sequence >> 8);
    out[6] = (uint8_t)(pkt->count & 0xFF);
    out[7] = (uint8_t)(pkt->count >> 8);
    for (uint16_t i = 0; i < pkt->count; ++i) {
        out[8 + i * 2] = (uint8_t)((uint16_t)pkt->samples[i] & 0xFF);
        out[9 + i * 2] = (uint8_t)((uint16_t)pkt->samples[i] >> 8);
    }
    return need;
}

ego_pkt_result_t ego_mic_decode(const uint8_t *data, size_t len, ego_mic_packet_t *out) {
    if (!data || len < 9) return EGO_PKT_TOO_SHORT;
    if (memcmp(data, "EGA1", 4) != 0) return EGO_PKT_BAD_MAGIC;
    const uint16_t sequence = (uint16_t)(data[4] | (data[5] << 8));
    const uint16_t count = (uint16_t)(data[6] | (data[7] << 8));
    if ((size_t)count * 2 > len - 8) return EGO_PKT_LENGTH_MISMATCH;
    if (count > EGO_MIC_SAMPLES_PER_PACKET) return EGO_PKT_LENGTH_MISMATCH;
    memset(out, 0, sizeof(*out));
    out->sequence = sequence;
    out->count = count;
    for (uint16_t i = 0; i < count; ++i) {
        out->samples[i] = (int16_t)((uint16_t)data[8 + i * 2] | ((uint16_t)data[9 + i * 2] << 8));
    }
    return EGO_PKT_OK;
}

size_t ego_speaker_encode(const ego_speaker_packet_t *pkt, uint8_t *out, size_t cap) {
    if (!pkt || !out) return 0;
    const size_t need = 8 + (size_t)pkt->count;
    if (cap < need) return 0;
    out[0] = 'E'; out[1] = 'G'; out[2] = 'T'; out[3] = '1';
    out[4] = (uint8_t)(pkt->sequence & 0xFF);
    out[5] = (uint8_t)(pkt->sequence >> 8);
    out[6] = (uint8_t)(pkt->count & 0xFF);
    out[7] = (uint8_t)(pkt->count >> 8);
    memcpy(out + 8, pkt->samples, pkt->count);
    return need;
}

ego_pkt_result_t ego_speaker_decode(const uint8_t *data, size_t len, ego_speaker_packet_t *out) {
    if (!data || len < 9) return EGO_PKT_TOO_SHORT;
    if (memcmp(data, "EGT1", 4) != 0) return EGO_PKT_BAD_MAGIC;
    const uint16_t sequence = (uint16_t)(data[4] | (data[5] << 8));
    const uint16_t count = (uint16_t)(data[6] | (data[7] << 8));
    if ((size_t)count > len - 8) return EGO_PKT_LENGTH_MISMATCH;
    if (count > EGO_SPEAKER_SAMPLES_PER_PACKET) return EGO_PKT_LENGTH_MISMATCH;
    memset(out, 0, sizeof(*out));
    out->sequence = sequence;
    out->count = count;
    memcpy(out->samples, data + 8, count);
    return EGO_PKT_OK;
}

uint16_t ego_mic_peak(const ego_mic_packet_t *pkt) {
    uint16_t peak = 0;
    if (!pkt) return 0;
    for (uint16_t i = 0; i < pkt->count; ++i) {
        const int v = pkt->samples[i];
        const uint16_t mag = (uint16_t)(v < 0 ? -v : v);
        if (mag > peak) peak = mag;
    }
    return peak;
}

int ego_pong_format(char *out, size_t cap, const char *ip, bool mic, bool spk, bool sec) {
    return snprintf(out, cap, "PONG EGO_ONE %s %s MIC=%d SPK=%d SEC=%d", EGO_FIRMWARE_VERSION,
                    ip ? ip : "0.0.0.0", mic ? 1 : 0, spk ? 1 : 0, sec ? 1 : 0);
}
