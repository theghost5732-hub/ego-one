/*
  EGO ONE firmware v1.7.0

  v1.7.0 (the external security review):
    - the microphone stream is encrypted and authenticated: AUDIO OPEN/AUDIOKEY
      handshake, ChaCha20-Poly1305 per frame, fresh 64-bit counter per direction
    - commands and control can travel over mutual TLS to the bridge (LINK ON)
    - the sensitive half of the serial console needs SERIAL AUTH <token>
    - the replay floor is saved on every command in a two-slot CRC record, and
      the boot epoch is inside every AUTH2 MAC
    - display and speaker tags are 128 bits
    - token buckets bound what a flood costs; STATUS reports rate_dropped
    - SECURE reports flash encryption, secure boot and NVS encryption state
  Single-file modular firmware, specialist workstreams integrated.

  v1.5.2 (hotfix after the 1.5.1 code review):
    - AUTH2 <nonce> <hmac> <command>: the pairing token never crosses the
      network (firmware, dashboard bridge and Android app changed together)
    - AUDIOHOST stores the host address again (audio was unreachable)
    - the replay floor is read from NVS before Preferences is closed
    - lockout is per source address, so a stranger cannot lock the owner out
    - TOKEN ROTATE actually rotates; the OTA download stops at the signed size

  v1.4.0 (this version):
    - ego_core: bounded command parser, SHA-256/HMAC, JSON writer, provider
      router, timers, mood engine, gesture classifier, session lockout
    - pairing token from esp_random in NVS; AUTH2 on every network command
    - signed OTA (RSA-2048) with 90 s probation rollback
    - MQTT and WebSocket over TLS with exponential backoff
    - mDNS (ego-one.local), heartbeat fields, token-gated Wi-Fi provisioning
    - real clock over NTP in Cairo time (EET-2, no DST), unsynced indicator

  v0.9.0 face update:
    - All 50 expression presets retuned with a wider parameter spread so they
      read as clearly distinct on the 128x64 OLED
    - furious now uses an angry OPEN mouth (was GRIN: looked like smiling)
    - wink_left / wink_right now fully close the eye (blink-style lines)
    - love draws heart-shaped eyes (drawHeart helper)
    - Smoother look: pill-shaped eyes (max corner radius), ellipse-arc
      smile/frown curves instead of straight line segments
    - SMALL_SMILE is now a shorter, shallower arc than SMILE;
      NEUTRAL is a short line, FLAT a longer line (were identical pairs)
    - WAVE mouth uses two soft arcs instead of zigzag line segments
    - Softer motion: slower transition easing (115 -> 180 ms tau),
      longer natural blink (170 -> 220 ms)
    - Note: a 1-bit OLED has no anti-aliasing; smoothness comes from
      arcs, maximum corner radii and slower motion, not shading

  v0.8.3 review fixes (Arduino-ESP32 core 2.0.17 verified build):
    - P0: remove i2s_wait_tx_done (not in legacy I2S API of core 2.0.17);
      speaker drain now uses time-based playback tracking instead
    - Speaker stream watchdog: idle timeout and max session length recover
      the DAC when TTS END is lost or the host dies mid-stream
    - Faster no-packet END handling so the host can resume the mic promptly
    - Speaker PCM rejects duplicate/late sequence numbers (wrap-safe)
    - UDP control pairing: AUDIOHOST binds host IP + token; commands and
      media/speaker packets from other LAN sources are rejected
    - Mic I2S pins: mck_io_num explicitly I2S_PIN_NO_CHANGE (no MCLK on GPIO0)
    - Wi-Fi loss stops the microphone too; on reconnect the device announces
      itself to the bound host so the host re-sends AUDIOHOST
    - Firmware version metadata aligned with the delivery (0.8.x)

  v0.7.1 audit fixes:
    - Replace mixed-integral max/min usage with strongly typed helpers
    - Follow ESP-IDF legacy I2S lifecycle: driver_install starts the peripheral
    - Explicitly route the built-in DAC output pads before enabling GPIO25
    - Target Arduino-ESP32 Core 2.0.17 (ESP-IDF 4.4.7)

  v0.7 additions:
    - Optional passive Wi-Fi management-frame monitor for deauth/disassoc burst alerts
    - Security monitor is receive-only, management-frame-only, current-channel-only
    - Security monitor auto-pauses during mic capture and speaker playback
    - Runtime security threshold/status/reset controls

  v0.6 additions:
    - Drain queued microphone DMA frames each main-loop pass to avoid 10 ms frame loss
    - Capture packet diagnostics and more explicit startup/teardown behavior
    - Firmware metadata and host compatibility checks

  v0.5 additions:
    - Host-to-device TTS playback on the classic ESP32 internal DAC (GPIO25)
    - Separate I2S0 DAC output and I2S1 INMP441 microphone capture
    - UDP speaker stream on port 4211 with sequence and packet validation
    - Mouth animation level derived from received playback amplitude

  v0.2 additions:
    - Frame-rate independent facial transitions and emotion intensity
    - Idle gaze wandering, manual gaze control, natural/double blinking
    - Speech-mouth animation level input
    - Non-blocking Wi-Fi reconnect and persisted credentials
    - UDP command channel on port 4210
    - Legacy 1025-byte XBM HUD frame support (type 0 player / type 1 lyrics)
    - Expanded diagnostics and safer command parsing
    - Optional INMP441 microphone capture and framed UDP PCM streaming

  Still not implemented:
    - External I2S amplifier/DAC backend (not assumed)
    - Camera, motors, Spotify, and desktop action skills
    - No deauthentication transmitter, RF jammer, or Wi-Fi interference capability

  Required Arduino library: U8g2
  ESP32 core: classic ESP32 Arduino core with WiFi/Preferences support
*/

#include <Arduino.h>
#include <Wire.h>
#include <U8g2lib.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <Preferences.h>
#include <math.h>
#include <driver/i2s.h>
#include <esp_wifi.h>
#include <esp_flash_encrypt.h>
#include <esp_secure_boot.h>
#include <freertos/FreeRTOS.h>
#include "ego_core.h"
#include "ego_ota.h"
#include "ego_auth.h"
#include "ego_audit.h"
#include "ego_obd.h"
#include "ego_pairing.h"
#include "ego_stream.h"
#include "ego_audio.h"
#include <HTTPClient.h>
#include <Update.h>
#include <esp_ota_ops.h>
#include <ESPmDNS.h>
#include <mbedtls/pk.h>
#include <WiFiClientSecure.h>
#include "ego_mqtt.h"
#include "ego_ws.h"
#include "ego_link.h"
#include "ego_serial.h"
#include "ego_nvs.h"
#include "ego_limits.h"

#if __has_include("secrets.h")
#include "secrets.h"
#endif
#ifndef EGO_MQTT_ENABLED
#define EGO_MQTT_ENABLED 0
#endif
#if !EGO_MQTT_ENABLED
// No secrets.h: the firmware still builds and MQTT simply stays off.
#define EGO_MQTT_HOST ""
#define EGO_MQTT_PORT 0
#define EGO_MQTT_USER ""
#define EGO_MQTT_PASSWORD ""
static const char EGO_MQTT_ROOT_CA[] = "";
#endif
#ifndef EGO_WS_ENABLED
#define EGO_WS_ENABLED 0
#endif
// v1.5.2: the WebSocket client used to verify the host with the *MQTT broker's*
// root CA, which is a different server. It now has its own CA and falls back to
// the MQTT one only when you leave it undefined, which is the old behaviour.
#ifndef EGO_WS_ROOT_CA
#define EGO_WS_ROOT_CA EGO_MQTT_ROOT_CA
#endif
#if !EGO_WS_ENABLED
#define EGO_WS_HOST ""
#define EGO_WS_PORT 0
#define EGO_WS_PATH "/robot"
#define EGO_WS_USER ""
#define EGO_WS_PASSWORD ""
#endif

// v1.7.0: the TLS control link (EGO-SEC-004). Commands and control travel over
// mutual TLS to the owner's bridge instead of a plain UDP datagram. Without
// secrets.h the link stays off and the UDP channel is what you have.
#ifndef EGO_LINK_ENABLED
#define EGO_LINK_ENABLED 0
#endif
#if !EGO_LINK_ENABLED
#define EGO_LINK_HOST ""
#define EGO_LINK_PORT 4243
static const char EGO_LINK_ROOT_CA[] = "";
static const char EGO_LINK_CLIENT_CERT[] = "";
static const char EGO_LINK_CLIENT_KEY[] = "";
#endif

// Face engine: expressions, animation and the 1-bit rasterizer.
// Compiled from the same src/ego_faces.cpp that the host preview tool uses.
#if __has_include("src/ego_faces.h")
#include "src/ego_faces.h"
#else
// Wokwi's browser editor puts extra files in the project root.
#include "ego_faces.h"
#endif

// ----------------------------- Hardware map -----------------------------
static constexpr uint8_t PIN_I2C_SDA = 21;
static constexpr uint8_t PIN_I2C_SCL = 22;
static constexpr uint8_t PIN_TOUCH   = 4;
static constexpr uint16_t UDP_PORT   = 4210;
static constexpr uint16_t SPEAKER_UDP_PORT = 4211;
static constexpr char FIRMWARE_VERSION[] = "1.7.0";
static constexpr size_t MEDIA_FRAME_BYTES = 1024; // 128x64 monochrome XBM
// Audio capture is opt-in at runtime: AUDIO START / AUDIO STOP.
static constexpr i2s_port_t MIC_I2S_PORT = I2S_NUM_1;
static constexpr i2s_port_t SPEAKER_I2S_PORT = I2S_NUM_0;
static constexpr uint32_t SPEAKER_SAMPLE_RATE = 16000;
static constexpr size_t SPEAKER_SAMPLES_PER_PACKET = 320;
static constexpr uint8_t PIN_MIC_BCLK = 32;
static constexpr uint8_t PIN_MIC_WS = 33;
static constexpr uint8_t PIN_MIC_SD = 34;
static constexpr uint32_t MIC_SAMPLE_RATE = 16000;
static constexpr size_t MIC_SAMPLES_PER_PACKET = 160;

// ------------------------------- Constants -------------------------------
static constexpr uint16_t DISPLAY_FPS_MS       = 33;   // ~30 FPS
static constexpr uint16_t BLINK_DURATION_MS   = 220;
static constexpr uint16_t LONG_PRESS_MS        = 750;
static constexpr uint16_t DOUBLE_TAP_MS        = 330;
static constexpr uint16_t TOUCH_DEBOUNCE_MS    = 35;
static constexpr uint16_t WIFI_RETRY_MS        = 12000;
static constexpr uint16_t GAZE_MIN_INTERVAL_MS = 1800;
static constexpr uint16_t GAZE_MAX_INTERVAL_MS = 4200;
static constexpr uint16_t MANUAL_GAZE_HOLD_MS  = 2400;
static constexpr uint16_t WINK_DURATION_MS     = 950;

// Full-buffer U8g2 driver for 128x64 SSD1306 I2C OLED.
U8G2_SSD1306_128X64_NONAME_F_HW_I2C u8g2(U8G2_R0, U8X8_PIN_NONE);

// ------------------------------- Data types ------------------------------
enum class EgoState : uint8_t {
  BOOTING,
  IDLE,
  LISTENING,
  THINKING,
  SPEAKING,
  FOCUS,
  MUSIC,
  OFFLINE,
  ERROR_STATE
};

enum class ScreenMode : uint8_t {
  FACE,
  CLOCK,
  STATUS,
  MEDIA
};

// The expression library, the animation and the rasterizer live in
// src/ego_faces.cpp. This sketch only drives them.
static constexpr uint8_t EXPRESSION_COUNT = ego::faces::kExpressionCount;

// Preset name, owned by the face engine.
static inline const char* expressionName(uint8_t index) { return ego::faces::expressionName(index); }

// ------------------------------- Runtime ---------------------------------
EgoState currentState = EgoState::BOOTING;
ScreenMode currentScreen = ScreenMode::FACE;
uint32_t lastFrameAt = 0;
uint32_t lastAnimationAt = 0;
bool touchRawLast = false;
bool touchStable = false;
bool touchLongSent = false;
uint32_t touchChangedAt = 0;
uint32_t touchPressedAt = 0;
uint32_t lastTapAt = 0;
bool waitingSecondTap = false;
uint32_t bootAt = 0;

// The face engine keeps its own animation state; the sketch only mirrors the
// current expression index for STATUS/INFO output.
static uint8_t currentExpression = 0;
static uint8_t faceFrame[ego::faces::kFrameBytes];

// Optional PC bridge. No Wi-Fi credentials are compiled into the firmware.
WiFiUDP udp;
WiFiUDP speakerUdp;
Preferences preferences;
bool wifiConfigured = false;
bool wifiStarted = false;
bool udpStarted = false;
bool speakerUdpStarted = false;
bool wifiWasConnected = false;
uint32_t nextWifiAttemptAt = 0;
uint8_t mediaFrame[MEDIA_FRAME_BYTES];
uint8_t mediaFrameType = 0;
IPAddress audioHostIp;
uint16_t audioHostPort = UDP_PORT;
bool audioCaptureEnabled = false;
bool audioI2sReady = false;
uint16_t audioSequence = 0;
uint32_t audioPacketsSent = 0;
uint32_t audioPacketsDropped = 0;
// Pairing and command authorization. Both live in portable modules so the code
// that runs here is the code the PC tests exercise (tests/test_auth.cpp).
// Pairing now needs a code shown on this display, and every network command
// needs "AUTH2 <nonce> <hmac> <command>": the pairing token itself never
// crosses the network (v1.5.2).
ego::auth::LanAuth lanAuth;
ego::pairing::Manager pairing;
// Lockout is per source address, not global: five wrong lines from a stranger
// on the LAN must not lock the owner out of their own robot. LanAuth's own
// global lockout is disabled below; these three tables do the work.
static ego::auth::SourceLimiter udpLimiter;
// EGO-SEC-006: the sensitive half of the USB console needs the pairing token.
ego::serial::Guard serialGuard;
// EGO-SEC-005: what a flood is allowed to cost. Commands, display frames and
// speaker packets each get their own bucket, so a flood on one channel cannot
// starve the others; the session table caps how many audio/link peers the device
// tracks at once.
ego::limits::TokenBucket udpCommandBucket;
ego::limits::TokenBucket mediaBucket;
ego::limits::TokenBucket speakerBucket;
ego::limits::SessionTable audioSessions;
// EGO-SEC-008: the replay floors and the boot epoch live in two alternating
// records, so a power cut in the middle of a write cannot roll either back.
ego::nvs::DualSlotStore durableState;
uint32_t egoBootEpoch = 0;

static bool egoWriteDurableSlot(void* context, uint8_t slot, const uint8_t* data,
                                size_t length) {
  (void)context;
  Preferences prefs;
  if (!prefs.begin("ego-state", false)) return false;
  const char* key = (slot == 0) ? "slotA" : "slotB";
  const size_t written = prefs.putBytes(key, data, length);
  prefs.end();
  return written == length;
}

// One record holds "<epoch>|<client:nonce,...>", the same floors text
// LanAuth::exportFloors produces.
static void egoSaveDurableState() {
  char floors[80];
  const size_t floorsLength = lanAuth.exportFloors(floors, sizeof(floors));
  char payload[ego::nvs::kPayloadMax];
  const int length = snprintf(payload, sizeof(payload), "%lu|%s",
                              (unsigned long)egoBootEpoch,
                              floorsLength > 0 ? floors : "");
  if (length <= 0 || (size_t)length >= sizeof(payload)) return;
  durableState.save(egoWriteDurableSlot, nullptr, payload, (size_t)length);
}
static ego::auth::SourceLimiter wsLimiter;
// Media and speaker frames are authenticated with a key derived from the
// pairing token and this boot id, so an IP address is no longer an identity and
// a frame captured before a reboot does not verify after it.
ego::stream::Verifier mediaStream;
ego::stream::Verifier speakerStream;
// v1.7.0: the microphone stream is encrypted, not only tagged (EGO-SEC-001).
// The session is opened by the host over the authenticated command channel and
// confirmed over UDP; the keys live only in RAM and die at the next reboot.
ego::audio::Session audioSession;
// TLS control link (EGO-SEC-004). WiFiClientSecure verifies the bridge against
// EGO_LINK_ROOT_CA and presents EGO_LINK_CLIENT_CERT, so both ends know who the
// other is. Every command still carries AUTH2 inside the tunnel.
WiFiClientSecure linkClient;
bool linkEnabled = false;
bool linkConfigured = false;
char linkHost[64] = {0};
uint16_t linkPort = ego::link::kDefaultPort;
ego::link::Framer linkFramer;
ego::link::Backoff linkBackoff;
static ego::auth::SourceLimiter linkLimiter;
uint32_t linkConnects = 0;
uint32_t linkFailures = 0;
uint32_t linkCommands = 0;
static constexpr uint32_t kLinkSource = 0xF0000001u;  // pseudo-address for the limiter
uint8_t audioHostSalt[ego::audio::kSaltLength];
bool audioSessionSaltPresent = false;
uint32_t audioSessionOpenedAt = 0;
uint32_t audioFramesRejected = 0;
uint8_t audioSealedFrame[ego::audio::kMaxFrameLength];
uint32_t egoBootId = 0;
// The last accepted nonce is saved at most every 30 s, so a captured frame
// cannot be replayed after a reboot (see docs/protocol-changes.md).
static uint32_t lastNonceSaveAt = 0;
static uint32_t lastNonceSaved = 0;
// At most kNonceSaveStride (64) accepted commands may sit between two NVS
// writes of the nonce floor. One write per 64 commands keeps flash wear
// negligible (100k erase cycles) while capping the post-reboot replay window.
// The constant lives in ego_auth.h so the tests measure the same number.
static void egoPersistNonceFloor(uint32_t now);
uint32_t unpairedCommandsDropped = 0;
bool speakerI2sReady = false;
bool speakerStreamActive = false;
bool speakerEndRequested = false;
bool speakerSequenceValid = false;
bool speakerReceivedAnyPacket = false;
uint16_t speakerExpectedSequence = 0;
uint32_t speakerPacketsReceived = 0;
uint32_t speakerPacketsDropped = 0;
uint32_t lastSpeakerPacketAt = 0;
uint32_t speakerEndAt = 0;
uint32_t speakerStartedAt = 0;
// Estimated moment the last queued sample finishes playing (millis clock).
uint32_t speakerDrainCompleteAt = 0;
// Speaker stream recovery bounds.
static constexpr uint32_t SPEAKER_IDLE_TIMEOUT_MS = 8000;   // no PCM, no END
static constexpr uint32_t SPEAKER_MAX_SESSION_MS = 90000;   // absolute cap
static constexpr uint32_t SPEAKER_END_NO_PACKET_MS = 600;   // END before any PCM
static constexpr uint32_t SPEAKER_END_SETTLE_MS = 220;      // reorder tolerance
static constexpr uint32_t SPEAKER_DRAIN_CAP_MS = 170;       // 8 x 320 samples @16 kHz
uint16_t speakerDacSamples[SPEAKER_SAMPLES_PER_PACKET];
int32_t micRawSamples[MIC_SAMPLES_PER_PACKET];
int16_t micPcmSamples[MIC_SAMPLES_PER_PACKET];
bool mediaFrameValid = false;

// Audio helpers are implemented below the command parser.
bool beginMicrophone();
void stopMicrophone();
bool beginSpeaker();
void stopSpeaker();
void handleSpeakerPackets(uint32_t now);
void updateSpeaker(uint32_t now);
void updateLink(uint32_t now);
void processLinkCommand(const char* line);
uint32_t mediaFrameReceivedAt = 0;
// 256, not 128: an AUTH2 envelope is 82 bytes before the command starts
// ("AUTH2 " + 10-digit nonce + 64-hex MAC + spaces), so 128 left no room for
// the 192-byte command the parser accepts.
static char udpTextBuffer[256];

// ------------------------ Passive Wi-Fi Security Monitor ------------------
// Receive-only detector. It never transmits raw 802.11 frames and never hops
// channels. It observes management frames only on the AP's current channel.
static portMUX_TYPE securityMux = portMUX_INITIALIZER_UNLOCKED;
static volatile uint16_t securityPendingDeauth = 0;
static volatile uint16_t securityPendingDisassoc = 0;
static volatile uint16_t securityPendingProtected = 0;
static volatile int8_t securityLastRssi = -127;
static bool securityMonitorEnabled = false;
static bool securityMonitorRequested = false;
static uint32_t securityResumeAt = 0;
static uint8_t securityTargetBssid[6] = {0};
static bool securityAlertActive = false;
static uint8_t securityAlertThreshold = 8;
static uint8_t securityChannel = 0;
static uint32_t securityTotalDeauth = 0;
static uint32_t securityTotalDisassoc = 0;
static uint32_t securityTotalProtected = 0;
static uint32_t securityAlertCount = 0;
static uint32_t securityLastTick = 0;
static uint32_t securityLastAlertAt = 0;
static uint8_t securityBucketIndex = 0;
static uint8_t securityDeauthBuckets[10] = {0};
static uint8_t securityDisassocBuckets[10] = {0};
static int8_t securityWindowLastRssi = -127;


// ------------------------------ Utilities --------------------------------
// Explicitly typed helpers avoid macro/template collisions between Arduino
// core versions and mixed signed/unsigned integer arguments.
static inline int egoMaxInt(int a, int b) { return (a > b) ? a : b; }
static inline size_t egoMinSize(size_t a, size_t b) { return (a < b) ? a : b; }
static inline uint16_t egoMinU16(uint16_t a, uint16_t b) { return (a < b) ? a : b; }
static const char* stateName(EgoState state) {
  switch (state) {
    case EgoState::BOOTING: return "BOOTING";
    case EgoState::IDLE: return "IDLE";
    case EgoState::LISTENING: return "LISTENING";
    case EgoState::THINKING: return "THINKING";
    case EgoState::SPEAKING: return "SPEAKING";
    case EgoState::FOCUS: return "FOCUS";
    case EgoState::MUSIC: return "MUSIC";
    case EgoState::OFFLINE: return "OFFLINE";
    case EgoState::ERROR_STATE: return "ERROR";
  }
  return "UNKNOWN";
}

static const char* screenName(ScreenMode mode) {
  switch (mode) {
    case ScreenMode::FACE: return "FACE";
    case ScreenMode::CLOCK: return "CLOCK";
    case ScreenMode::STATUS: return "STATUS";
    case ScreenMode::MEDIA: return "MEDIA";
  }
  return "UNKNOWN";
}

