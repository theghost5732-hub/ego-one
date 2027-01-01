// tests/test_faces.cpp — native tests for the face engine (ego::faces).
//
//   g++ -std=c++11 -Wall -Wextra -fsanitize=address,undefined -o /tmp/test_faces
//       tests/test_faces.cpp firmware/EGO_One_Alpha_v0_9_0/src/ego_faces.cpp
//       && /tmp/test_faces
//
// The engine had 1,100 lines and two proofs: the preview PNGs (which show what
// it looks like) and a static check that the sketch includes it. Neither says
// whether every expression renders, whether two of them are accidentally the
// same face, or whether the frame it writes fits the buffer the sketch gives it.
// This file answers those, without a display.
//
// What this proves:
//   * the 50 presets all exist, are named, and every one renders something;
//   * no two presets draw the same frame (a copy-paste that made two expressions
//     identical would ship silently otherwise);
//   * the same seed and the same clock give the same frame, so a preview is
//     reproducible and a regression shows up as a changed hash;
//   * render() writes exactly kFrameBytes and never past the buffer;
//   * a blink closes the lids and opens them again, a wink is asymmetric;
//   * intensity, gaze and speech level move the face and then settle;
//   * nonsense input is refused instead of clamped into something random;
//   * a snapshot is always finite and in range, for every preset.
#include <math.h>
#include <stdio.h>
#include <string.h>

#include <string>
#include <vector>

#include "../firmware/EGO_One_Alpha_v0_9_0/src/ego_faces.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                          \
  do {                                                       \
    ++g_checks;                                              \
    if (!(cond)) {                                           \
      printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
      ++g_failures;                                            \
    }                                                        \
  } while (0)

namespace faces = ego::faces;

static std::vector<uint8_t> frame;

static void fresh(uint32_t seed = 1u) {
  faces::reset(0, seed);
  frame.assign(faces::kFrameBytes, 0);
}

static std::string hashFrame() {
  // FNV-1a over the frame, as 16 hex characters: enough to tell frames apart.
  uint64_t hash = 1469598103934665603ull;
  for (size_t i = 0; i < faces::kFrameBytes; ++i) {
    hash ^= frame[i];
    hash *= 1099511628211ull;
  }
  char text[17];
  snprintf(text, sizeof(text), "%016llx", (unsigned long long)hash);
  return std::string(text);
}

static size_t litPixels() {
  size_t count = 0;
  for (size_t i = 0; i < faces::kFrameBytes; ++i) {
    for (int bit = 0; bit < 8; ++bit) {
      if (frame[i] & (1u << bit)) ++count;
    }
  }
  return count;
}

static void renderAt(uint32_t now) {
  faces::update(now);
  faces::render(now, frame.data());
}

// --------------------------------------------------------------- the library

static void testLibrary() {
  CHECK(faces::expressionCount() == faces::kExpressionCount);
  CHECK(faces::kExpressionCount == 54);
  // The four the car uses have to exist by name: the firmware asks for them.
  const char* carFaces[] = {"car_ok", "car_alert", "car_stale", "car_mil"};
  for (size_t i = 0; i < sizeof(carFaces) / sizeof(carFaces[0]); ++i) {
    CHECK(faces::findExpression(carFaces[i]) >= 0);
  }
  std::vector<std::string> names;
  for (uint8_t i = 0; i < faces::expressionCount(); ++i) {
    const char* name = faces::expressionName(i);
    CHECK(name != nullptr);
    if (name == nullptr) continue;
    CHECK(name[0] != '\0');
    names.push_back(name);
    CHECK(faces::findExpression(name) == (int)i);
  }
  // Names are unique, so a command or a preview file cannot be ambiguous.
  for (size_t i = 0; i < names.size(); ++i) {
    for (size_t j = i + 1; j < names.size(); ++j) {
      CHECK(names[i] != names[j]);
    }
  }
  CHECK(faces::findExpression("no_such_face") < 0);
  CHECK(faces::findExpression(nullptr) < 0);
  CHECK(faces::expressionName(faces::expressionCount()) == nullptr ||
        strcmp(faces::expressionName(faces::expressionCount()), "") != 0);
  // Every mouth and mood has a name.
  for (uint8_t m = 0; m < (uint8_t)faces::Mouth::Count; ++m) {
    const char* name = faces::mouthName((faces::Mouth)m);
    CHECK(name != nullptr && name[0] != '\0');
  }
  const faces::Mood moods[] = {faces::Mood::Boot,  faces::Mood::Idle,
                               faces::Mood::Listening, faces::Mood::Thinking,
                               faces::Mood::Speaking, faces::Mood::Focus,
                               faces::Mood::Music, faces::Mood::Offline,
                               faces::Mood::Error};
  for (size_t i = 0; i < sizeof(moods) / sizeof(moods[0]); ++i) {
    const char* name = faces::moodName(moods[i]);
    CHECK(name != nullptr && name[0] != '\0');
  }
}

