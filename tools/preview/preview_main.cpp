/*
  EGO ONE — face preview generator (host build)

  It links the same src/ego_faces.cpp that the firmware compiles, drives it
  frame by frame, and writes each frame as a PBM (128x64, 1 bit). A Python
  step turns those into the PNGs under preview/. Nothing here redraws the
  face: if the firmware changes, the previews change with it.

  Build:  make -C tools/preview
  Run:    tools/preview/preview dump preview/raw
*/
#include "ego_faces.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace ego::faces;

namespace {

void ensureDir(const std::string& path) {
  std::string cmd = "mkdir -p '" + path + "'";
  if (system(cmd.c_str()) != 0) {
    fprintf(stderr, "cannot create %s\n", path.c_str());
    exit(1);
  }
}

// XBM (page-major, LSB = top) -> PBM P4 (row-major, MSB = left).
void writePBM(const std::string& path, const uint8_t* xbm) {
  FILE* f = fopen(path.c_str(), "wb");
  if (!f) {
    fprintf(stderr, "cannot write %s\n", path.c_str());
    exit(1);
  }
  fprintf(f, "P4\n%u %u\n", (unsigned)kWidth, (unsigned)kHeight);
  uint8_t row[kWidth / 8];
  for (int y = 0; y < (int)kHeight; ++y) {
    memset(row, 0, sizeof(row));
    for (int x = 0; x < (int)kWidth; ++x) {
      const bool on = ((xbm[(y >> 3) * kWidth + x] >> (y & 7)) & 1u) != 0;
      if (on) row[x >> 3] = (uint8_t)(row[x >> 3] | (uint8_t)(0x80u >> (x & 7)));
    }
    fwrite(row, 1, sizeof(row), f);
  }
  fclose(f);
}

std::string slug(const std::string& s) {
  std::string out;
  for (char c : s) {
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out.push_back(c);
    else if (c >= 'A' && c <= 'Z') out.push_back((char)(c - 'A' + 'a'));
    else out.push_back('_');
  }
  return out;
}

struct Shot {
  uint8_t frame[kFrameBytes];
};

// Settle the springs, then wait out any blink that happens to be running so
// the still portrait is not captured mid-lid.
void settle(uint32_t& t, uint32_t ms) {
  const uint32_t until = t + ms;
  while (t < until) {
    t += 33;
    update(t);
  }
  for (int guard = 0; guard < 40 && snapshot().blinking; ++guard) {
    t += 33;
    update(t);
  }
}

void renderStill(const std::string& dir, const std::string& name, uint32_t seed = 7u) {
  uint32_t t = 0;
  reset(t, seed);
  settle(t, 660);
  uint8_t frame[kFrameBytes];
  render(t, frame);
  writePBM(dir + "/" + name + ".pbm", frame);
}

void modeExpressions(const std::string& dir) {
  for (uint8_t i = 0; i < expressionCount(); ++i) {
    uint32_t t = 0;
    reset(t, 0x51ED270Bu + i * 7919u);
    setExpression(i);
    setIntensity(100);
    settle(t, 660);
    uint8_t frame[kFrameBytes];
    render(t, frame);
    char name[96];
    snprintf(name, sizeof(name), "%02u_%s", (unsigned)i + 1u, expressionName(i));
    writePBM(dir + "/" + slug(name) + ".pbm", frame);
    const Snapshot s = snapshot();
    printf("%-14s lid=%.2f gaze=(%.2f,%.2f) brow=(%.2f,%.2f) mouth=%s curve=%.2f open=%.2f\n",
           expressionName(i), s.lidOpen, s.gazeX, s.gazeY, s.browRaise, s.browAngle,
           mouthName((Mouth)s.mouthStyle), s.mouthCurve, s.mouthOpen);
  }
}

void modeIntensity(const std::string& dir) {
  const uint8_t levels[] = {0, 25, 50, 75, 100};
  const char* names[] = {"neutral", "happy", "angry", "surprised", "sad", "love"};
  for (const char* n : names) {
    for (uint8_t lv : levels) {
      uint32_t t = 0;
      reset(t, 4242u);
      setExpressionByName(n);
      setIntensity(lv);
      settle(t, 660);
      uint8_t frame[kFrameBytes];
      render(t, frame);
      char name[96];
      snprintf(name, sizeof(name), "%s_i%03u", n, (unsigned)lv);
      writePBM(dir + "/" + slug(name) + ".pbm", frame);
    }
  }
}

void modeStates(const std::string& dir) {
  struct StateCase {
    Mood mood;
    const char* expression;
    uint8_t speech;
  };
  const StateCase cases[] = {
      {Mood::Boot, "curious", 0},
      {Mood::Idle, "calm", 0},
      {Mood::Listening, "listening", 0},
      {Mood::Thinking, "thinking", 0},
      {Mood::Speaking, "speaking", 72},
      {Mood::Focus, "focused", 0},
      {Mood::Music, "happy", 0},
      {Mood::Offline, "concerned", 0},
      {Mood::Error, "worried", 0},
  };
  for (const StateCase& c : cases) {
    uint32_t t = 0;
    reset(t, 909u);
    setMood(c.mood);
    setExpressionByName(c.expression);
    if (c.speech) setSpeechLevel(c.speech);
    settle(t, 660);
    if (c.speech) setSpeechLevel(c.speech);
    uint8_t frame[kFrameBytes];
    render(t, frame);
    char name[96];
    snprintf(name, sizeof(name), "state_%s", moodName(c.mood));
    writePBM(dir + "/" + slug(name) + ".pbm", frame);
  }
}

void sequence(const std::string& dir, const std::string& name, uint32_t stepMs, int frames,
              uint32_t seed) {
  uint32_t t = 0;
  reset(t, seed);
  settle(t, 660);
  uint8_t frame[kFrameBytes];
  for (int i = 0; i < frames; ++i) {
    render(t, frame);
    char path[160];
    snprintf(path, sizeof(path), "%s/%s_%02d.pbm", dir.c_str(), name.c_str(), i);
    writePBM(path, frame);
    t += stepMs;
    update(t);
  }
}

void modeAnim(const std::string& dir) {
  {  // single blink
    uint32_t t = 0;
    reset(t, 11u);
    setExpressionByName("calm");
    settle(t, 660);
    blinkNow(false);
    uint8_t frame[kFrameBytes];
    for (int i = 0; i < 12; ++i) {
      render(t, frame);
      char path[160];
      snprintf(path, sizeof(path), "%s/blink_%02d.pbm", dir.c_str(), i);
      writePBM(path, frame);
      t += 33;
      update(t);
    }
  }
  {  // double blink
    uint32_t t = 0;
    reset(t, 12u);
    setExpressionByName("happy");
    settle(t, 660);
    blinkNow(true);
    uint8_t frame[kFrameBytes];
    for (int i = 0; i < 20; ++i) {
      render(t, frame);
      char path[160];
      snprintf(path, sizeof(path), "%s/doubleblink_%02d.pbm", dir.c_str(), i);
      writePBM(path, frame);
      t += 33;
      update(t);
    }
  }
  {  // saccade: look right, snap
    uint32_t t = 0;
    reset(t, 13u);
    setExpressionByName("calm");
    settle(t, 660);
    setGaze(6, -2);
    uint8_t frame[kFrameBytes];
    for (int i = 0; i < 12; ++i) {
      render(t, frame);
      char path[160];
      snprintf(path, sizeof(path), "%s/saccade_%02d.pbm", dir.c_str(), i);
      writePBM(path, frame);
      t += 30;
      update(t);
    }
  }
  {  // expression transition: neutral -> surprised
    uint32_t t = 0;
    reset(t, 14u);
    setExpressionByName("neutral");
    settle(t, 660);
    setExpressionByName("surprised");
    uint8_t frame[kFrameBytes];
    for (int i = 0; i < 12; ++i) {
      render(t, frame);
      char path[160];
      snprintf(path, sizeof(path), "%s/transition_%02d.pbm", dir.c_str(), i);
      writePBM(path, frame);
      t += 33;
      update(t);
    }
  }
  {  // wink
    uint32_t t = 0;
    reset(t, 15u);
    setExpressionByName("happy");
    settle(t, 660);
    wink(true);
    uint8_t frame[kFrameBytes];
    for (int i = 0; i < 16; ++i) {
      render(t, frame);
      char path[160];
      snprintf(path, sizeof(path), "%s/wink_%02d.pbm", dir.c_str(), i);
      writePBM(path, frame);
      t += 40;
      update(t);
    }
  }
  {  // idle life, 6 seconds at 4 fps
    uint32_t t = 0;
    reset(t, 16u);
    setMood(Mood::Idle);
    setExpressionByName("calm");
    settle(t, 660);
    uint8_t frame[kFrameBytes];
    for (int i = 0; i < 24; ++i) {
      render(t, frame);
      char path[160];
      snprintf(path, sizeof(path), "%s/idle_%02d.pbm", dir.c_str(), i);
      writePBM(path, frame);
      t += 250;
      update(t);
    }
  }
  {  // speaking mouth, driven by speech level
    uint32_t t = 0;
    reset(t, 17u);
    setMood(Mood::Speaking);
    setExpressionByName("speaking");
    settle(t, 660);
    const uint8_t levels[] = {20, 80, 35, 95, 45, 70, 25, 88, 40, 60, 30, 75};
    uint8_t frame[kFrameBytes];
    for (int i = 0; i < 12; ++i) {
      setSpeechLevel(levels[i]);
      update(t + 33);
      t += 33;
      render(t, frame);
      char path[160];
      snprintf(path, sizeof(path), "%s/speech_%02d.pbm", dir.c_str(), i);
      writePBM(path, frame);
      t += 60;
      update(t);
    }
  }
}

// Pairwise similarity: the 50 presets have to be visibly different, not
// just differently named.
void modeDistinct() {
  std::vector<std::vector<uint8_t>> frames;
  std::vector<std::string> names;
  for (uint8_t i = 0; i < expressionCount(); ++i) {
    uint32_t t = 0;
    reset(t, 0x51ED270Bu + i * 7919u);
    setExpression(i);
    setIntensity(100);
    settle(t, 660);
    std::vector<uint8_t> f(kFrameBytes);
    render(t, f.data());
    frames.push_back(f);
    names.push_back(expressionName(i));
  }
  struct Pair {
    int a, b, diff;
  };
  std::vector<Pair> pairs;
  for (size_t i = 0; i < frames.size(); ++i) {
    for (size_t j = i + 1; j < frames.size(); ++j) {
      int diff = 0;
      for (int k = 0; k < (int)kFrameBytes; ++k) {
        uint8_t x = (uint8_t)(frames[i][k] ^ frames[j][k]);
        while (x) { diff += (x & 1); x >>= 1; }
      }
      pairs.push_back({(int)i, (int)j, diff});
    }
  }
  for (size_t i = 0; i < pairs.size(); ++i) {
    for (size_t j = i + 1; j < pairs.size(); ++j) {
      if (pairs[j].diff < pairs[i].diff) {
        Pair tmp = pairs[i];
        pairs[i] = pairs[j];
        pairs[j] = tmp;
      }
    }
  }
  printf("closest expression pairs (pixels that differ, out of %d):\n", (int)kWidth * (int)kHeight);
  for (int i = 0; i < 12 && i < (int)pairs.size(); ++i) {
    printf("  %-14s vs %-14s  %4d\n", names[pairs[i].a].c_str(), names[pairs[i].b].c_str(),
           pairs[i].diff);
  }
}

}  // namespace

int main(int argc, char** argv) {
  const std::string mode = (argc > 1) ? argv[1] : "dump";
  const std::string dir = (argc > 2) ? argv[2] : "preview/raw";
  if (mode == "distinct") {
    modeDistinct();
    return 0;
  }
  ensureDir(dir);
  if (mode == "expressions" || mode == "dump") {
    ensureDir(dir + "/expressions");
    modeExpressions(dir + "/expressions");
  }
  if (mode == "intensity" || mode == "dump") {
    ensureDir(dir + "/intensity");
    modeIntensity(dir + "/intensity");
  }
  if (mode == "states" || mode == "dump") {
    ensureDir(dir + "/states");
    modeStates(dir + "/states");
  }
  if (mode == "anim" || mode == "dump") {
    ensureDir(dir + "/anim");
    modeAnim(dir + "/anim");
  }
  return 0;
}