// Explicit prototypes keep this sketch valid in Arduino IDE preprocessing
// and in direct C++ syntax checks without relying on generated prototypes.
void setExpressionByName(const char* name);
void setExpression(uint8_t index);
int findExpression(const char* name);
void setExpressionIntensity(uint8_t intensity);
void setState(EgoState nextState);
void updateFaceAnimation(uint32_t now);
void renderFace(uint32_t now);
void onShortTouch();
void onDoubleTouch();
void onLongTouch();
void updateTouch(uint32_t now);
void renderClock();
void renderStatus();
void renderMedia();
void renderDisplay(uint32_t now);
static bool parseIntPair(const char* text, int& a, int& b);
void processHostCommand(const char* command);
void processSerialCommand(const char* command);
void handleSerialCommands();
bool beginMicrophone();
void stopMicrophone();
bool beginSpeaker();
void stopSpeaker();
void handleSpeakerPackets(uint32_t now);
void updateSpeaker(uint32_t now);
void updateMicrophone();
void securityPromiscuousCallback(void* buffer, wifi_promiscuous_pkt_type_t type);
void startSecurityMonitor();
void stopSecurityMonitor(const char* reason = nullptr);
void printSecurityStatus();
void updateSecurityMonitor(uint32_t now);
void startWifiFromSavedCredentials();
void updateNetwork(uint32_t now);
void handleUdpPackets(uint32_t now);
void setup();
void loop();
// v1.1.0 extended command surface (implemented with ego_core.h).
static bool egoHandleExtended(const char* raw);
static void egoDispatch(const ego::Command& cmd);
static void egoFeatureTick(uint32_t now);
static void egoSetNotify(const char* text, uint32_t holdMs);
static void egoPersonaApply(uint8_t index);
static void egoSelfTest();
static void egoRunOnDeviceTests();
static uint8_t egoBatteryPercent();
static void egoRenderNotifyOverlay();
static void egoJoinArgs(const ego::Command& cmd, size_t from, char* out, size_t cap);
static bool egoOtaVerify(const uint8_t digest[32], const uint8_t* signature, size_t signatureLength, void* context);
static void egoOtaRun(const char* url);
// v1.5.2: one floor per client, saved as "client:nonce,client:nonce". Two
// triggers: 30 s of wall time, or kNonceSaveStride accepted commands. The
// stride is what bounds the replay window across a reboot: without it a frame
// captured seconds before the power cut could be replayed after it. The rule
// itself lives in ego::auth::nonceSaveDue so attack_hardening.cpp measures the
// same code path instead of a copy of it.
static uint32_t acceptedSinceSave = 0;
static void egoPersistNonceFloor(uint32_t now) {
  // v1.7.0 (EGO-SEC-008): every accepted command is saved, not every 64th. The
  // two-slot record makes the write cheap enough and the window one command wide
  // instead of 64. nonceSaveDue() stays in ego_auth for the tests that measure
  // the old bound; the firmware no longer relies on it.
  (void)now;
  if (acceptedSinceSave == 0) return;
  egoSaveDurableState();
  lastNonceSaveAt = now;
  acceptedSinceSave = 0;
  return;
  if (!ego::auth::nonceSaveDue(acceptedSinceSave, now, lastNonceSaveAt)) return;
  char floors[96];
  const size_t length = lanAuth.exportFloors(floors, sizeof(floors));
  if (length == 0) return;
  preferences.begin("ego-auth", false);
  preferences.putString("floors", floors);
  preferences.end();
  lastNonceSaveAt = now;
  acceptedSinceSave = 0;
}
static void egoOtaStatus();
static void egoOtaConfirm();
static void egoOtaBootCheck(uint32_t now);
static bool egoOtaFetchManifest(const char* url, ego::ota::Manifest& out);
static void egoMqttInitTopics();
static bool egoMqttConnect();
static void egoMqttDisconnect(const char* reason);
static void egoMqttTick(uint32_t now);
static void egoMqttPublishStatus();
static void egoMqttHandleIncoming();
static bool egoWsConnect();
static void egoWsDisconnect(const char* reason);
static void egoWsTick(uint32_t now);
static void egoWsSend(const char* text);
static void egoWsHandleIncoming();
static void egoMdnsStart();
static void egoProvisionTick(uint32_t now);
static bool egoProvisionStart();
static void egoProvisionStop(const char* reason);

// Maps the firmware state machine onto the face engine's timing moods.
static ego::faces::Mood faceMoodForState(EgoState state) {
  switch (state) {
    case EgoState::BOOTING:     return ego::faces::Mood::Boot;
    case EgoState::LISTENING:   return ego::faces::Mood::Listening;
    case EgoState::THINKING:    return ego::faces::Mood::Thinking;
    case EgoState::SPEAKING:    return ego::faces::Mood::Speaking;
    case EgoState::FOCUS:       return ego::faces::Mood::Focus;
    case EgoState::MUSIC:       return ego::faces::Mood::Music;
    case EgoState::OFFLINE:     return ego::faces::Mood::Offline;
    case EgoState::ERROR_STATE: return ego::faces::Mood::Error;
    case EgoState::IDLE:
    default:                    return ego::faces::Mood::Idle;
  }
}

// ------------------------ v1.1.0 runtime state ----------------------------
ego::RouterState routerState;
ego::TimerStore timerStore;
ego::MoodEngine moodEngine;
ego::GestureDetector gestureDetector;
ego::SessionState hostSession;
// ---- security event log (1.5.3, unreleased) ----
// A tamper-evident ring of what happened to the device, chained with the pairing
// token (see ego_audit.h). It lives in NVS under "ego-audit": "log" is the blob
// and "seq" the total ever recorded, so entries removed behind the device's back
// show up as a gap on the next boot.
ego::audit::Log auditLog;
static uint32_t auditLastSaveAt = 0;

static void egoAuditPersist() {
  uint8_t blob[ego::audit::kBlobSize];
  const size_t length = auditLog.save(blob, sizeof(blob));
  if (length == 0) return;
  preferences.begin("ego-audit", false);
  preferences.putBytes("log", blob, length);
  preferences.putUInt("seq", auditLog.recorded());
  preferences.end();
  auditLastSaveAt = millis();
}

// Records an event and persists it. Writes are throttled to one NVS write per
// 10 s unless `urgent`, so a flood of refused commands cannot wear the flash:
// the entries are kept in RAM either way and the next urgent event saves them.
static void egoAuditRecord(ego::audit::Event event, const char* detail,
                           bool urgent = false) {
  if (!auditLog.record(event, millis() / 1000u, detail)) return;
  if (urgent || auditLastSaveAt == 0 ||
      (uint32_t)(millis() - auditLastSaveAt) > 10000u) {
    egoAuditPersist();
  }
}

static void egoAuditAddress(ego::audit::Event event, const IPAddress& address) {
  char detail[ego::audit::kDetailCapacity];
  snprintf(detail, sizeof(detail), "%u.%u.%u.%u", address[0], address[1],
           address[2], address[3]);
  egoAuditRecord(event, detail);
}

// ---- OBD-II (1.5.3, unreleased) ----
// The car side: an ELM327-compatible adapter on a UART. Nothing is opened or
// sent until OBD START, so a board with no adapter behaves exactly as before.
// Pins default to UART2's usual pair and can be overridden at runtime with
// OBD START <rx> <tx>, because the adapter is wired by hand.
#ifndef EGO_OBD_RX_PIN
#define EGO_OBD_RX_PIN 16
#endif
#ifndef EGO_OBD_TX_PIN
#define EGO_OBD_TX_PIN 17
#endif
#ifndef EGO_OBD_BAUD
#define EGO_OBD_BAUD 38400
#endif
#define EGO_OBD_MAX_VALUES 24
#define EGO_OBD_POLL_MS 250        // one request at a time, four per second
#define EGO_OBD_CLEAR_WINDOW_MS 60000

static ego::obd::Elm327 obdAdapter;
static HardwareSerial& obdPort = Serial2;
static bool obdStarted = false;
static bool obdStreaming = false;
static uint8_t obdRxPin = EGO_OBD_RX_PIN;
static uint8_t obdTxPin = EGO_OBD_TX_PIN;
static uint32_t obdNextPollAt = 0;
static uint8_t obdPidCursor = 0;
static bool obdMilKnown = false;
static bool obdMil = false;
static uint8_t obdDtcCount = 0;
static uint32_t obdClearArmedAt = 0;
static float obdValues[EGO_OBD_MAX_VALUES];
static uint32_t obdValueAt[EGO_OBD_MAX_VALUES];
static bool obdValueValid[EGO_OBD_MAX_VALUES];

static int egoObdIndex(uint8_t pid) {
  for (size_t i = 0; i < ego::obd::pidCount() && i < EGO_OBD_MAX_VALUES; ++i) {
    if (ego::obd::pidAt(i)->pid == pid) return (int)i;
  }
  return -1;
}

static size_t egoObdWrite(const char* data, size_t length, void* context) {
  (void)context;
  if (!obdStarted) return 0;
  return obdPort.write((const uint8_t*)data, length);
}

static size_t egoObdRead(char* out, size_t capacity, void* context) {
  (void)context;
  if (!obdStarted) return 0;
  size_t count = 0;
  while (count < capacity && obdPort.available() > 0) {
    out[count++] = (char)obdPort.read();
  }
  return count;
}

static void egoObdStart(uint8_t rxPin, uint8_t txPin) {
  obdRxPin = rxPin;
  obdTxPin = txPin;
  obdPort.end();
  obdPort.begin(EGO_OBD_BAUD, SERIAL_8N1, obdRxPin, obdTxPin);
  obdStarted = true;
  obdStreaming = false;
  obdMilKnown = false;
  obdPidCursor = 0;
  memset(obdValueValid, 0, sizeof(obdValueValid));
  obdAdapter.begin(egoObdWrite, egoObdRead, nullptr, millis());
}

// The whole car side runs from here, from loop(), and never blocks: the module
// sends one command at a time and gives up at its own deadline.
static void egoObdTick(uint32_t now) {
  if (!obdStarted) return;
  obdAdapter.tick(now);

  ego::obd::Reading reading;
  while (obdAdapter.takeReading(&reading)) {
    const int index = egoObdIndex(reading.pid);
    if (index >= 0) {
      obdValues[index] = reading.value;
      obdValueAt[index] = now;
      obdValueValid[index] = true;
    }
  }

  bool mil = false;
  uint8_t stored = 0;
  if (obdAdapter.takeMonitorStatus(&mil, &stored)) {
    obdMil = mil;
    obdDtcCount = stored;
    obdMilKnown = true;
  }

  bool cleared = false;
  if (obdAdapter.tookClear(&cleared)) {
    Serial.println(cleared ? "OK dtc cleared" : "ERR the car refused to clear the codes");
  }

  char codes[ego::obd::kMaxDtcs][ego::obd::kDtcCapacity];
  const size_t dtcs = obdAdapter.takeDtcs(codes, ego::obd::kMaxDtcs);
  for (size_t i = 0; i < dtcs; ++i) {
    const char* text = ego::obd::describeDtc(codes[i]);
    Serial.printf("[OBD] dtc %s%s%s\n", codes[i], text ? " - " : "", text ? text : "");
  }

  if (!obdStreaming || obdAdapter.state() != ego::obd::State::Ready) return;
  if ((int32_t)(now - obdNextPollAt) < 0) return;
  // Round robin over the PID table, with the monitor status every few rounds so
  // the MIL and the stored-code count stay current.
  if (obdPidCursor % 24 == 23) {
    if (obdAdapter.requestMonitorStatus()) {
      ++obdPidCursor;
      obdNextPollAt = now + EGO_OBD_POLL_MS;
      return;
    }
  }
  for (size_t tries = 0; tries < ego::obd::pidCount(); ++tries) {
    const ego::obd::PidSpec* spec = ego::obd::pidAt(obdPidCursor % ego::obd::pidCount());
    ++obdPidCursor;
    if (obdAdapter.requestPid(spec->pid)) {
      obdNextPollAt = now + EGO_OBD_POLL_MS;
      return;
    }
  }
}
// ---- signed OTA state (v1.2.0) ----
// Public key only. The matching private key never enters this repository;
// tools/ota/README.md explains how to generate a pair and replace this PEM.
static const char EGO_OTA_PUBLIC_KEY[] =
    "-----BEGIN PUBLIC KEY-----\n"
    "MIIBIjANBgkqhkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEA6Sv/wHzKZ8cBbpV3NtD7\n"
    "HZpR9m8jzPnJWkHrJfo94ZpmuE8dTB6A7CyAKWn2wHwTbkAU3tjKnaCRJl0hHsFK\n"
    "U3xHQVHtZ9WFG0yqWVXxns9kLJ1Aw9b8x3RMt05goiVnqZLIAKIBh6cYec+ju2Is\n"
    "vG3JkviPeOYahGByC6e2x5jRZUCoJWzS3ZWEaR7v6iDpqUipg3NfSJllLCNbaWRm\n"
    "9h34fu9godH8hzVj2L7uUlJUkZdaJzCffLULi/rEApxz8UDbPW7C3D2vDrdJIKYo\n"
    "NM/LDBXcDWqAzyQ/6MgBsP8X1BCcYJ6QV1tdQQHgt3bYIQ8D/onZZDzmzZi8zVbn\n"
    "TwIDAQAB\n"
    "-----END PUBLIC KEY-----\n";
static constexpr uint32_t OTA_ROLLBACK_WINDOW_MS = 90000;
ego::ota::RollbackGuard otaRollback;
ego::ota::Job otaJob;
ego::ota::State otaLastState = ego::ota::State::IDLE;
char otaLastVersion[ego::ota::kVersionLength] = {0};
// ---- MQTT over TLS (v1.3.0) ----
WiFiClientSecure mqttClient;
ego::mqtt::Backoff mqttBackoff(2000, 60000);
bool mqttEnabled = EGO_MQTT_ENABLED ? true : false;
bool mqttConnected = false;
uint32_t mqttNextAttemptAt = 0;
uint32_t mqttLastPublishAt = 0;
uint32_t mqttPacketsOut = 0;
uint32_t mqttPacketsIn = 0;
uint32_t mqttReconnects = 0;
uint8_t mqttPacketId = 1;
char mqttDeviceId[24] = {0};
char mqttTopicStatus[64] = {0};
char mqttTopicCommand[64] = {0};
// ---- WebSocket over TLS (v1.3.0) ----
WiFiClientSecure wsClient;
ego::mqtt::Backoff wsBackoff(3000, 60000);
bool wsEnabled = EGO_WS_ENABLED ? true : false;
bool wsConnected = false;
uint32_t wsNextAttemptAt = 0;
uint32_t wsLastSendAt = 0;
uint32_t wsFramesOut = 0;
uint32_t wsFramesIn = 0;
uint32_t wsReconnects = 0;
char wsPath[48] = EGO_WS_PATH;
// ---- mDNS, heartbeat and Wi-Fi provisioning (v1.4.0) ----
bool mdnsStarted = false;
uint32_t lastHostCommandAt = 0;
uint32_t commandsAccepted = 0;
uint32_t commandsRejected = 0;
bool provisioningActive = false;
uint32_t provisioningStartedAt = 0;
uint32_t provisioningUntil = 0;
WiFiServer provisioningServer(80);
char provisioningSsid[24] = {0};
char pairToken[33] = {0};
static void egoStreamRefresh() {
  if (pairToken[0] == '\0') {
    mediaStream.clear();
    speakerStream.clear();
    return;
  }
  mediaStream.begin(pairToken, egoBootId);
  speakerStream.begin(pairToken, egoBootId);
}

// Generates a new 128-bit pairing token on the device, stores it in NVS and
// re-derives the stream keys. Serial only (physical access): the owner has to
// read the new token off the cable and type it into the host. Rotation also
// clears the replay floor, because the credential it guarded is gone.
static bool egoRotateToken() {
  static const char kHex[] = "0123456789abcdef";
  char next[33];
  for (size_t i = 0; i < 32; i += 8) {
    const uint32_t chunk = esp_random();
    for (size_t j = 0; j < 8; ++j) next[i + j] = kHex[(chunk >> (j * 4)) & 0x0F];
  }
  next[32] = '\0';
  if (!lanAuth.setToken(next)) return false;
  lanAuth.setNonceFloor(0);
  lastNonceSaved = 0;
  lastNonceSaveAt = 0;
  strncpy(pairToken, next, sizeof(pairToken) - 1);
  pairToken[32] = '\0';
  preferences.begin("ego-auth", false);
  preferences.putString("token", pairToken);
  preferences.putString("floors", "");
  preferences.putUInt("nonce", 0);
  preferences.end();
  acceptedSinceSave = 0;
  pairing.restore(pairToken);
  egoStreamRefresh();
  // Re-key the audit chain and make the rotation its first entry.
  auditLog.setKey(pairToken);
  egoAuditRecord(ego::audit::Event::TokenRotate, "rotated over serial", true);
  udpLimiter.clear();
  wsLimiter.clear();
  return true;
}
char lastNonce[33] = {0};
uint8_t activePersona = 0;
bool deviceAsleep = false;
char notifyText[40] = {0};
uint32_t notifyUntil = 0;
uint32_t lastActivityAt = 0;
#define EGO_BATTERY_SENSE_PIN -1
static constexpr uint8_t EGO_PERSONA_COUNT = 3;
static const char* EGO_PERSONAS[EGO_PERSONA_COUNT] = {"calm", "playful", "focused"};

// ---------------------------- State Manager -------------------------------
void setState(EgoState nextState) {
  if (currentState == nextState) return;
  currentState = nextState;
  Serial.print("[STATE] ");
  Serial.println(stateName(currentState));

  ego::faces::setMood(faceMoodForState(currentState));
  switch (currentState) {
    case EgoState::IDLE:        ego::faces::setIntensity(82); setExpressionByName("calm"); break;
    case EgoState::LISTENING:   ego::faces::setIntensity(92); setExpressionByName("listening"); break;
    case EgoState::THINKING:    ego::faces::setIntensity(92); setExpressionByName("thinking"); break;
    case EgoState::SPEAKING:    ego::faces::setIntensity(100); setExpressionByName("speaking"); break;
    case EgoState::FOCUS:       ego::faces::setIntensity(88); setExpressionByName("focused"); break;
    case EgoState::MUSIC:       ego::faces::setIntensity(100); setExpressionByName("happy"); break;
    case EgoState::OFFLINE:     ego::faces::setIntensity(90); setExpressionByName("concerned"); break;
    case EgoState::ERROR_STATE: ego::faces::setIntensity(100); setExpressionByName("worried"); break;
    case EgoState::BOOTING:     ego::faces::setIntensity(100); setExpressionByName("curious"); break;
  }
}

// ----------------------------- Face Engine --------------------------------
// Adapters over ego::faces. The expression table, the spring animation, the
// blink/saccade scheduler and the supersampled 1-bit rasterizer are all in
// src/ego_faces.cpp; that same file is compiled by the host preview tool, so
// preview/*.png is rendered by the code that ships in this firmware.
int findExpression(const char* name) { return ego::faces::findExpression(name); }

void setExpression(uint8_t index) {
  if (!ego::faces::setExpression(index)) return;
  currentExpression = index;
  Serial.print("[FACE] ");
  Serial.print(expressionName(currentExpression));
  Serial.print(" intensity=");
  Serial.println(ego::faces::intensity());
}

void setExpressionByName(const char* name) {
  const int index = ego::faces::findExpression(name);
  if (index >= 0) setExpression((uint8_t)index);
}

void setExpressionIntensity(uint8_t intensity) {
  ego::faces::setIntensity(intensity);
  Serial.print("[FACE] intensity=");
  Serial.println(ego::faces::intensity());
}

void updateFaceAnimation(uint32_t now) { ego::faces::update(now); }

void renderFace(uint32_t now) {
  // While a pairing window is open the display shows the code, because that
  // code is the only thing that turns a stranger's request into a pairing.
  if (pairing.state() == ego::pairing::State::AWAITING_CONFIRM) {
    char line[24];
    u8g2.setFont(u8g2_font_6x12_tf);
    u8g2.drawStr(6, 12, "PAIR EGO ONE");
    u8g2.setFont(u8g2_font_logisoso24_tf);
    u8g2.drawStr(18, 44, pairing.code());
    u8g2.setFont(u8g2_font_5x8_tf);
    snprintf(line, sizeof(line), "%us left", (unsigned)pairing.secondsLeft(now));
    u8g2.drawStr(6, 62, line);
    return;
  }
  ego::faces::render(now, faceFrame);
  u8g2.drawXBMP(0, 0, ego::faces::kWidth, ego::faces::kHeight, faceFrame);
}

// ---------------------------- Touch Manager -------------------------------
void onShortTouch() {
  currentScreen = (ScreenMode)(((uint8_t)currentScreen + 1) % 4);
  Serial.print("[TOUCH] short -> screen ");
  Serial.println(screenName(currentScreen));
}

void onDoubleTouch() {
  if (currentState == EgoState::FOCUS) setState(EgoState::IDLE);
  else setState(EgoState::FOCUS);
  Serial.println("[TOUCH] double");
}

void onLongTouch() {
  // A long press controls the real microphone lifecycle, not just the face state.
  if (audioCaptureEnabled) {
    stopMicrophone();
    if (currentState == EgoState::LISTENING) setState(EgoState::IDLE);
    Serial.println("[TOUCH] long -> microphone OFF");
    return;
  }
  if (speakerStreamActive) {
    Serial.println("[TOUCH] long ignored while speaker playback is active");
    return;
  }
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[TOUCH] microphone unavailable: Wi-Fi disconnected");
    setState(EgoState::OFFLINE);
    return;
  }
  if (audioHostIp == IPAddress()) {
    Serial.println("[TOUCH] microphone unavailable: configure AUDIOHOST first");
    setState(EgoState::ERROR_STATE);
    return;
  }
  if (securityMonitorEnabled) stopSecurityMonitor("microphone capture starting");
  if (beginMicrophone()) {
    audioCaptureEnabled = true;
    currentScreen = ScreenMode::FACE;
    setState(EgoState::LISTENING);
    Serial.println("[TOUCH] long -> microphone ON");
  } else {
    setState(EgoState::ERROR_STATE);
    Serial.println("[TOUCH] microphone initialization failed");
  }
}

void updateTouch(uint32_t now) {
  bool raw = digitalRead(PIN_TOUCH) == HIGH;
  if (raw != touchRawLast) {
    touchRawLast = raw;
    touchChangedAt = now;
  }

  if ((now - touchChangedAt) >= TOUCH_DEBOUNCE_MS && raw != touchStable) {
    touchStable = raw;
    if (touchStable) {
      touchPressedAt = now;
      touchLongSent = false;
    } else {
      if (!touchLongSent) {
        if (waitingSecondTap && (now - lastTapAt) <= DOUBLE_TAP_MS) {
          waitingSecondTap = false;
          onDoubleTouch();
        } else {
          waitingSecondTap = true;
          lastTapAt = now;
        }
      }
    }
  }

  if (touchStable && !touchLongSent && (now - touchPressedAt) >= LONG_PRESS_MS) {
    touchLongSent = true;
    waitingSecondTap = false;
    onLongTouch();
  }

  if (waitingSecondTap && (now - lastTapAt) > DOUBLE_TAP_MS) {
    waitingSecondTap = false;
    onShortTouch();
  }
}

// ---------------------------- Screen Manager ------------------------------
void renderClock() {
  // Placeholder clock until a time source is connected in a later task.
  u8g2.setFont(u8g2_font_6x12_tf);
  u8g2.drawStr(33, 25, "EGO ONE");
  u8g2.setFont(u8g2_font_logisoso24_tf);
  u8g2.drawStr(27, 53, "--:--");
  u8g2.setFont(u8g2_font_5x8_tf);
  u8g2.drawStr(39, 63, "TIME NOT SET");
}

void renderStatus() {
  u8g2.setFont(u8g2_font_6x12_tf);
  // One version string in this sketch: the banner prints the constant, so a
  // release cannot ship with a display that disagrees with STATUS and PONG.
  char banner[24];
  snprintf(banner, sizeof(banner), "EGO ONE / v%s", FIRMWARE_VERSION);
  u8g2.drawStr(3, 12, banner);
  u8g2.drawHLine(3, 16, 122);
  u8g2.drawStr(3, 31, "STATE:");
  u8g2.drawStr(48, 31, stateName(currentState));
  u8g2.drawStr(3, 46, "FACE:");
  u8g2.drawStr(48, 46, expressionName(currentExpression));
  u8g2.setFont(u8g2_font_5x8_tf);
  if (!securityMonitorEnabled) u8g2.drawStr(3, 63, "SECURITY MONITOR: OFF");
  else if (securityAlertActive) u8g2.drawStr(3, 63, "SEC ALERT / CHECK WIFI");
  else u8g2.drawStr(3, 63, "SECURITY MONITOR: ACTIVE");
}