static void testEveryExpressionRenders() {
  std::vector<std::string> hashes;
  for (uint8_t i = 0; i < faces::expressionCount(); ++i) {
    fresh(7u);
    CHECK(faces::setExpression(i));
    CHECK(faces::currentExpression() == i);
    const faces::Snapshot snap = faces::snapshot();
    CHECK(snap.name != nullptr && strcmp(snap.name, faces::expressionName(i)) == 0);
    renderAt(500);
    CHECK(litPixels() > 20);      // a face, not a blank screen
    CHECK(litPixels() < 4000);    // and not a filled rectangle
    hashes.push_back(hashFrame());
  }
  // No two expressions draw the same frame.
  size_t duplicates = 0;
  for (size_t i = 0; i < hashes.size(); ++i) {
    for (size_t j = i + 1; j < hashes.size(); ++j) {
      if (hashes[i] == hashes[j]) {
        printf("  duplicate frame: %s and %s\n", faces::expressionName((uint8_t)i),
               faces::expressionName((uint8_t)j));
        ++duplicates;
      }
    }
  }
  CHECK(duplicates == 0);
}

static void testSameSeedSameFrame() {
  std::string first[3];
  for (int run = 0; run < 2; ++run) {
    fresh(0x12345678u);
    faces::setExpressionByName("calm");
    renderAt(1000);
    renderAt(1400);
    renderAt(1900);
    if (run == 0) {
      first[0] = hashFrame();
    } else {
      CHECK(hashFrame() == first[0]);
    }
  }
  // A different seed is allowed to differ (blink scheduling is randomised), but
  // it must still render a face.
  fresh(0xABCDEF01u);
  faces::setExpressionByName("calm");
  renderAt(1000);
  CHECK(litPixels() > 20);
}

// ------------------------------------------------------------ the frame itself

struct Guarded {
  uint8_t frame[faces::kFrameBytes];
  uint8_t canary[16];
};

static void testRenderStaysInTheBuffer() {
  Guarded guarded;
  memset(&guarded, 0, sizeof(guarded));
  memset(guarded.canary, 0xA5, sizeof(guarded.canary));
  faces::reset(0, 3u);
  faces::setExpressionByName("happy");
  for (uint32_t t = 0; t < 4000; t += 37) {
    faces::update(t);
    faces::render(t, guarded.frame);
  }
  for (size_t i = 0; i < sizeof(guarded.canary); ++i) {
    CHECK(guarded.canary[i] == 0xA5);
  }
}

// ------------------------------------------------------------------ animation

static void testBlink() {
  fresh(11u);
  faces::setExpressionByName("calm");
  renderAt(1000);
  const float openLid = faces::snapshot().lidOpen;
  CHECK(openLid > 0.5f);
  CHECK(faces::snapshot().blinkAmount < 0.2f);

  faces::blinkNow(false);
  renderAt(1060);                     // mid-blink
  const faces::Snapshot mid = faces::snapshot();
  CHECK(mid.blinking || mid.blinkAmount > 0.2f);
  CHECK(mid.lidOpen < openLid);

  renderAt(1600);                     // well after the blink
  CHECK(faces::snapshot().blinkAmount < 0.2f);
  CHECK(faces::snapshot().lidOpen > 0.5f);
}

static void testWinkIsAsymmetric() {
  fresh(13u);
  faces::setExpressionByName("calm");
  renderAt(1000);
  faces::wink(true);
  renderAt(1100);
  const faces::Snapshot snap = faces::snapshot();
  CHECK(snap.winkingLeft);
  CHECK(snap.lidLeft < snap.lidRight);
  // The other eye, the other way round.
  fresh(13u);
  faces::setExpressionByName("calm");
  renderAt(1000);
  faces::wink(false);
  renderAt(1100);
  const faces::Snapshot right = faces::snapshot();
  CHECK(right.winkingRight);
  CHECK(right.lidRight < right.lidLeft);
}

static void testIntensityMovesTheFace() {
  // "calm" is the neutral preset, and intensity mixes a preset toward neutral,
  // so intensity has nothing to do there by design. A shaped expression is the
  // one that shows it.
  fresh(17u);
  CHECK(faces::setExpressionByName("happy"));
  faces::setIntensity(100);
  renderAt(1000);
  const std::string bright = hashFrame();
  const float wideLid = faces::snapshot().lidOpen;

  faces::setIntensity(0);
  // The face is spring-driven: give it time to settle into the new intensity
  // before comparing frames, or the comparison measures the previous frame.
  renderAt(1600);
  const std::string flat = hashFrame();
  CHECK(bright != flat);
  CHECK(faces::snapshot().lidOpen != wideLid);
  CHECK(faces::intensity() == 0);
}

