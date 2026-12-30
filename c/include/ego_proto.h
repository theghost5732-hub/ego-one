/* ego_proto.h - the EGO One wire protocol in portable C11.
 *
 * Mirrors firmware/EGO_One_Alpha_v0_9_0: the text command grammar, the host
 * pairing/token rules, and the two UDP packet formats (EGA1 mic, EGT1 speaker).
 * No Arduino headers: this is meant to be linked into host tools and into the
 * firmware itself.
 */
#ifndef EGO_PROTO_H
#define EGO_PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define EGO_UDP_PORT 4210
#define EGO_SPEAKER_UDP_PORT 4211
#define EGO_MAX_COMMAND_LEN 127
#define EGO_MAX_TOKEN_LEN 23
#define EGO_MAX_IP_LEN 15
#define EGO_MIC_SAMPLES_PER_PACKET 160
#define EGO_SPEAKER_SAMPLES_PER_PACKET 320
#define EGO_FIRMWARE_VERSION "0.9.0"

typedef enum {
    EGO_CMD_NONE = 0,
    EGO_CMD_FACE,
    EGO_CMD_EMOTION,
    EGO_CMD_INTENSITY,
    EGO_CMD_GAZE,
    EGO_CMD_LEVEL,
    EGO_CMD_STATE,
    EGO_CMD_SCREEN,
    EGO_CMD_AUDIOHOST,
    EGO_CMD_AUDIOHOST_RELEASE,
    EGO_CMD_AUDIO_START,
    EGO_CMD_AUDIO_STOP,
    EGO_CMD_TTS_START,
    EGO_CMD_TTS_END,
    EGO_CMD_TTS_ABORT,
    EGO_CMD_SECURITY_ON,
    EGO_CMD_SECURITY_OFF,
    EGO_CMD_SECURITY_STATUS,
    EGO_CMD_SECURITY_RESET,
    EGO_CMD_SECURITY_THRESHOLD,
    EGO_CMD_WIFI,
    EGO_CMD_WIFI_CLEAR,
    EGO_CMD_PING,
    EGO_CMD_INFO,
    EGO_CMD_HELP,
    EGO_CMD_UNKNOWN
} ego_cmd_kind_t;

typedef struct {
    ego_cmd_kind_t kind;
    char text[64];   /* face/emotion/state/screen name, or ssid */
    int intensity;   /* EMOTION/INTENSITY/LEVEL/THRESHOLD */
    int x;           /* GAZE */
    int y;
    char ip[EGO_MAX_IP_LEN + 1];
    int port;
    char token[EGO_MAX_TOKEN_LEN + 1];
    char password[65];
    const char *error; /* static string, NULL when the parse succeeded */
} ego_cmd_t;

typedef enum {
    EGO_PARSE_OK = 0,
    EGO_PARSE_EMPTY,
    EGO_PARSE_TOO_LONG,
    EGO_PARSE_UNKNOWN,
    EGO_PARSE_BAD_ARGS
} ego_parse_result_t;

ego_parse_result_t ego_parse_host_command(const char *text, ego_cmd_t *out);
ego_parse_result_t ego_parse_serial_command(const char *text, ego_cmd_t *out);
/* Canonical wire text; returns characters written or -1 when the buffer is small. */
int ego_cmd_format(const ego_cmd_t *cmd, char *out, size_t cap);

/* --- pairing / auth ---------------------------------------------------- */
typedef struct {
    bool paired;
    char ip[EGO_MAX_IP_LEN + 1];
    int port;
    bool has_token;
    char token[EGO_MAX_TOKEN_LEN + 1];
} ego_binding_t;

typedef enum {
    EGO_VERDICT_DELIVER = 0,
    EGO_VERDICT_UNPAIRED_SENDER,
    EGO_VERDICT_MISSING_AUTH,
    EGO_VERDICT_BAD_TOKEN,
    EGO_VERDICT_MALFORMED
} ego_verdict_t;

void ego_binding_init(ego_binding_t *b);
/* Decide what to do with one datagram. Fills `out` only on EGO_VERDICT_DELIVER. */
ego_verdict_t ego_binding_authorize(const ego_binding_t *b, const char *source_ip,
                                    const char *text, ego_cmd_t *out);
typedef enum {
    EGO_CLAIM_OK = 0,
    EGO_CLAIM_TOKEN_MISMATCH,
    EGO_CLAIM_SPEAKER_BUSY,
    EGO_CLAIM_MALFORMED
} ego_claim_result_t;
ego_claim_result_t ego_binding_claim(ego_binding_t *b, const char *ip, int port,
                                     const char *token, bool speaker_active);
void ego_binding_release(ego_binding_t *b);

/* --- packets ----------------------------------------------------------- */
typedef struct {
    uint16_t sequence;
    uint16_t count;
    int16_t samples[EGO_MIC_SAMPLES_PER_PACKET];
} ego_mic_packet_t;

typedef struct {
    uint16_t sequence;
    uint16_t count;
    uint8_t samples[EGO_SPEAKER_SAMPLES_PER_PACKET];
} ego_speaker_packet_t;

typedef enum {
    EGO_PKT_OK = 0,
    EGO_PKT_TOO_SHORT,
    EGO_PKT_BAD_MAGIC,
    EGO_PKT_LENGTH_MISMATCH
} ego_pkt_result_t;

/* Encoders return bytes written (0 when the buffer is too small). */
size_t ego_mic_encode(const ego_mic_packet_t *pkt, uint8_t *out, size_t cap);
ego_pkt_result_t ego_mic_decode(const uint8_t *data, size_t len, ego_mic_packet_t *out);
size_t ego_speaker_encode(const ego_speaker_packet_t *pkt, uint8_t *out, size_t cap);
ego_pkt_result_t ego_speaker_decode(const uint8_t *data, size_t len, ego_speaker_packet_t *out);
uint16_t ego_mic_peak(const ego_mic_packet_t *pkt);

/* --- PING reply -------------------------------------------------------- */
int ego_pong_format(char *out, size_t cap, const char *ip, bool mic, bool spk, bool sec);

#endif /* EGO_PROTO_H */