void renderMedia() {
  if (!mediaFrameValid) {
    u8g2.setFont(u8g2_font_6x12_tf);
    u8g2.drawStr(20, 22, "EGO ONE / MEDIA");
    u8g2.drawHLine(8, 28, 112);
    u8g2.drawStr(12, 43, "WAITING FOR PC HUD");
    u8g2.drawStr(23, 58, "UDP PORT 4210");
    return;
  }
  // Legacy bridge: packet type 0 = player, type 1 = lyrics; both are XBM 128x64.
  u8g2.drawXBMP(0, 0, 128, 64, mediaFrame);
}

void renderDisplay(uint32_t now) {
  u8g2.clearBuffer();
  switch (currentScreen) {
    case ScreenMode::FACE:   renderFace(now); break;
    case ScreenMode::CLOCK:  renderClock(); break;
    case ScreenMode::STATUS: renderStatus(); break;
    case ScreenMode::MEDIA:  renderMedia(); break;
  }
  egoRenderNotifyOverlay();
  u8g2.sendBuffer();
}

// ------------------------------ Diagnostics -------------------------------
static char serialBuffer[128];
static uint8_t serialLength = 0;

static bool parseIntPair(const char* text, int& a, int& b) {
  if (!text) return false;
  char* end = nullptr;
  long first = strtol(text, &end, 10);
  if (end == text || *end != ' ') return false;
  while (*end == ' ') ++end;
  char* end2 = nullptr;
  long second = strtol(end, &end2, 10);
  if (end2 == end || *end2 != '\0') return false;
  a = (int)constrain(first, -8, 8);
  b = (int)constrain(second, -6, 6);
  return true;
}

void processHostCommand(const char* command) {
  if (!command || !*command) return;
  lastHostCommandAt = millis();
  commandsAccepted++;
  if (egoHandleExtended(command)) return;
  // Face-engine commands: EYES, SQUINT, MOUTH, BLINK, BLINK2, WINK.
  if (ego::faces::handleCommand(command)) {
    Serial.print("OK ");
    Serial.println(command);
    return;
  }
  if (strncmp(command, "FACE ", 5) == 0) {
    const char* name = command + 5;
    int idx = findExpression(name);
    if (idx >= 0) setExpression((uint8_t)idx);
    else Serial.println("ERR unknown expression");
  } else if (strncmp(command, "EMOTION ", 8) == 0) {
    // Parsed with the bounded parser, not sscanf: this path is reachable from
    // UDP, MQTT and WebSocket.
    ego::Command parsed;
    char copy[64];
    snprintf(copy, sizeof(copy), "%s", command);
    int idx = -1;
    long intensity = 100;
    if (ego::parseCommand(copy, strlen(copy), parsed) && parsed.argCount >= 1) {
      idx = findExpression(parsed.args[0]);
      if (parsed.argCount >= 2) {
        if (!ego::parseInt(parsed.args[1], 0, 100, intensity)) intensity = 100;
      }
    }
    if (idx < 0) Serial.println("ERR unknown emotion");
    else {
      ego::faces::setIntensity((uint8_t)intensity);
      setExpression((uint8_t)idx);
    }
  } else if (strncmp(command, "INTENSITY ", 10) == 0) {
    int v = atoi(command + 10);
    setExpressionIntensity((uint8_t)constrain(v, 0, 100));
    Serial.print("OK intensity="); Serial.println(ego::faces::intensity());
  } else if (strncmp(command, "GAZE ", 5) == 0) {
    int x = 0, y = 0;
    if (parseIntPair(command + 5, x, y)) {
      ego::faces::setGaze((int8_t)x, (int8_t)y);
      Serial.println("OK gaze");
    } else Serial.println("ERR use GAZE <x -8..8> <y -6..6>");
  } else if (strncmp(command, "LEVEL ", 6) == 0) {
    ego::faces::setSpeechLevel((uint8_t)constrain(atoi(command + 6), 0, 100));
    Serial.println("OK level");
  } else if (strncmp(command, "STATE ", 6) == 0) {
    const char* name = command + 6;
    if (strcmp(name, "IDLE") == 0) setState(EgoState::IDLE);
    else if (strcmp(name, "LISTENING") == 0) setState(EgoState::LISTENING);
    else if (strcmp(name, "THINKING") == 0) setState(EgoState::THINKING);
    else if (strcmp(name, "SPEAKING") == 0) setState(EgoState::SPEAKING);
    else if (strcmp(name, "FOCUS") == 0) setState(EgoState::FOCUS);
    else if (strcmp(name, "MUSIC") == 0) setState(EgoState::MUSIC);
    else if (strcmp(name, "OFFLINE") == 0) setState(EgoState::OFFLINE);
    else if (strcmp(name, "ERROR") == 0) setState(EgoState::ERROR_STATE);
    else Serial.println("ERR unknown state");
  } else if (strncmp(command, "PAIR ", 5) == 0) {
    // Pairing: a code on this display, then the token is generated here.
    // Nothing about the token comes from the caller.
    const char* sub = command + 5;
    if (strcmp(sub, "START") == 0) {
      if (lanAuth.paired()) {
        Serial.println("ERR already paired; send PAIR FORGET over serial to reset");
      } else if (pairing.begin(millis(), esp_random)) {
        Serial.printf("[PAIR] code %s valid for %u s\n", pairing.code(),
                      (unsigned)(ego::pairing::kWindowMs / 1000));
        egoAuditRecord(ego::audit::Event::PairingOpen, "code on display", true);
      } else {
        Serial.println("ERR pairing could not start");
      }
    } else if (strncmp(sub, "CONFIRM ", 8) == 0) {
      char token[ego::pairing::kTokenCapacity];
      const ego::pairing::Result result =
          pairing.confirm(sub + 8, millis(), esp_random, token, sizeof(token));
      if (result == ego::pairing::Result::OK) {
        strncpy(pairToken, token, sizeof(pairToken) - 1);
        pairToken[32] = '\0';
        lanAuth.setToken(pairToken);
        preferences.begin("ego-auth", false);
        preferences.putString("token", pairToken);
        preferences.end();
        egoStreamRefresh();
        // The token is the chain key, so the log starts again from it: links
        // made under the old key cannot be recomputed without it.
        auditLog.setKey(pairToken);
        egoAuditRecord(ego::audit::Event::PairingOk, "token generated", true);
        Serial.println("OK paired");
      } else {
        egoAuditRecord(ego::audit::Event::PairingFail,
                       ego::pairing::resultName(result));
        Serial.printf("ERR pair %s\n", ego::pairing::resultName(result));
      }
    } else if (strcmp(sub, "STATUS") == 0) {
      Serial.printf("OK paired=%d state=%s left=%u\n", lanAuth.paired() ? 1 : 0,
                    ego::pairing::stateName(pairing.state()),
                    (unsigned)pairing.secondsLeft(millis()));
    } else {
      Serial.println("ERR use PAIR START | PAIR CONFIRM <code> | PAIR STATUS");
    }
  } else if (strncmp(command, "LINK ", 5) == 0 || strcmp(command, "LINK STATUS") == 0) {
    // EGO-SEC-004: LINK ON <host> <port> turns the TLS control link on. There is
    // no plaintext mode: the transport is WiFiClientSecure with a pinned CA and a
    // client certificate, and configValid() refuses anything else.
    ego::Command parsed;
    char copy[128];
    snprintf(copy, sizeof(copy), "%s", command);
    if (!ego::parseCommand(copy, strlen(copy), parsed) || parsed.argCount < 1) {
      Serial.println("ERR use LINK ON <host> <port> | LINK OFF | LINK STATUS");
    } else if (strcmp(parsed.args[0], "STATUS") == 0) {
      Serial.printf("[LINK] configured=%d enabled=%d connected=%d host=%s port=%u connects=%u failures=%u commands=%u\n",
                    linkConfigured ? 1 : 0, linkEnabled ? 1 : 0,
                    linkClient.connected() ? 1 : 0, linkHost, (unsigned)linkPort,
                    (unsigned)linkConnects, (unsigned)linkFailures,
                    (unsigned)linkCommands);
    } else if (strcmp(parsed.args[0], "OFF") == 0) {
      linkEnabled = false;
      linkClient.stop();
      linkFramer.reset();
      Serial.println("OK link off");
    } else if (strcmp(parsed.args[0], "ON") == 0 && parsed.argCount >= 3) {
      unsigned long port = 0;
      if (!ego::parseUInt(parsed.args[2], 65535, port) || port == 0 || strlen(parsed.args[1]) >= sizeof(linkHost)) {
        Serial.println("ERR use LINK ON <host> <port>");
      } else if (!ego::link::configValid(true, parsed.args[1], (uint16_t)port)) {
        Serial.println("ERR link needs TLS with a real host (see docs/production-hardening.md)");
      } else if (EGO_LINK_ROOT_CA[0] == '\0' || EGO_LINK_CLIENT_CERT[0] == '\0' ||
                 EGO_LINK_CLIENT_KEY[0] == '\0') {
        Serial.println("ERR no link certificates: generate them and put them in secrets.h");
      } else {
        strncpy(linkHost, parsed.args[1], sizeof(linkHost) - 1);
        linkHost[sizeof(linkHost) - 1] = '\0';
        linkPort = (uint16_t)port;
        linkConfigured = true;
        linkEnabled = true;
        linkBackoff.reset();
        Serial.print("OK link on ");
        Serial.print(linkHost);
        Serial.print(":");
        Serial.println(linkPort);
      }
    } else {
      Serial.println("ERR use LINK ON <host> <port> | LINK OFF | LINK STATUS");
    }
  } else if (strncmp(command, "AUDIOHOST ", 10) == 0) {
    // Audio destination only. It no longer carries or sets a credential: the
    // pairing token is generated on the device and never accepted from a
    // message. Reaching this branch already required the AUTH2 envelope.
    ego::Command parsed;
    char copy[64];
    snprintf(copy, sizeof(copy), "%s", command);
    if (!ego::parseCommand(copy, strlen(copy), parsed) || parsed.argCount < 2) {
      Serial.println("ERR use AUDIOHOST <IPv4> <port>");
    } else if (speakerStreamActive) {
      Serial.println("ERR cannot re-pair during speaker playback");
    } else {
      unsigned long port = 0;
      IPAddress requested;
      if (!ego::parseUInt(parsed.args[1], 65535, port) || port < 1 ||
          !requested.fromString(parsed.args[0])) {
        Serial.println("ERR use AUDIOHOST <IPv4> <port>");
      } else {
        audioHostPort = (uint16_t)port;
        // v1.5.2: this line is the whole point of the branch. Without it the
        // reply below claimed success while audioHostIp stayed 0.0.0.0, so
        // AUDIO START, TTS START and every microphone/speaker/display packet
        // were refused with "ERR set AUDIOHOST first" and nothing said why.
        audioHostIp = requested;
        Serial.print("OK audio host=");
        Serial.print(requested);
        Serial.print(":");
        Serial.println(audioHostPort);
      }
    }
  } else if (strcmp(command, "AUDIOHOST RELEASE") == 0) {
    // Serial always allowed; over UDP this must arrive in an AUTH2 envelope.
    audioHostIp = IPAddress();
    audioHostPort = UDP_PORT;
    Serial.println("OK audio host released");
  } else if (strcmp(command, "SECURE") == 0) {
    // EGO-SEC-002: what the chip actually has switched on, not what the build
    // hoped for. The Arduino core cannot enable flash encryption or NVS
    // encryption (see docs/production-hardening.md), so on a stock build these
    // read false and the token in NVS is readable from a flash dump. A device
    // built from the ESP-IDF path reports true here.
    char json[192];
    snprintf(json, sizeof(json),
             "{\"flash_enc\":%s,\"secure_boot\":%s,\"nvs_enc\":\"not available on the Arduino core\","
             "\"nvs_secrets_encrypted\":%s,\"advice\":\"%s\"}",
             esp_flash_encryption_enabled() ? "true" : "false",
             esp_secure_boot_enabled() ? "true" : "false",
             esp_flash_encryption_enabled() ? "true" : "false",
             esp_flash_encryption_enabled()
                 ? "production build"
                 : "build with ESP-IDF flash encryption before a device leaves the bench");
    Serial.print("[SECURE] ");
    Serial.println(json);
  } else if (strncmp(command, "AUDIO OPEN ", 11) == 0) {
    // EGO-SEC-001: open the encrypted microphone session. The host proves it
    // holds the pairing token by sending this inside an AUTH2 envelope; the
    // device proves the same by answering with a confirm MAC over the two
    // salts. Nothing here trusts the source address.
    if (pairToken[0] == '\0' || !lanAuth.paired()) {
      Serial.println("ERR pair the device first");
    } else if (speakerStreamActive) {
      Serial.println("ERR cannot open an audio session during playback");
    } else if (audioHostIp == IPAddress()) {
      Serial.println("ERR set AUDIOHOST first");
    } else {
      const char* saltHex = command + 11;
      uint8_t hostSalt[ego::audio::kSaltLength];
      if (strlen(saltHex) != ego::audio::kSaltLength * 2 ||
          !ego::auth::decodeHex(saltHex, hostSalt, sizeof(hostSalt))) {
        Serial.println("ERR use AUDIO OPEN <32 hex chars>");
      } else {
        uint8_t deviceSalt[ego::audio::kSaltLength];
        ego::audio::fillSalt(deviceSalt, esp_random);
        if (!audioSession.beginDevice(pairToken, egoBootId, hostSalt, deviceSalt)) {
          Serial.println("ERR audio session could not start");
        } else {
          memcpy(audioHostSalt, hostSalt, sizeof(audioHostSalt));
          audioSessionSaltPresent = true;
          audioSessionOpenedAt = millis();
          uint8_t confirm[ego::audio::kConfirmLength];
          audioSession.confirmTag(confirm);
          char deviceSaltHex[ego::audio::kSaltLength * 2 + 1];
          char confirmHex[ego::audio::kConfirmLength * 2 + 1];
          ego::auth::encodeHex(deviceSalt, sizeof(deviceSalt), deviceSaltHex);
          ego::auth::encodeHex(confirm, sizeof(confirm), confirmHex);
          char reply[96];
          snprintf(reply, sizeof(reply), "AUDIOKEY %s %s", deviceSaltHex, confirmHex);
          // The reply is unauthenticated by design: it carries no secret, and
          // the host cannot be fooled by a forged one because the confirm MAC
          // only verifies under the key the host derived from the token.
          if (udp.beginPacket(audioHostIp, audioHostPort)) {
            udp.write((const uint8_t*)reply, strlen(reply));
            udp.endPacket();
          }
          Serial.print("OK ");
          Serial.println(reply);
        }
      }
    }
  } else if (strcmp(command, "AUDIOBENCH") == 0 || strncmp(command, "AUDIOBENCH ", 11) == 0) {
    // On-device cost of sealing one 10 ms microphone frame, in microseconds.
    // The PC number in docs/security-audio.md is not the ESP32 number; this is.
    if (!audioSession.ready()) {
      Serial.println("ERR open an audio session first (AUDIO OPEN)");
    } else {
      long rounds = 200;
      ego::Command parsed;
      char copy[32];
      snprintf(copy, sizeof(copy), "%s", command);
      if (ego::parseCommand(copy, strlen(copy), parsed) && parsed.argCount >= 1) {
        long requested = 0;
        if (ego::parseInt(parsed.args[0], 1, 2000, requested)) rounds = requested;
      }
      const uint32_t start = micros();
      const double perFrame = ego::audio::benchmarkMicSealUs(audioSession, (int)rounds);
      const uint32_t elapsed = micros() - start;
      (void)elapsed;
      char json[128];
      snprintf(json, sizeof(json),
               "{\"frames\":%ld,\"us_per_frame\":%.2f,\"us_per_second_of_audio\":%.0f}",
               rounds, perFrame, perFrame * 100.0);
      Serial.print("[AUDIOBENCH] ");
      Serial.println(json);
    }
  } else if (strcmp(command, "AUDIO START") == 0) {
    if (securityMonitorEnabled) stopSecurityMonitor("microphone capture starting");
    if (speakerStreamActive) Serial.println("ERR speaker is still active");
    else if (WiFi.status() != WL_CONNECTED) Serial.println("ERR Wi-Fi is not connected");
    else if (audioHostIp == IPAddress()) Serial.println("ERR set AUDIOHOST first");
    else if (!audioSession.ready()) Serial.println("ERR open an encrypted session first (AUDIO OPEN)");
    else if (!beginMicrophone()) Serial.println("ERR microphone initialization failed");
    else {
      // ESP-IDF legacy i2s_driver_install() starts the peripheral automatically.
      audioCaptureEnabled = true;
      setState(EgoState::LISTENING);
      Serial.println("OK microphone streaming");
    }
  } else if (strcmp(command, "AUDIO STOP") == 0) {
    stopMicrophone();
    Serial.println("OK microphone stopped");
  } else if (strcmp(command, "TTS START") == 0) {
    if (securityMonitorEnabled) stopSecurityMonitor("speaker playback starting");
    if (WiFi.status() != WL_CONNECTED) Serial.println("ERR Wi-Fi is not connected");
    else if (audioHostIp == IPAddress()) Serial.println("ERR pair AUDIOHOST first");
    else if (!beginSpeaker()) Serial.println("ERR speaker DAC initialization failed");
    else {
      stopMicrophone();
      speakerStreamActive = true;
      speakerEndRequested = false;
      speakerSequenceValid = false;
      speakerReceivedAnyPacket = false;
      lastSpeakerPacketAt = millis();
      speakerStartedAt = millis();
      speakerDrainCompleteAt = millis();
      ego::faces::setSpeechLevel(0);
      currentScreen = ScreenMode::FACE;
      setState(EgoState::SPEAKING);
      Serial.println("OK speaker stream started");
    }
  } else if (strcmp(command, "TTS END") == 0) {
    if (speakerStreamActive) {
      speakerEndRequested = true;
      speakerEndAt = millis();
      Serial.println("OK speaker stream draining");
    } else Serial.println("ERR no active speaker stream");
  } else if (strcmp(command, "TTS ABORT") == 0) {
    stopSpeaker();
    ego::faces::setSpeechLevel(0);
    setState(EgoState::IDLE);
    Serial.println("OK speaker stream aborted");
  } else if (strcmp(command, "SECURITY ON") == 0) {
    securityMonitorRequested = true;
    securityResumeAt = millis() + 1000;
    startSecurityMonitor();
  } else if (strcmp(command, "SECURITY OFF") == 0) {
    securityMonitorRequested = false;
    securityResumeAt = 0;
    stopSecurityMonitor("manual request");
    Serial.println("[SECURITY] passive monitor disabled");
  } else if (strcmp(command, "SECURITY STATUS") == 0) {
    printSecurityStatus();
  } else if (strcmp(command, "SECURITY RESET") == 0) {
    portENTER_CRITICAL(&securityMux);
    securityPendingDeauth = securityPendingDisassoc = securityPendingProtected = 0;
    portEXIT_CRITICAL(&securityMux);
    memset(securityDeauthBuckets, 0, sizeof(securityDeauthBuckets));
    memset(securityDisassocBuckets, 0, sizeof(securityDisassocBuckets));
    securityTotalDeauth = securityTotalDisassoc = securityTotalProtected = 0;
    securityAlertCount = 0;
    securityAlertActive = false;
    securityLastAlertAt = 0;
    Serial.println("[SECURITY] counters and alert state reset");
  } else if (strncmp(command, "SECURITY THRESHOLD ", 19) == 0) {
    int value = atoi(command + 19);
    if (value < 1 || value > 100) Serial.println("ERR threshold range is 1..100");
    else {
      securityAlertThreshold = (uint8_t)value;
      Serial.print("[SECURITY] alert threshold="); Serial.println(securityAlertThreshold);
    }
  } else if (strcmp(command, "SCREEN FACE") == 0) currentScreen = ScreenMode::FACE;
  else if (strcmp(command, "SCREEN CLOCK") == 0) currentScreen = ScreenMode::CLOCK;
  else if (strcmp(command, "SCREEN STATUS") == 0) currentScreen = ScreenMode::STATUS;
  else if (strcmp(command, "SCREEN MEDIA") == 0) currentScreen = ScreenMode::MEDIA;
  else if (strcmp(command, "PING") == 0) {
    Serial.println("PONG");
    // Reply over UDP so the PC can configure and start streaming without Serial Monitor.
    uint16_t replyPort = udp.remotePort();
    IPAddress replyIp = udp.remoteIP();
    if (udpStarted && replyPort > 0 && replyIp != IPAddress()) {
      if (udp.beginPacket(replyIp, replyPort)) {
        udp.print("PONG EGO_ONE ");
        udp.print(FIRMWARE_VERSION);
        udp.print(" ");
        udp.print(WiFi.localIP());
        udp.print(" MIC=");
        udp.print(audioCaptureEnabled ? "1" : "0");
        udp.print(" SPK=");
        udp.print(speakerStreamActive ? "1" : "0");
        udp.print(" SEC=");
        udp.print(securityMonitorEnabled ? "1" : "0");
        udp.print(" BOOT=");
        for (int shift = 28; shift >= 0; shift -= 4) {
          udp.print("0123456789abcdef"[(egoBootId >> shift) & 0x0F]);
        }
        udp.print(" EPOCH=");
        udp.print((unsigned long)egoBootEpoch);
        udp.endPacket();
      }
    }
  }
  else if (strcmp(command, "INFO") == 0) {
    Serial.print("firmware="); Serial.println(FIRMWARE_VERSION);
    Serial.print("state="); Serial.println(stateName(currentState));
    Serial.print("screen="); Serial.println(screenName(currentScreen));
    Serial.print("expression="); Serial.println(expressionName(currentExpression));
    Serial.print("intensity="); Serial.println(ego::faces::intensity());
    Serial.print("face_engine="); Serial.println(ego::faces::kEngineVersion);
    Serial.print("face_mood="); Serial.println(ego::faces::moodName(faceMoodForState(currentState)));
    Serial.print("expression_count="); Serial.println(EXPRESSION_COUNT);
    Serial.print("wifi="); Serial.println(WiFi.status() == WL_CONNECTED ? "CONNECTED" : "DISCONNECTED");
    if (WiFi.status() == WL_CONNECTED) { Serial.print("ip="); Serial.println(WiFi.localIP()); }
    Serial.print("udp_port="); Serial.println(UDP_PORT);
    Serial.print("speaker_port="); Serial.println(SPEAKER_UDP_PORT);
    Serial.print("mic="); Serial.println(audioCaptureEnabled ? "STREAMING" : "STOPPED");
    Serial.print("audio_packets="); Serial.print(audioPacketsSent); Serial.print(" dropped="); Serial.println(audioPacketsDropped);
    Serial.print("speaker="); Serial.println(speakerStreamActive ? "PLAYING" : "STOPPED");
    Serial.print("speaker_packets="); Serial.print(speakerPacketsReceived); Serial.print(" dropped="); Serial.println(speakerPacketsDropped);
    Serial.print("unpaired_commands_dropped="); Serial.println(unpairedCommandsDropped);
    Serial.print("host_paired="); Serial.println(audioHostIp != IPAddress() ? "YES" : "NO");
    Serial.println("speaker_dac=GPIO25 (classic ESP32 internal DAC)");
    Serial.print("security_monitor="); Serial.println(securityMonitorEnabled ? "ON" : "OFF");
    Serial.print("security_requested="); Serial.println(securityMonitorRequested ? "YES" : "NO");
    Serial.print("security_alert="); Serial.println(securityAlertActive ? "ACTIVE" : "NONE");
    Serial.print("security_channel="); Serial.println(securityChannel);
    Serial.print("deauth_total="); Serial.println(securityTotalDeauth);
    Serial.print("disassoc_total="); Serial.println(securityTotalDisassoc);
    Serial.print("protected_mgmt_total="); Serial.println(securityTotalProtected);
    Serial.print("security_alerts="); Serial.println(securityAlertCount);
    Serial.print("security_threshold_10s="); Serial.println(securityAlertThreshold);
    Serial.println("mic_dma_drain=up to 4 x 10ms frames per loop");
    Serial.println("chip_target=classic_esp32_with_internal_dac");
    Serial.print("media_frame="); Serial.println(mediaFrameValid ? (mediaFrameType == 0 ? "PLAYER" : "LYRICS") : "NONE");
    if (mediaFrameValid) { Serial.print("media_age_ms="); Serial.println(millis() - mediaFrameReceivedAt); }
    Serial.print("free_heap="); Serial.println(ESP.getFreeHeap());
    Serial.print("uptime_ms="); Serial.println(millis());
  } else if (strcmp(command, "HELP") == 0) {
    Serial.println("FACE <name> | EMOTION <name> [0-100] | INTENSITY <0-100>");
    Serial.println("STATE <IDLE/LISTENING/THINKING/SPEAKING/FOCUS/MUSIC/OFFLINE/ERROR>");
    Serial.println("GAZE <x> <y> | LEVEL <0-100> | SCREEN <FACE/CLOCK/STATUS/MEDIA>");
    Serial.println("EYES <open 0-100> <width 16-32> | SQUINT <0-100> | MOUTH <style> <open 0-100>");
    Serial.println("BLINK | BLINK2 | WINK L|R | FACELIST | FACEINFO");
    Serial.println("WIFI <ssid>|<password> | WIFI CLEAR | INFO | PING");
    Serial.println("FACTORY RESET | FACTORY RESET CONFIRM (erases everything, serial only)");
  Serial.println("AUDIOHOST <IPv4> <port> | AUDIOHOST RELEASE | AUDIO START | AUDIO STOP");
  Serial.println("AUDIO OPEN <32 hex> (opens the encrypted microphone session) | AUDIOBENCH [n]");
  Serial.println("SECURE (reports flash encryption, secure boot and NVS encryption state)");
  Serial.println("LINK ON <host> <port> | LINK OFF | LINK STATUS (mutual TLS control link)");
  Serial.println("SERIAL AUTH <token> | SERIAL LOCK | SERIAL STATUS (unlock the sensitive console commands)");
    Serial.println("TTS START | TTS END | TTS ABORT (speaker UDP port 4211)");
    Serial.println("SECURITY ON/OFF/STATUS/RESET | SECURITY THRESHOLD <1-100>");
  Serial.println("ROUTER LIST|ADD <id> <model> <key 0/1> <avail 0/1>|SELECT <id> [model]|ASK <text>|DELTA <text>|DONE|ERROR [msg]|FAILOVER|STATUS");
  Serial.println("TIMER ADD <seconds> [label]|LIST|CLEAR | NOTIFY <text> | PERSONA calm|playful|focused | MOOD SET <n>|IMPULSE <n> [ms]");
  Serial.println("SLEEP | WAKE | BATTERY | TOKEN [ROTATE] | STATUS | SELFTEST | TEST");
  Serial.println("PAIR START | PAIR CONFIRM <code> | PAIR STATUS (code shows on the display)");
  Serial.println("OTA UPDATE <https url> | OTA STATUS | OTA CONFIRM (needs EGO_OTA_ROOT_CA)");
  Serial.println("MQTT [ON|OFF] (status JSON; TLS only, credentials in secrets.h)");
  Serial.println("WS [ON|OFF] (WebSocket over TLS, same AUTH2 rule)");
  Serial.println("MDNS | PROVISION START|STOP|STATUS (AP setup window, needs the pairing token)");
    Serial.println("Security monitor is passive RX-only; pauses during audio and resumes when idle.");
  Serial.println("Long touch toggles real microphone capture; configure AUDIOHOST first.");
  } else if (strcmp(command, "FACELIST") == 0) {
    Serial.print("faces="); Serial.println(EXPRESSION_COUNT);
    for (uint8_t i = 0; i < EXPRESSION_COUNT; ++i) {
      Serial.print(i); Serial.print(' '); Serial.println(expressionName(i));
    }
  } else if (strcmp(command, "FACEINFO") == 0) {
    const ego::faces::Snapshot f = ego::faces::snapshot();
    Serial.print("face="); Serial.println(f.name);
    Serial.print("intensity="); Serial.println(ego::faces::intensity());
    Serial.printf("lid=%.2f gaze=(%.2f,%.2f) brow=(%.2f,%.2f) squint=%.2f upper_lid=%.2f\n",
                  f.lidOpen, f.gazeX, f.gazeY, f.browRaise, f.browAngle, f.squint, f.upperLid);
    Serial.printf("mouth=%s curve=%.2f open=%.2f width=%.1f squash=%.2f blink=%.2f\n",
                  ego::faces::mouthName((ego::faces::Mouth)f.mouthStyle), f.mouthCurve, f.mouthOpen,
                  f.mouthWidth, f.squash, f.blinkAmount);
    Serial.print("blinking="); Serial.print(f.blinking ? 1 : 0);
    Serial.print(" wink_left="); Serial.print(f.winkingLeft ? 1 : 0);
    Serial.print(" wink_right="); Serial.println(f.winkingRight ? 1 : 0);
  } else if (command[0] != '\0') {
    Serial.println("ERR unknown command; send HELP");
  }
}

