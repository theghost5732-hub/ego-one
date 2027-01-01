/*
  EGO ONE — face engine (v1.0.0)
  ---------------------------------------------------------------------------
  Procedural face renderer for the 128x64 1-bit OLED.

  The engine owns:
    * the expression library (54 presets, richer than the v0.9.0 table, including
    four for the car: car_ok, car_alert, car_stale, car_mil)
    * the animation layer (springs, irregular blink scheduler, saccades,
      idle micro-motion, squash/stretch, breathing)
    * the rasterizer (4x4 supersampled coverage + ordered dithering, so
      curves get real anti-aliasing on a display that has no grey levels)

  It has no Arduino dependency: the same .cpp is compiled into the firmware
  and into the host preview tool that generates the preview PNGs. That is what
  makes the previews proof of the shipped code rather than a redrawing.

  Output format: XBM, 128x64, page-major, LSB = topmost pixel of the page.
  That is exactly what u8g2.drawXBMP() expects.
*/
#pragma once

#include <stdint.h>

namespace ego {
namespace faces {

constexpr uint8_t  kWidth          = 128;
constexpr uint8_t  kHeight         = 64;
constexpr uint16_t kFrameBytes     = (uint16_t)kWidth * (uint16_t)kHeight / 8u;
constexpr uint8_t  kExpressionCount = 54;
constexpr const char* kEngineVersion = "1.0.0";

// Coarse activity hint. It only changes timing: blink cadence, idle motion.
enum class Mood : uint8_t {
  Boot = 0,
  Idle,
  Listening,
  Thinking,
  Speaking,
  Focus,
  Music,
  Offline,
  Error
};

// Mouth vocabulary, kept small enough to read at 128x64.
enum class Mouth : uint8_t {
  Neutral = 0,
  Flat,
  Smile,
  SmallSmile,
  Frown,
  Open,
  Grin,
  OShape,
  Wave,
  Smirk,
  Count
};

// ---- expression library ---------------------------------------------------
uint8_t     expressionCount();
const char* expressionName(uint8_t index);
int         findExpression(const char* name);
uint8_t     currentExpression();
uint8_t     intensity();
const char* mouthName(Mouth mouth);
const char* moodName(Mood mood);

// ---- controls -------------------------------------------------------------
bool setExpression(uint8_t index);
bool setExpressionByName(const char* name);
void setIntensity(uint8_t value);          // 0..100, scales the preset
void setMood(Mood mood);
void setSpeechLevel(uint8_t level);        // 0..100, decays on its own
void setGaze(int8_t x, int8_t y);          // manual look offset, holds ~2.4 s
void blinkNow(bool doubleBlink = false);
void wink(bool leftSide);

// Face-only serial commands. Returns true when the command was consumed.
bool handleCommand(const char* command);

// ---- frame pipeline -------------------------------------------------------
void reset(uint32_t nowMs, uint32_t seed = 1u);
void update(uint32_t nowMs);
void render(uint32_t nowMs, uint8_t* out /* kFrameBytes */);

// Introspection for tests, diagnostics and the preview tool.
struct Snapshot {
  const char* name;
  float lidOpen;
  float lidLeft;
  float lidRight;
  float gazeX;
  float gazeY;
  float browRaise;
  float browAngle;
  float squint;
  float upperLid;
  float mouthCurve;
  float mouthOpen;
  float mouthWidth;
  float squash;
  float blinkAmount;
  uint8_t mouthStyle;
  bool blinking;
  bool winkingLeft;
  bool winkingRight;
};
Snapshot snapshot();

}  // namespace faces
}  // namespace ego
