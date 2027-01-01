/*
  EGO ONE — face engine implementation (v1.0.0)

  Rendering model
  ---------------
  Every frame is drawn into a 4x4 supersampled coverage buffer (16 samples
  per pixel), then reduced to 1 bit with an ordered 4x4 Bayer threshold.
  That gives 17 coverage levels on a panel that only has two: curved lids,
  pupils and mouth arcs come out smooth instead of stair-stepped, and the
  dither only appears on true edge pixels (coverage 2..14).

  Animation model
  ---------------
  Each facial parameter is a spring (stiffness 330, damping 34) chasing a
  target, so expression changes ease in with a small natural overshoot
  instead of snapping. On top of the preset targets the engine adds the
  life layer: irregular blinks, saccades, idle wander, squint blips, brow
  flashes, breathing and squash/stretch.

  Inspiration (ideas only, no copied code): FluxGarage/RoboEyes (MIT) for
  mood-driven lids and the auto-blinker idea, 78/xiaozhi-esp32 (MIT) for
  state-driven faces on small panels.
*/
#include "ego_faces.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

namespace ego {
namespace faces {
namespace {

constexpr int W = (int)kWidth;
constexpr int H = (int)kHeight;

// ------------------------- supersampled canvas ----------------------------
constexpr int SS = 4;                 // 4x4 subsamples per pixel
constexpr int SSN = SS * SS;          // 16 coverage levels
// Fixed point, 1/64 px. Every shape parameter is converted once per shape and
// every "is this point inside" test is integer arithmetic, so the firmware and
// the dashboard's JavaScript port compute the same bits instead of agreeing
// most of the time. 1/64 keeps the largest product in any test under 2^53, so
// the JS side stays exact in doubles.
constexpr int32_t FX = 64;
inline int32_t fxi(double v) { return (int32_t)llrint(v * (double)FX); }
inline int32_t fxSample(int cell, int sub) { return cell * FX + ((2 * sub + 1) * FX) / (2 * SS); }

uint16_t gCov[W * H];

inline double clampf(double v, double lo, double hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}
inline double lerpf(double a, double b, double t) { return a + (b - a) * t; }

// The state a frame is drawn from is snapped to a 1/4096 grid. The firmware and
// the dashboard port integrate the same springs, but not bit-identically: a
// difference of 1e-9 in a lid angle is nothing to the eye and a whole pixel to
// the dither. Quantising the state, not every operation, makes the two agree by
// construction: after one frame both sides hold the same numbers.
constexpr double kStateGrid = 4096.0;
inline double qstate(double v) {
  const double x = v * kStateGrid;
  return (x >= 0.0 ? floor(x + 0.5) : ceil(x - 0.5)) / kStateGrid;
}
inline double smooth01(double t) {
  t = clampf(t, 0.0, 1.0);
  return t * t * (3.0 - 2.0 * t);
}

void canvasClear() { memset(gCov, 0, sizeof(gCov)); }

// Soft finish. A hard edge is all the eye can see on a 1-bit panel: this pass
// spreads every edge over two pixels, so the ramp the dither paints is a real
// gradient and not a step. Separable 3-tap binomial, integer only, 2 x 8192
// taps per frame.
uint16_t gSoft[W * H];

void softPass() {
  for (int y = 0; y < H; ++y) {
    const int row = y * W;
    int prev = gCov[row];
    for (int x = 0; x < W; ++x) {
      const int cur = gCov[row + x];
      const int next = gCov[row + (x + 1 < W ? x + 1 : x)];
      gSoft[row + x] = (uint16_t)((prev + 6 * cur + next + 4) >> 3);
      prev = cur;
    }
  }
  for (int x = 0; x < W; ++x) {
    int prev = gSoft[x];
    for (int y = 0; y < H; ++y) {
      const int cur = gSoft[y * W + x];
      const int next = gSoft[(y + 1 < H ? y + 1 : y) * W + x];
      gCov[y * W + x] = (uint16_t)((prev + 6 * cur + next + 4) >> 3);
      prev = cur;
    }
  }
}

inline void coverAdd(int x, int y, int n) {
  if (n <= 0) return;
  const int i = y * W + x;
  const int v = (int)gCov[i] + n;
  gCov[i] = (uint16_t)(v > SSN ? SSN : v);
}
inline void coverSub(int x, int y, int n) {
  if (n <= 0) return;
  const int i = y * W + x;
  const int v = (int)gCov[i] - n;
  gCov[i] = (uint16_t)(v < 0 ? 0 : v);
}

template <typename Fn>
void rasterBounds(double x0, double y0, double x1, double y1, bool erase, Fn inside) {
  int ix0 = (int)floor(x0);
  int iy0 = (int)floor(y0);
  int ix1 = (int)ceil(x1);
  int iy1 = (int)ceil(y1);
  if (ix0 < 0) ix0 = 0;
  if (iy0 < 0) iy0 = 0;
  if (ix1 > W - 1) ix1 = W - 1;
  if (iy1 > H - 1) iy1 = H - 1;
  for (int y = iy0; y <= iy1; ++y) {
    for (int x = ix0; x <= ix1; ++x) {
      int hits = 0;
      for (int sy = 0; sy < SS; ++sy) {
        const int32_t py = fxSample(y, sy);
        for (int sx = 0; sx < SS; ++sx) {
          if (inside(fxSample(x, sx), py)) ++hits;
        }
      }
      if (erase) coverSub(x, y, hits);
      else coverAdd(x, y, hits);
    }
  }
}

// ------------------------------ primitives --------------------------------
void fillEllipse(double cx, double cy, double rx, double ry, bool erase) {
  if (rx <= 0.0 || ry <= 0.0) return;
  const int32_t cxq = fxi(cx), cyq = fxi(cy);
  const int64_t rxq = fxi(rx), ryq = fxi(ry);
  if (rxq <= 0 || ryq <= 0) return;
  const int64_t rx2 = rxq * rxq, ry2 = ryq * ryq;
  const int64_t lim = rx2 * ry2;
  rasterBounds((double)(cxq - rxq) / (double)FX, (double)(cyq - ryq) / (double)FX,
               (double)(cxq + rxq) / (double)FX, (double)(cyq + ryq) / (double)FX, erase,
               [=](int32_t px, int32_t py) {
                 const int64_t dx = (int64_t)px - cxq, dy = (int64_t)py - cyq;
                 return dx * dx * ry2 + dy * dy * rx2 <= lim;
               });
}

// Ellipse with a different radius above and below the centre: the shape an
// eyelid opening actually has. upperR / lowerR are >= 0.
void fillLens(double cx, double cy, double rx, double upperR, double lowerR, bool erase) {
  if (rx <= 0.0) return;
  const double top = upperR > 0.01 ? upperR : 0.01;
  const double bot = lowerR > 0.01 ? lowerR : 0.01;
  const int32_t cxq = fxi(cx), cyq = fxi(cy);
  const int64_t rxq = fxi(rx);
  const int64_t topq = fxi(top), botq = fxi(bot);
  if (rxq <= 0 || topq <= 0 || botq <= 0) return;
  const int64_t rx2 = rxq * rxq;
  rasterBounds((double)(cxq - rxq) / (double)FX, (double)(cyq - topq) / (double)FX,
               (double)(cxq + rxq) / (double)FX, (double)(cyq + botq) / (double)FX, erase,
               [=](int32_t px, int32_t py) {
                 const int64_t dx = (int64_t)px - cxq, dy = (int64_t)py - cyq;
                 const int64_t ry = (dy < 0) ? topq : botq;
                 return dx * dx * ry * ry + dy * dy * rx2 <= rx2 * ry * ry;
               });
}

void fillCircle(double cx, double cy, double r, bool erase) { fillEllipse(cx, cy, r, r, erase); }

void fillRoundRect(double x, double y, double w, double h, double r, bool erase) {
  if (w <= 0.0 || h <= 0.0) return;
  const double rr = clampf(r, 0.0, 0.5 * (w < h ? w : h));
  const int32_t xq = fxi(x), yq = fxi(y);
  const int32_t wq = fxi(w), hq = fxi(h);
  const int64_t rrq = fxi(rr);
  const int32_t cx0 = xq + (int32_t)rrq, cx1 = xq + wq - (int32_t)rrq;
  const int32_t cy0 = yq + (int32_t)rrq, cy1 = yq + hq - (int32_t)rrq;
  const int64_t rr2 = rrq * rrq;
  rasterBounds((double)xq / (double)FX, (double)yq / (double)FX,
               (double)(xq + wq) / (double)FX, (double)(yq + hq) / (double)FX,
               erase, [=](int32_t px, int32_t py) {
    if (px < xq || px > xq + wq || py < yq || py > yq + hq) return false;
    const int64_t qx = px < cx0 ? (int64_t)(cx0 - px) : (px > cx1 ? (int64_t)(px - cx1) : 0);
    const int64_t qy = py < cy0 ? (int64_t)(cy0 - py) : (py > cy1 ? (int64_t)(py - cy1) : 0);
    return qx * qx + qy * qy <= rr2;
  });
}

void fillPolygon(const double* pts, int count, bool erase) {
  if (count < 3 || count > 16) return;
  double minX = pts[0], maxX = pts[0], minY = pts[1], maxY = pts[1];
  for (int i = 1; i < count; ++i) {
    const double px = pts[2 * i], py = pts[2 * i + 1];
    if (px < minX) minX = px;
    if (px > maxX) maxX = px;
    if (py < minY) minY = py;
    if (py > maxY) maxY = py;
  }
  int32_t xs[16], ys[16];
  for (int i = 0; i < count; ++i) {
    xs[i] = fxi(pts[2 * i]);
    ys[i] = fxi(pts[2 * i + 1]);
  }
  rasterBounds(minX, minY, maxX, maxY, erase, [=](int32_t px, int32_t py) {
    bool in = false;
    for (int i = 0, j = count - 1; i < count; j = i++) {
      const int32_t xi = xs[i], yi = ys[i], xj = xs[j], yj = ys[j];
      if ((yi > py) != (yj > py)) {
        const int64_t lhs = ((int64_t)px - xi) * ((int64_t)yj - yi);
        const int64_t rhs = ((int64_t)py - yi) * ((int64_t)xj - xi);
        if (yj > yi ? lhs < rhs : lhs > rhs) in = !in;
      }
    }
    return in;
  });
}

// Capsule: everything within r of the segment. Fill-only use in practice.
void strokeCapsule(double x0, double y0, double x1, double y1, double r, bool erase) {
  if (r <= 0.0) return;
  const int32_t x0q = fxi(x0), y0q = fxi(y0), x1q = fxi(x1), y1q = fxi(y1);
  const int64_t rq = fxi(r);
  const int64_t dx = (int64_t)x1q - x0q, dy = (int64_t)y1q - y0q;
  const int64_t len2 = dx * dx + dy * dy;
  const int64_t r2 = rq * rq;
  const int32_t bx0 = (x0q < x1q ? x0q : x1q) - (int32_t)rq;
  const int32_t by0 = (y0q < y1q ? y0q : y1q) - (int32_t)rq;
  const int32_t bx1 = (x0q > x1q ? x0q : x1q) + (int32_t)rq;
  const int32_t by1 = (y0q > y1q ? y0q : y1q) + (int32_t)rq;
  rasterBounds((double)bx0 / (double)FX, (double)by0 / (double)FX,
               (double)bx1 / (double)FX, (double)by1 / (double)FX, erase,
               [=](int32_t px, int32_t py) {
                 const int64_t vx = (int64_t)px - x0q, vy = (int64_t)py - y0q;
                 const int64_t vv = vx * vx + vy * vy;
                 if (len2 <= 0) return vv <= r2;
                 const int64_t dot = vx * dx + vy * dy;
                 if (dot <= 0) return vv <= r2;
                 if (dot >= len2) {
                   const int64_t wx = (int64_t)px - x1q, wy = (int64_t)py - y1q;
                   return wx * wx + wy * wy <= r2;
                 }
                 return vv * len2 - dot * dot <= r2 * len2;
               });
}

// Tapered stroke: a quad with round caps, filled as a polygon so the interior
// reaches full coverage. A capsule of radius ~1 px leaves its middle at half
// coverage, which the dither paints as a dashed line; this stays solid and
// still ends in a point.
void strokeTapered(double x0, double y0, double r0, double x1, double y1, double r1) {
  const double dx = x1 - x0, dy = y1 - y0;
  const double len = sqrt(dx * dx + dy * dy);
  if (len > 0.001) {
    const double nx = -dy / len, ny = dx / len;
    const double pts[8] = {x0 + nx * r0, y0 + ny * r0, x1 + nx * r1, y1 + ny * r1,
                          x1 - nx * r1, y1 - ny * r1, x0 - nx * r0, y0 - ny * r0};
    fillPolygon(pts, 4, false);
  }
  fillCircle(x0, y0, r0, false);
  fillCircle(x1, y1, r1, false);
}

// A curved stroke of even thickness with ends that thin out. strokeArc's
// tolerance is normalised by the smaller radius, so on a wide shallow arc it
// comes out several pixels thick in the middle: this walks the arc instead and
// strokes it segment by segment, which keeps the line one weight all the way.
void strokeArcSoft(double cx, double cy, double rx, double ry, double a0, double a1,
                   double thickness) {
  if (rx <= 0.0 || ry <= 0.0 || thickness <= 0.0) return;
  const int N = 10;
  const double rMid = thickness * 0.5;
  double px = cx + rx * (double)cos(a0);
  double py = cy + ry * (double)sin(a0);
  double pr = rMid * 0.55;
  for (int i = 1; i <= N; ++i) {
    const double t = (double)i / (double)N;
    const double a = a0 + (a1 - a0) * t;
    const double x = cx + rx * (double)cos(a);
    const double y = cy + ry * (double)sin(a);
    // Parabola instead of a sine for the taper: 4t(1-t) is exact in binary.
    const double r = rMid * (0.55 + 0.45 * (double)(4.0 * t * (1.0 - t)));
    strokeTapered(px, py, pr, x, y, r);
    px = x; py = y; pr = r;
  }
}

void fillHeart(double cx, double cy, double r, bool erase) {
  fillCircle(cx - r * 0.52, cy - r * 0.34, r * 0.60, erase);
  fillCircle(cx + r * 0.52, cy - r * 0.34, r * 0.60, erase);
  const double pts[6] = {cx - r * 1.02, cy - r * 0.18,
                        cx + r * 1.02, cy - r * 0.18,
                        cx, cy + r * 1.05};
  fillPolygon(pts, 3, erase);
}

// ------------------------------- randomness -------------------------------
uint32_t gRng = 0x9E3779B9u;

inline uint32_t rndNext() {
  uint32_t x = gRng;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  gRng = x;
  return x;
}
inline double rndUnit() { return (double)(rndNext() >> 8) * (1.0 / 16777216.0); }
inline double rndRange(double a, double b) { return a + (b - a) * rndUnit(); }
inline int rndInt(int a, int b) { return a + (int)(rndNext() % (uint32_t)(b - a + 1)); }
inline bool rndChance(double p) { return rndUnit() < p; }

}  // namespace

namespace {

// ------------------------------ presets -----------------------------------
// One row per expression. Fields are deliberately coarse integers so the
// table stays readable and a row can be retuned without touching the engine.
//
//   lidOpen    0..100  how far the lids are apart (100 = wide open)
//   eyeWidth   16..32  full eye width in pixels
//   gazeX/Y   -10..10  where the pupil rests, -10 = far left/up
//   browRaise -10..10  brow height offset
//   browAngle -10..10  + raises the inner end (sad/surprised), - drops it (angry)
//   squint     0..10   lower lid rise
//   upperLid   0..10   upper lid droop
//   pupil     -10..10  pupil dilation
//   mouthCurve-10..10  smile (+) / frown (-) depth
//   mouthOpen  0..10   mouth opening
//   mouthWidth 10..24  mouth width in pixels
//   asym       0..10   left/right eye asymmetry
//   flags              bit0 heart eyes, bit1 happy closed eyes, bit2/3 wink
struct Preset {
  const char* name;
  int8_t lidOpen;
  int8_t eyeWidth;
  int8_t gazeX;
  int8_t gazeY;
  int8_t browRaise;
  int8_t browAngle;
  int8_t squint;
  int8_t upperLid;
  int8_t pupil;
  int8_t mouthCurve;
  int8_t mouthOpen;
  int8_t mouthWidth;
  int8_t asym;
  uint8_t flags;
  Mouth mouth;
};

enum PresetFlags : uint8_t {
  FlagHeartEyes   = 0x01,
  FlagClosedHappy = 0x02,
  FlagWinkLeft    = 0x04,
  FlagWinkRight   = 0x08
};

const Preset kPresets[] = {
  {"neutral",      84,26,  0, 0,  0, 0, 0,0, 0,  0,0,16, 0, 0, Mouth::Neutral},
  {"happy",        74,28,  0,-1,  4, 1, 2,0, 2,  6,1,19, 0, 0, Mouth::Smile},
  {"very_happy",   62,30,  0,-1,  6, 2, 3,0, 3,  8,2,21, 1, 0, Mouth::Grin},
  {"excited",     100,28,  0,-2,  7, 2, 0,0, 5,  7,3,19, 1, 0, Mouth::Open},
  {"delighted",    84,28,  3,-1,  6, 2, 2,0, 3,  7,2,19, 3, 0, Mouth::Grin},
  {"curious",      94,24,  5,-1,  5, 3, 1,0, 2,  4,0,16, 4, 0, Mouth::SmallSmile},
  {"very_curious",100,26,  7,-3,  7, 4, 0,0, 4,  0,3,13, 5, 0, Mouth::OShape},
  {"thinking",     62,23,  4,-4,  2,-2, 2,1, 0,  0,0,15, 2, 0, Mouth::Flat},
  {"deep_thinking",46,21, -4,-4, -1,-3, 4,2,-2, -2,0,14, 1, 0, Mouth::Flat},
  {"listening",    98,27,  0, 0,  4, 0, 0,0, 3,  1,0,16, 0, 0, Mouth::Neutral},
  {"attentive",    96,26,  2,-1,  5, 1, 1,0, 2,  3,0,16, 1, 0, Mouth::SmallSmile},
  {"speaking",     84,26,  0, 0,  1, 0, 0,0, 0,  3,3,15, 0, 0, Mouth::Open},
  {"whispering",   58,22,  2, 1,  0,-1, 2,1,-1,  2,1,12, 1, 0, Mouth::OShape},
  {"confused",     74,24, -5, 0,  6, 4, 1,0, 0, -3,0,16, 6, 0, Mouth::Wave},
  {"very_confused",54,23,  5, 1, -3,-4, 4,2, 2,  0,2,13, 7, 0, Mouth::OShape},
  {"surprised",   100,28,  0,-1,  8, 3, 0,0, 6,  2,3,14, 0, 0, Mouth::OShape},
  {"shocked",     100,31,  0, 0,  9, 4, 0,0, 7,  0,4,16, 0, 0, Mouth::Open},
  {"sad",          58,25,  0, 3, -6,-3, 3,2,-2, -6,0,16, 1, 0, Mouth::Frown},
  {"very_sad",     40,24, -1, 4, -8,-4, 5,3,-3, -8,0,16, 2, 0, Mouth::Frown},
  {"worried",      66,23,  0, 2,  4, 3, 3,1,-1, -4,0,14, 2, 0, Mouth::Frown},
  {"concerned",    74,24, -2, 1,  3, 2, 2,1,-1, -3,0,15, 2, 0, Mouth::Wave},
  {"sleepy",       24,26,  0, 3, -2,-1, 6,4,-2,  0,0,13, 0, 0, Mouth::Neutral},
  {"very_sleepy",   8,25,  0, 4, -4,-2, 8,6,-2, -1,0,13, 0, 0, Mouth::Flat},
  {"waking_up",    48,25,  0, 2,  3, 1, 3,2, 2,  0,2,13, 0, 0, Mouth::OShape},
  {"focused",      56,29,  0, 0, -6,-5, 3,2, 2,  0,0,14, 0, 0, Mouth::Flat},
  {"determined",   64,29,  0,-1, -6,-6, 2,1, 2,  2,0,16, 0, 0, Mouth::Flat},
  {"playful",      80,26,  5,-1,  5, 2, 1,0, 3,  6,1,17, 4, 0, Mouth::Smile},
  {"mischievous",  52,27,  6, 1, -2, 3, 4,2, 2,  5,1,16, 6, 0, Mouth::Smirk},
  {"shy",          48,22, -5, 3,  2, 2, 3,1, 0,  4,0,13, 3, 0, Mouth::SmallSmile},
  {"proud",        72,28,  0,-3,  6, 1, 1,0, 3,  7,2,19, 0, 0, Mouth::Grin},
  {"love",         84,27,  0, 0,  4, 1, 1,0, 4,  7,1,19, 0, FlagHeartEyes, Mouth::Smile},
  {"grateful",     76,25,  0, 2,  3, 1, 2,0, 1,  6,1,16, 0, 0, Mouth::Smile},
  {"relieved",     66,25,  0, 1,  2, 1, 3,1, 1,  5,0,16, 0, 0, Mouth::SmallSmile},
  {"bored",        38,27,  3, 2, -2,-1, 5,3,-1,  0,0,14, 0, 0, Mouth::Flat},
  {"unimpressed",  46,28, -3, 1, -4,-5, 4,3, 0, -1,0,16, 0, 0, Mouth::Flat},
  {"annoyed",      58,26,  0, 0, -5,-6, 3,2, 1, -3,0,14, 0, 0, Mouth::Frown},
  {"angry",        62,28,  0, 1, -8,-8, 3,2, 2, -4,0,14, 0, 0, Mouth::Frown},
  {"furious",      54,31,  0, 1, -9,-9, 3,3, 3,  0,4,15, 1, 0, Mouth::Open},
  {"suspicious",   50,23,  6, 0, -3, 2, 4,2, 1,  0,0,13, 5, 0, Mouth::Flat},
  {"skeptical",    52,25,  5, 0,  3, 3, 3,1, 1, -1,0,14, 7, 0, Mouth::Wave},
  {"embarrassed",  44,23, -4, 3,  3, 2, 3,1, 0,  4,1,14, 5, 0, Mouth::SmallSmile},
  {"nervous",      56,23, -5,-1,  4, 2, 3,1, 1, -2,1,14, 5, 0, Mouth::Wave},
  {"scared",       98,25,  0, 2,  7, 4, 0,0, 6,  2,3,13, 2, 0, Mouth::OShape},
  {"tired",        36,25,  1, 3, -3,-1, 6,4,-2, -2,0,14, 1, 0, Mouth::Frown},
  {"calm",         86,26,  0, 0,  1, 0, 1,0, 0,  2,0,15, 0, 0, Mouth::SmallSmile},
  {"serious",      66,23,  0, 0, -3,-4, 2,1, 0,  0,0,14, 0, 0, Mouth::Flat},
  {"silly",        92,25, -5,-2,  5, 3, 1,0, 3,  5,2,14, 6, 0, Mouth::OShape},
  {"laughing",     26,28,  0, 1,  6, 2, 0,0, 3,  8,4,22, 0, FlagClosedHappy, Mouth::Grin},
  // ---- the car (see ego::obd::CarState): the device reacts to what it reads
  {"car_ok",       78,28,  0,-1,  2, 0, 1,3, 2,  9,0,17, 0, 0, Mouth::Smile},
  {"car_alert",   100,26, -1, 0,  4, 5, 0,0, 1, -4,0,14, 0, 0, Mouth::Frown},
  {"car_stale",    74,26, -3,-1,  3, 2, 0,1, 0,  1,1,14, 7, 0, Mouth::Wave},
  {"car_mil",      68,28,  0, 0,  6, 0, 3,1, 1, -2,2,14, 0, 0, Mouth::Open},
  {"wink_left",    78,27,  0, 0,  4, 1, 1,0, 2,  6,1,16, 0, FlagWinkLeft, Mouth::Smile},
  {"wink_right",   78,27,  0, 0,  4, 1, 1,0, 2,  6,1,16, 0, FlagWinkRight, Mouth::Smile}
};

constexpr uint8_t kPresetCount = (uint8_t)(sizeof(kPresets) / sizeof(kPresets[0]));
static_assert(kPresetCount == kExpressionCount, "preset table size must match kExpressionCount");

const char* const kMouthNames[] = {"neutral", "flat", "smile", "small_smile", "frown",
                                   "open", "grin", "o_shape", "wave", "smirk"};

// ------------------------------ live state --------------------------------
struct Params {
  double lidOpen;      // 0..1
  double eyeWidth;     // px
  double gazeX;        // -1..1
  double gazeY;
  double browRaise;    // px
  double browAngle;    // -1..1
  double squint;       // 0..1
  double upperLid;     // 0..1
  double pupil;        // scale
  double mouthCurve;   // -1..1
  double mouthOpen;    // 0..1
  double mouthWidth;   // px
  double asym;         // 0..1
};

Params gBase;     // preset, intensity applied
Params gTarget;   // base + life layer (recomputed each update)
Params gCur;      // sprung current values
Params gVel;      // spring velocities

double gSquash = 1.0;
double gSquashVel = 0.0;
double gBob = 0.0;
double gWanderX = 0.0, gWanderVelX = 0.0;
double gWanderY = 0.0, gWanderVelY = 0.0;
double gWanderTargetX = 0.0, gWanderTargetY = 0.0;
double gMicroX = 0.0, gMicroY = 0.0;
double gSquintBlip = 0.0, gSquintBlipTarget = 0.0;
double gBrowBlip = 0.0, gBrowBlipTarget = 0.0;
double gBreathPhase = 0.0;
double gBlinkAmount = 0.0;

uint8_t gExpression = 0;
uint8_t gIntensity = 100;
Mood gMood = Mood::Idle;
uint8_t gSpeechLevel = 0;
uint32_t gSpeechUntil = 0;
double gManualGazeX = 0.0, gManualGazeY = 0.0;
uint32_t gManualGazeUntil = 0;
uint32_t gLastUpdate = 0;
bool gInitialised = false;

bool gBlinkActive = false;
uint32_t gBlinkStart = 0;
uint32_t gBlinkDuration = 220;
uint32_t gBlinkNext = 0;
bool gBlinkSecond = false;

bool gWinkLeft = false, gWinkRight = false;
uint32_t gWinkUntil = 0;
uint32_t gExpressionExpiresAt = 0;

uint32_t gNextWanderAt = 0;
uint32_t gNextMicroAt = 0;
uint32_t gNextSquintAt = 0;
uint32_t gNextBrowAt = 0;

Mouth gMouthStyle = Mouth::Neutral;
uint32_t gStyleChangedAt = 0;

// ------------------------------ helpers -----------------------------------
const char* moodExpressionName(Mood mood) {
  switch (mood) {
    case Mood::Boot:      return "curious";
    case Mood::Listening: return "listening";
    case Mood::Thinking:  return "thinking";
    case Mood::Speaking:  return "speaking";
    case Mood::Focus:     return "focused";
    case Mood::Music:     return "happy";
    case Mood::Offline:   return "concerned";
    case Mood::Error:     return "worried";
    case Mood::Idle:
    default:              return "calm";
  }
}

uint32_t blinkBaseInterval(Mood mood) {
  switch (mood) {
    case Mood::Listening: return 2900;
    case Mood::Thinking:  return 4300;
    case Mood::Speaking:  return 3200;
    case Mood::Focus:     return 5200;
    case Mood::Music:     return 3100;
    case Mood::Offline:   return 4200;
    case Mood::Error:     return 3000;
    case Mood::Boot:      return 2600;
    case Mood::Idle:
    default:              return 3500;
  }
}

void scheduleNextBlink(uint32_t now) {
  uint32_t base = blinkBaseInterval(gMood);
  const double sleepy = (gTarget.lidOpen < 0.42) ? 1.8 : 1.0;
  uint32_t interval = (uint32_t)((double)base * rndRange(0.55, 1.65) * sleepy);
  if (interval < 900u) interval = 900u;
  gBlinkNext = now + interval;
}

double blinkCurve(double p) {
  if (p < 0.36) return smooth01(p / 0.36);
  if (p < 0.56) return 1.0;
  return 1.0 - smooth01((p - 0.56) / 0.44);
}

void startBlink(uint32_t now, uint32_t duration) {
  gBlinkActive = true;
  gBlinkStart = now;
  gBlinkDuration = duration;
  gSquashVel -= 0.45;   // the tiniest head-dip on each blink
}

void applyPreset() {
  const Preset& p = kPresets[gExpression];
  const Preset& n = kPresets[0];
  const double a = clampf((double)gIntensity / 100.0, 0.0, 1.0);
  const double ai = smooth01(a);

  auto mix = [&](int pv, int nv) -> double {
    return ((double)nv + ((double)pv - (double)nv) * ai);
  };

  gBase.lidOpen    = clampf(mix(p.lidOpen, n.lidOpen) / 100.0, 0.0, 1.0);
  gBase.eyeWidth   = clampf(mix(p.eyeWidth, n.eyeWidth), 14.0, 32.0);
  gBase.gazeX      = clampf(mix(p.gazeX, n.gazeX) / 10.0, -1.0, 1.0);
  gBase.gazeY      = clampf(mix(p.gazeY, n.gazeY) / 10.0, -1.0, 1.0);
  gBase.browRaise  = clampf(mix(p.browRaise, n.browRaise) / 10.0 * 3.0, -3.6, 3.6);
  gBase.browAngle  = clampf(mix(p.browAngle, n.browAngle) / 10.0, -1.0, 1.0);
  gBase.squint     = clampf(mix(p.squint, n.squint) / 10.0, 0.0, 1.0);
  gBase.upperLid   = clampf(mix(p.upperLid, n.upperLid) / 10.0, 0.0, 1.0);
  gBase.pupil      = clampf(1.0 + mix(p.pupil, n.pupil) / 10.0 * 0.45, 0.6, 1.5);
  gBase.mouthCurve = clampf(mix(p.mouthCurve, n.mouthCurve) / 10.0, -1.0, 1.0);
  gBase.mouthOpen  = clampf(mix(p.mouthOpen, n.mouthOpen) / 10.0, 0.0, 1.0);
  gBase.mouthWidth = clampf(mix(p.mouthWidth, n.mouthWidth), 9.0, 26.0);
  gBase.asym       = clampf(mix(p.asym, n.asym) / 10.0, 0.0, 1.0);

  if (ai > 0.15) {
    if (p.flags & FlagWinkLeft) gWinkLeft = true;
    if (p.flags & FlagWinkRight) gWinkRight = true;
  }
}

inline void springTo(double& v, double& vel, double target, double stiffness, double damping, double dt) {
  const double acc = (target - v) * stiffness - vel * damping;
  vel += acc * dt;
  v += vel * dt;
}

void springParams(const Params& target, double dt, double stiffness, double damping) {
  springTo(gCur.lidOpen, gVel.lidOpen, target.lidOpen, stiffness, damping, dt);
  springTo(gCur.eyeWidth, gVel.eyeWidth, target.eyeWidth, stiffness, damping, dt);
  springTo(gCur.gazeX, gVel.gazeX, target.gazeX, stiffness * 1.35, damping * 1.15, dt);
  springTo(gCur.gazeY, gVel.gazeY, target.gazeY, stiffness * 1.35, damping * 1.15, dt);
  springTo(gCur.browRaise, gVel.browRaise, target.browRaise, stiffness, damping, dt);
  springTo(gCur.browAngle, gVel.browAngle, target.browAngle, stiffness, damping, dt);
  springTo(gCur.squint, gVel.squint, target.squint, stiffness, damping, dt);
  springTo(gCur.upperLid, gVel.upperLid, target.upperLid, stiffness, damping, dt);
  springTo(gCur.pupil, gVel.pupil, target.pupil, stiffness, damping, dt);
  springTo(gCur.mouthCurve, gVel.mouthCurve, target.mouthCurve, stiffness, damping, dt);
  springTo(gCur.mouthOpen, gVel.mouthOpen, target.mouthOpen, stiffness, damping, dt);
  springTo(gCur.mouthWidth, gVel.mouthWidth, target.mouthWidth, stiffness, damping, dt);
  springTo(gCur.asym, gVel.asym, target.asym, stiffness, damping, dt);
}

}  // namespace

namespace {
double gSquintBlipVel = 0.0;
double gBrowBlipVel = 0.0;
uint32_t gSquintBlipUntil = 0;
uint32_t gBrowBlipUntil = 0;
}  // namespace

// ------------------------------ public API --------------------------------
uint8_t expressionCount() { return kPresetCount; }

const char* expressionName(uint8_t index) {
  if (index >= kPresetCount) return "unknown";
  return kPresets[index].name;
}

const char* mouthName(Mouth mouth) {
  const uint8_t i = (uint8_t)mouth;
  if (i >= (uint8_t)Mouth::Count) return "neutral";
  return kMouthNames[i];
}

const char* moodName(Mood mood) {
  switch (mood) {
    case Mood::Boot: return "BOOT";
    case Mood::Idle: return "IDLE";
    case Mood::Listening: return "LISTENING";
    case Mood::Thinking: return "THINKING";
    case Mood::Speaking: return "SPEAKING";
    case Mood::Focus: return "FOCUS";
    case Mood::Music: return "MUSIC";
    case Mood::Offline: return "OFFLINE";
    case Mood::Error: return "ERROR";
  }
  return "IDLE";
}

int findExpression(const char* name) {
  if (!name || !*name) return -1;
  for (uint8_t i = 0; i < kPresetCount; ++i) {
    if (strcmp(name, kPresets[i].name) == 0) return (int)i;
  }
  return -1;
}

uint8_t currentExpression() { return gExpression; }
uint8_t intensity() { return gIntensity; }

void reset(uint32_t nowMs, uint32_t seed) {
  gRng = seed ? seed : 0x9E3779B9u;
  gExpression = 0;
  gIntensity = 100;
  gMood = Mood::Idle;
  gSpeechLevel = 0;
  gSpeechUntil = 0;
  gManualGazeUntil = 0;
  gManualGazeX = gManualGazeY = 0.0;
  gWinkLeft = gWinkRight = false;
  gWinkUntil = 0;
  gExpressionExpiresAt = 0;
  gBlinkActive = false;
  gBlinkAmount = 0.0;
  gBlinkSecond = false;
  gSquash = 1.0;
  gSquashVel = 0.0;
  gBob = 0.0;
  gWanderX = gWanderVelX = gWanderTargetX = 0.0;
  gWanderY = gWanderVelY = gWanderTargetY = 0.0;
  gMicroX = gMicroY = 0.0;
  gSquintBlip = gSquintBlipVel = gSquintBlipTarget = 0.0;
  gBrowBlip = gBrowBlipVel = gBrowBlipTarget = 0.0;
  gSquintBlipUntil = 0;
  gBrowBlipUntil = 0;
  gBreathPhase = 0.0;
  gStyleChangedAt = nowMs;
  gMouthStyle = Mouth::Neutral;

  applyPreset();
  gCur = gBase;
  gTarget = gBase;
  gVel = Params();
  gVel = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};