// ------------------------- UDP command authorization -----------------------
// Pairing model: the pairing token is generated on the device and never crosses
// the network. Every network command arrives as
//
//   AUTH2 <nonce> <hmac> <command>
//
// where hmac = HMAC-SHA256(token, nonce || ' ' || command). A captured packet
// therefore carries no credential, and its nonce is spent. The v1.5.1
// "AUTH <token> <nonce> <command>" form is refused here; it survives only on
// USB serial (processSerialCommand), where the channel is physical access.
// PING stays open so any sender can discover the device.
void processUdpCommand(const char* command, const IPAddress& sender) {
  if (!command || !*command) return;

  // PING is the only thing an unpaired stranger may ask for: it answers PONG
  // and nothing else.
  if (strcmp(command, "PING") == 0) { processHostCommand(command); return; }

  if (!lanAuth.paired()) {
    // Before the device has a token, pairing is the only command allowed.
    if (strncmp(command, "PAIR ", 5) == 0) { processHostCommand(command); return; }
    unpairedCommandsDropped++;
    Serial.println("[NET] refused: device is not paired");
    return;
  }

  // Per-source lockout: this address alone is throttled, the owner's is not.
  const uint32_t source = (uint32_t)sender;
  const uint32_t now = millis();
  if (!udpLimiter.allow(source, now)) {
    unpairedCommandsDropped++;
    egoAuditAddress(ego::audit::Event::AuthLockout, sender);
    return;
  }

  // EGO-SEC-005: a paired host (or anyone replaying its frames) cannot spend
  // every loop pass on commands. The bucket is global, the lockout above stays
  // per address.
  if (!udpCommandBucket.take(now)) {
    unpairedCommandsDropped++;
    return;
  }

  const char* inner = nullptr;
  const ego::auth::Result result = lanAuth.authorizeLine(command, now, &inner, false);
  if (result == ego::auth::Result::OK) {
    udpLimiter.recordSuccess(source);
    ++acceptedSinceSave;
    egoPersistNonceFloor(now);
    processHostCommand(inner);
    return;
  }
  udpLimiter.recordFailure(source, now);
  egoAuditAddress(ego::audit::Event::AuthFail, sender);
  unpairedCommandsDropped++;
  Serial.printf("[NET] command refused (%s)\n", ego::auth::resultName(result));
}

// Set by "FACTORY RESET", cleared by anything else. Wiping a device is
// destructive and irreversible, so it takes two lines and it is serial only.
static uint32_t factoryResetArmedAt = 0;

void processSerialCommand(const char* command) {
  // EGO-SEC-006: WIFI, TOKEN, PAIRFORGET, FACTORY, AUDIOHOST, OTA, LINK, MQTT,
  // WS and the rest of the identity-changing commands need an unlocked console.
  // PING, STATUS, INFO, FACE and the other diagnostics stay open so a locked
  // device can still be inspected.
  {
    const ego::serial::Decision decision = serialGuard.check(command, pairToken, millis());
    if (decision == ego::serial::Decision::HANDLED) {
      if (strncmp(command, "SERIAL AUTH", 11) == 0) {
        Serial.printf("OK serial unlocked for %u s\n",
                      (unsigned)(ego::serial::kWindowMs / 1000UL));
      } else if (strncmp(command, "SERIAL STATUS", 13) == 0) {
        Serial.printf("[SERIAL] locked=%d left_s=%u failures=%u refused=%u unlocks=%u\n",
                      serialGuard.unlocked(millis()) ? 0 : 1,
                      (unsigned)serialGuard.secondsLeft(millis()),
                      (unsigned)serialGuard.failures(), (unsigned)serialGuard.refused(),
                      (unsigned)serialGuard.unlocks());
      } else {
        Serial.println("OK serial locked");
      }
      return;
    }
    if (decision == ego::serial::Decision::LOCKED_OUT) {
      Serial.println("ERR serial locked out after wrong tokens; wait 30 s");
      return;
    }
    if (decision == ego::serial::Decision::NEEDS_TOKEN) {
      Serial.println("ERR serial locked: send SERIAL AUTH <pairing token> first");
      return;
    }
  }

  // Serial is physical access, so a pasted network envelope is accepted here as
  // a fallback for older tools: both AUTH2 and the v1.5.1 AUTH form work. This
  // is the only place the legacy form is still parsed; UDP, MQTT and WebSocket
  // refuse it (see processUdpCommand).
  if (command != nullptr &&
      (strncmp(command, "AUTH2 ", 6) == 0 || strncmp(command, "AUTH ", 5) == 0)) {
    const char* inner = nullptr;
    const ego::auth::Result result = lanAuth.authorizeLine(command, millis(), &inner, true);
    if (result != ego::auth::Result::OK) {
      Serial.printf("ERR envelope refused (%s)\n", ego::auth::resultName(result));
      return;
    }
    ++acceptedSinceSave;
    egoPersistNonceFloor(millis());
    processSerialCommand(inner);
    return;
  }
  if (strcmp(command, "FACTORY RESET") == 0) {
    factoryResetArmedAt = millis();
    Serial.println("WARNING: this erases Wi-Fi credentials, the pairing token, the nonce floor");
    Serial.println("and every preference on the device. It cannot be undone.");
    Serial.println("Send FACTORY RESET CONFIRM within 60 s to do it.");
    return;
  }
  if (strcmp(command, "FACTORY RESET CONFIRM") == 0) {
    if (factoryResetArmedAt == 0 || (uint32_t)(millis() - factoryResetArmedAt) > 60000u) {
      Serial.println("ERR factory reset was not armed (send FACTORY RESET first, within 60 s)");
      return;
    }
    Serial.println("[FACTORY] erasing Wi-Fi credentials, pairing token and preferences");
    egoAuditRecord(ego::audit::Event::FactoryReset, "serial confirm", true);
    preferences.begin("ego-audit", false);
    preferences.remove("log");
    preferences.remove("seq");
    preferences.end();
    stopSecurityMonitor("factory reset");
    preferences.begin("ego-net", false);
    preferences.clear();
    preferences.end();
    preferences.begin("ego-auth", false);
    preferences.clear();
    preferences.end();
    preferences.begin("ego-state", false);
    preferences.clear();
    preferences.end();
    lanAuth.clearToken();
    lanAuth.setNonceFloor(0);
    mediaStream.clear();
    speakerStream.clear();
    pairing.forget();
    pairToken[0] = '\0';
    hostSession.authenticated = false;
    Serial.println("OK factory reset done; restarting unpaired");
    Serial.flush();
    delay(200);
    ESP.restart();
    return;
  }
  if (factoryResetArmedAt != 0) factoryResetArmedAt = 0;
  if (strncmp(command, "PAIRFORGET", 10) == 0) {
    // Serial only. This throws the credential away and the device goes back to
    // needing a code from its own display; it must never be reachable over the
    // network, which is why it lives here and not in processHostCommand.
    egoAuditRecord(ego::audit::Event::TokenRotate, "forgotten over serial", true);
    lanAuth.clearToken();
    lanAuth.setNonceFloor(0);
    mediaStream.clear();
    speakerStream.clear();
    lastNonceSaved = 0;
    preferences.begin("ego-auth", false);
    preferences.remove("nonce");
    preferences.end();
    pairing.forget();
    pairToken[0] = '\0';
    preferences.begin("ego-auth", false);
    preferences.remove("token");
    preferences.end();
    hostSession.authenticated = false;
    Serial.println("OK pairing forgotten; send PAIR START to pair again");
    return;
  }
  if (strncmp(command, "WIFI ", 5) == 0) {
    const char* config = command + 5;
    if (strcmp(config, "CLEAR") == 0) {
      stopSecurityMonitor("Wi-Fi credentials cleared");
      preferences.begin("ego-net", false);
      preferences.clear();
      preferences.end();
      wifiConfigured = false;
      udp.stop(); speakerUdp.stop();
      udpStarted = false; speakerUdpStarted = false; wifiStarted = false;
      stopMicrophone(); stopSpeaker();
      WiFi.disconnect(true, true);
      egoAuditRecord(ego::audit::Event::WifiChange, "cleared", true);
      Serial.println("OK Wi-Fi credentials cleared; network control disabled");
      return;
    }
    const char* separator = strchr(config, '|');
    if (!separator || separator == config || strlen(separator + 1) < 8) {
      Serial.println("ERR use WIFI <ssid>|<password> (password min 8 chars)");
      return;
    }
    char ssid[33] = {0};
    char password[65] = {0};
    size_t ssidLen = egoMinSize((size_t)(separator - config), sizeof(ssid) - 1);
    size_t passLen = egoMinSize(strlen(separator + 1), sizeof(password) - 1);
    memcpy(ssid, config, ssidLen);
    memcpy(password, separator + 1, passLen);
    preferences.begin("ego-net", false);
    preferences.putString("ssid", ssid);
    preferences.putString("pass", password);
    preferences.end();
    Serial.println("OK Wi-Fi saved; connecting");
    egoAuditRecord(ego::audit::Event::WifiChange, "saved", true);
    startWifiFromSavedCredentials();
    return;
  }
  processHostCommand(command);
}

void handleSerialCommands() {
  // Non-blocking line parser: never wait for a full command inside loop().
  while (Serial.available() > 0) {
    const char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c == '\n') {
      serialBuffer[serialLength] = '\0';
      processSerialCommand(serialBuffer);
      serialLength = 0;
    } else if (serialLength < sizeof(serialBuffer) - 1) {
      serialBuffer[serialLength++] = c;
    } else {
      serialLength = 0;
      Serial.println("ERR command too long");
    }
  }
}

// ----------------------------- Audio Capture ------------------------------
// Packet wire format (little-endian): "EGA1" + uint16 sequence + uint16 count
// + int16 PCM samples. One packet contains 10 ms at 16 kHz mono.
bool beginMicrophone() {
  if (audioI2sReady) return true;
  i2s_config_t config = {};
  config.mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_RX);
  config.sample_rate = MIC_SAMPLE_RATE;
  config.bits_per_sample = I2S_BITS_PER_SAMPLE_32BIT;
  config.channel_format = I2S_CHANNEL_FMT_ONLY_LEFT;
  config.communication_format = I2S_COMM_FORMAT_STAND_I2S;
  config.intr_alloc_flags = ESP_INTR_FLAG_LEVEL1;
  config.dma_buf_count = 4;
  config.dma_buf_len = MIC_SAMPLES_PER_PACKET;
  config.use_apll = false;
  config.tx_desc_auto_clear = false;
  config.fixed_mclk = 0;
  esp_err_t err = i2s_driver_install(MIC_I2S_PORT, &config, 0, nullptr);
  if (err != ESP_OK) {
    Serial.printf("[MIC] driver install failed: %d\n", (int)err);
    return false;
  }
  i2s_pin_config_t pins = {};
  pins.mck_io_num = I2S_PIN_NO_CHANGE; // never route MCLK to GPIO0
  pins.bck_io_num = PIN_MIC_BCLK;
  pins.ws_io_num = PIN_MIC_WS;
  pins.data_out_num = I2S_PIN_NO_CHANGE;
  pins.data_in_num = PIN_MIC_SD;
  err = i2s_set_pin(MIC_I2S_PORT, &pins);
  if (err != ESP_OK) {
    Serial.printf("[MIC] pin setup failed: %d\n", (int)err);
    i2s_driver_uninstall(MIC_I2S_PORT);
    return false;
  }
  i2s_zero_dma_buffer(MIC_I2S_PORT);
  audioI2sReady = true;
  Serial.println("[MIC] I2S ready (16 kHz mono)");
  return true;
}

void stopMicrophone() {
  audioCaptureEnabled = false;
  if (audioI2sReady) {
    i2s_stop(MIC_I2S_PORT);
    i2s_driver_uninstall(MIC_I2S_PORT);
    audioI2sReady = false;
  }
  if (currentState == EgoState::LISTENING) setState(EgoState::IDLE);
  Serial.println("[MIC] capture stopped");
}

// Classic ESP32 internal DAC output: I2S0 right channel maps to GPIO25.
// The microphone uses I2S1 so both paths do not contend for one controller.
bool beginSpeaker() {
  if (speakerI2sReady) return true;
  i2s_config_t config = {};
  config.mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX | I2S_MODE_DAC_BUILT_IN);
  config.sample_rate = SPEAKER_SAMPLE_RATE;
  config.bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT;
  config.channel_format = I2S_CHANNEL_FMT_ONLY_RIGHT;
  config.communication_format = I2S_COMM_FORMAT_STAND_MSB;
  config.intr_alloc_flags = ESP_INTR_FLAG_LEVEL1;
  config.dma_buf_count = 8;
  config.dma_buf_len = SPEAKER_SAMPLES_PER_PACKET;
  config.use_apll = false;
  config.tx_desc_auto_clear = true;
  config.fixed_mclk = 0;

  esp_err_t err = i2s_driver_install(SPEAKER_I2S_PORT, &config, 0, nullptr);
  if (err != ESP_OK) {
    Serial.printf("[SPK] driver install failed: %d\n", (int)err);
    return false;
  }
  // driver_install() already starts legacy I2S; route its internal DAC pads.
  err = i2s_set_pin(SPEAKER_I2S_PORT, nullptr);
  if (err != ESP_OK) {
    Serial.printf("[SPK] internal DAC pin routing failed: %d\n", (int)err);
    i2s_driver_uninstall(SPEAKER_I2S_PORT);
    return false;
  }
  err = i2s_set_dac_mode(I2S_DAC_CHANNEL_RIGHT_EN);
  if (err != ESP_OK) {
    Serial.printf("[SPK] DAC mode failed: %d\n", (int)err);
    i2s_driver_uninstall(SPEAKER_I2S_PORT);
    return false;
  }
  i2s_zero_dma_buffer(SPEAKER_I2S_PORT);
  speakerI2sReady = true;
  Serial.println("[SPK] I2S0 DAC ready (16 kHz, GPIO25)");
  return true;
}

void stopSpeaker() {
  if (speakerI2sReady) {
    // Legacy I2S on core 2.0.17 has no i2s_wait_tx_done; tx_desc_auto_clear
    // feeds zeros on underflow, so a brief zeroed buffer avoids a pop.
    i2s_zero_dma_buffer(SPEAKER_I2S_PORT);
    delay(40);
    i2s_stop(SPEAKER_I2S_PORT);
    i2s_set_dac_mode(I2S_DAC_CHANNEL_DISABLE);
    i2s_driver_uninstall(SPEAKER_I2S_PORT);
    speakerI2sReady = false;
  }
  speakerStreamActive = false;
  speakerEndRequested = false;
  ego::faces::setSpeechLevel(0);
  Serial.println("[SPK] playback stopped");
}

void handleSpeakerPackets(uint32_t now) {
  for (uint8_t processed = 0; processed < 3; ++processed) {
    int packetSize = speakerUdp.parsePacket();
    if (packetSize <= 0) return;
    // EGO-SEC-005: 120 packets/s, burst 200. A flood is dropped before the tag
    // check, so it cannot even cost an HMAC per packet.
    if (!speakerBucket.take(now)) {
      while (speakerUdp.available()) speakerUdp.read();
      speakerPacketsDropped++;
      continue;
    }
    if (packetSize < (int)(ego::stream::kSpeakerSamplesOffset + 1 + ego::stream::kTagLength) ||
        packetSize > (int)(ego::stream::kSpeakerSamplesOffset + SPEAKER_SAMPLES_PER_PACKET +
                           ego::stream::kTagLength)) {
      while (speakerUdp.available()) speakerUdp.read();
      speakerPacketsDropped++;
      continue;
    }
    uint8_t packet[ego::stream::kSpeakerSamplesOffset + SPEAKER_SAMPLES_PER_PACKET +
                   ego::stream::kTagLength];
    int received = speakerUdp.read(packet, sizeof(packet));
    while (speakerUdp.available()) speakerUdp.read();
    uint16_t sequence = 0;
    uint16_t count = 0;
    const uint8_t* samples = nullptr;
    if (!speakerStream.openSpeaker(packet, (size_t)(received > 0 ? received : 0), &sequence,
                                   &count, &samples)) {
      // Bad tag, wrong boot id, replayed counter or malformed header: the DAC
      // never sees it.
      speakerPacketsDropped++;
      continue;
    }
    // Only the paired host may drive the DAC.
    if (audioHostIp == IPAddress() || speakerUdp.remoteIP() != audioHostIp) {
      speakerPacketsDropped++;
      continue;
    }
    if (count == 0 || count > SPEAKER_SAMPLES_PER_PACKET || received != (int)(8 + count) || !speakerStreamActive || !speakerI2sReady) {
      speakerPacketsDropped++;
      continue;
    }
    if (speakerSequenceValid) {
      uint16_t gap = (uint16_t)(sequence - speakerExpectedSequence);
      if (gap >= 0x8000) {
        // Duplicate or late packet: playing it would corrupt the stream.
        speakerPacketsDropped++;
        continue;
      }
      if (gap > 0) speakerPacketsDropped += gap; // lost packets
    }
    speakerExpectedSequence = (uint16_t)(sequence + 1);
    speakerSequenceValid = true;

    uint32_t sumSquares = 0;
    for (uint16_t i = 0; i < count; ++i) {
      uint8_t sample = samples[i];
      int16_t centered = (int16_t)sample - 128;
      sumSquares += (uint32_t)(centered * centered);
      // I2S built-in DAC consumes the most significant 8 bits of each 16-bit word.
      speakerDacSamples[i] = (uint16_t)(((uint16_t)sample) << 8);
    }
    size_t bytesWritten = 0;
    esp_err_t writeErr = i2s_write(SPEAKER_I2S_PORT, speakerDacSamples,
                                   (size_t)count * sizeof(uint16_t),
                                   &bytesWritten, pdMS_TO_TICKS(2));
    if (writeErr != ESP_OK || bytesWritten != (size_t)count * sizeof(uint16_t)) {
      speakerPacketsDropped++;
    } else {
      speakerPacketsReceived++;
      speakerReceivedAnyPacket = true;
      // Track when the queued audio finishes playing. Legacy I2S on core
      // 2.0.17 exposes no TX-done query, so estimate from sample count and
      // cap the estimate at the DMA buffer depth (8 x 320 samples @16 kHz).
      uint32_t playMs = (uint32_t)(((uint32_t)count * 1000UL) / SPEAKER_SAMPLE_RATE);
      uint32_t base = ((int32_t)(speakerDrainCompleteAt - now) > 0) ? speakerDrainCompleteAt : now;
      speakerDrainCompleteAt = base + playMs;
      if ((int32_t)(speakerDrainCompleteAt - now) > (int32_t)SPEAKER_DRAIN_CAP_MS) {
        speakerDrainCompleteAt = now + SPEAKER_DRAIN_CAP_MS;
      }
      float rms = sqrtf((float)sumSquares / (float)count);
      ego::faces::setSpeechLevel((uint8_t)constrain((int)(rms * 100.0f / 52.0f), 0, 100));
    }
    lastSpeakerPacketAt = now;
  }
}