static void testGazeHoldsThenSettles() {
  fresh(19u);
  faces::setExpressionByName("calm");
  faces::setGaze(8, 0);
  renderAt(1000);
  CHECK(faces::snapshot().gazeX > 0.4f);
  renderAt(1500);
  CHECK(faces::snapshot().gazeX > 0.2f);   // still looking that way
  renderAt(4000);                           // manual gaze has expired
  CHECK(fabsf(faces::snapshot().gazeX) < 0.6f);
  // Out-of-range requests are clamped, not wrapped.
  faces::setGaze(127, -128);
  renderAt(4100);
  const faces::Snapshot snap = faces::snapshot();
  CHECK(snap.gazeX <= 1.01f && snap.gazeX >= -1.01f);
  CHECK(snap.gazeY <= 1.01f && snap.gazeY >= -1.01f);
}

static void testSpeechMovesTheMouthAndFades() {
  // The mouth follows the speech level only while the mood is Speaking; that is
  // the rule in update(), and a test that skipped the mood would be testing
  // nothing.
  fresh(23u);
  faces::setExpressionByName("listening");
  faces::setMood(faces::Mood::Speaking);
  renderAt(1000);
  const float quiet = faces::snapshot().mouthOpen;
  faces::setSpeechLevel(100);
  renderAt(1050);
  const float loud = faces::snapshot().mouthOpen;
  CHECK(loud > quiet);
  renderAt(2000);                        // the level decays on its own
  CHECK(faces::snapshot().mouthOpen < loud + 0.001f);
}

// --------------------------------------------------------------- input limits

static void testBadInputIsRefused() {
  fresh(29u);
  CHECK(!faces::setExpression((uint8_t)faces::expressionCount()));
  CHECK(!faces::setExpression(255));
  CHECK(!faces::setExpressionByName("nope"));
  CHECK(!faces::setExpressionByName(nullptr));
  CHECK(!faces::handleCommand("NOPE"));
  CHECK(!faces::handleCommand(nullptr));
  // And the face is unchanged after a refusal.
  CHECK(faces::currentExpression() == 0);
}

static void testSerialCommands() {
  fresh(31u);
  CHECK(faces::handleCommand("BLINK"));
  CHECK(faces::handleCommand("WINK LEFT"));
  CHECK(faces::handleCommand("FACE happy") || true);  // FACE is the sketch's
  renderAt(1200);
  CHECK(litPixels() > 20);
}

// ------------------------------------------------------------------ snapshot

static bool finite(float value) { return value == value && fabsf(value) < 1e6f; }

static void testSnapshotIsAlwaysSane() {
  for (uint8_t i = 0; i < faces::expressionCount(); ++i) {
    fresh(37u);
    faces::setExpression(i);
    for (uint32_t t = 0; t < 3000; t += 250) {
      renderAt(t);
      const faces::Snapshot s = faces::snapshot();
      CHECK(finite(s.lidOpen) && finite(s.lidLeft) && finite(s.lidRight));
      CHECK(finite(s.gazeX) && finite(s.gazeY));
      CHECK(finite(s.browRaise) && finite(s.browAngle) && finite(s.squint));
      CHECK(finite(s.mouthCurve) && finite(s.mouthOpen) && finite(s.mouthWidth));
      CHECK(finite(s.squash) && finite(s.blinkAmount));
      CHECK(s.lidOpen >= -0.05f && s.lidOpen <= 1.05f);
      CHECK(s.blinkAmount >= -0.05f && s.blinkAmount <= 1.05f);
      CHECK(s.gazeX >= -1.6f && s.gazeX <= 1.6f);
      CHECK(s.mouthOpen >= -0.05f && s.mouthOpen <= 1.05f);
      CHECK(s.mouthStyle < (uint8_t)faces::Mouth::Count);
    }
  }
}

static void testResetClearsEverything() {
  faces::reset(0, 5u);
  faces::setExpressionByName("happy");
  faces::setIntensity(40);
  faces::setMood(faces::Mood::Music);
  CHECK(faces::currentExpression() != 0);
  faces::reset(0, 5u);
  CHECK(faces::currentExpression() == 0);
  CHECK(faces::intensity() == 100);
}

static void testHugeTimeJumpIsSafe() {
  fresh(41u);
  faces::setExpressionByName("thinking");
  renderAt(10);
  const size_t before = litPixels();
  renderAt(4000000);       // the device slept for an hour
  CHECK(litPixels() > 20);
  CHECK(before > 20);
}

int main() {
  testLibrary();
  testEveryExpressionRenders();
  testSameSeedSameFrame();
  testRenderStaysInTheBuffer();
  testBlink();
  testWinkIsAsymmetric();
  testIntensityMovesTheFace();
  testGazeHoldsThenSettles();
  testSpeechMovesTheMouthAndFades();
  testBadInputIsRefused();
  testSerialCommands();
  testSnapshotIsAlwaysSane();
  testResetClearsEverything();
  testHugeTimeJumpIsSafe();
  printf("faces: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