  gLastUpdate = nowMs;
  gNextWanderAt = nowMs + 900u;
  gNextMicroAt = nowMs + 500u;
  gNextSquintAt = nowMs + (uint32_t)rndRange(6000.0, 12000.0);
  gNextBrowAt = nowMs + (uint32_t)rndRange(9000.0, 18000.0);
  gBlinkNext = nowMs + (uint32_t)rndRange(700.0, 1800.0);
  gInitialised = true;
}

bool setExpression(uint8_t index) {
  if (index >= kPresetCount) return false;
  const bool changed = (index != gExpression);
  gExpression = index;
  gExpressionExpiresAt = 0;
  gWinkLeft = gWinkRight = false;
  applyPreset();

  const uint8_t flags = kPresets[index].flags;
  if (flags & FlagWinkLeft) gWinkLeft = true;
  if (flags & FlagWinkRight) gWinkRight = true;
  if (gWinkLeft || gWinkRight) {
    gWinkUntil = gLastUpdate + 900u;
    gExpressionExpiresAt = gWinkUntil;
  }
  if (changed) {
    gSquashVel -= 0.9;                       // small pop on every new expression
    gNextWanderAt = gLastUpdate + (uint32_t)rndRange(900.0, 2200.0);
  }
  return true;
}

bool setExpressionByName(const char* name) {
  const int index = findExpression(name);
  if (index < 0) return false;
  return setExpression((uint8_t)index);
}

void setIntensity(uint8_t value) {
  gIntensity = (uint8_t)clampf((double)value, 0.0, 100.0);
  applyPreset();
}

void setMood(Mood mood) {
  gMood = mood;
  scheduleNextBlink(gLastUpdate);
}

void setSpeechLevel(uint8_t level) {
  gSpeechLevel = (uint8_t)clampf((double)level, 0.0, 100.0);
  gSpeechUntil = gLastUpdate + 150u;
}

void setGaze(int8_t x, int8_t y) {
  gManualGazeX = clampf((double)x / 8.0, -1.0, 1.0);
  gManualGazeY = clampf((double)y / 6.0, -1.0, 1.0);
  gManualGazeUntil = gLastUpdate + 2400u;
}

void blinkNow(bool doubleBlink) {
  startBlink(gLastUpdate, 200);
  gBlinkSecond = doubleBlink;
  gBlinkNext = gLastUpdate + 4000u;
}

void wink(bool leftSide) {
  if (leftSide) gWinkLeft = true; else gWinkRight = true;
  gWinkUntil = gLastUpdate + 900u;
}

// ------------------------------- update -----------------------------------
// Defined with the manual-override layer further down.
void applyOverrides(Params& t, uint32_t nowMs);

void update(uint32_t nowMs) {
  if (!gInitialised) reset(nowMs, 0x9E3779B9u);

  double dt = (double)(nowMs - gLastUpdate) * 0.001;
  if (dt > 0.09) dt = 0.09;
  if (dt < 0.001) dt = 0.001;
  gLastUpdate = nowMs;

  if (gSpeechLevel != 0 && (int32_t)(nowMs - gSpeechUntil) >= 0) gSpeechLevel = 0;

  if (gExpressionExpiresAt != 0 && (int32_t)(nowMs - gExpressionExpiresAt) >= 0) {
    gExpressionExpiresAt = 0;
    gWinkLeft = gWinkRight = false;
    setExpressionByName(moodExpressionName(gMood));
  }
  if ((gWinkLeft || gWinkRight) && (int32_t)(nowMs - gWinkUntil) >= 0) {
    gWinkLeft = gWinkRight = false;
  }

  // ---- blink scheduler: irregular by design, never a metronome ------------
  if (!gBlinkActive && (int32_t)(nowMs - gBlinkNext) >= 0) {
    uint32_t duration = 220u;
    if (gTarget.lidOpen < 0.42 && rndChance(0.35)) duration = 420u;   // sleepy slow blink
    else if (rndChance(0.06)) duration = 360u;
    startBlink(nowMs, duration);
    gBlinkSecond = rndChance(0.08);
  }
  if (gBlinkActive) {
    const uint32_t elapsed = nowMs - gBlinkStart;
    if (elapsed >= gBlinkDuration) {
      gBlinkActive = false;
      gBlinkAmount = 0.0;
      if (gBlinkSecond) {
        gBlinkSecond = false;
        gBlinkNext = nowMs + (uint32_t)rndRange(130.0, 240.0);
      } else {
        scheduleNextBlink(nowMs);
      }
    } else {
      gBlinkAmount = blinkCurve((double)elapsed / (double)gBlinkDuration);
    }
  }

  // ---- gaze: idle wander plus micro-saccades ------------------------------
  if ((int32_t)(nowMs - gNextWanderAt) >= 0) {
    const bool lively = (gMood == Mood::Idle || gMood == Mood::Music || gMood == Mood::Listening);
    if (lively) {
      if (rndChance(0.16)) {
        gWanderTargetX = rndRange(-0.62, 0.62);
        gWanderTargetY = rndRange(-0.32, 0.36);
      } else {
        gWanderTargetX = rndRange(-0.26, 0.26);
        gWanderTargetY = rndRange(-0.18, 0.20);
      }
    } else {
      gWanderTargetX = 0.0;
      gWanderTargetY = 0.0;
    }
    gNextWanderAt = nowMs + (uint32_t)rndRange(1600.0, 3900.0);
  }
  if ((int32_t)(nowMs - gNextMicroAt) >= 0) {
    gMicroX = rndRange(-0.045, 0.045);
    gMicroY = rndRange(-0.03, 0.03);
    gNextMicroAt = nowMs + (uint32_t)rndRange(650.0, 1750.0);
  }

  // ---- idle micro-expressions --------------------------------------------
  if ((int32_t)(nowMs - gNextSquintAt) >= 0) {
    gSquintBlipTarget = rndRange(0.12, 0.3);
    gSquintBlipUntil = nowMs + 240u;
    gNextSquintAt = nowMs + (uint32_t)rndRange(7000.0, 16000.0);
  }
  if (gSquintBlipUntil != 0 && (int32_t)(nowMs - gSquintBlipUntil) >= 0) {
    gSquintBlipTarget = 0.0;
    gSquintBlipUntil = 0;
  }
  if ((int32_t)(nowMs - gNextBrowAt) >= 0) {
    gBrowBlipTarget = rndRange(0.5, 1.6);
    gBrowBlipUntil = nowMs + 300u;
    gNextBrowAt = nowMs + (uint32_t)rndRange(9000.0, 20000.0);
  }
  if (gBrowBlipUntil != 0 && (int32_t)(nowMs - gBrowBlipUntil) >= 0) {
    gBrowBlipTarget = 0.0;
    gBrowBlipUntil = 0;
  }

  gBreathPhase += dt;
  const double breath = sin(gBreathPhase * 6.28318530718 / 4.6);
  gBob = 0.55 * breath;

  // ---- assemble this frame's target --------------------------------------
  Params t = gBase;
  const bool manual = (gManualGazeUntil != 0) && ((int32_t)(gManualGazeUntil - nowMs) > 0);
  if (manual) {
    t.gazeX = gManualGazeX;
    t.gazeY = gManualGazeY;
    gWanderTargetX = 0.0;
    gWanderTargetY = 0.0;
  } else {
    t.gazeX = clampf(gBase.gazeX + gWanderX + gMicroX, -1.0, 1.0);
    t.gazeY = clampf(gBase.gazeY + gWanderY + gMicroY, -1.0, 1.0);
  }
  t.squint = clampf(gBase.squint + gSquintBlip, 0.0, 1.0);
  t.browRaise = clampf(gBase.browRaise + gBrowBlip, -4.5, 4.5);
  if (gMood == Mood::Speaking && gSpeechLevel > 0) {
    const double s = (double)gSpeechLevel / 100.0;
    t.mouthOpen = clampf(gBase.mouthOpen + s * 0.95, 0.0, 1.0);
    t.mouthCurve = clampf(gBase.mouthCurve + s * 0.15, -1.0, 1.0);
    t.eyeWidth = clampf(gBase.eyeWidth + s * 1.5, 14.0, 32.0);
  }
  applyOverrides(t, nowMs);
  gTarget = t;

  // ---- integrate ----------------------------------------------------------
  int steps = (int)ceil(dt / 0.016);
  if (steps < 1) steps = 1;
  if (steps > 6) steps = 6;
  const double h = dt / (double)steps;
  for (int i = 0; i < steps; ++i) {
    springParams(t, h, 330.0, 34.0);
    springTo(gWanderX, gWanderVelX, gWanderTargetX, 900.0, 52.0, h);
    springTo(gWanderY, gWanderVelY, gWanderTargetY, 900.0, 52.0, h);
    springTo(gSquintBlip, gSquintBlipVel, gSquintBlipTarget, 300.0, 32.0, h);
    springTo(gBrowBlip, gBrowBlipVel, gBrowBlipTarget, 260.0, 30.0, h);
    springTo(gSquash, gSquashVel, 1.0, 250.0, 24.0, h);
  }

  gCur.lidOpen    = clampf(gCur.lidOpen, 0.0, 1.0);
  gCur.gazeX      = clampf(gCur.gazeX, -1.05, 1.05);
  gCur.gazeY      = clampf(gCur.gazeY, -1.05, 1.05);
  gCur.squint     = clampf(gCur.squint, 0.0, 1.0);
  gCur.upperLid   = clampf(gCur.upperLid, 0.0, 1.0);
  gCur.browAngle  = clampf(gCur.browAngle, -1.1, 1.1);
  gCur.pupil      = clampf(gCur.pupil, 0.55, 1.55);
  gCur.mouthCurve = clampf(gCur.mouthCurve, -1.0, 1.0);
  gCur.mouthOpen  = clampf(gCur.mouthOpen, 0.0, 1.0);
  gCur.mouthWidth = clampf(gCur.mouthWidth, 8.0, 27.0);
  gCur.eyeWidth   = clampf(gCur.eyeWidth, 13.0, 33.0);
  gCur.asym       = clampf(gCur.asym, 0.0, 1.0);
  gCur.lidOpen    = clampf(gCur.lidOpen * (1.0 - gBlinkAmount), 0.0, 1.0);

  // ---- snap the state both engines will draw from -------------------------
  gCur.lidOpen = qstate(gCur.lidOpen);
  gCur.eyeWidth = qstate(gCur.eyeWidth);
  gCur.gazeX = qstate(gCur.gazeX);
  gCur.gazeY = qstate(gCur.gazeY);
  gCur.browRaise = qstate(gCur.browRaise);
  gCur.browAngle = qstate(gCur.browAngle);
  gCur.squint = qstate(gCur.squint);
  gCur.upperLid = qstate(gCur.upperLid);
  gCur.pupil = qstate(gCur.pupil);
  gCur.mouthCurve = qstate(gCur.mouthCurve);
  gCur.mouthOpen = qstate(gCur.mouthOpen);
  gCur.mouthWidth = qstate(gCur.mouthWidth);
  gCur.asym = qstate(gCur.asym);
  gSquash = qstate(gSquash);
  gBob = qstate(gBob);
  gWanderX = qstate(gWanderX);
  gWanderY = qstate(gWanderY);
  gMicroX = qstate(gMicroX);
  gMicroY = qstate(gMicroY);
  gSquintBlip = qstate(gSquintBlip);
  gBrowBlip = qstate(gBrowBlip);
  gBlinkAmount = qstate(gBlinkAmount);

  // ---- mouth style --------------------------------------------------------
  Mouth style = kPresets[gExpression].mouth;
  if (gMood == Mood::Speaking && gSpeechLevel > 55) style = Mouth::Open;
  if (style != gMouthStyle && (uint32_t)(nowMs - gStyleChangedAt) >= 110u) {
    gMouthStyle = style;
    gStyleChangedAt = nowMs;
  }
}

// ------------------------------- rendering --------------------------------
namespace {

constexpr double kPivotX = 64.0;
constexpr double kPivotY = 34.0;
constexpr double kEyeCy = 26.0;
constexpr double kEyeDx = 21.0;
constexpr double kMouthCy = 52.0;
constexpr double kEyeFullH = 26.0;      // half height is 13 px at lidOpen = 1

// 8x8 Bayer matrix, 64 steps. With 6x6 supersampling and the soft pass there
// are enough distinct coverage values for four or five visible greys on the
// ramp; a 4x4 matrix only had room for two.
const uint8_t kBayer8[64] = {0,  32, 8,  40, 2,  34, 10, 42,
                             48, 16, 56, 24, 50, 18, 58, 26,
                             12, 44, 4,  36, 14, 46, 6,  38,
                             60, 28, 52, 20, 62, 30, 54, 22,
                             3,  35, 11, 43, 1,  33, 9,  41,
                             51, 19, 59, 27, 49, 17, 57, 25,
                             15, 47, 7,  39, 13, 45, 5,  37,
                             63, 31, 55, 23, 61, 29, 53, 21};

// Squash/stretch + breathing applied about the face pivot.
struct Xf {
  double sx;
  double sy;
  double bob;
  double x(double v) const { return kPivotX + (v - kPivotX) * sx; }
  double y(double v) const { return kPivotY + (v - kPivotY) * sy + bob; }
  double w(double v) const { return v * sx; }
  double h(double v) const { return v * sy; }
};

void drawOneEye(const Xf& xf, bool leftSide, double openness, double halfW, double pupilScale,
                double gx, double gy, double squint, double upperLid, double lidSlant,
                bool closedHappy, bool heart) {
  const double cxw = kPivotX + (leftSide ? -kEyeDx : kEyeDx);
  const double cx = xf.x(cxw);
  const double cy = xf.y(kEyeCy);
  const double rx = xf.w(halfW);
  const double full = xf.h(kEyeFullH * 0.5);
  const double upper = full * openness * (1.0 - 0.55 * upperLid);
  const double lower = full * openness * (1.0 - 0.55 * squint);

  if (closedHappy) {
    // ^ ^ : the laughing / delighted eye. Drawn above the eye centre.
    // A chevron reads as a happy ^ far better than a shallow arc at 128x64.
    strokeCapsule(cx - rx * 0.95, cy + xf.h(2.6), cx, cy - xf.h(3.4), 1.8, false);
    strokeCapsule(cx, cy - xf.h(3.4), cx + rx * 0.95, cy + xf.h(2.6), 1.8, false);
    return;
  }
  if (openness <= 0.09) {
    // Relaxed closed lid: a soft downward arc, not a straight line.
    strokeArcSoft(cx, cy - xf.h(1.0), rx * 0.92, xf.h(2.6), 0.30, 2.84, 1.85);
    return;
  }
  if (heart) {
    fillHeart(cx, cy, rx * 0.80, false);
    return;
  }

  fillLens(cx, cy, rx, upper, lower, false);

  // Slanted upper lid: the corner closer to the nose drops for angry /
  // determined looks and rises for sad ones. This is what turns the same
  // oval into a glare instead of a stare.
  if (fabs(lidSlant) > 1.3 && upper > xf.h(3.2)) {
    const double innerX = cx + (leftSide ? rx : -rx);
    const double outerX = cx + (leftSide ? -rx : rx);
    const double baseY = cy - upper * 0.58;
    const double limit = upper * 0.55;
    const double slant = clampf(lidSlant, -limit, limit);
    const double innerY = baseY + slant;
    const double outerY = baseY - slant * 0.35;
    // Erase everything above a gently bowed line: a real lid edge, not a
    // straight cut. Seven points: five along the lid, two closing above.
    double pts[14];
    for (int i = 0; i < 5; ++i) {
      const double t = (double)i / 4.0;
      pts[2 * i] = lerpf(outerX - 2.0, innerX + 2.0, t);
      pts[2 * i + 1] = lerpf(outerY, innerY, t) - sin(t * 3.141592653589793) * upper * 0.16;
    }
    pts[10] = innerX + 2.0; pts[11] = innerY - 26.0;
    pts[12] = outerX - 2.0; pts[13] = outerY - 26.0;
    fillPolygon(pts, 7, true);
  }

  // Pupil, clamped inside the visible opening so it never touches the lid.
  const double maxPupil = (upper < lower ? upper : lower);
  double pr = xf.h(4.0) * pupilScale;
  if (pr > maxPupil * 0.80) pr = maxPupil * 0.80;
  if (pr > 1.15) {
    const double roomX = rx - pr - xf.w(1.6);
    const double roomY = maxPupil - pr - xf.h(1.0);
    const double px = cx + clampf(gx, -1.0, 1.0) * (roomX > 0.0 ? roomX : 0.0);
    const double py = cy + clampf(gy, -1.0, 1.0) * (roomY > 0.0 ? roomY : 0.0);
    fillCircle(px, py, pr, true);
    fillCircle(px - pr * 0.30, py - pr * 0.34, (pr * 0.26 > 0.62 ? pr * 0.26 : 0.62), false);
  }
}

void drawBrow(const Xf& xf, bool leftSide, double halfW, double eyeUpper, double browRaise,
              double browAngle) {
  const double cxw = kPivotX + (leftSide ? -kEyeDx : kEyeDx);
  const double cx = xf.x(cxw);
  const double eyeTop = xf.y(kEyeCy) - eyeUpper;
  double baseY = eyeTop - xf.h(5.2) - xf.h(browRaise);
  const double minY = eyeTop - xf.h(2.6);
  const double maxLift = eyeTop - xf.h(11.0);
  if (baseY > minY) baseY = minY;
  if (baseY < maxLift) baseY = maxLift;
  const double halfBrow = xf.w(halfW * 0.64);
  const double tilt = clampf(browAngle * xf.h(5.0), -xf.h(6.0), xf.h(6.0));
  const double innerX = cx + (leftSide ? halfBrow : -halfBrow);
  const double outerX = cx + (leftSide ? -halfBrow : halfBrow);
  const double innerY0 = baseY - tilt;
  const double outerY0 = baseY + tilt * 0.42;
  // Neither end may drop into the eye: a tilted brow that crosses the lid reads
  // as a scratch on the panel, not as a brow.
  const double browFloor = eyeTop - xf.h(2.6);
  const double innerY = innerY0 > browFloor ? browFloor : innerY0;
  const double outerY = outerY0 > browFloor ? browFloor : outerY0;
  // A brow is a curve, not a bar: it bows upward over the eye and thins to a
  // point at both ends, so the silhouette is soft instead of a straight cut.
  const double snap = (floor(outerY) + 0.5) - outerY;
  const double bow = xf.h(1.15);
  const int N = 8;
  double px = outerX;
  double py = outerY + snap;
  double pr = xf.h(0.75);
  for (int i = 1; i <= N; ++i) {
    const double t = (double)i / (double)N;
    const double x = lerpf(outerX, innerX, t);
    // A parabola, not a sine: with t = i/8 every term is exact in binary, so
    // the host build and the JavaScript port agree to the last bit.
    const double arc = 4.0 * t * (1.0 - t);
    const double y = lerpf(outerY, innerY, t) - arc * bow + snap;
    const double r = xf.h(0.75 + 0.55 * arc);
    strokeTapered(px, py, pr, x, y, r);
    px = x; py = y; pr = r;
  }
}

void drawMouth(const Xf& xf, Mouth style, double curve, double open, double widthPx) {
  const double cx = xf.x(kPivotX);
  const double cy = xf.y(kMouthCy);
  const double halfW = xf.w(widthPx * 0.60);   // 1.20x the preset number
  const double c = fabs(curve);
  switch (style) {
    case Mouth::Neutral:
      strokeTapered(cx - halfW * 0.60, cy, xf.h(0.55), cx + halfW * 0.60, cy, xf.h(0.55));
      break;
    case Mouth::Flat:
      strokeTapered(cx - halfW * 0.80, cy, xf.h(0.50), cx + halfW * 0.80, cy, xf.h(0.50));
      break;
    case Mouth::Smile: {
      const double ry = xf.h(1.6 + 4.6 * c);
      strokeArcSoft(cx, cy - xf.h(1.0), halfW, ry, 0.30, 2.84, xf.h(1.90));
      break;
    }
    case Mouth::SmallSmile: {
      const double ry = xf.h(1.0 + 2.2 * c);
      strokeArcSoft(cx, cy - xf.h(0.4), halfW * 0.70, ry, 0.45, 2.69, xf.h(1.75));
      break;
    }
    case Mouth::Frown: {
      const double ry = xf.h(1.4 + 3.8 * c);
      strokeArcSoft(cx, cy + ry, halfW * 0.86, ry, 3.50, 5.93, xf.h(1.85));
      break;
    }
    case Mouth::Open: {
      const double ry = xf.h(1.7 + 5.0 * open);
      fillEllipse(cx, cy, halfW * 0.60, ry, false);
      break;
    }
    case Mouth::Grin: {
      const double h = xf.h(3.0 + 3.2 * open);
      fillRoundRect(cx - halfW, cy - h * 0.5, halfW * 2.0, h, xf.h(2.2), false);
      strokeCapsule(cx - halfW * 0.66, cy - h * 0.16, cx + halfW * 0.66, cy - h * 0.16,
                    xf.h(0.85), true);
      break;
    }
    case Mouth::OShape: {
      const double ry = xf.h(2.3 + 2.8 * open);
      const double rx = halfW * 0.30;
      fillEllipse(cx, cy, rx, ry, false);
      fillEllipse(cx, cy, rx - xf.w(1.5), ry - xf.h(1.5), true);
      break;
    }
    case Mouth::Wave: {
      const double rx = halfW * 0.46;
      strokeArcSoft(cx - rx * 0.95, cy + xf.h(1.3), rx, xf.h(1.7), 3.45, 5.98, xf.h(1.75));
      strokeArcSoft(cx + rx * 0.95, cy - xf.h(1.3), rx, xf.h(1.7), 0.35, 2.79, xf.h(1.75));
      break;
    }
    case Mouth::Smirk: {
      strokeArcSoft(cx + halfW * 0.12, cy - xf.h(1.0), halfW * 0.78,
                    xf.h(1.4 + 3.4 * c), 0.22, 2.05, xf.h(1.85));
      break;
    }
    case Mouth::Count:
    default:
      break;
  }
}

void composeFrame(uint8_t* out) {
  memset(out, 0, kFrameBytes);
  for (int y = 0; y < H; ++y) {
    const int page = (y >> 3) * W;
    const uint8_t bit = (uint8_t)(1u << (y & 7));
    const int row = y * W;
    const uint8_t* bayer = kBayer8 + (y & 7) * 8;
    for (int x = 0; x < W; ++x) {
      const int tone = ((int)gCov[row + x] * 64) / SSN;   // 0..64
      bool on;
      if (tone >= 56) on = true;          // solid interior
      else if (tone <= 6) on = false;     // no stray dots in the empty field
      else on = tone > (int)bayer[x & 7];
      if (on) out[page + x] |= bit;
    }
  }
}

}  // namespace

void render(uint32_t nowMs, uint8_t* out) {
  if (!out) return;
  if (!gInitialised) update(nowMs);
  canvasClear();

  const double breath = gBob / 0.55;
  const double squash = clampf(gSquash, 0.86, 1.14) * (1.0 + 0.010 * breath);
  Xf xf;
  xf.sy = squash;
  xf.sx = 1.0 / sqrt(squash);
  xf.bob = gBob;

  const Preset& p = kPresets[gExpression];
  const bool strong = (gIntensity > 15);
  const bool heart = strong && (p.flags & FlagHeartEyes);
  const bool closedHappy = strong && (p.flags & FlagClosedHappy);

  double openL = gCur.lidOpen;
  double openR = gCur.lidOpen;
  if (gCur.asym > 0.01) {
    openL *= (1.0 - 0.22 * gCur.asym);
    openR *= (1.0 + 0.10 * gCur.asym);
  }
  if (gWinkLeft) openL = 0.0;
  if (gWinkRight) openR = 0.0;

  const double halfW = gCur.eyeWidth * 0.5;
  const double fullHalf = kEyeFullH * 0.5;
  const double upperL = fullHalf * openL * (1.0 - 0.55 * gCur.upperLid);
  const double upperR = fullHalf * openR * (1.0 - 0.55 * gCur.upperLid);

  const double slant = -gCur.browAngle * xf.h(3.2);
  drawOneEye(xf, true, openL, halfW, gCur.pupil, gCur.gazeX, gCur.gazeY, gCur.squint,
             gCur.upperLid, slant, closedHappy, heart);
  drawOneEye(xf, false, openR, halfW, gCur.pupil, gCur.gazeX, gCur.gazeY, gCur.squint,
             gCur.upperLid, slant, closedHappy, heart);
  // Asymmetry is not only an eye thing: on a face that is meant to look unsure
  // one brow rises and the other tilts, which is what reads as "does not
  // understand" from across a room.
  const double browAsym = clampf(gCur.asym * 1.0, 0.0, 1.0);
  drawBrow(xf, true, halfW, xf.h(upperL), gCur.browRaise + browAsym * 1.2,
           clampf(gCur.browAngle, -0.9, 0.9));
  drawBrow(xf, false, halfW, xf.h(upperR), gCur.browRaise + browAsym * 1.2,
           clampf(gCur.browAngle + browAsym * 0.35, -0.9, 0.9));
  drawMouth(xf, gMouthStyle, gCur.mouthCurve, gCur.mouthOpen, gCur.mouthWidth);

  softPass();
  composeFrame(out);
}

Snapshot snapshot() {
  Snapshot s;
  s.name = expressionName(gExpression);
  s.lidOpen = gCur.lidOpen;
  // What the two eyes are actually drawn with: the asymmetric preset factor and
  // the wink override live in render(), and a snapshot that ignored them said
  // both eyes were open while one of them was shut.
  double left = gCur.lidOpen;
  double right = gCur.lidOpen;
  if (gCur.asym > 0.01) {
    left *= (1.0 - 0.22 * gCur.asym);
    right *= (1.0 + 0.10 * gCur.asym);
  }
  if (gWinkLeft) left = 0.0;
  if (gWinkRight) right = 0.0;
  s.lidLeft = clampf(left, 0.0, 1.0);
  s.lidRight = clampf(right, 0.0, 1.0);
  s.gazeX = gCur.gazeX;
  s.gazeY = gCur.gazeY;
  s.browRaise = gCur.browRaise;
  s.browAngle = gCur.browAngle;
  s.squint = gCur.squint;
  s.upperLid = gCur.upperLid;
  s.mouthCurve = gCur.mouthCurve;
  s.mouthOpen = gCur.mouthOpen;
  s.mouthWidth = gCur.mouthWidth;
  s.squash = gSquash;
  s.blinkAmount = gBlinkAmount;
  s.mouthStyle = (uint8_t)gMouthStyle;
  s.blinking = gBlinkActive;
  s.winkingLeft = gWinkLeft;
  s.winkingRight = gWinkRight;
  return s;
}

// --------------------------- manual overrides -----------------------------
// Serial commands can drive one or two parameters directly for a few
// seconds (tuning on the bench, screenshots, host-side calibration).
namespace {
enum OverrideBits : uint8_t {
  OvLid = 0x01,
  OvEyeWidth = 0x02,
  OvSquint = 0x04,
  OvMouth = 0x08
};
uint8_t gOvFlags = 0;
uint32_t gOvUntil = 0;
double gOvLid = 1.0;
double gOvEyeW = 26.0;
double gOvSquint = 0.0;
double gOvMouthOpen = 0.0;
Mouth gOvMouthStyle = Mouth::Neutral;
}  // namespace

void applyOverrides(Params& t, uint32_t nowMs) {
  if (gOvFlags == 0) return;
  if ((int32_t)(nowMs - gOvUntil) >= 0) {
    gOvFlags = 0;
    return;
  }
  if (gOvFlags & OvLid) t.lidOpen = gOvLid;
  if (gOvFlags & OvEyeWidth) t.eyeWidth = gOvEyeW;
  if (gOvFlags & OvSquint) t.squint = gOvSquint;
  if (gOvFlags & OvMouth) t.mouthOpen = gOvMouthOpen;
}

int mouthIndexFromName(const char* name) {
  if (!name) return -1;
  for (uint8_t i = 0; i < (uint8_t)Mouth::Count; ++i) {
    if (strcmp(name, kMouthNames[i]) == 0) return (int)i;
  }
  return -1;
}

bool handleCommand(const char* command) {
  if (!command || !*command) return false;

  if (strncmp(command, "EYES ", 5) == 0) {
    int open = -1, width = -1;
    const int fields = sscanf(command + 5, "%d %d", &open, &width);
    if (fields < 1) return false;
    gOvFlags |= OvLid;
    gOvLid = clampf((double)open / 100.0, 0.0, 1.0);
    if (fields >= 2 && width > 0) {
      gOvFlags |= OvEyeWidth;
      gOvEyeW = clampf((double)width, 14.0, 32.0);
    }
    gOvUntil = gLastUpdate + 2600u;
    return true;
  }
  if (strncmp(command, "SQUINT ", 7) == 0) {
    const int value = atoi(command + 7);
    gOvFlags |= OvSquint;
    gOvSquint = clampf((double)value / 100.0, 0.0, 1.0);
    gOvUntil = gLastUpdate + 2600u;
    return true;
  }
  if (strncmp(command, "MOUTH ", 6) == 0) {
    char name[24] = {0};
    int open = -1;
    const int fields = sscanf(command + 6, "%23s %d", name, &open);
    const int idx = (fields >= 1) ? mouthIndexFromName(name) : -1;
    if (idx < 0) return false;
    gOvFlags |= OvMouth;
    gOvMouthStyle = (Mouth)idx;
    gOvMouthOpen = (fields >= 2) ? clampf((double)open / 100.0, 0.0, 1.0) : 0.0;
    gMouthStyle = (Mouth)idx;
    gOvUntil = gLastUpdate + 2600u;
    return true;
  }
  if (strcmp(command, "BLINK") == 0) {
    blinkNow(false);
    return true;
  }
  if (strcmp(command, "BLINK2") == 0) {
    blinkNow(true);
    return true;
  }
  if (strncmp(command, "WINK ", 5) == 0) {
    const char side = command[5];
    if (side == 'L' || side == 'l') { wink(true); return true; }
    if (side == 'R' || side == 'r') { wink(false); return true; }
    return false;
  }
  return false;
}

}  // namespace faces
}  // namespace ego