void updateSpeaker(uint32_t now) {
  if (!speakerStreamActive) return;
  if (!speakerEndRequested) {
    // Watchdog: a lost TTS END or a dead host must never lock the speaker.
    if ((uint32_t)(now - lastSpeakerPacketAt) > SPEAKER_IDLE_TIMEOUT_MS ||
        (uint32_t)(now - speakerStartedAt) > SPEAKER_MAX_SESSION_MS) {
      Serial.println("[SPK] watchdog: stream timed out, recovering to IDLE");
      stopSpeaker();
      setState(EgoState::IDLE);
    }
    return;
  }
  // Commands and PCM use different UDP destination ports; tolerate reordering.
  if (!speakerReceivedAnyPacket) {
    if ((uint32_t)(now - speakerEndAt) > SPEAKER_END_NO_PACKET_MS) {
      stopSpeaker();
      setState(EgoState::IDLE);
    }
    return;
  }
  if ((uint32_t)(now - speakerEndAt) < SPEAKER_END_SETTLE_MS) return;
  if ((uint32_t)(now - lastSpeakerPacketAt) < 100) return;
  // Close once the estimated drain point passes; hard cap 1500 ms after END.
  if ((int32_t)(now - speakerDrainCompleteAt) >= 0 || (uint32_t)(now - speakerEndAt) > 1500) {
    stopSpeaker();
    setState(EgoState::IDLE);
  }
}

void updateMicrophone() {
  if (!audioCaptureEnabled || !audioI2sReady || WiFi.status() != WL_CONNECTED || audioHostIp == IPAddress()) return;

  // The display loop runs at ~30 FPS while the microphone produces 100 frames/s.
  // Drain up to four already-buffered 10 ms DMA frames on each pass. A single
  // read per loop silently discarded most of the capture timeline.
  for (uint8_t drained = 0; drained < 4; ++drained) {
    size_t bytesRead = 0;
    // Zero wait: audio must never stall display, touch, or command processing.
    esp_err_t err = i2s_read(MIC_I2S_PORT, micRawSamples, sizeof(micRawSamples), &bytesRead, 0);
    if (err != ESP_OK || bytesRead == 0) break;
    if (bytesRead < sizeof(int32_t) * MIC_SAMPLES_PER_PACKET) {
      audioPacketsDropped++;
      continue;
    }

    for (size_t i = 0; i < MIC_SAMPLES_PER_PACKET; ++i) {
      // INMP441 delivers 24-bit signed data in a 32-bit I2S slot.
      int32_t sample = micRawSamples[i] >> 16;
      micPcmSamples[i] = (int16_t)constrain(sample, -32768, 32767);
    }

    uint8_t packet[8 + MIC_SAMPLES_PER_PACKET * sizeof(int16_t)];
    packet[0] = 'E'; packet[1] = 'G'; packet[2] = 'A'; packet[3] = '1';
    packet[4] = (uint8_t)(audioSequence & 0xFF);
    packet[5] = (uint8_t)(audioSequence >> 8);
    packet[6] = (uint8_t)(MIC_SAMPLES_PER_PACKET & 0xFF);
    packet[7] = (uint8_t)(MIC_SAMPLES_PER_PACKET >> 8);
    memcpy(packet + 8, micPcmSamples, sizeof(micPcmSamples));
    if (udp.beginPacket(audioHostIp, audioHostPort)) {
      udp.write(packet, sizeof(packet));
      if (udp.endPacket()) audioPacketsSent++;
      else audioPacketsDropped++;
    } else audioPacketsDropped++;
    audioSequence++;
  }
}

// ------------------------ Passive Wi-Fi Security Monitor ------------------
// ESP-IDF calls this callback from its Wi-Fi driver task. Keep it deliberately
// tiny: parse subtype/RSSI and increment counters only. No Serial, allocation,
// packet storage, channel changes, injection, or packet transmission here.
void securityPromiscuousCallback(void* buffer, wifi_promiscuous_pkt_type_t type) {
  if (!buffer || type != WIFI_PKT_MGMT) return;
  const wifi_promiscuous_pkt_t* packet = (const wifi_promiscuous_pkt_t*)buffer;
  const uint16_t length = packet->rx_ctrl.sig_len;
  if (length < 30) return; // 24-byte 802.11 header + 2-byte reason + 4-byte FCS

  const uint8_t* frame = packet->payload;
  const uint8_t frameType = (frame[0] >> 2) & 0x03;
  const uint8_t subtype = (frame[0] >> 4) & 0x0F;
  if (frameType != 0 || (subtype != 0x0A && subtype != 0x0C)) return;

  // Address 3 is the BSSID for infrastructure deauth/disassoc management frames.
  // Ignore nearby APs so their roaming traffic does not trigger EGO alerts.
  if (memcmp(frame + 16, securityTargetBssid, sizeof(securityTargetBssid)) != 0) return;

  const bool protectedFrame = (frame[1] & 0x40) != 0;
  portENTER_CRITICAL(&securityMux);
  if (subtype == 0x0C) {
    if (securityPendingDeauth < UINT16_MAX) securityPendingDeauth++;
  } else {
    if (securityPendingDisassoc < UINT16_MAX) securityPendingDisassoc++;
  }
  if (protectedFrame && securityPendingProtected < UINT16_MAX) securityPendingProtected++;
  securityLastRssi = packet->rx_ctrl.rssi;
  portEXIT_CRITICAL(&securityMux);
}

void startSecurityMonitor() {
  if (securityMonitorEnabled) {
    Serial.println("[SECURITY] passive monitor already active");
    return;
  }
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[SECURITY] connect Wi-Fi before enabling monitor");
    return;
  }
  if (audioCaptureEnabled || speakerStreamActive) {
    Serial.println("[SECURITY] stop audio before enabling monitor");
    return;
  }

  const uint8_t* connectedBssid = WiFi.BSSID();
  if (!connectedBssid) {
    Serial.println("[SECURITY] cannot read connected AP BSSID");
    return;
  }
  memcpy(securityTargetBssid, connectedBssid, sizeof(securityTargetBssid));

  wifi_promiscuous_filter_t filter = {};
  filter.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT;
  esp_err_t err = esp_wifi_set_promiscuous_filter(&filter);
  if (err != ESP_OK) {
    Serial.printf("[SECURITY] filter setup failed: %d\n", (int)err);
    return;
  }
  err = esp_wifi_set_promiscuous_rx_cb(&securityPromiscuousCallback);
  if (err != ESP_OK) {
    Serial.printf("[SECURITY] callback setup failed: %d\n", (int)err);
    return;
  }
  err = esp_wifi_set_promiscuous(true);
  if (err != ESP_OK) {
    Serial.printf("[SECURITY] monitor start failed: %d\n", (int)err);
    return;
  }

  memset(securityDeauthBuckets, 0, sizeof(securityDeauthBuckets));
  memset(securityDisassocBuckets, 0, sizeof(securityDisassocBuckets));
  securityBucketIndex = 0;
  securityLastTick = millis();
  securityAlertActive = false;
  wifi_second_chan_t second = WIFI_SECOND_CHAN_NONE;
  uint8_t primary = 0;
  if (esp_wifi_get_channel(&primary, &second) == ESP_OK) securityChannel = primary;
  securityMonitorEnabled = true;
  securityResumeAt = 0;
  Serial.printf("[SECURITY] passive monitor ON, channel=%u, threshold=%u frames/10s\n",
                securityChannel, securityAlertThreshold);
  Serial.printf("[SECURITY] target AP BSSID=%02X:%02X:%02X:%02X:%02X:%02X\n",
                securityTargetBssid[0], securityTargetBssid[1], securityTargetBssid[2],
                securityTargetBssid[3], securityTargetBssid[4], securityTargetBssid[5]);
  Serial.println("[SECURITY] receive-only management-frame detector; no Wi-Fi disruption/transmission");
}

void stopSecurityMonitor(const char* reason) {
  if (!securityMonitorEnabled) return;
  esp_wifi_set_promiscuous(false);
  securityMonitorEnabled = false;
  if (securityMonitorRequested) {
    // Keep the request across audio pauses and Wi-Fi disconnect/reconnect cycles.
    // updateSecurityMonitor() resumes only when the radio is safe to monitor.
    securityResumeAt = millis() + 1500;
  }
  if (reason && *reason) {
    Serial.print("[SECURITY] monitor paused: ");
    Serial.println(reason);
  }
}

void printSecurityStatus() {
  Serial.print("[SECURITY] monitor="); Serial.println(securityMonitorEnabled ? "ON" : "OFF");
  Serial.print("[SECURITY] alert="); Serial.println(securityAlertActive ? "ACTIVE" : "NONE");
  Serial.print("[SECURITY] channel="); Serial.println(securityChannel);
  Serial.print("[SECURITY] deauth_total="); Serial.println(securityTotalDeauth);
  Serial.print("[SECURITY] disassoc_total="); Serial.println(securityTotalDisassoc);
  Serial.print("[SECURITY] protected_mgmt_total="); Serial.println(securityTotalProtected);
  Serial.print("[SECURITY] alerts="); Serial.println(securityAlertCount);
  Serial.print("[SECURITY] threshold_10s="); Serial.println(securityAlertThreshold);
  Serial.print("[SECURITY] last_rssi_dbm="); Serial.println(securityWindowLastRssi);
  Serial.println("[SECURITY] coverage=current AP channel only; enable affects Wi-Fi throughput");
}

void updateSecurityMonitor(uint32_t now) {
  // Resume an explicitly requested monitor after audio or Wi-Fi interruptions.
  if (securityMonitorRequested && !securityMonitorEnabled &&
      WiFi.status() == WL_CONNECTED && !audioCaptureEnabled && !speakerStreamActive &&
      securityResumeAt != 0 && (int32_t)(now - securityResumeAt) >= 0) {
    securityResumeAt = now + 5000; // bounded retry interval if the driver rejects promiscuous mode
    startSecurityMonitor();
  }
  if (!securityMonitorEnabled || (uint32_t)(now - securityLastTick) < 1000) return;
  securityLastTick = now;

  uint16_t deauth = 0, disassoc = 0, protectedFrames = 0;
  int8_t rssi = -127;
  portENTER_CRITICAL(&securityMux);
  deauth = securityPendingDeauth; securityPendingDeauth = 0;
  disassoc = securityPendingDisassoc; securityPendingDisassoc = 0;
  protectedFrames = securityPendingProtected; securityPendingProtected = 0;
  rssi = securityLastRssi;
  portEXIT_CRITICAL(&securityMux);

  securityTotalDeauth += deauth;
  securityTotalDisassoc += disassoc;
  securityTotalProtected += protectedFrames;
  securityWindowLastRssi = rssi;
  securityDeauthBuckets[securityBucketIndex] = (uint8_t)egoMinU16((uint16_t)255, deauth);
  securityDisassocBuckets[securityBucketIndex] = (uint8_t)egoMinU16((uint16_t)255, disassoc);
  securityBucketIndex = (uint8_t)((securityBucketIndex + 1) % 10);

  uint16_t totalInWindow = 0;
  for (uint8_t i = 0; i < 10; ++i) {
    totalInWindow += securityDeauthBuckets[i];
    totalInWindow += securityDisassocBuckets[i];
  }

  if (totalInWindow >= securityAlertThreshold &&
      (securityLastAlertAt == 0 || (uint32_t)(now - securityLastAlertAt) >= 15000)) {
    securityAlertActive = true;
    securityLastAlertAt = now;
    securityAlertCount++;
    Serial.printf("[SECURITY][ALERT] %u deauth/disassoc management frames in rolling ~10s; channel=%u RSSI=%d dBm\n",
                  totalInWindow, securityChannel, (int)rssi);
    Serial.println("[SECURITY][ALERT] possible disruption attempt or AP/client roaming; verify router logs");
  }
}

// ======================= v1.1.0 extended features =========================
// Everything below is new in 1.0.0. The face drawing routines above are
// unchanged on purpose: rendering is owned by a separate workstream.

static void egoJoinArgs(const ego::Command& cmd, size_t from, char* out, size_t cap) {
  if (out == nullptr || cap == 0) return;
  out[0] = '\0';
  size_t written = 0;
  for (size_t i = from; i < cmd.argCount; ++i) {
    if (i > from && written + 1 < cap) out[written++] = ' ';
    for (size_t j = 0; cmd.args[i][j] != '\0' && written + 1 < cap; ++j) {
      out[written++] = cmd.args[i][j];
    }
  }
  out[written] = '\0';
}

static void egoSetNotify(const char* text, uint32_t holdMs) {
  if (text == nullptr) return;
  size_t i = 0;
  for (; text[i] != '\0' && i + 1 < sizeof(notifyText); ++i) notifyText[i] = text[i];
  notifyText[i] = '\0';
  notifyUntil = millis() + holdMs;
}

static void egoPersonaApply(uint8_t index) {
  if (index >= EGO_PERSONA_COUNT) return;
  activePersona = index;
  switch (index) {
    case 0:  // calm: slow mood, low expressiveness
      moodEngine.setBase(0);
      ego::faces::setIntensity(78);
      break;
    case 1:  // playful: quick changes, high expressiveness
      moodEngine.setBase(25);
      ego::faces::setIntensity(100);
      break;
    default:  // focused
      moodEngine.setBase(-10);
      ego::faces::setIntensity(86);
      break;
  }
  Serial.print("[PERSONA] ");
  Serial.println(EGO_PERSONAS[activePersona]);
}

static uint8_t egoBatteryPercent() {
#if EGO_BATTERY_SENSE_PIN >= 0
  // 18650 through a 1:1 divider (100k/100k). 4.20 V = 100 %, 3.30 V = 0 %.
  uint32_t millivolts = 0;
  for (uint8_t i = 0; i < 8; ++i) millivolts += analogReadMilliVolts(EGO_BATTERY_SENSE_PIN);
  millivolts /= 8;
  const uint32_t packMillivolts = millivolts * 2;
  if (packMillivolts >= 4200) return 100;
  if (packMillivolts <= 3300) return 0;
  return (uint8_t)(((packMillivolts - 3300) * 100) / 900);
#else
  return 255;  // sense pin not wired: reported as "unknown", never guessed
#endif
}

static void egoRenderNotifyOverlay() {
  if (notifyText[0] == '\0' || (int32_t)(millis() - notifyUntil) >= 0) {
    notifyText[0] = '\0';
    return;
  }
  u8g2.setDrawColor(0);
  u8g2.drawBox(0, 18, 128, 28);
  u8g2.setDrawColor(1);
  u8g2.drawRFrame(2, 20, 124, 24, 4);
  u8g2.setFont(u8g2_font_6x12_tf);
  u8g2.drawStr(6, 30, "EGO");
  u8g2.drawStr(6, 41, notifyText);
}

// Timers, mood decay, auto-sleep and battery watch run once per loop.
static void egoFeatureTick(uint32_t now) {
  moodEngine.tick(now);

  ego::TimerSlot fired;
  while (timerStore.popDue(now, fired)) {
    egoSetNotify(fired.label[0] ? fired.label : "timer done", 6000);
    moodEngine.impulse(20, now, 4000);
    setExpressionByName("excited");
    Serial.print("[TIMER] fired: ");
    Serial.println(fired.label);
  }

  // Auto-sleep after two minutes without touch, host traffic or audio.
  const bool busy = audioCaptureEnabled || speakerStreamActive || routerState.status() == ego::RouterStatus::BUSY;
  if (!busy && !deviceAsleep && (uint32_t)(now - lastActivityAt) > 120000UL) {
    deviceAsleep = true;
    setState(EgoState::IDLE);
    setExpressionByName("sleepy");
    Serial.println("[FEATURE] auto-sleep");
  }

  // Router watchdog: a silent host must never leave the face stuck thinking.
  if (routerState.timedOut(now)) {
    routerState.fail("host timeout");
    setState(EgoState::ERROR_STATE);
    egoSetNotify("router timeout", 4000);
    Serial.println("[ROUTER] timeout");
  }

  const uint8_t battery = egoBatteryPercent();
  if (battery != 255 && battery <= 15 && (uint32_t)(now - notifyUntil) > 20000UL) {
    egoSetNotify("battery low", 5000);
    moodEngine.impulse(-15, now, 5000);
  }
}

static void egoRunOnDeviceTests() {
  uint16_t passed = 0;
  uint16_t failed = 0;
  char hex[65];
  uint8_t digest[32];

  ego::sha256("abc", 3, digest);
  ego::toHex(digest, 32, hex);
  if (strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0) ++passed; else ++failed;

  ego::hmacSha256((const uint8_t*)"key", 3, "The quick brown fox jumps over the lazy dog", 43, digest);
  ego::toHex(digest, 32, hex);
  if (strcmp(hex, "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8") == 0) ++passed; else ++failed;

  char b64[16];
  ego::base64Encode((const uint8_t*)"foo", 3, b64, sizeof(b64));
  if (strcmp(b64, "Zm9v") == 0) ++passed; else ++failed;

  ego::Command cmd;
  char line[] = "ROUTER SELECT web claude";
  if (ego::parseCommand(line, strlen(line), cmd) && cmd.argCount == 3 && strcmp(cmd.name, "ROUTER") == 0) ++passed; else ++failed;

  long value = 0;
  if (!ego::parseInt("101", 0, 100, value) && ego::parseInt("42", 0, 100, value)) ++passed; else ++failed;

  char small[8];
  ego::JsonWriter writer(small, sizeof(small));
  writer.beginObject(); writer.key("k"); writer.string("0123456789"); writer.endObject();
  if (!writer.ok()) ++passed; else ++failed;

  ego::RouterState probe;
  probe.addProvider("a", "A", "m", false, false);
  probe.addProvider("b", "B", "m", false, true);
  if (probe.select("b", nullptr) && probe.failover()) ++passed; else ++failed;

  ego::TimerStore timers;
  ego::TimerSlot slot;
  if (timers.add(ego::TimerKind::COUNTDOWN, 0, 10, "t") && !timers.popDue(5, slot) && timers.popDue(11, slot)) ++passed; else ++failed;

  ego::GestureDetector detector;
  detector.configure(30, 300, 700);
  detector.update(true, 0); detector.update(true, 40); detector.update(false, 100);
  detector.update(false, 140); detector.update(true, 200); detector.update(true, 240);
  detector.update(false, 300); detector.update(false, 340);
  detector.update(true, 400); detector.update(true, 440); detector.update(false, 500);
  if (detector.update(false, 540) == ego::Gesture::TRIPLE_TAP) ++passed; else ++failed;

  const uint8_t a[4] = {1, 2, 3, 4};
  const uint8_t b[4] = {1, 2, 3, 4};
  const uint8_t c[4] = {1, 2, 3, 5};
  if (ego::constantTimeEqual(a, b, 4) && !ego::constantTimeEqual(a, c, 4)) ++passed; else ++failed;

  Serial.print("[TEST] on-device core tests: ");
  Serial.print(passed);
  Serial.print(" passed, ");
  Serial.print(failed);
  Serial.println(" failed");
}

static void egoSelfTest() {
  bool ok = true;
  Serial.println("[SELFTEST] start");
  Serial.print("[SELFTEST] free_heap="); Serial.println(ESP.getFreeHeap());
  if (ESP.getFreeHeap() < 20000) ok = false;

  // OLED at 0x3C on the shared I2C bus.
  Wire.beginTransmission(0x3C);
  const bool displayFound = Wire.endTransmission() == 0;
  Serial.print("[SELFTEST] oled_0x3C="); Serial.println(displayFound ? "OK" : "MISSING");
  if (!displayFound) ok = false;

  // NVS round-trip in a scratch namespace.
  preferences.begin("ego-diag", false);
  preferences.putUInt("probe", 0x45474f31u);
  const uint32_t readback = preferences.getUInt("probe", 0);
  preferences.remove("probe");
  preferences.end();
  Serial.print("[SELFTEST] nvs="); Serial.println(readback == 0x45474f31u ? "OK" : "FAIL");
  if (readback != 0x45474f31u) ok = false;

  Serial.print("[SELFTEST] pairing_token="); Serial.println(pairToken[0] ? "SET" : "MISSING");
  if (pairToken[0] == '\0') ok = false;

  egoRunOnDeviceTests();
  Serial.print("[SELFTEST] result="); Serial.println(ok ? "PASS" : "FAIL");
}

