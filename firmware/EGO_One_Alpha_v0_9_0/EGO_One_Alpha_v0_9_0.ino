/*
  EGO ONE — Alpha Firmware v0.9.0
  Single-file modular firmware, specialist workstreams integrated.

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
#include <freertos/FreeRTOS.h>

// ----------------------------- Hardware map -----------------------------
static constexpr uint8_t PIN_I2C_SDA = 21;
static constexpr uint8_t PIN_I2C_SCL = 22;
static constexpr uint8_t PIN_TOUCH   = 4;
static constexpr uint16_t UDP_PORT   = 4210;
static constexpr uint16_t SPEAKER_UDP_PORT = 4211;
static constexpr char FIRMWARE_VERSION[] = "0.9.0";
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

enum class MouthStyle : uint8_t {
  NEUTRAL,
  SMILE,
  FROWN,
  OPEN,
  GRIN,
  O_SHAPE,
  SMALL_SMILE,
  FLAT,
  WAVE
};

struct ExpressionPreset {
  const char* name;
  uint8_t openness;       // 5..30
  uint8_t eyeWidth;       // 17..29
  int8_t gazeX;           // -5..5
  int8_t gazeY;           // -4..4
  int8_t browAngle;       // -4..4
  uint8_t asymmetry;      // 0..7
  MouthStyle mouth;
  int8_t mouthAmount;     // -5..5
};

struct FaceFrame {
  float openness;
  float eyeWidth;
  float gazeX;
  float gazeY;
  float browAngle;
  float asymmetry;
  float mouthAmount;
  MouthStyle mouth;
};

// ------------------------- Expression library ----------------------------
// The 50 entries are intentionally distinct parameter combinations.
// They are procedural presets, not 50 unrelated bitmap images.
static const ExpressionPreset EXPRESSIONS[] = {
  {"neutral",          22,24, 0, 0, 0,0, MouthStyle::NEUTRAL, 0},
  {"happy",            20,27, 0,-1, 3,0, MouthStyle::SMILE, 5},
  {"very_happy",       16,29, 0,-1, 4,0, MouthStyle::GRIN, 5},
  {"excited",          28,27, 0,-2, 3,0, MouthStyle::OPEN, 4},
  {"delighted",        24,26, 2,-1, 3,2, MouthStyle::GRIN, 4},
  {"curious",          25,22, 4,-1, 2,5, MouthStyle::SMALL_SMILE, 2},
  {"very_curious",     29,24, 5,-3, 3,7, MouthStyle::O_SHAPE, 3},
  {"thinking",         16,22, 3,-4,-2,0, MouthStyle::FLAT, 0},
  {"deep_thinking",    12,20,-3,-4,-3,0, MouthStyle::FLAT,-2},
  {"listening",        27,26, 0, 0, 2,0, MouthStyle::NEUTRAL, 0},
  {"attentive",        26,25, 2,-1, 3,0, MouthStyle::SMALL_SMILE, 2},
  {"speaking",         22,24, 0, 0, 0,0, MouthStyle::OPEN, 3},
  {"whispering",       17,21, 2, 1,-1,0, MouthStyle::O_SHAPE, 1},
  {"confused",         20,23,-4, 0, 3,7, MouthStyle::WAVE,-3},
  {"very_confused",    14,22, 4, 1,-4,7, MouthStyle::O_SHAPE, 2},
  {"surprised",        30,26, 0,-1, 4,0, MouthStyle::O_SHAPE, 5},
  {"shocked",          30,29, 0, 0, 4,0, MouthStyle::OPEN, 5},
  {"sad",              15,24, 0, 3,-4,0, MouthStyle::FROWN,-4},
  {"very_sad",          9,23,-1, 4,-4,1, MouthStyle::FROWN,-5},
  {"worried",          17,22, 0, 2, 3,3, MouthStyle::FROWN,-3},
  {"concerned",        19,23,-2, 1, 2,2, MouthStyle::WAVE,-2},
  {"sleepy",            8,25, 0, 3,-1,0, MouthStyle::NEUTRAL, 0},
  {"very_sleepy",       5,24, 0, 4,-2,0, MouthStyle::FLAT,-1},
  {"waking_up",        13,24, 0, 2, 2,0, MouthStyle::O_SHAPE, 2},
  {"focused",          13,28, 0, 0,-4,0, MouthStyle::FLAT, 0},
  {"determined",       15,28, 0,-1,-4,0, MouthStyle::FLAT, 2},
  {"playful",          21,25, 4,-1, 3,7, MouthStyle::SMILE, 4},
  {"mischievous",      14,26, 5, 1,-2,6, MouthStyle::SMALL_SMILE, 5},
  {"shy",              13,21,-4, 3, 1,3, MouthStyle::SMALL_SMILE, 2},
  {"proud",            18,27, 0,-3, 4,0, MouthStyle::GRIN, 4},
  {"love",             24,26, 0, 0, 2,0, MouthStyle::SMILE, 5},
  {"grateful",         20,24, 0, 2, 2,0, MouthStyle::SMILE, 4},
  {"relieved",         18,24, 0, 1, 1,0, MouthStyle::SMALL_SMILE, 3},
  {"bored",             9,26, 3, 2,-1,0, MouthStyle::FLAT, 0},
  {"unimpressed",      10,27,-3, 1,-3,0, MouthStyle::FLAT,-1},
  {"annoyed",          13,25, 0, 0,-3,0, MouthStyle::FROWN,-2},
  {"angry",            12,27, 0, 1,-4,0, MouthStyle::FROWN,-4},
  {"furious",          10,29, 0, 1,-4,1, MouthStyle::OPEN, 5},
  {"suspicious",       12,22, 5, 0,-2,6, MouthStyle::FLAT,-1},
  {"skeptical",        16,24, 4, 0, 2,7, MouthStyle::WAVE,-1},
  {"embarrassed",      13,22,-3, 3, 2,5, MouthStyle::SMALL_SMILE, 3},
  {"nervous",          16,22,-4,-1, 3,5, MouthStyle::WAVE,-3},
  {"scared",           28,24, 0, 2, 4,2, MouthStyle::O_SHAPE, 4},
  {"tired",             9,24, 1, 3,-2,0, MouthStyle::FROWN,-1},
  {"calm",             20,25, 0, 0, 0,0, MouthStyle::SMALL_SMILE, 2},
  {"serious",          17,22, 0, 0,-2,0, MouthStyle::FLAT, 0},
  {"silly",            24,24,-4,-2, 3,7, MouthStyle::O_SHAPE, 3},
  {"laughing",          8,27, 0, 1, 3,0, MouthStyle::GRIN, 5},
  {"wink_left",        24,26, 0, 0, 2,0, MouthStyle::SMILE, 3},
  {"wink_right",       24,26, 0, 0, 2,0, MouthStyle::SMILE, 3}
};
static constexpr uint8_t EXPRESSION_COUNT = sizeof(EXPRESSIONS) / sizeof(EXPRESSIONS[0]);

// ------------------------------- Runtime ---------------------------------
EgoState currentState = EgoState::BOOTING;
ScreenMode currentScreen = ScreenMode::FACE;
uint8_t currentExpression = 0;
FaceFrame faceCurrent = {25,25,0,0,0,0,0,MouthStyle::NEUTRAL};
FaceFrame faceTarget  = {25,25,0,0,0,0,0,MouthStyle::NEUTRAL};

uint32_t lastFrameAt = 0;
uint32_t lastAnimationAt = 0;
uint32_t nextBlinkAt = 0;
uint32_t blinkStartedAt = 0;
bool blinkActive = false;
bool doubleBlinkPending = false;
bool touchRawLast = false;
bool touchStable = false;
bool touchLongSent = false;
uint32_t touchChangedAt = 0;
uint32_t touchPressedAt = 0;
uint32_t lastTapAt = 0;
bool waitingSecondTap = false;
uint32_t bootAt = 0;

// Face behavior state. Offsets are added to the expression's own gaze target.
uint8_t emotionIntensity = 100;
uint32_t faceTransitionStartedAt = 0;
uint32_t expressionExpiresAt = 0;
float gazeOffsetX = 0.0f;
float gazeOffsetY = 0.0f;
float gazeOffsetTargetX = 0.0f;
float gazeOffsetTargetY = 0.0f;
uint32_t nextGazeAt = 0;
uint32_t manualGazeUntil = 0;
uint8_t speechLevel = 0;
uint32_t speechLevelUntil = 0;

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
// Host pairing: first AUDIOHOST claim binds the host IP (and optional token).
// Once bound, UDP commands/media from any other source are rejected.
char audioHostToken[24] = {0};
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
uint32_t mediaFrameReceivedAt = 0;
static char udpTextBuffer[128];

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
static float smoothApproach(float current, float target, float factor) {
  return current + (target - current) * factor;
}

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
void applyExpressionPreset(uint8_t index);
static uint16_t blinkIntervalForState();
void updateFaceAnimation(uint32_t now);
void drawEye(int16_t x, int16_t y, int16_t w, int16_t h, int8_t gazeX, int8_t gazeY, int8_t brow, bool blink);
void drawMouth(MouthStyle style, int8_t amount);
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

// ---------------------------- State Manager -------------------------------
void setState(EgoState nextState) {
  if (currentState == nextState) return;
  currentState = nextState;
  Serial.print("[STATE] ");
  Serial.println(stateName(currentState));

  expressionExpiresAt = 0;
  switch (currentState) {
    case EgoState::IDLE:        emotionIntensity = 82; setExpressionByName("calm"); break;
    case EgoState::LISTENING:   emotionIntensity = 92; setExpressionByName("listening"); break;
    case EgoState::THINKING:    emotionIntensity = 92; setExpressionByName("thinking"); break;
    case EgoState::SPEAKING:    emotionIntensity = 100; setExpressionByName("speaking"); break;
    case EgoState::FOCUS:       emotionIntensity = 88; setExpressionByName("focused"); break;
    case EgoState::MUSIC:       emotionIntensity = 100; setExpressionByName("happy"); break;
    case EgoState::OFFLINE:     emotionIntensity = 90; setExpressionByName("concerned"); break;
    case EgoState::ERROR_STATE: emotionIntensity = 100; setExpressionByName("worried"); break;
    case EgoState::BOOTING:     emotionIntensity = 100; setExpressionByName("curious"); break;
  }
  nextBlinkAt = millis() + (uint32_t)random(2600, 5200);
  nextGazeAt = millis() + (uint32_t)random(GAZE_MIN_INTERVAL_MS, GAZE_MAX_INTERVAL_MS + 1);
}

// ----------------------------- Face Engine --------------------------------
int findExpression(const char* name) {
  if (!name) return -1;
  for (uint8_t i = 0; i < EXPRESSION_COUNT; ++i) {
    if (strcmp(name, EXPRESSIONS[i].name) == 0) return (int)i;
  }
  return -1;
}

void applyExpressionPreset(uint8_t index) {
  if (index >= EXPRESSION_COUNT) return;
  const ExpressionPreset& p = EXPRESSIONS[index];
  const ExpressionPreset& neutral = EXPRESSIONS[0];
  const float amount = (float)emotionIntensity / 100.0f;

  faceTarget.openness = neutral.openness + ((float)p.openness - neutral.openness) * amount;
  faceTarget.eyeWidth = neutral.eyeWidth + ((float)p.eyeWidth - neutral.eyeWidth) * amount;
  faceTarget.gazeX = (float)p.gazeX * amount;
  faceTarget.gazeY = (float)p.gazeY * amount;
  faceTarget.browAngle = (float)p.browAngle * amount;
  faceTarget.asymmetry = (float)p.asymmetry * amount;
  faceTarget.mouth = (amount < 0.12f) ? MouthStyle::NEUTRAL : p.mouth;
  faceTarget.mouthAmount = (float)p.mouthAmount * amount;
}

void setExpression(uint8_t index) {
  if (index >= EXPRESSION_COUNT) return;
  currentExpression = index;
  applyExpressionPreset(index);
  faceTransitionStartedAt = millis();
  expressionExpiresAt = 0;

  // Winks are transient gestures, not permanent facial states.
  if (strcmp(EXPRESSIONS[index].name, "wink_left") == 0 ||
      strcmp(EXPRESSIONS[index].name, "wink_right") == 0) {
    expressionExpiresAt = faceTransitionStartedAt + WINK_DURATION_MS;
  }
  Serial.print("[FACE] ");
  Serial.print(EXPRESSIONS[index].name);
  Serial.print(" intensity=");
  Serial.println(emotionIntensity);
}

void setExpressionIntensity(uint8_t intensity) {
  emotionIntensity = constrain(intensity, 0, 100);
  applyExpressionPreset(currentExpression);
  faceTransitionStartedAt = millis();
}

void setExpressionByName(const char* name) {
  int index = findExpression(name);
  if (index >= 0) setExpression((uint8_t)index);
}

static uint16_t blinkIntervalForState() {
  switch (currentState) {
    case EgoState::LISTENING: return (uint16_t)random(2100, 3900);
    case EgoState::THINKING:  return (uint16_t)random(3200, 5600);
    case EgoState::FOCUS:     return (uint16_t)random(3800, 6500);
    case EgoState::SPEAKING:  return (uint16_t)random(2600, 4700);
    case EgoState::MUSIC:     return (uint16_t)random(2400, 4300);
    case EgoState::OFFLINE:   return (uint16_t)random(3000, 5200);
    case EgoState::ERROR_STATE: return (uint16_t)random(2200, 3900);
    default: return (uint16_t)random(2600, 5100);
  }
}

void updateFaceAnimation(uint32_t now) {
  // Time-based exponential easing keeps movement consistent at different FPS.
  uint32_t dt = (lastAnimationAt == 0) ? DISPLAY_FPS_MS : (now - lastAnimationAt);
  lastAnimationAt = now;
  if (dt > 100) dt = 100;
  const float factor = 1.0f - expf(-(float)dt / 180.0f);

  faceCurrent.openness  = smoothApproach(faceCurrent.openness,  faceTarget.openness,  factor);
  faceCurrent.eyeWidth  = smoothApproach(faceCurrent.eyeWidth,  faceTarget.eyeWidth,  factor);
  faceCurrent.gazeX     = smoothApproach(faceCurrent.gazeX,     faceTarget.gazeX,     factor);
  faceCurrent.gazeY     = smoothApproach(faceCurrent.gazeY,     faceTarget.gazeY,     factor);
  faceCurrent.browAngle = smoothApproach(faceCurrent.browAngle, faceTarget.browAngle, factor);
  faceCurrent.asymmetry = smoothApproach(faceCurrent.asymmetry, faceTarget.asymmetry, factor);
  faceCurrent.mouthAmount = smoothApproach(faceCurrent.mouthAmount, faceTarget.mouthAmount, factor);
  if ((uint32_t)(now - faceTransitionStartedAt) >= 105) faceCurrent.mouth = faceTarget.mouth;

  // Restore a wink to the state-appropriate expression after a brief gesture.
  if (expressionExpiresAt != 0 && (int32_t)(now - expressionExpiresAt) >= 0) {
    expressionExpiresAt = 0;
    switch (currentState) {
      case EgoState::LISTENING: setExpressionByName("listening"); break;
      case EgoState::THINKING: setExpressionByName("thinking"); break;
      case EgoState::SPEAKING: setExpressionByName("speaking"); break;
      case EgoState::FOCUS: setExpressionByName("focused"); break;
      case EgoState::MUSIC: setExpressionByName("happy"); break;
      default: setExpressionByName("calm"); break;
    }
  }

  // Tiny gaze shifts make EGO feel present without constant random motion.
  if (currentState == EgoState::IDLE && currentScreen == ScreenMode::FACE &&
      (int32_t)(now - manualGazeUntil) >= 0 && (int32_t)(now - nextGazeAt) >= 0) {
    gazeOffsetTargetX = (float)random(-3, 4);
    gazeOffsetTargetY = (float)random(-2, 3);
    nextGazeAt = now + (uint32_t)random(GAZE_MIN_INTERVAL_MS, GAZE_MAX_INTERVAL_MS + 1);
  }
  if ((int32_t)(now - manualGazeUntil) >= 0 && currentState != EgoState::IDLE) {
    gazeOffsetTargetX = 0.0f;
    gazeOffsetTargetY = 0.0f;
  }
  gazeOffsetX = smoothApproach(gazeOffsetX, gazeOffsetTargetX, factor * 0.75f);
  gazeOffsetY = smoothApproach(gazeOffsetY, gazeOffsetTargetY, factor * 0.75f);

  if (!blinkActive && (int32_t)(now - nextBlinkAt) >= 0) {
    blinkActive = true;
    blinkStartedAt = now;
    // Consume the pending flag as soon as the second blink begins.
    if (doubleBlinkPending) doubleBlinkPending = false;
  }
  if (blinkActive && (uint32_t)(now - blinkStartedAt) >= BLINK_DURATION_MS) {
    blinkActive = false;
    // A small percentage of blinks are naturally followed by a second blink.
    if (random(0, 100) < 9) {
      doubleBlinkPending = true;
      nextBlinkAt = now + 190;
    } else {
      doubleBlinkPending = false;
      nextBlinkAt = now + blinkIntervalForState();
    }
  }
  if (speechLevelUntil != 0 && (int32_t)(now - speechLevelUntil) >= 0) speechLevel = 0;
}

void drawHeart(int16_t cx, int16_t cy, int16_t r) {
  u8g2.drawDisc(cx - r, cy - r / 2, r);
  u8g2.drawDisc(cx + r, cy - r / 2, r);
  u8g2.drawTriangle(cx - 2 * r, cy - r / 2, cx + 2 * r, cy - r / 2, cx, cy + 2 * r);
}

void drawEye(int16_t x, int16_t y, int16_t w, int16_t h, int8_t gazeX, int8_t gazeY, int8_t brow, bool blink) {
  if (blink) {
    u8g2.drawHLine(x + 2, y + h / 2, w - 4);
    u8g2.drawHLine(x + 5, y + h / 2 + 2, w - 10);
    return;
  }

  // Heart eyes for the love preset: unmistakable even on 128x64.
  if (strcmp(EXPRESSIONS[currentExpression].name, "love") == 0) {
    drawHeart(x + w / 2, y + h / 2, 5);
    if (brow != 0) {
      int16_t bx1 = x + 2;
      int16_t bx2 = (int16_t)(x + w - 2);
      int16_t by = y - 3;
      u8g2.drawLine(bx1, by + brow, bx2, by - brow);
    }
    return;
  }

  // White eye body, black pupil: high-contrast face on a monochrome OLED.
  // Pill shape (maximum corner radius) for a softer look.
  int16_t radius = (h < w ? h : w) / 2;
  u8g2.drawRBox(x, y, w, h, radius);

  int16_t pupilR = (h < 13) ? 2 : 4;
  int16_t pupilX = (int16_t)(x + (w / 2) + gazeX);
  int16_t pupilY = (int16_t)(y + (h / 2) + gazeY);
  pupilX = constrain(pupilX, x + pupilR + 2, x + w - pupilR - 2);
  pupilY = constrain(pupilY, y + pupilR + 1, y + h - pupilR - 1);

  u8g2.setDrawColor(0);
  u8g2.drawDisc(pupilX, pupilY, pupilR);
  u8g2.setDrawColor(1);

  // Brow is deliberately subtle; its slope changes the expression.
  if (brow != 0) {
    int16_t bx1 = x + 2;
    int16_t bx2 = (int16_t)(x + w - 2);
    int16_t by = y - 3;
    u8g2.drawLine(bx1, by + brow, bx2, by - brow);
  }
}

void drawMouth(MouthStyle style, int8_t amount) {
  const int16_t cx = 64;
  const int16_t cy = 54;
  const int16_t width = (int16_t)(8 + abs((int)amount) * 2);
  switch (style) {
    case MouthStyle::NEUTRAL:
      // Short flat line; FLAT below is a longer line so the two read differently.
      u8g2.drawHLine(cx - width / 2 + 2, cy, width - 4);
      break;
    case MouthStyle::FLAT:
      u8g2.drawHLine(cx - width / 2 - 1, cy, width + 2);
      break;
    case MouthStyle::SMILE: {
      // Smooth arc: lower half of an ellipse.
      int16_t rx = width / 2 + 1;
      int16_t ry = (int16_t)egoMaxInt(3, 2 + (int)amount);
      u8g2.drawEllipse(cx, cy - 1, rx, ry, U8G2_DRAW_LOWER_LEFT | U8G2_DRAW_LOWER_RIGHT);
      break;
    }
    case MouthStyle::SMALL_SMILE: {
      // Shorter, shallower arc so it clearly differs from SMILE.
      int16_t rx = width / 2 - 1;
      int16_t ry = (int16_t)egoMaxInt(2, 1 + (int)amount / 2);
      u8g2.drawEllipse(cx, cy - 1, rx, ry, U8G2_DRAW_LOWER_LEFT | U8G2_DRAW_LOWER_RIGHT);
      break;
    }
    case MouthStyle::FROWN: {
      // Smooth arc: upper half of an ellipse.
      int16_t rx = width / 2 + 1;
      int16_t ry = (int16_t)egoMaxInt(2, abs((int)amount));
      u8g2.drawEllipse(cx, cy + 2 + ry, rx, ry, U8G2_DRAW_UPPER_LEFT | U8G2_DRAW_UPPER_RIGHT);
      break;
    }
    case MouthStyle::OPEN:
      u8g2.drawEllipse(cx, cy, egoMaxInt(3, width / 3), egoMaxInt(3, 2 + abs((int)amount)));
      break;
    case MouthStyle::O_SHAPE:
      u8g2.drawCircle(cx, cy, egoMaxInt(3, 3 + abs((int)amount) / 2));
      break;
    case MouthStyle::GRIN:
      u8g2.drawRBox(cx - width / 2, cy - 3, width, 7, 3);
      u8g2.setDrawColor(0);
      u8g2.drawHLine(cx - width / 2 + 2, cy - 1, width - 4);
      u8g2.setDrawColor(1);
      break;
    case MouthStyle::WAVE: {
      // Confused squiggle as two soft arcs instead of zigzag segments.
      int16_t rx = (int16_t)egoMaxInt(3, width / 4);
      u8g2.drawEllipse(cx - rx, cy + 2, rx, 2, U8G2_DRAW_UPPER_LEFT | U8G2_DRAW_UPPER_RIGHT);
      u8g2.drawEllipse(cx + rx, cy - 2, rx, 2, U8G2_DRAW_LOWER_LEFT | U8G2_DRAW_LOWER_RIGHT);
      break;
    }
  }
}

void renderFace(uint32_t now) {
  (void)now;
  int16_t eyeH = (int16_t)round(faceCurrent.openness);
  int16_t eyeW = (int16_t)round(faceCurrent.eyeWidth);
  eyeH = constrain(eyeH, 5, 30);
  eyeW = constrain(eyeW, 17, 29);

  int16_t leftH = eyeH - (int16_t)round(faceCurrent.asymmetry * 0.35f);
  int16_t rightH = eyeH + (int16_t)round(faceCurrent.asymmetry * 0.35f);
  leftH = constrain(leftH, 5, 30);
  rightH = constrain(rightH, 5, 30);

  // Intentional one-eye closure for wink presets (fully closed, like a blink).
  bool winkL = strcmp(EXPRESSIONS[currentExpression].name, "wink_left") == 0;
  bool winkR = strcmp(EXPRESSIONS[currentExpression].name, "wink_right") == 0;
  if (winkL) leftH = 5;
  if (winkR) rightH = 5;

  bool blink = blinkActive;
  if (blink) {
    uint32_t elapsed = millis() - blinkStartedAt;
    float phase = (float)elapsed / BLINK_DURATION_MS;
    float amount = (phase < 0.5f) ? (phase * 2.0f) : ((1.0f - phase) * 2.0f);
    leftH = (int16_t)egoMaxInt(3, (int)leftH - (int)(leftH * amount));
    rightH = (int16_t)egoMaxInt(3, (int)rightH - (int)(rightH * amount));
  }

  int16_t leftX = 20;
  int16_t rightX = 128 - 20 - eyeW;
  int16_t leftY = 27 - leftH / 2;
  int16_t rightY = 27 - rightH / 2;
  int8_t gx = (int8_t)round(faceCurrent.gazeX + gazeOffsetX);
  int8_t gy = (int8_t)round(faceCurrent.gazeY + gazeOffsetY);
  int8_t brow = (int8_t)round(faceCurrent.browAngle);

  drawEye(leftX, leftY, eyeW, leftH, gx, gy, brow, (blink && leftH <= 5) || winkL);
  drawEye(rightX, rightY, eyeW, rightH, gx, gy, -brow, (blink && rightH <= 5) || winkR);

  int8_t mouthAmount = (int8_t)round(faceCurrent.mouthAmount);
  MouthStyle mouthStyle = faceCurrent.mouth;
  if (currentState == EgoState::SPEAKING && speechLevel > 0) {
    mouthAmount = (int8_t)constrain((int)mouthAmount + (int)(speechLevel / 22), -5, 9);
    if (speechLevel > 62) mouthStyle = MouthStyle::OPEN;
  }
  drawMouth(mouthStyle, mouthAmount);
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
  u8g2.drawStr(3, 12, "EGO ONE / ALPHA");
  u8g2.drawHLine(3, 16, 122);
  u8g2.drawStr(3, 31, "STATE:");
  u8g2.drawStr(48, 31, stateName(currentState));
  u8g2.drawStr(3, 46, "FACE:");
  u8g2.drawStr(48, 46, EXPRESSIONS[currentExpression].name);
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
  if (strncmp(command, "FACE ", 5) == 0) {
    const char* name = command + 5;
    int idx = findExpression(name);
    if (idx >= 0) setExpression((uint8_t)idx);
    else Serial.println("ERR unknown expression");
  } else if (strncmp(command, "EMOTION ", 8) == 0) {
    char name[40] = {0};
    int intensity = 100;
    int count = sscanf(command + 8, "%39s %d", name, &intensity);
    int idx = (count >= 1) ? findExpression(name) : -1;
    if (idx < 0) Serial.println("ERR unknown emotion");
    else {
      emotionIntensity = (uint8_t)constrain((count >= 2) ? intensity : 100, 0, 100);
      setExpression((uint8_t)idx);
    }
  } else if (strncmp(command, "INTENSITY ", 10) == 0) {
    int v = atoi(command + 10);
    setExpressionIntensity((uint8_t)constrain(v, 0, 100));
    Serial.print("OK intensity="); Serial.println(emotionIntensity);
  } else if (strncmp(command, "GAZE ", 5) == 0) {
    int x = 0, y = 0;
    if (parseIntPair(command + 5, x, y)) {
      gazeOffsetTargetX = (float)x;
      gazeOffsetTargetY = (float)y;
      manualGazeUntil = millis() + MANUAL_GAZE_HOLD_MS;
      Serial.println("OK gaze");
    } else Serial.println("ERR use GAZE <x -8..8> <y -6..6>");
  } else if (strncmp(command, "LEVEL ", 6) == 0) {
    speechLevel = (uint8_t)constrain(atoi(command + 6), 0, 100);
    speechLevelUntil = millis() + 220;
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
  } else if (strncmp(command, "AUDIOHOST ", 10) == 0) {
    char ipText[16] = {0};
    int port = UDP_PORT;
    char token[24] = {0};
    int fields = sscanf(command + 10, "%15s %d %23s", ipText, &port, token);
    if (fields < 2 || port < 1 || port > 65535 || !audioHostIp.fromString(ipText)) {
      Serial.println("ERR use AUDIOHOST <IPv4> <port> [token]");
    } else if (speakerStreamActive) {
      Serial.println("ERR cannot re-pair during speaker playback");
    } else if (audioHostToken[0] != '\0' && strcmp(token, audioHostToken) != 0) {
      // A bound host must prove its token to re-pair or refresh the binding.
      Serial.println("ERR token mismatch");
    } else {
      audioHostPort = (uint16_t)port;
      strncpy(audioHostToken, token, sizeof(audioHostToken) - 1);
      audioHostToken[sizeof(audioHostToken) - 1] = '\0';
      Serial.print("OK audio host="); Serial.print(audioHostIp);
      Serial.print(":"); Serial.print(audioHostPort);
      Serial.println(audioHostToken[0] != '\0' ? " (token set)" : " (no token)");
    }
  } else if (strcmp(command, "AUDIOHOST RELEASE") == 0) {
    // Serial always allowed; over UDP this must arrive with the AUTH prefix.
    audioHostIp = IPAddress();
    audioHostPort = UDP_PORT;
    audioHostToken[0] = '\0';
    Serial.println("OK audio host released");
  } else if (strcmp(command, "AUDIO START") == 0) {
    if (securityMonitorEnabled) stopSecurityMonitor("microphone capture starting");
    if (speakerStreamActive) Serial.println("ERR speaker is still active");
    else if (WiFi.status() != WL_CONNECTED) Serial.println("ERR Wi-Fi is not connected");
    else if (audioHostIp == IPAddress()) Serial.println("ERR set AUDIOHOST first");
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
      speechLevel = 0;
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
    speechLevel = 0;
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
        udp.endPacket();
      }
    }
  }
  else if (strcmp(command, "INFO") == 0) {
    Serial.print("firmware="); Serial.println(FIRMWARE_VERSION);
    Serial.print("state="); Serial.println(stateName(currentState));
    Serial.print("screen="); Serial.println(screenName(currentScreen));
    Serial.print("expression="); Serial.println(EXPRESSIONS[currentExpression].name);
    Serial.print("intensity="); Serial.println(emotionIntensity);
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
    Serial.println("WIFI <ssid>|<password> | WIFI CLEAR | INFO | PING");
    Serial.println("AUDIOHOST <IPv4> <port> [token] | AUDIOHOST RELEASE | AUDIO START | AUDIO STOP");
    Serial.println("TTS START | TTS END | TTS ABORT (speaker UDP port 4211)");
    Serial.println("SECURITY ON/OFF/STATUS/RESET | SECURITY THRESHOLD <1-100>");
    Serial.println("Security monitor is passive RX-only; pauses during audio and resumes when idle.");
  Serial.println("Long touch toggles real microphone capture; configure AUDIOHOST first.");
  } else if (command[0] != '\0') {
    Serial.println("ERR unknown command; send HELP");
  }
}

// ------------------------- UDP command authorization -----------------------
// Pairing model: the first AUDIOHOST claim binds the host IP (and optional
// token). After binding, commands and media/speaker packets from any other
// LAN source are dropped. When a token is set, commands must arrive as
// "AUTH <token> <command>" from the bound IP; AUDIOHOST carries its token
// inline; PING stays open so any sender can discover the device.
// Serial commands are physical access and always allowed.
void processUdpCommand(const char* command, const IPAddress& sender) {
  if (!command || !*command) return;
  if (audioHostIp != IPAddress() && sender != audioHostIp) {
    if (strcmp(command, "PING") == 0) processHostCommand(command);
    else {
      unpairedCommandsDropped++;
      Serial.println("[NET] command from unpaired sender ignored");
    }
    return;
  }
  if (audioHostToken[0] != '\0') {
    if (strncmp(command, "AUTH ", 5) == 0) {
      const char* token = command + 5;
      const char* space = strchr(token, ' ');
      size_t tokenLen = space ? (size_t)(space - token) : 0;
      if (!space || tokenLen != strlen(audioHostToken) ||
          strncmp(token, audioHostToken, tokenLen) != 0) {
        unpairedCommandsDropped++;
        Serial.println("[NET] command with bad token ignored");
        return;
      }
      processHostCommand(space + 1);
    } else if (strncmp(command, "AUDIOHOST ", 10) == 0 || strcmp(command, "PING") == 0) {
      processHostCommand(command);
    } else {
      unpairedCommandsDropped++;
      Serial.println("[NET] command missing AUTH prefix ignored");
    }
    return;
  }
  processHostCommand(command);
}

void processSerialCommand(const char* command) {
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
  speechLevel = 0;
  speechLevelUntil = 0;
  Serial.println("[SPK] playback stopped");
}

void handleSpeakerPackets(uint32_t now) {
  for (uint8_t processed = 0; processed < 3; ++processed) {
    int packetSize = speakerUdp.parsePacket();
    if (packetSize <= 0) return;
    if (packetSize < 9 || packetSize > (int)(8 + SPEAKER_SAMPLES_PER_PACKET)) {
      while (speakerUdp.available()) speakerUdp.read();
      speakerPacketsDropped++;
      continue;
    }
    uint8_t packet[8 + SPEAKER_SAMPLES_PER_PACKET];
    int received = speakerUdp.read(packet, sizeof(packet));
    while (speakerUdp.available()) speakerUdp.read();
    if (received < 9 || packet[0] != 'E' || packet[1] != 'G' || packet[2] != 'T' || packet[3] != '1') {
      speakerPacketsDropped++;
      continue;
    }
    uint16_t sequence = (uint16_t)((uint16_t)packet[4] | ((uint16_t)packet[5] << 8));
    uint16_t count = (uint16_t)((uint16_t)packet[6] | ((uint16_t)packet[7] << 8));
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
      uint8_t sample = packet[8 + i];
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
      speechLevel = (uint8_t)constrain((int)(rms * 100.0f / 52.0f), 0, 100);
      speechLevelUntil = now + 90;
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

void handleUdpPackets(uint32_t now) {
  // Limit packet work per loop so display and touch remain responsive.
  for (uint8_t processed = 0; processed < 2; ++processed) {
    int packetSize = udp.parsePacket();
    if (packetSize <= 0) return;

    if (packetSize == (int)(MEDIA_FRAME_BYTES + 1)) {
      IPAddress sender = udp.remoteIP();
      int type = udp.read();
      int received = udp.read(mediaFrame, MEDIA_FRAME_BYTES);
      while (udp.available()) udp.read();
      // Once a host is paired, only it may push media frames.
      if (audioHostIp != IPAddress() && sender != audioHostIp) {
        unpairedCommandsDropped++;
        continue;
      }
      if ((type == 0 || type == 1) && received == (int)MEDIA_FRAME_BYTES) {
        mediaFrameType = (uint8_t)type;
        mediaFrameValid = true;
        mediaFrameReceivedAt = now;
        currentScreen = ScreenMode::MEDIA;
      }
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
  randomSeed((uint32_t)esp_random());

  pinMode(PIN_TOUCH, INPUT);
  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL);
  u8g2.begin();
  u8g2.setContrast(210);

  bootAt = millis();
  nextBlinkAt = bootAt + (uint32_t)random(2600, 4700);
  nextGazeAt = bootAt + (uint32_t)random(GAZE_MIN_INTERVAL_MS, GAZE_MAX_INTERVAL_MS + 1);
  setExpressionByName("curious");
  currentState = EgoState::BOOTING;

  Serial.println();
  Serial.println("================================");
  Serial.println(" EGO ONE — ALPHA FIRMWARE v0.9.0 ");
  Serial.println("================================");
  Serial.print("Expressions: "); Serial.println(EXPRESSION_COUNT);
  Serial.println("Send HELP for serial commands.");
  Serial.println("Passive Wi-Fi security monitor is OFF by default; use SECURITY ON.");

  // Network startup is asynchronous; the face never waits for Wi-Fi.
  startWifiFromSavedCredentials();

  // Brief boot state, then ready. No blocking startup animation.
  setState(EgoState::IDLE);
}

// ---------------------------------- Loop -----------------------------------
void loop() {
  const uint32_t now = millis();
  handleSerialCommands();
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