static void egoDispatch(const ego::Command& cmd) {
  const char* name = cmd.name;

  if (strcmp(name, "TEST") == 0) { egoRunOnDeviceTests(); return; }
  if (strcmp(name, "SELFTEST") == 0) { egoSelfTest(); return; }

  if (strcmp(name, "ROUTER") == 0) {
    const char* action = cmd.argCount > 0 ? cmd.args[0] : "STATUS";
    if (strcmp(action, "LIST") == 0) {
      Serial.print("[ROUTER] providers="); Serial.println(routerState.providerCount());
      for (size_t i = 0; i < routerState.providerCount(); ++i) {
        const ego::ProviderInfo* info = routerState.providerAt(i);
        Serial.print("  ");
        Serial.print(info->id);
        Serial.print(" model=");
        Serial.print(info->model);
        Serial.print(" key=");
        Serial.print(info->requiresKey ? "required" : "none");
        Serial.print(" available=");
        Serial.println(info->available ? "yes" : "no");
      }
      return;
    }
    if (strcmp(action, "ADD") == 0 && cmd.argCount >= 5) {
      long requiresKey = 0, available = 1;
      const bool parsed = ego::parseInt(cmd.args[3], 0, 1, requiresKey) && ego::parseInt(cmd.args[4], 0, 1, available);
      if (!parsed || !routerState.addProvider(cmd.args[1], cmd.args[1], cmd.args[2], requiresKey == 1, available == 1)) {
        Serial.println("ERR ROUTER ADD id model needsKey(0/1) available(0/1)");
      } else {
        Serial.println("OK provider added");
      }
      return;
    }
    if (strcmp(action, "SELECT") == 0) {
      const char* id = cmd.argCount > 1 ? cmd.args[1] : nullptr;
      const char* model = cmd.argCount > 2 ? cmd.args[2] : nullptr;
      if (!routerState.select(id, model)) { Serial.print("ERR "); Serial.println(routerState.lastError()); }
      else { Serial.print("OK provider="); Serial.println(routerState.current()->id); }
      return;
    }
    if (strcmp(action, "ASK") == 0) {
      char prompt[ego::kMaxTextLen];
      egoJoinArgs(cmd, 1, prompt, sizeof(prompt));
      if (prompt[0] == '\0') { Serial.println("ERR ROUTER ASK <text>"); return; }
      if (!routerState.beginRequest(millis(), 25000)) { Serial.print("ERR "); Serial.println(routerState.lastError()); return; }
      setState(EgoState::THINKING);
      lastActivityAt = millis();
      Serial.print("OK router busy provider=");
      Serial.println(routerState.current()->id);
      return;
    }
    if (strcmp(action, "DELTA") == 0) {
      char text[ego::kMaxTextLen];
      egoJoinArgs(cmd, 1, text, sizeof(text));
      if (!routerState.appendDelta(text)) Serial.println("ERR delta rejected");
      else { if (currentState != EgoState::SPEAKING) setState(EgoState::SPEAKING); lastActivityAt = millis(); }
      return;
    }
    if (strcmp(action, "DONE") == 0) {
      routerState.complete();
      setState(EgoState::IDLE);
      Serial.print("OK reply=");
      Serial.println(routerState.reply());
      return;
    }
    if (strcmp(action, "ERROR") == 0 || strcmp(action, "FAIL") == 0) {
      routerState.fail(cmd.argCount > 1 ? cmd.args[1] : "provider error");
      setState(EgoState::ERROR_STATE);
      Serial.print("ERR "); Serial.println(routerState.lastError());
      return;
    }
    if (strcmp(action, "FAILOVER") == 0) {
      if (routerState.failover()) { Serial.print("OK provider="); Serial.println(routerState.current()->id); }
      else Serial.println("ERR no provider available");
      return;
    }
    // STATUS
    char json[512];
    ego::JsonWriter writer(json, sizeof(json));
    writer.beginObject();
    writer.key("status");
    switch (routerState.status()) {
      case ego::RouterStatus::IDLE: writer.string("idle"); break;
      case ego::RouterStatus::BUSY: writer.string("busy"); break;
      case ego::RouterStatus::ERROR: writer.string("error"); break;
      default: writer.string("offline"); break;
    }
    writer.key("providers"); writer.number((long)routerState.providerCount());
    const ego::ProviderInfo* info = routerState.current();
    writer.key("provider"); writer.string(info ? info->id : "");
    writer.key("model"); writer.string(info ? info->model : "");
    writer.key("requests"); writer.number((long)routerState.requests());
    writer.key("failures"); writer.number((long)routerState.failures());
    writer.key("fallbacks"); writer.number((long)routerState.fallbacks());
    writer.key("elapsed_ms"); writer.number((long)routerState.elapsedMs(millis()));
    writer.key("obd");
    writer.string(obdStarted ? ego::obd::stateName((uint8_t)obdAdapter.state()) : "off");
    writer.key("audit_events"); writer.number((long)auditLog.count());
    writer.key("audit_tampered"); writer.boolean(auditLog.tampered());
    writer.endObject();
    Serial.print("OK ");
    Serial.println(writer.ok() ? json : "{\"error\":\"status too big\"}");
    return;
  }

  if (strcmp(name, "OBD") == 0) {
    // Reading the car. Only OBD CLEAR CONFIRM ever writes to the bus, and it
    // needs OBD CLEAR ARM first, within 60 s: the same two-step rule the
    // factory reset uses, because clearing codes erases evidence.
    const char* action = cmd.argCount > 0 ? cmd.args[0] : "STATUS";
    if (strcmp(action, "START") == 0) {
      long rx = obdRxPin;
      long tx = obdTxPin;
      if (cmd.argCount >= 3) {
        if (!ego::parseInt(cmd.args[1], 0, 39, rx) || !ego::parseInt(cmd.args[2], 0, 39, tx)) {
          Serial.println("ERR OBD START [rxPin txPin]");
          return;
        }
      }
      egoObdStart((uint8_t)rx, (uint8_t)tx);
      Serial.printf("OK obd started rx=%ld tx=%ld baud=%d\n", rx, tx, EGO_OBD_BAUD);
      return;
    }
    if (strcmp(action, "STOP") == 0) {
      obdStarted = false;
      obdStreaming = false;
      obdAdapter.stop();
      obdPort.end();
      Serial.println("OK obd stopped");
      return;
    }
    if (strcmp(action, "POLL") == 0) {
      const bool on = cmd.argCount >= 2 && strcmp(cmd.args[1], "ON") == 0;
      if (cmd.argCount < 2 || (strcmp(cmd.args[1], "ON") != 0 && strcmp(cmd.args[1], "OFF") != 0)) {
        Serial.println("ERR OBD POLL ON|OFF");
        return;
      }
      obdStreaming = on;
      obdNextPollAt = millis();
      Serial.printf("OK obd poll %s\n", on ? "on" : "off");
      return;
    }
    if (strcmp(action, "DTC") == 0) {
      const char* which = cmd.argCount >= 2 ? cmd.args[1] : "STORED";
      uint8_t mode = 0x03;
      if (strcmp(which, "PENDING") == 0) mode = 0x07;
      else if (strcmp(which, "PERMANENT") == 0) mode = 0x0A;
      else if (strcmp(which, "STORED") != 0) { Serial.println("ERR OBD DTC STORED|PENDING|PERMANENT"); return; }
      Serial.println(obdAdapter.requestDtcs(mode) ? "OK reading dtcs" : "ERR obd is busy or not ready");
      return;
    }
    if (strcmp(action, "MONITOR") == 0) {
      Serial.println(obdAdapter.requestMonitorStatus() ? "OK reading monitor status" : "ERR obd is busy or not ready");
      return;
    }
    if (strcmp(action, "CLEAR") == 0) {
      if (cmd.argCount >= 2 && strcmp(cmd.args[1], "CONFIRM") == 0) {
        if (obdClearArmedAt == 0 || (uint32_t)(millis() - obdClearArmedAt) > EGO_OBD_CLEAR_WINDOW_MS) {
          Serial.println("ERR OBD CLEAR was not armed (send OBD CLEAR first, within 60 s)");
          return;
        }
        obdClearArmedAt = 0;
        egoAuditRecord(ego::audit::Event::ObdClear, "mode 04", true);
        obdAdapter.allowClear(true);
        const bool queued = obdAdapter.requestClearDtcs();
        obdAdapter.allowClear(false);   // one request, no standing permission
        Serial.println(queued ? "OK clearing dtcs" : "ERR obd is busy or not ready");
        return;
      }
      obdClearArmedAt = millis();
      Serial.println("WARNING: this erases the stored fault codes and the freeze frames on the car.");
      Serial.println("It does not fix anything, and it removes the evidence a mechanic needs.");
      Serial.println("Send OBD CLEAR CONFIRM within 60 s to do it.");
      return;
    }
    if (strcmp(action, "STATUS") == 0) {
      char json[512];
      ego::JsonWriter writer(json, sizeof(json));
      writer.beginObject();
      writer.key("state"); writer.string(ego::obd::stateName((uint8_t)obdAdapter.state()));
      writer.key("started"); writer.boolean(obdStarted);
      writer.key("streaming"); writer.boolean(obdStreaming);
      writer.key("answers"); writer.number((long)obdAdapter.answers());
      writer.key("timeouts"); writer.number((long)obdAdapter.timeouts());
      writer.key("mil");
      if (obdMilKnown) writer.boolean(obdMil); else writer.raw("null");
      writer.key("dtcs");
      if (obdMilKnown) writer.number((long)obdDtcCount); else writer.raw("null");
      writer.key("pids");
      writer.beginArray();
      for (size_t i = 0; i < ego::obd::pidCount() && i < EGO_OBD_MAX_VALUES; ++i) {
        if (!obdValueValid[i]) continue;
        const ego::obd::PidSpec* spec = ego::obd::pidAt(i);
        writer.beginObject();
        writer.key("p"); writer.string(spec->name);
        writer.key("v"); writer.number((long)(obdValues[i] * 10.0f));
        writer.key("u"); writer.string(spec->unit);
        writer.key("age_s"); writer.number((long)((millis() - obdValueAt[i]) / 1000u));
        writer.endObject();
      }
      writer.endArray();
      writer.endObject();
      Serial.print("OK ");
      Serial.println(writer.ok() ? json : "{\"error\":\"obd status too big\"}");
      return;
    }
    Serial.println("ERR OBD START|STOP|POLL ON|OFF|DTC|MONITOR|CLEAR|STATUS");
    return;
  }

  if (strcmp(name, "AUDIT") == 0) {
    // The log holds no secrets (event names, uptime seconds, an address), but
    // it does say when this device was attacked, so it needs the token like any
    // other command. Over USB serial it is already behind physical access.
    const char* action = cmd.argCount > 0 ? cmd.args[0] : "SHOW";
    if (strcmp(action, "CLEAR") == 0) {
      auditLog.clear();
      egoAuditPersist();
      Serial.println("OK audit cleared");
      return;
    }
    char json[768];
    if (!auditLog.render(json, sizeof(json))) {
      Serial.println("ERR audit log too big to render");
      return;
    }
    Serial.print("OK ");
    Serial.println(json);
    return;
  }

  if (strcmp(name, "TIMER") == 0) {
    const char* action = cmd.argCount > 0 ? cmd.args[0] : "LIST";
    if (strcmp(action, "ADD") == 0 && cmd.argCount >= 2) {
      long seconds = 0;
      if (!ego::parseInt(cmd.args[1], 1, 86400, seconds)) { Serial.println("ERR TIMER ADD <seconds 1..86400> [label]"); return; }
      char label[24];
      egoJoinArgs(cmd, 2, label, sizeof(label));
      if (!timerStore.add(ego::TimerKind::COUNTDOWN, millis(), (uint32_t)seconds * 1000UL, label)) { Serial.println("ERR timer table full"); return; }
      Serial.print("OK timer added seconds="); Serial.println(seconds);
      return;
    }
    if (strcmp(action, "CLEAR") == 0) { timerStore.cancelAll(); Serial.println("OK timers cleared"); return; }
    Serial.print("[TIMER] active="); Serial.println(timerStore.count());
    for (size_t i = 0; i < timerStore.count(); ++i) {
      const ego::TimerSlot* slot = timerStore.at(i);
      Serial.print("  ");
      Serial.print(slot->label[0] ? slot->label : "timer");
      Serial.print(" remaining_ms=");
      Serial.println((long)timerStore.remainingMs(i, millis()));
    }
    return;
  }

  if (strcmp(name, "NOTIFY") == 0) {
    char text[sizeof(notifyText)];
    egoJoinArgs(cmd, 0, text, sizeof(text));
    if (text[0] == '\0') { Serial.println("ERR NOTIFY <text>"); return; }
    egoSetNotify(text, 6000);
    Serial.println("OK notify");
    return;
  }

  if (strcmp(name, "PERSONA") == 0) {
    if (cmd.argCount == 0) { Serial.print("OK persona="); Serial.println(EGO_PERSONAS[activePersona]); return; }
    for (uint8_t i = 0; i < EGO_PERSONA_COUNT; ++i) {
      if (strcmp(cmd.args[0], EGO_PERSONAS[i]) == 0) { egoPersonaApply(i); Serial.println("OK persona"); return; }
    }
    Serial.println("ERR persona calm|playful|focused");
    return;
  }

  if (strcmp(name, "MOOD") == 0) {
    long value = 0;
    if (cmd.argCount >= 2 && strcmp(cmd.args[0], "SET") == 0 && ego::parseInt(cmd.args[1], -100, 100, value)) {
      moodEngine.setBase((int)value);
      Serial.println("OK mood");
      return;
    }
    if (cmd.argCount >= 2 && strcmp(cmd.args[0], "IMPULSE") == 0 && ego::parseInt(cmd.args[1], -100, 100, value)) {
      long holdMs = 4000;
      if (cmd.argCount >= 3) ego::parseInt(cmd.args[2], 100, 60000, holdMs);
      moodEngine.impulse((int)value, millis(), (uint32_t)holdMs);
      Serial.println("OK impulse");
      return;
    }
    Serial.print("[MOOD] value="); Serial.println((int)moodEngine.value(millis()));
    return;
  }

  if (strcmp(name, "SLEEP") == 0) {
    deviceAsleep = true; setState(EgoState::IDLE); setExpressionByName("sleepy");
    Serial.println("OK asleep"); return;
  }
  if (strcmp(name, "WAKE") == 0) {
    deviceAsleep = false; lastActivityAt = millis(); setState(EgoState::IDLE); setExpressionByName("waking_up");
    Serial.println("OK awake"); return;
  }
  if (strcmp(name, "PROVISION") == 0) {
    if (cmd.argCount > 0 && strcmp(cmd.args[0], "START") == 0) {
      Serial.println(egoProvisionStart() ? "OK provisioning started" : "ERR provisioning failed");
      return;
    }
    if (cmd.argCount > 0 && strcmp(cmd.args[0], "STOP") == 0) { egoProvisionStop("manual"); Serial.println("OK provisioning stopped"); return; }
    char json[200];
    ego::JsonWriter writer(json, sizeof(json));
    writer.beginObject();
    writer.key("active"); writer.boolean(provisioningActive);
    writer.key("ssid"); writer.string(provisioningSsid);
    writer.key("remaining_ms"); writer.number((long)((int32_t)(provisioningUntil - millis()) > 0 ? (int32_t)(provisioningUntil - millis()) : 0));
    writer.key("mdns"); writer.boolean(mdnsStarted);
    writer.endObject();
    Serial.print("OK "); Serial.println(writer.ok() ? json : "{\"error\":\"too big\"}");
    return;
  }
  if (strcmp(name, "MDNS") == 0) {
    egoMdnsStart();
    Serial.printf("OK mdns=%s host=ego-one.local ip=%s\n", mdnsStarted ? "up" : "down",
                  WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString().c_str() : "-");
    return;
  }
  if (strcmp(name, "WS") == 0) {
    if (cmd.argCount > 0 && strcmp(cmd.args[0], "ON") == 0) { wsEnabled = true; wsNextAttemptAt = millis(); Serial.println("OK ws enabled"); return; }
    if (cmd.argCount > 0 && strcmp(cmd.args[0], "OFF") == 0) { egoWsDisconnect("manual"); wsEnabled = false; Serial.println("OK ws disabled"); return; }
    char json[200];
    ego::JsonWriter writer(json, sizeof(json));
    writer.beginObject();
    writer.key("enabled"); writer.boolean(wsEnabled);
    writer.key("connected"); writer.boolean(wsConnected);
    writer.key("out"); writer.number((long)wsFramesOut);
    writer.key("in"); writer.number((long)wsFramesIn);
    writer.key("reconnects"); writer.number((long)wsReconnects);
    writer.endObject();
    Serial.print("OK "); Serial.println(writer.ok() ? json : "{\"error\":\"too big\"}");
    return;
  }
  if (strcmp(name, "MQTT") == 0) {
    if (cmd.argCount > 0 && strcmp(cmd.args[0], "ON") == 0) { mqttEnabled = true; mqttNextAttemptAt = millis(); Serial.println("OK mqtt enabled"); return; }
    if (cmd.argCount > 0 && strcmp(cmd.args[0], "OFF") == 0) { egoMqttDisconnect("manual"); mqttEnabled = false; Serial.println("OK mqtt disabled"); return; }
    char json[220];
    ego::JsonWriter writer(json, sizeof(json));
    writer.beginObject();
    writer.key("enabled"); writer.boolean(mqttEnabled);
    writer.key("connected"); writer.boolean(mqttConnected);
    writer.key("device"); writer.string(mqttDeviceId);
    writer.key("topic_status"); writer.string(mqttTopicStatus);
    writer.key("out"); writer.number((long)mqttPacketsOut);
    writer.key("in"); writer.number((long)mqttPacketsIn);
    writer.key("reconnects"); writer.number((long)mqttReconnects);
    writer.key("next_retry_ms"); writer.number((long)((int32_t)(mqttNextAttemptAt - millis()) > 0 ? (int32_t)(mqttNextAttemptAt - millis()) : 0));
    writer.endObject();
    Serial.print("OK "); Serial.println(writer.ok() ? json : "{\"error\":\"too big\"}");
    return;
  }
  if (strcmp(name, "OTA") == 0) {
    const char* action = cmd.argCount > 0 ? cmd.args[0] : "STATUS";
    if (strcmp(action, "STATUS") == 0) { egoOtaStatus(); return; }
    if (strcmp(action, "CONFIRM") == 0) { egoOtaConfirm(); return; }
    if (strcmp(action, "UPDATE") == 0 && cmd.argCount >= 2) { egoOtaRun(cmd.args[1]); return; }
    Serial.println("ERR OTA UPDATE <https url> | OTA STATUS | OTA CONFIRM");
    return;
  }
  if (strcmp(name, "STATUS") == 0) {
    // One-line JSON for the dashboard: heap, uptime, wifi, expression, battery.
    // Field names are the dashboard contract, so the buffer grows instead of
    // the names shrinking. Worst case measured by tests/test_status_json.cpp
    // (422 bytes); 256 made every STATUS reply answer "status too big".
    char json[512];
    ego::JsonWriter writer(json, sizeof(json));
    writer.beginObject();
    writer.key("fw"); writer.string(FIRMWARE_VERSION);
    writer.key("state"); writer.string(stateName(currentState));
    writer.key("face"); writer.string(expressionName(currentExpression));
    writer.key("heap"); writer.number((long)ESP.getFreeHeap());
    writer.key("uptime_s"); writer.number((long)(millis() / 1000UL));
    writer.key("wifi"); writer.boolean(WiFi.status() == WL_CONNECTED);
    writer.key("ip"); writer.string(WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString().c_str() : "");
    writer.key("mic"); writer.boolean(audioCaptureEnabled);
    writer.key("spk"); writer.boolean(speakerStreamActive);
    writer.key("boot_epoch"); writer.number((long)egoBootEpoch);
    writer.key("rate_dropped"); writer.number((long)(udpCommandBucket.dropped() +
                                                     mediaBucket.dropped() +
                                                     speakerBucket.dropped()));
    writer.key("flash_enc"); writer.boolean(esp_flash_encryption_enabled());
    writer.key("secure_boot"); writer.boolean(esp_secure_boot_enabled());
    writer.key("audio_session"); writer.boolean(audioSession.ready());
    writer.key("audio_rejected"); writer.number((long)audioFramesRejected);
    const uint8_t percent = egoBatteryPercent();
    writer.key("battery");
    if (percent == 255) writer.string("unknown"); else writer.number((long)percent);
    writer.key("persona"); writer.string(EGO_PERSONAS[activePersona]);
    writer.key("timers"); writer.number((long)timerStore.count());
    writer.key("mdns"); writer.boolean(mdnsStarted);
    writer.key("rssi"); writer.number((long)(WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0));
    writer.key("host_last_seen_s"); writer.number((long)((millis() - lastHostCommandAt) / 1000UL));
    writer.key("commands_ok"); writer.number((long)commandsAccepted);
    writer.key("commands_rejected"); writer.number((long)unpairedCommandsDropped);
    writer.key("mqtt"); writer.boolean(mqttConnected);
    writer.key("ws"); writer.boolean(wsConnected);
    writer.key("ota"); writer.string(ego::ota::stateName(otaLastState));
    writer.key("ota_pending"); writer.boolean(otaRollback.pending);
    writer.key("router");
    switch (routerState.status()) {
      case ego::RouterStatus::IDLE: writer.string("idle"); break;
      case ego::RouterStatus::BUSY: writer.string("busy"); break;
      case ego::RouterStatus::ERROR: writer.string("error"); break;
      default: writer.string("offline"); break;
    }
    writer.endObject();
    const char* payload = writer.ok() ? json : "{\"error\":\"status too big\"}";
    Serial.print("[STATUS] "); Serial.println(payload);
    // The TLS link gets the same JSON, so a host on the link can poll status the
    // way the UDP dashboard does.
    if (linkClient.connected()) {
      linkClient.println(payload);
    }
    // Reply to whoever asked over UDP (the dashboard polls this).
    if (udpStarted) {
      const IPAddress replyIp = udp.remoteIP();
      const uint16_t replyPort = udp.remotePort();
      if (replyPort > 0 && replyIp != IPAddress() && udp.beginPacket(replyIp, replyPort)) {
        udp.print(payload);
        udp.endPacket();
      }
    }
    return;
  }
  if (strcmp(name, "BATTERY") == 0) {
    const uint8_t percent = egoBatteryPercent();
    if (percent == 255) Serial.println("OK battery=unknown (no sense pin wired)");
    else { Serial.print("OK battery_percent="); Serial.println(percent); }
    return;
  }
  if (strcmp(name, "TOKEN") == 0) {
    // Physical serial access only. The token is never printed over the network.
    // v1.5.2: TOKEN ROTATE actually rotates. Before this it printed the old
    // token and ignored the argument, so the dashboard button looked like it
    // worked and changed nothing.
    if (cmd.argCount >= 2 && strcmp(cmd.args[0], "ROTATE") == 0) {
      if (!egoRotateToken()) {
        Serial.println("ERR token rotate failed");
        return;
      }
      Serial.print("OK token rotated; the new token is ");
      Serial.println(pairToken);
      Serial.println("Update the host bridge (--token or config/secrets.json) and every other host now.");
      return;
    }
    Serial.print("[TOKEN] ");
    Serial.println(pairToken[0] ? pairToken : "unset");
    return;
  }

  Serial.println("ERR unhandled extended command");
}

static bool egoHandleExtended(const char* raw) {
  if (raw == nullptr || *raw == '\0') return false;
  const size_t length = strlen(raw);
  if (length == 0 || length > ego::kMaxCommandLen) return false;
  char buffer[ego::kMaxCommandLen + 1];
  memcpy(buffer, raw, length);
  buffer[length] = '\0';
  ego::Command cmd;
  if (!ego::parseCommand(buffer, length, cmd)) return false;
  const char* name = cmd.name;
  static const char* const extended[] = {"ROUTER", "TIMER", "NOTIFY", "PERSONA", "MOOD",
                                         "SLEEP", "WAKE", "BATTERY", "TOKEN", "SELFTEST", "TEST", "STATUS", "OTA", "MQTT", "WS", "MDNS", "PROVISION", "AUDIT", "OBD"};
  bool handled = false;
  for (size_t i = 0; i < sizeof(extended) / sizeof(extended[0]); ++i) {
    if (strcmp(name, extended[i]) == 0) { handled = true; break; }
  }
  if (!handled) return false;
  egoDispatch(cmd);
  return true;
}


// ------------------------------ Signed OTA --------------------------------
// Flow: fetch <url>.manifest, verify it parses, stream <url> into Update while
// hashing, verify hash + RSA signature, then commit. A failed check calls
// Update.abort() so nothing bootable is written.
static bool egoOtaVerify(const uint8_t digest[32], const uint8_t* signature,
                         size_t signatureLength, void* context) {
  (void)context;
  if (signature == nullptr || signatureLength != 256) return false;
  mbedtls_pk_context key;
  mbedtls_pk_init(&key);
  int rc = mbedtls_pk_parse_public_key(
      &key, (const unsigned char*)EGO_OTA_PUBLIC_KEY, sizeof(EGO_OTA_PUBLIC_KEY));
  if (rc == 0) {
    rc = mbedtls_pk_verify(&key, MBEDTLS_MD_SHA256, digest, 32, signature, signatureLength);
  }
  mbedtls_pk_free(&key);
  if (rc != 0) Serial.printf("[OTA] signature check failed (mbedtls %d)\n", rc);
  return rc == 0;
}

// The OTA download must verify the server certificate. HTTPClient::begin(url)
// with no client builds a WiFiClientSecure and calls setInsecure() on this core
// (2.0.17), which is why the client is created here with the CA from secrets.h
// and passed in explicitly. No CA, no OTA.
static bool egoOtaTlsReady() {
#ifdef EGO_OTA_ROOT_CA
  if (EGO_OTA_ROOT_CA[0] == '\0') {
    Serial.println("ERR OTA needs EGO_OTA_ROOT_CA in secrets.h");
    return false;
  }
  return true;
#else
  Serial.println("ERR OTA needs EGO_OTA_ROOT_CA in secrets.h");
  return false;
#endif
}

// Device id used to bind an OTA manifest to this robot.
static const char* egoDeviceId() {
  static char id[24] = {0};
  if (id[0] == '\0') {
    uint8_t mac[6] = {0};
    WiFi.macAddress(mac);
    snprintf(id, sizeof(id), "ego-%02x%02x%02x", mac[3], mac[4], mac[5]);
  }
  return id;
}

static bool egoOtaFetchManifest(const char* url, ego::ota::Manifest& out) {
  if (!egoOtaTlsReady()) return false;
  char manifestUrl[192];
  snprintf(manifestUrl, sizeof(manifestUrl), "%s.manifest", url);
  WiFiClientSecure otaClient;
#ifdef EGO_OTA_ROOT_CA
  otaClient.setCACert(EGO_OTA_ROOT_CA);
#endif
  HTTPClient http;
  http.setTimeout(8000);
  if (!http.begin(otaClient, manifestUrl)) {
    Serial.println("[OTA] cannot open manifest url");
    return false;
  }
  const int code = http.GET();
  if (code != 200) {
    Serial.printf("[OTA] manifest http %d\n", code);
    http.end();
    return false;
  }
  char body[ego::ota::kMaxManifestBytes + 1];
  const int read = http.getStreamPtr()->readBytes(body, ego::ota::kMaxManifestBytes);
  http.end();
  if (read <= 0) {
    Serial.println("[OTA] empty manifest");
    return false;
  }
  body[read] = '\0';
  char error[48];
  const bool parsed = ego::ota::parseManifest(body, (size_t)read, out, error, sizeof(error));
  if (!parsed) {
    Serial.print("[OTA] manifest rejected: ");
    Serial.println(error);
  }
  return parsed;
}

static void egoOtaRun(const char* url) {
  if (WiFi.status() != WL_CONNECTED) { Serial.println("ERR Wi-Fi is not connected"); return; }
  if (url == nullptr || *url == '\0' || strlen(url) > 160) { Serial.println("ERR OTA <https url>"); return; }
  if (strncmp(url, "https://", 8) != 0) {
    // Plain HTTP would let anyone on the path swap the image; the signature
    // would still catch it, but refuse anyway to keep the rule simple.
    Serial.println("ERR OTA requires https");
    return;
  }
  if (speakerStreamActive || audioCaptureEnabled) { Serial.println("ERR stop audio before OTA"); return; }

  ego::ota::Manifest manifest;
  if (!egoOtaFetchManifest(url, manifest)) { otaLastState = ego::ota::State::IDLE; return; }

  if (!egoOtaTlsReady()) { otaLastState = ego::ota::State::IDLE; return; }
  WiFiClientSecure otaClient;
#ifdef EGO_OTA_ROOT_CA
  otaClient.setCACert(EGO_OTA_ROOT_CA);
#endif
  HTTPClient http;
  http.setTimeout(15000);
  if (!http.begin(otaClient, url)) { Serial.println("[OTA] cannot open image url"); return; }
  const int code = http.GET();
  if (code != 200) { Serial.printf("[OTA] image http %d\n", code); http.end(); return; }
  const int declared = http.getSize();
  if (declared > 0 && (uint32_t)declared != manifest.size) {
    Serial.println("[OTA] content-length does not match manifest");
    http.end();
    return;
  }
  if (!Update.begin(manifest.size)) {
    Serial.printf("[OTA] not enough space: %s\n", Update.errorString());
    http.end();
    return;
  }

  otaJob.begin(manifest, FIRMWARE_VERSION, egoDeviceId());
  egoAuditRecord(ego::audit::Event::OtaStart, manifest.version, true);
  otaLastState = ego::ota::State::RECEIVING;
  WiFiClient* stream = http.getStreamPtr();
  uint8_t buffer[1024];
  bool aborted = false;
  size_t received = 0;
  // v1.5.2: stop at the size the manifest signed. The old loop only ended when
  // the server closed the connection, so a server that kept it open (chunked,
  // keep-alive, or a stalled socket) left loop() blocked in here forever with
  // the face frozen. The two bounds below are what makes it terminate: the
  // signed length, and a hard wall-clock ceiling for a transfer that stalls.
  const uint32_t otaStartedAt = millis();
  constexpr uint32_t OTA_TRANSFER_TIMEOUT_MS = 180000;
  while (http.connected() && received < manifest.size) {
    if ((uint32_t)(millis() - otaStartedAt) > OTA_TRANSFER_TIMEOUT_MS) {
      Serial.println("[OTA] transfer timed out");
      aborted = true;
      break;
    }
    const size_t available = stream->available();
    if (available == 0) { delay(1); continue; }
    size_t toRead = available > sizeof(buffer) ? sizeof(buffer) : available;
    if (toRead > manifest.size - received) toRead = manifest.size - received;
    const int read = stream->readBytes(buffer, toRead);
    if (read <= 0) break;
    received += (size_t)read;
    if (!otaJob.feed(buffer, (size_t)read)) {
      Serial.println("[OTA] stream exceeds manifest size");
      aborted = true;
      break;
    }
    if (Update.write(buffer, (size_t)read) != (size_t)read) {
      Serial.printf("[OTA] flash write failed: %s\n", Update.errorString());
      aborted = true;
      break;
    }
  }
  http.end();

  if (!aborted && received != manifest.size) {
    // The connection dropped early: the image is short, so nothing may be
    // committed.
    Serial.printf("[OTA] short image: %u of %u bytes\n", (unsigned)received,
                  (unsigned)manifest.size);
    aborted = true;
  }

  if (aborted) {
    Update.abort();
    otaLastState = otaJob.state();
    egoAuditRecord(ego::audit::Event::OtaFail, "transfer aborted", true);
    return;
  }

  const ego::ota::State result = otaJob.finish(egoOtaVerify, nullptr);
  otaLastState = result;
  if (result != ego::ota::State::READY) {
    // Nothing is committed: the running image stays in place.
    Update.abort();
    Serial.print("[OTA] rejected: ");
    Serial.println(ego::ota::stateName(result));
    egoAuditRecord(ego::audit::Event::OtaFail, ego::ota::stateName(result), true);
    return;
  }
  if (!Update.end(true)) {
    Serial.printf("[OTA] commit failed: %s\n", Update.errorString());
    otaLastState = ego::ota::State::IDLE;
    return;
  }

  strncpy(otaLastVersion, manifest.version, sizeof(otaLastVersion) - 1);
  preferences.begin("ego-ota", false);
  preferences.putString("version", manifest.version);
  preferences.putUChar("pending", 1);
  preferences.end();
  ego::ota::rollbackBegin(otaRollback, millis(), OTA_ROLLBACK_WINDOW_MS);
  egoAuditRecord(ego::audit::Event::OtaOk, manifest.version, true);
  Serial.printf("[OTA] %s verified and written; rebooting in 2 s (send OTA CONFIRM after reboot)\n",
                manifest.version);
  delay(2000);
  ESP.restart();
}

static void egoOtaStatus() {
  char json[256];
  ego::JsonWriter writer(json, sizeof(json));
  writer.beginObject();
  writer.key("state"); writer.string(ego::ota::stateName(otaLastState));
  writer.key("running_version"); writer.string(FIRMWARE_VERSION);
  writer.key("last_version"); writer.string(otaLastVersion);
  writer.key("pending_confirm"); writer.boolean(otaRollback.pending);
  writer.key("confirm_in_ms"); writer.number((long)ego::ota::rollbackRemainingMs(otaRollback, millis()));
  writer.endObject();
  Serial.print("OK "); Serial.println(writer.ok() ? json : "{\"error\":\"status too big\"}");
}

static void egoOtaConfirm() {
  ego::ota::rollbackConfirm(otaRollback);
  preferences.begin("ego-ota", false);
  preferences.putUChar("pending", 0);
  preferences.end();
  esp_ota_mark_app_valid_cancel_rollback();
  Serial.println("OK OTA confirmed; this image is now the fallback-free boot target");
}

// Runs once from setup(): if the previous boot wrote an image and it never
// confirmed itself, switch the boot target back and restart.
static void egoOtaBootCheck(uint32_t now) {
  preferences.begin("ego-ota", true);
  const uint8_t pending = preferences.getUChar("pending", 0);
  String lastVersion = preferences.getString("version", "");
  preferences.end();
  if (pending == 0) {
    otaRollback.pending = false;
    otaRollback.confirmed = true;
    return;
  }
  ego::ota::rollbackBegin(otaRollback, now, OTA_ROLLBACK_WINDOW_MS);
  Serial.printf("[OTA] image %s is on probation for %u ms; send OTA CONFIRM\n",
                lastVersion.c_str(), (unsigned)OTA_ROLLBACK_WINDOW_MS);
}

// Called every loop pass: the probation deadline is enforced here.
static void egoOtaRollbackTick(uint32_t now) {
  if (!ego::ota::rollbackDue(otaRollback, now)) return;
  otaRollback.pending = false;
  preferences.begin("ego-ota", false);
  preferences.putUChar("pending", 0);
  preferences.end();
  Serial.println("[OTA][ROLLBACK] new image never confirmed; reverting boot partition");
  const esp_partition_t* running = esp_ota_get_running_partition();
  const esp_partition_t* previous = esp_ota_get_next_update_partition(nullptr);
  if (previous != nullptr && running != nullptr && previous != running) {
    if (esp_ota_set_boot_partition(previous) == ESP_OK) {
      delay(500);
      ESP.restart();
    }
  }
  Serial.println("[OTA][ROLLBACK] no other partition to fall back to; staying put");
}


// ---------------------------- MQTT over TLS -------------------------------
// The broker connection is TLS with the CA from secrets.h; plain TCP is never
// used. Commands arriving on ego/<id>/cmd must still carry
// the AUTH2 envelope, because the broker only proves the
// publisher's broker identity, not ours, and it sees the payload in clear.
static void egoMqttInitTopics() {
  uint8_t mac[6] = {0};
  WiFi.macAddress(mac);
  snprintf(mqttDeviceId, sizeof(mqttDeviceId), "ego-%02x%02x%02x", mac[3], mac[4], mac[5]);
  snprintf(mqttTopicStatus, sizeof(mqttTopicStatus), "ego/%s/status", mqttDeviceId);
  snprintf(mqttTopicCommand, sizeof(mqttTopicCommand), "ego/%s/cmd", mqttDeviceId);
}

static bool egoMqttConnect() {
  if (!mqttEnabled || WiFi.status() != WL_CONNECTED) return false;
  if (strlen(EGO_MQTT_HOST) == 0 || EGO_MQTT_PORT == 0) return false;
  mqttClient.setCACert(EGO_MQTT_ROOT_CA);
  // v1.5.2: 2 s, not 6. WiFiClientSecure::connect() blocks, so the face stops
  // for as long as this takes; 2 s is the shortest timeout that still works on
  // a slow link, and egoMqttTick() skips the attempt entirely while audio is
  // running.
  mqttClient.setTimeout(2);
  if (!mqttClient.connect(EGO_MQTT_HOST, EGO_MQTT_PORT)) {
    Serial.println("[MQTT] TLS connect failed");
    mqttClient.stop();  // release any partial TLS state before the retry
    return false;
  }
  uint8_t packet[ego::mqtt::kMaxPacketLength];
  const size_t length = ego::mqtt::buildConnect(packet, sizeof(packet), mqttDeviceId,
                                                EGO_MQTT_USER, EGO_MQTT_PASSWORD, 45);
  if (length == 0 || mqttClient.write(packet, length) != length) {
    Serial.println("[MQTT] CONNECT write failed");
    mqttClient.stop();
    return false;
  }
  mqttPacketsOut++;
  // Wait for CONNACK (2 + 2 bytes) with a bounded timeout. v1.5.2 cut this
  // from 5 s to 1.5 s: a broker that answers later than that is a broker the
  // robot does not need to be connected to this second.
  const uint32_t deadline = millis() + 1500;
  uint8_t response[8];
  size_t received = 0;
  while (millis() < deadline && received < 4) {
    if (mqttClient.available() > 0) response[received++] = (uint8_t)mqttClient.read();
  }
  ego::mqtt::PacketType type;
  ego::mqtt::Publish publish;
  size_t consumed = 0;
  uint8_t code = 0;
  if (received < 4 || !ego::mqtt::decodePacket(response, received, type, publish, consumed, code) ||
      type != ego::mqtt::PacketType::CONNACK || code != 0) {
    Serial.println("[MQTT] CONNACK rejected");
    mqttClient.stop();
    return false;
  }
  const size_t subscribe = ego::mqtt::buildSubscribe(packet, sizeof(packet), mqttTopicCommand,
                                                     mqttPacketId++);
  if (subscribe > 0) {
    mqttClient.write(packet, subscribe);
    mqttPacketsOut++;
  }
  mqttConnected = true;
  mqttLastPublishAt = 0;
  mqttBackoff.reset();
  Serial.printf("[MQTT] connected to %s:%d as %s\n", EGO_MQTT_HOST, EGO_MQTT_PORT, mqttDeviceId);
  egoMqttPublishStatus();
  return true;
}

static void egoMqttDisconnect(const char* reason) {
  if (!mqttConnected) return;
  uint8_t packet[4];
  const size_t length = ego::mqtt::buildDisconnect(packet, sizeof(packet));
  if (length > 0) mqttClient.write(packet, length);
  mqttClient.stop();
  mqttConnected = false;
  const uint32_t delayMs = mqttBackoff.next();
  mqttNextAttemptAt = millis() + delayMs;
  mqttReconnects++;
  Serial.printf("[MQTT] disconnected (%s), retry in %u ms\n", reason ? reason : "?",
                (unsigned)delayMs);
}

static void egoMqttPublishStatus() {
  if (!mqttConnected) return;
  char payload[ego::mqtt::kMaxPayloadLength];
  ego::JsonWriter writer(payload, sizeof(payload));
  writer.beginObject();
  writer.key("fw"); writer.string(FIRMWARE_VERSION);
  writer.key("state"); writer.string(stateName(currentState));
  writer.key("face"); writer.string(expressionName(currentExpression));
  writer.key("heap"); writer.number((long)ESP.getFreeHeap());
  writer.key("uptime_s"); writer.number((long)(millis() / 1000UL));
  writer.key("wifi"); writer.boolean(WiFi.status() == WL_CONNECTED);
  writer.key("router");
  switch (routerState.status()) {
    case ego::RouterStatus::IDLE: writer.string("idle"); break;
    case ego::RouterStatus::BUSY: writer.string("busy"); break;
    case ego::RouterStatus::ERROR: writer.string("error"); break;
    default: writer.string("offline"); break;
  }
  writer.endObject();
  if (!writer.ok()) return;
  uint8_t packet[ego::mqtt::kMaxPacketLength];
  const size_t length = ego::mqtt::buildPublish(packet, sizeof(packet), mqttTopicStatus, payload, true);
  if (length > 0 && mqttClient.write(packet, length) == length) {
    mqttPacketsOut++;
    mqttLastPublishAt = millis();
  }
}

static void egoMqttHandleIncoming() {
  uint8_t buffer[ego::mqtt::kMaxPacketLength + 8];
  size_t used = 0;
  while (mqttClient.available() > 0 && used < sizeof(buffer)) {
    const int value = mqttClient.read();
    if (value < 0) break;
    buffer[used++] = (uint8_t)value;
    if (used < 2) continue;
    size_t remaining = 0, lengthBytes = 0;
    if (!ego::mqtt::readRemainingLength(buffer + 1, used - 1, remaining, lengthBytes)) continue;
    if (used < 1 + lengthBytes + remaining) continue;  // wait for the rest
    ego::mqtt::PacketType type;
    ego::mqtt::Publish publish;
    size_t consumed = 0;
    uint8_t code = 0;
    if (!ego::mqtt::decodePacket(buffer, used, type, publish, consumed, code)) {
      egoMqttDisconnect("malformed packet");
      return;
    }
    mqttPacketsIn++;
    if (type == ego::mqtt::PacketType::PUBLISH) {
      // The broker terminates TLS, so a broker identity is not a device
      // identity: every command still needs AUTH2 (v1.5.2: the token is no
      // longer in the payload). No lockout here: the broker already decides who
      // may publish, and a wrong-token publish must not throttle the owner.
      const char* inner = nullptr;
      const ego::auth::Result result = lanAuth.authorizeLine(publish.payload, millis(), &inner, false);
      if (result == ego::auth::Result::OK) {
        ++acceptedSinceSave;
        egoPersistNonceFloor(millis());
        processHostCommand(inner);
      } else {
        unpairedCommandsDropped++;
        Serial.printf("[MQTT] command refused (%s)\n", ego::auth::resultName(result));
      }
    }
    memmove(buffer, buffer + consumed, used - consumed);
    used -= consumed;
  }
}

static void egoMqttTick(uint32_t now) {
  if (!mqttEnabled) return;
  // A reconnect blocks loop() while the TLS handshake runs. Never do it in the
  // middle of playback or capture: the face and the audio come first, and the
  // backoff will try again a few seconds later.
  if (speakerStreamActive || audioCaptureEnabled) return;
  if (!mqttConnected) {
    if ((int32_t)(now - mqttNextAttemptAt) < 0) return;
    if (!egoMqttConnect()) {
      mqttNextAttemptAt = now + mqttBackoff.next();
      return;
    }
  }
  if (!mqttClient.connected()) {
    egoMqttDisconnect("socket closed");
    return;
  }
  egoMqttHandleIncoming();
  if ((uint32_t)(now - mqttLastPublishAt) >= 30000UL) egoMqttPublishStatus();
  static uint32_t lastPing = 0;
  if ((uint32_t)(now - lastPing) >= 20000UL) {
    lastPing = now;
    uint8_t packet[4];
    const size_t length = ego::mqtt::buildPingReq(packet, sizeof(packet));
    if (length > 0) mqttClient.write(packet, length);
  }
}


// --------------------------- WebSocket over TLS ---------------------------
// Same command surface as the other transports, one text frame per message.
// The TLS socket carries the browser dashboard when the host is not on the LAN;
// every command frame must still carry the AUTH2 envelope.
static void egoWsSend(const char* text) {
  if (!wsConnected || text == nullptr) return;
  uint8_t frame[ego::ws::kMaxFramePayload + 16];
  const size_t length = ego::ws::encodeFrame(frame, sizeof(frame), ego::ws::Opcode::TEXT, text,
                                             strlen(text), esp_random());
  if (length > 0 && wsClient.write(frame, length) == length) {
    wsFramesOut++;
    wsLastSendAt = millis();
  }
}

static bool egoWsConnect() {
  if (!wsEnabled || WiFi.status() != WL_CONNECTED) return false;
  if (strlen(EGO_WS_HOST) == 0 || EGO_WS_PORT == 0) return false;
  wsClient.setCACert(EGO_WS_ROOT_CA);
  wsClient.setTimeout(2);   // v1.5.2: was 6; see the note in egoMqttConnect
  if (!wsClient.connect(EGO_WS_HOST, EGO_WS_PORT)) {
    Serial.println("[WS] TLS connect failed");
    wsClient.stop();  // release any partial TLS state before the retry
    return false;
  }
  uint8_t randomBytes[ego::ws::kKeyBytes];
  for (size_t i = 0; i < sizeof(randomBytes); ++i) randomBytes[i] = (uint8_t)(esp_random() & 0xff);
  char key[ego::ws::kKeyBase64Length + 1];
  if (!ego::ws::makeKey(randomBytes, key)) { wsClient.stop(); return false; }
  char request[320];
  const size_t length = ego::ws::buildHandshake(request, sizeof(request), EGO_WS_HOST, wsPath, key,
                                                EGO_WS_PORT);
  if (length == 0 || wsClient.write((const uint8_t*)request, length) != length) {
    wsClient.stop();
    return false;
  }
  // Read the HTTP response headers and check the accept value.
  char headers[384];
  size_t used = 0;
  const uint32_t deadline = millis() + 2000;   // v1.5.2: was 6 s
  while (millis() < deadline && used < sizeof(headers) - 1) {
    if (wsClient.available() > 0) {
      const int value = wsClient.read();
      if (value < 0) break;
      headers[used++] = (char)value;
      headers[used] = '\0';
      if (strstr(headers, "\r\n\r\n") != nullptr) break;
    }
  }
  headers[used] = '\0';
  const char* accept = strstr(headers, "Sec-WebSocket-Accept:");
  if (strstr(headers, "101") == nullptr || accept == nullptr) {
    Serial.println("[WS] handshake rejected");
    wsClient.stop();
    return false;
  }
  char acceptValue[64];
  size_t index = 0;
  const char* cursor = accept + strlen("Sec-WebSocket-Accept:");
  while (*cursor == ' ') ++cursor;
  while (*cursor != '\0' && *cursor != '\r' && *cursor != '\n' && index + 1 < sizeof(acceptValue)) {
    acceptValue[index++] = *cursor++;
  }
  acceptValue[index] = '\0';
  if (!ego::ws::verifyAccept(key, acceptValue)) {
    Serial.println("[WS] bad Sec-WebSocket-Accept");
    wsClient.stop();
    return false;
  }
  wsConnected = true;
  wsBackoff.reset();
  Serial.printf("[WS] connected to %s:%d%s\n", EGO_WS_HOST, EGO_WS_PORT, wsPath);
  char hello[64];
  snprintf(hello, sizeof(hello), "{\"hello\":\"ego-one\",\"fw\":\"%s\"}", FIRMWARE_VERSION);
  egoWsSend(hello);
  return true;
}

static void egoWsDisconnect(const char* reason) {
  if (!wsConnected) return;
  uint8_t frame[8];
  const size_t length = ego::ws::encodeFrame(frame, sizeof(frame), ego::ws::Opcode::CLOSE, nullptr, 0,
                                             esp_random());
  if (length > 0) wsClient.write(frame, length);
  wsClient.stop();
  wsConnected = false;
  wsNextAttemptAt = millis() + wsBackoff.next();
  wsReconnects++;
  Serial.printf("[WS] disconnected (%s)\n", reason ? reason : "?");
}

static void egoWsHandleIncoming() {
  uint8_t buffer[ego::ws::kMaxFramePayload + 16];
  size_t used = 0;
  while (wsClient.available() > 0 && used < sizeof(buffer)) {
    const int value = wsClient.read();
    if (value < 0) break;
    buffer[used++] = (uint8_t)value;
  }
  if (used == 0) return;
  ego::ws::Frame frame;
  size_t consumed = 0;
  if (!ego::ws::decodeFrame(buffer, used, frame, consumed)) {
    egoWsDisconnect("malformed frame");
    return;
  }
  wsFramesIn++;
  if (frame.opcode == ego::ws::Opcode::PING) {
    uint8_t pong[32];
    const size_t length = ego::ws::encodeFrame(pong, sizeof(pong), ego::ws::Opcode::PONG,
                                               frame.payload, frame.payloadLength, esp_random());
    if (length > 0) wsClient.write(pong, length);
    return;
  }
  if (frame.opcode == ego::ws::Opcode::CLOSE) { egoWsDisconnect("peer close"); return; }
  if (frame.opcode != ego::ws::Opcode::TEXT) return;

  {
    // Same rule as UDP, per client address: one noisy peer is throttled, the
    // owner's dashboard is not.
    const uint32_t source = (uint32_t)wsClient.remoteIP();
    const uint32_t now = millis();
    if (!wsLimiter.allow(source, now)) return;
    const char* inner = nullptr;
    const ego::auth::Result result = lanAuth.authorizeLine(frame.payload, now, &inner, false);
    if (result == ego::auth::Result::OK) {
      wsLimiter.recordSuccess(source);
      ++acceptedSinceSave;
      egoPersistNonceFloor(now);
      processHostCommand(inner);
    } else {
      wsLimiter.recordFailure(source, now);
      unpairedCommandsDropped++;
      Serial.printf("[WS] command refused (%s)\n", ego::auth::resultName(result));
    }
  }
}

static void egoWsTick(uint32_t now) {
  if (!wsEnabled) return;
  // Same rule as MQTT: no handshake while the speaker or the microphone is
  // running.
  if (speakerStreamActive || audioCaptureEnabled) return;
  if (!wsConnected) {
    if ((int32_t)(now - wsNextAttemptAt) < 0) return;
    if (!egoWsConnect()) { wsNextAttemptAt = now + wsBackoff.next(); return; }
  }
  if (!wsClient.connected()) { egoWsDisconnect("socket closed"); return; }
  egoWsHandleIncoming();
  if ((uint32_t)(now - wsLastSendAt) >= 30000UL) {
    char payload[ego::ws::kMaxFramePayload];
    ego::JsonWriter writer(payload, sizeof(payload));
    writer.beginObject();
    writer.key("fw"); writer.string(FIRMWARE_VERSION);
    writer.key("state"); writer.string(stateName(currentState));
    writer.key("face"); writer.string(expressionName(currentExpression));
    writer.key("heap"); writer.number((long)ESP.getFreeHeap());
    writer.key("wifi"); writer.boolean(WiFi.status() == WL_CONNECTED);
    writer.endObject();
    if (writer.ok()) egoWsSend(payload);
  }
}


// ------------------- mDNS, heartbeat and provisioning ----------------------
static void egoMdnsStart() {
  if (mdnsStarted || WiFi.status() != WL_CONNECTED) return;
  if (!MDNS.begin("ego-one")) {
    Serial.println("[MDNS] start failed");
    return;
  }
  MDNS.addService("ego", "tcp", UDP_PORT);
  // No firmware version in the TXT record: a device on the LAN should not
  // announce which release it runs. The device id stays, because discovery
  // needs it and it is not a secret.
  MDNS.addServiceTxt("ego", "tcp", "id", (const char*)mqttDeviceId);
  mdnsStarted = true;
  Serial.printf("[MDNS] ego-one.local -> %s\n", WiFi.localIP().toString().c_str());
}

// Wi-Fi provisioning without a reflash: the device raises its own AP, serves one
// small form, and needs the pairing token before it will store anything. The AP
// is open on purpose (a phone cannot type a WPA2 key you have not shown it), so
// the token is the gate and the window is time-boxed.
static bool egoProvisionStart() {
  if (provisioningActive) return true;
  uint8_t mac[6] = {0};
  WiFi.macAddress(mac);
  snprintf(provisioningSsid, sizeof(provisioningSsid), "EGO-One-%02X%02X", mac[4], mac[5]);
  stopMicrophone();
  stopSpeaker();
  if (!lanAuth.paired()) {
    Serial.println("[PROV] pair the device first (PAIR START)");
    return false;
  }
  // The AP used to be open and the form posted the pairing token over plain
  // HTTP. It is now WPA2 with a one-window password shown on the console and
  // the display, and the token is still required inside the form.
  static char provisioningPassword[9] = {0};
  for (uint8_t i = 0; i < 4; ++i) {
    snprintf(provisioningPassword + i * 2, 3, "%02x", (unsigned)(esp_random() & 0xff));
  }
  provisioningPassword[8] = '\0';
  WiFi.mode(WIFI_AP);
  if (!WiFi.softAP(provisioningSsid, provisioningPassword)) {
    Serial.println("[PROV] softAP failed");
    return false;
  }
  provisioningServer.begin();
  provisioningServer.setNoDelay(true);
  provisioningActive = true;
  provisioningStartedAt = millis();
  provisioningUntil = provisioningStartedAt + 300000UL;  // five minutes
  Serial.printf("[PROV] AP %s password %s at %s, window 5 min\n", provisioningSsid,
                provisioningPassword, WiFi.softAPIP().toString().c_str());
  Serial.println("[PROV] open http://192.168.4.1/ and paste the pairing token");
  return true;
}

static void egoProvisionStop(const char* reason) {
  if (!provisioningActive) return;
  provisioningServer.end();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  provisioningActive = false;
  Serial.printf("[PROV] stopped (%s)\n", reason ? reason : "?");
  startWifiFromSavedCredentials();
}

static void egoProvisionTick(uint32_t now) {
  if (!provisioningActive) return;
  if ((int32_t)(now - provisioningUntil) >= 0) { egoProvisionStop("window expired"); return; }

  WiFiClient client = provisioningServer.available();
  if (!client) return;
  client.setTimeout(2);
  char request[512];
  size_t used = 0;
  uint32_t deadline = millis() + 2000;
  while (client.connected() && millis() < deadline && used < sizeof(request) - 1) {
    if (client.available() > 0) {
      const int value = client.read();
      if (value < 0) break;
      request[used++] = (char)value;
      if (used >= 4 && strstr(request, "\r\n\r\n") != nullptr) break;
    }
  }
  request[used] = '\0';

  if (strncmp(request, "GET / ", 6) == 0 || strncmp(request, "GET /?", 6) == 0) {
    char page[640];
    snprintf(page, sizeof(page),
             "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nConnection: close\r\n\r\n"
             "<html><body style='font-family:sans-serif'><h3>EGO One setup</h3>"
             "<form method='POST' action='/save'>"
             "SSID<br><input name='s' maxlength='32'><br>Password<br>"
             "<input name='p' type='password' maxlength='64'><br>"
             "Pairing token<br><input name='t' maxlength='32'><br><br>"
             "<input type='submit' value='Save and restart'></form>"
             "<p>Device %s</p></body></html>", provisioningSsid);
    client.print(page);
    client.stop();
    return;
  }
  if (strncmp(request, "POST /save", 10) == 0) {
    // Body follows the headers; read it with the same bounded loop.
    char body[256];
    size_t bodyUsed = 0;
    const char* separator = strstr(request, "\r\n\r\n");
    if (separator != nullptr) {
      const char* rest = separator + 4;
      while (*rest != '\0' && bodyUsed < sizeof(body) - 1) body[bodyUsed++] = *rest++;
    }
    while (client.connected() && bodyUsed < sizeof(body) - 1 && millis() < deadline) {
      if (client.available() > 0) {
        const int value = client.read();
        if (value < 0) break;
        body[bodyUsed++] = (char)value;
      }
    }
    body[bodyUsed] = '\0';

    char ssid[33] = {0};
    char password[65] = {0};
    char token[33] = {0};
    bool haveSsid = false, havePassword = false, haveToken = false;
    char* field = body;
    while (field != nullptr && *field != '\0') {
      char* pair = strchr(field, '&');
      if (pair != nullptr) *pair = '\0';
      char* equals = strchr(field, '=');
      if (equals != nullptr) {
        *equals = '\0';
        const char* value = equals + 1;
        char* destination = nullptr;
        size_t capacity = 0;
        if (strcmp(field, "s") == 0) { destination = ssid; capacity = sizeof(ssid); haveSsid = true; }
        else if (strcmp(field, "p") == 0) { destination = password; capacity = sizeof(password); havePassword = true; }
        else if (strcmp(field, "t") == 0) { destination = token; capacity = sizeof(token); haveToken = true; }
        if (destination != nullptr) {
          size_t written = 0;
          for (const char* c = value; *c != '\0' && written + 1 < capacity; ++c) {
            // Minimal form decoding: %XX and '+'.
            if (*c == '+') destination[written++] = ' ';
            else if (*c == '%' && c[1] != '\0' && c[2] != '\0') {
              char hexPair[3] = {c[1], c[2], 0};
              destination[written++] = (char)strtol(hexPair, nullptr, 16);
              c += 2;
            } else destination[written++] = *c;
          }
          destination[written] = '\0';
        }
      }
      field = pair ? pair + 1 : nullptr;
    }

    const bool tokenOk = haveToken && pairToken[0] != '\0' && strcmp(token, pairToken) == 0;
    if (!haveSsid || strlen(ssid) == 0 || !havePassword || strlen(password) < 8 || !tokenOk) {
      client.print("HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n"
                   "Bad request: SSID, a password of 8+ characters and the pairing token are required.");
      client.stop();
      Serial.println("[PROV] rejected: bad form or wrong token");
      return;
    }
    preferences.begin("ego-net", false);
    preferences.putString("ssid", ssid);
    preferences.putString("pass", password);
    preferences.end();
    client.print("HTTP/1.1 200 OK\r\nConnection: close\r\n\r\nSaved. Restarting...");
    client.stop();
    Serial.println("[PROV] credentials stored; restarting");
    delay(800);
    ESP.restart();
  }
  client.print("HTTP/1.1 404 Not Found\r\nConnection: close\r\n\r\n");
  client.stop();
}

// ------------------------------ Network -----------------------------------
void startWifiFromSavedCredentials() {
  stopSecurityMonitor("Wi-Fi reconfiguration");
  preferences.begin("ego-net", true);
  String ssid = preferences.getString("ssid", "");
  String password = preferences.getString("pass", "");
  preferences.end();

  if (ssid.length() == 0) {
    wifiConfigured = false;
    Serial.println("[WIFI] no saved credentials");
    return;
  }
  wifiConfigured = true;
  udp.stop();
  speakerUdp.stop();
  udpStarted = false;
  speakerUdpStarted = false;
  wifiStarted = true;
  wifiWasConnected = false;
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(ssid.c_str(), password.c_str());
  nextWifiAttemptAt = millis() + WIFI_RETRY_MS;
  Serial.println("[WIFI] connection started (non-blocking)");
}

void updateNetwork(uint32_t now) {
  if (!wifiConfigured) return;
  if (WiFi.status() == WL_CONNECTED) {
    bool justReconnected = !wifiWasConnected;
    if (justReconnected) {
      wifiWasConnected = true;
      Serial.print("[WIFI] connected ip="); Serial.println(WiFi.localIP());
      egoMdnsStart();
    }
    if (!udpStarted) {
      if (udp.begin(UDP_PORT)) {
        udpStarted = true;
        Serial.print("[UDP] control/mic port "); Serial.println(UDP_PORT);
      }
    }
    if (!speakerUdpStarted) {
      if (speakerUdp.begin(SPEAKER_UDP_PORT)) {
        speakerUdpStarted = true;
        Serial.print("[UDP] speaker port "); Serial.println(SPEAKER_UDP_PORT);
      }
    }
    if (justReconnected && udpStarted && audioHostIp != IPAddress()) {
      // Tell the bound host we are back so it re-sends AUDIOHOST and resumes.
      if (udp.beginPacket(audioHostIp, audioHostPort)) {
        udp.print("EGO ONLINE ");
        udp.print(FIRMWARE_VERSION);
        udp.endPacket();
      }
    }
    handleUdpPackets(now);
    handleSpeakerPackets(now);
    updateLink(now);
    return;
  }

  if (wifiWasConnected) {
    wifiWasConnected = false;
    stopSecurityMonitor("Wi-Fi disconnected");
    udp.stop();
    speakerUdp.stop();
    udpStarted = false;
    speakerUdpStarted = false;
    stopMicrophone();
    stopSpeaker();
    Serial.println("[WIFI] connection lost");
  }
  if (!wifiStarted || (int32_t)(now - nextWifiAttemptAt) >= 0) {
    WiFi.disconnect(false, false);
    WiFi.mode(WIFI_STA);
    preferences.begin("ego-net", true);
    String ssid = preferences.getString("ssid", "");
    String password = preferences.getString("pass", "");
    preferences.end();
    if (ssid.length() > 0) {
      WiFi.begin(ssid.c_str(), password.c_str());
      wifiStarted = true;
      nextWifiAttemptAt = now + WIFI_RETRY_MS;
      Serial.println("[WIFI] retrying...");
    }
  }
}

// ---------------------------------------------------------------- TLS link
// EGO-SEC-004. The device is the TLS client: it connects out to the owner's
// bridge, verifies the bridge's certificate against EGO_LINK_ROOT_CA, and
// presents EGO_LINK_CLIENT_CERT so the bridge knows which robot it is talking
// to. Commands inside the tunnel still carry AUTH2: TLS protects the transport,
// the pairing token still authorizes the command.
static void linkLineSink(const char* line, void* context) {
  (void)context;
  processLinkCommand(line);
}

void processLinkCommand(const char* line) {
  if (line == nullptr || *line == '\0') return;
  const uint32_t now = millis();
  if (!linkLimiter.allow(kLinkSource, now)) {
    linkClient.println("ERR locked");
    return;
  }
  const char* inner = nullptr;
  const ego::auth::Result result = lanAuth.authorizeLine(line, now, &inner, false);
  if (result != ego::auth::Result::OK) {
    linkLimiter.recordFailure(kLinkSource, now);
    egoAuditAddress(ego::audit::Event::AuthFail, IPAddress((uint32_t)0));
    unpairedCommandsDropped++;
    linkClient.print("ERR ");
    linkClient.println(ego::auth::resultName(result));
    return;
  }
  linkLimiter.recordSuccess(kLinkSource);
  ++acceptedSinceSave;
  egoPersistNonceFloor(now);
  ++linkCommands;
  processHostCommand(inner);
  if (strncmp(inner, "PING", 4) == 0) {
    linkClient.print("PONG EGO_ONE ");
    linkClient.print(FIRMWARE_VERSION);
    linkClient.print(" ");
    linkClient.print(WiFi.localIP());
    linkClient.print(" BOOT=");
    for (int shift = 28; shift >= 0; shift -= 4) {
      linkClient.print("0123456789abcdef"[(egoBootId >> shift) & 0x0F]);
    }
  } else if (strncmp(inner, "STATUS", 6) != 0) {
    // STATUS answers with the JSON above; everything else gets a short ack so
    // the host can tell "ran" from "never arrived".
    linkClient.print("OK ");
    linkClient.println(inner);
  }
}

void updateLink(uint32_t now) {
  if (!linkEnabled || !linkConfigured) return;
  if (WiFi.status() != WL_CONNECTED) return;

  if (!linkClient.connected()) {
    if (!linkBackoff.ready(now)) return;
    linkClient.stop();
    linkClient.setCACert(EGO_LINK_ROOT_CA);
    linkClient.setCertificate(EGO_LINK_CLIENT_CERT);
    linkClient.setPrivateKey(EGO_LINK_CLIENT_KEY);
    linkClient.setHandshakeTimeout(8);
    if (linkClient.connect(linkHost, linkPort)) {
      linkBackoff.recordSuccess();
      linkFramer.reset();
      ++linkConnects;
      Serial.print("[LINK] connected ");
      Serial.print(linkHost);
      Serial.print(":");
      Serial.println(linkPort);
      linkClient.print("HELLO EGO_ONE ");
      linkClient.println(FIRMWARE_VERSION);
    } else {
      ++linkFailures;
      linkBackoff.recordFailure(now);
      linkClient.stop();
      Serial.printf("[LINK] connect failed (%u), retrying in %u ms\n",
                    (unsigned)linkFailures, (unsigned)linkBackoff.nextDelayMs());
    }
    return;
  }

  // Bounded per pass so a chatty host cannot starve the face.
  uint8_t chunk[64];
  for (uint8_t pass = 0; pass < 4; ++pass) {
    size_t got = 0;
    while (got < sizeof(chunk) && linkClient.available() > 0) {
      chunk[got++] = (uint8_t)linkClient.read();
    }
    if (got == 0) break;
    linkFramer.feed(chunk, got, linkLineSink, nullptr);
  }
}

void handleUdpPackets(uint32_t now) {
  // Limit packet work per loop so display and touch remain responsive.
  for (uint8_t processed = 0; processed < 2; ++processed) {
    int packetSize = udp.parsePacket();
    if (packetSize <= 0) return;

    if (packetSize == (int)ego::stream::kMediaFrameLength) {
      // EGO-SEC-005: at most 30 display frames a second, burst 60.
      if (!mediaBucket.take(millis())) {
        while (udp.available()) udp.read();
        continue;
      }
      // A display frame is authenticated, not just addressed: the tag is an
      // HMAC over the counter and the bitmap with a key only the paired host
      // can derive. A spoofed source address draws nothing.
      static uint8_t mediaPacket[ego::stream::kMediaFrameLength];
      IPAddress sender = udp.remoteIP();
      int received = udp.read(mediaPacket, sizeof(mediaPacket));
      while (udp.available()) udp.read();
      if (audioHostIp == IPAddress() || sender != audioHostIp) {
        unpairedCommandsDropped++;
        continue;
      }
      uint8_t frameTypeOut = 0;
      const uint8_t* payload = nullptr;
      size_t payloadLength = 0;
      if (received != (int)sizeof(mediaPacket) ||
          !mediaStream.openMedia(mediaPacket, (size_t)received, &frameTypeOut, &payload,
                                 &payloadLength) ||
          payloadLength != MEDIA_FRAME_BYTES) {
        unpairedCommandsDropped++;
        continue;
      }
      memcpy(mediaFrame, payload, MEDIA_FRAME_BYTES);
      mediaFrameType = frameTypeOut;
      mediaFrameValid = true;
      mediaFrameReceivedAt = now;
      currentScreen = ScreenMode::MEDIA;
      continue;
    }

    if (packetSize > 0 && packetSize < (int)sizeof(udpTextBuffer)) {
      IPAddress sender = udp.remoteIP();
      int received = udp.read((uint8_t*)udpTextBuffer, sizeof(udpTextBuffer) - 1);
      if (received > 0) {
        udpTextBuffer[received] = '\0';
        while (received > 0 && (udpTextBuffer[received - 1] == '\r' || udpTextBuffer[received - 1] == '\n')) {
          udpTextBuffer[--received] = '\0';
        }
        processUdpCommand(udpTextBuffer, sender);
      }
    } else {
      while (udp.available()) udp.read();
    }
  }
}

// --------------------------------- Setup -----------------------------------
void setup() {
  Serial.begin(115200);
  delay(40);
  egoBootId = (uint32_t)esp_random();
  randomSeed((uint32_t)esp_random());

  pinMode(PIN_TOUCH, INPUT);
  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL);
  u8g2.begin();
  u8g2.setContrast(210);

  bootAt = millis();
  ego::faces::reset(bootAt, (uint32_t)esp_random());
  setExpressionByName("curious");
  currentState = EgoState::BOOTING;

  Serial.println();
  Serial.println("================================");
  Serial.printf(" EGO ONE FIRMWARE v%s \n", FIRMWARE_VERSION);
  Serial.println("================================");
  Serial.print("Expressions: "); Serial.println(EXPRESSION_COUNT);
  Serial.println("Send HELP for serial commands.");
  Serial.println("Passive Wi-Fi security monitor is OFF by default; use SECURITY ON.");

  // Lockout is per source address in this build (udpLimiter / wsLimiter), so
  // the shared counter inside LanAuth is switched off: a stranger's five bad
  // lines used to lock every host out of the robot for 30 s at a time.
  {
    ego::auth::Policy neverLock;
    neverLock.lockAfterFailures = 0xffffffffu;
    neverLock.initialLockMs = 0;
    neverLock.maxLockMs = 0;
    lanAuth.setPolicy(neverLock);
  }

  // Pairing token: restored from NVS. A device with no token is unpaired, and
  // an unpaired device answers nothing but PING and PAIR (see processUdpCommand).
  preferences.begin("ego-auth", true);
  String storedToken = preferences.getString("token", "");
  // v1.5.2: read the nonce floor while the handle is still open. It used to be
  // read after preferences.end(), on a closed handle, which returns 0 every
  // time -- so the replay floor was lost on every boot and the promise in
  // SECURITY.md was false.
  const String storedFloors = preferences.getString("floors", "");
  const uint32_t storedNonce = preferences.getUInt("nonce", 0);   // v1.5.1 key
  preferences.end();
  // EGO-SEC-008: recover the two-slot record (boot epoch + replay floors). The
  // record is the authority when it verifies; the old "floors" string is the
  // migration path for a device that has never written one.
  {
    uint8_t slotA[ego::nvs::kRecordMax];
    uint8_t slotB[ego::nvs::kRecordMax];
    Preferences statePrefs;
    size_t aLength = 0;
    size_t bLength = 0;
    if (statePrefs.begin("ego-state", true)) {
      aLength = statePrefs.getBytes("slotA", slotA, sizeof(slotA));
      bLength = statePrefs.getBytes("slotB", slotB, sizeof(slotB));
      statePrefs.end();
    }
    if (durableState.recover(slotA, aLength, slotB, bLength)) {
      const char* payload = (const char*)durableState.record().payload;
      const size_t payloadLength = durableState.record().length;
      char text[ego::nvs::kPayloadMax + 1];
      const size_t copy = payloadLength < sizeof(text) - 1 ? payloadLength : sizeof(text) - 1;
      memcpy(text, payload, copy);
      text[copy] = '\0';
      char* bar = strchr(text, '|');
      if (bar != nullptr) {
        *bar = '\0';
        const unsigned long storedEpoch = strtoul(text, nullptr, 10);
        egoBootEpoch = (uint32_t)storedEpoch;
        if (bar[1] != '\0' && storedFloors.length() == 0) {
          lanAuth.importFloors(bar + 1);
        }
      }
    }
  }
  // One boot, one epoch. It only ever goes up, so a command captured before a
  // reboot cannot be replayed after it once the MAC binds to it.
  ++egoBootEpoch;
  // EGO-SEC-008: the MAC binds to this epoch, so a command captured before this
  // boot cannot verify in it.
  lanAuth.setBootEpoch(egoBootEpoch);
  // EGO-SEC-005: 20 commands/s (burst 40), 30 display frames/s (burst 60, the
  // face runs at 30 fps), 120 speaker packets/s (burst 200: 320 samples at
  // 16 kHz is 50 packets/s), 4 tracked audio peers that expire after 30 s.
  udpCommandBucket.configure(20, 40);
  mediaBucket.configure(30, 60);
  speakerBucket.configure(120, 200);
  audioSessions.configure(4, 30000);
  if (storedToken.length() == 32 && lanAuth.setToken(storedToken.c_str())) {
    strncpy(pairToken, storedToken.c_str(), sizeof(pairToken) - 1);
    pairToken[32] = '\0';
    pairing.restore(pairToken);
    if (storedFloors.length() > 0) {
      lanAuth.importFloors(storedFloors.c_str());
    } else if (storedNonce > 0) {
      // Migrate the v1.5.1 single counter into client 0 (the serial path).
      lanAuth.setNonceFloor(storedNonce);
    }
    // Derive the stream keys now: a device that booted paired must accept
    // display and speaker frames from the host without re-pairing first.
    egoStreamRefresh();
    Serial.println("[AUTH] paired token restored from NVS");
    egoSaveDurableState();
  } else {
    pairToken[0] = '\0';
    mediaStream.clear();
    speakerStream.clear();
    Serial.println("[AUTH] not paired: send PAIR START, then PAIR CONFIRM <code from the display>");
    egoSaveDurableState();
  }
  // Security event log. Keyed by the pairing token: an edited log cannot be
  // made to verify without it. An unpaired device has no key yet, so it records
  // nothing until it pairs (PAIR CONFIRM re-keys and starts the chain).
  auditLog.setKey(pairToken);
  if (pairToken[0] != '\0') {
    preferences.begin("ego-audit", true);
    const size_t storedLength = preferences.getBytesLength("log");
    const uint32_t storedSeq = preferences.getUInt("seq", ego::audit::kNoCounter);
    uint8_t auditBlob[ego::audit::kBlobSize];
    bool auditLoaded = false;
    if (storedLength == sizeof(auditBlob)) {
      preferences.getBytes("log", auditBlob, sizeof(auditBlob));
      auditLoaded = auditLog.load(auditBlob, sizeof(auditBlob));
    }
    preferences.end();
    if (auditLoaded) {
      auditLog.setExpectedRecorded(storedSeq);
      if (auditLog.tampered()) {
        Serial.println("[AUDIT] the stored event log does not verify: entries were changed or removed");
      }
    } else if (storedLength > 0) {
      Serial.println("[AUDIT] stored event log unreadable; starting a new one");
    }
    egoAuditRecord(ego::audit::Event::Boot, FIRMWARE_VERSION, true);
  }
  egoOtaBootCheck(millis());
  egoMqttInitTopics();
  lastActivityAt = millis();
  egoPersonaApply(0);
  routerState.reset();

  // Network startup is asynchronous; the face never waits for Wi-Fi.
  startWifiFromSavedCredentials();

  // Brief boot state, then ready. No blocking startup animation.
  setState(EgoState::IDLE);
}

// ---------------------------------- Loop -----------------------------------
void loop() {
  const uint32_t now = millis();
  handleSerialCommands();
  egoFeatureTick(now);
  egoObdTick(now);
  egoOtaRollbackTick(now);
  egoMqttTick(now);
  egoWsTick(now);
  egoProvisionTick(now);
  updateNetwork(now);
  updateSecurityMonitor(now);
  updateMicrophone();
  updateSpeaker(now);
  updateTouch(now);
  updateFaceAnimation(now);

  if ((uint32_t)(now - lastFrameAt) >= DISPLAY_FPS_MS) {
    lastFrameAt = now;
    renderDisplay(now);
  }
}
