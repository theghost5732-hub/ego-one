/* EGO One face renderer: a port of the firmware's own engine.
 *
 * Source of truth: firmware/EGO_One_Alpha_v0_9_0/src/ego_faces.cpp (engine v1.0.0).
 * The port keeps the same pipeline:
 *   4x4 supersampled coverage buffer -> ordered 4x4 Bayer dither -> 1-bit XBM,
 *   springs on every facial parameter, and the same life layer (irregular blinks,
 *   saccades, idle wander, squint/brow blips, breathing, squash and stretch).
 *
 * Presets, geometry, physics constants and the Bayer matrix are NOT written here:
 * they come from web/gen/firmware.js, generated from the C++ by
 * dashboard/tools/gen_firmware.py. `dashboard/tests/face_parity.mjs` renders the
 * same frames through this port and through the compiled C++ and compares them
 * byte for byte, so a drifting port fails the test instead of lying on screen.
 */
(function (global) {
  'use strict';

  var FW = global.EGO_FW;
  if (!FW) throw new Error('firmware.js must be loaded before face.js');

  var W = FW.display.width;
  var H = FW.display.height;
  var G = FW.geometry;
  var PH = FW.physics;

  // Mouth enum, in the order of ego_faces.h.
  var M = { NEUTRAL: 0, FLAT: 1, SMILE: 2, SMALL_SMILE: 3, FROWN: 4, OPEN: 5, GRIN: 6, O_SHAPE: 7, WAVE: 8, SMIRK: 9 };
  var FLAG = { HEART: 1, CLOSED_HAPPY: 2, WINK_LEFT: 4, WINK_RIGHT: 8 };
  var MOODS = ['Boot', 'Idle', 'Listening', 'Thinking', 'Speaking', 'Focus', 'Music', 'Offline', 'Error'];

  // ---------------------------------------------------------------- helpers
  function clampf(v, lo, hi) { return v < lo ? lo : (v > hi ? hi : v); }
  function lerpf(a, b, t) { return a + (b - a) * t; }
  // Same 1/4096 state grid as the firmware, same rounding: round half away
  // from zero. Both sides draw from identical numbers after one frame.
  var STATE_GRID = 4096;
  function qstate(v) {
    var x = v * STATE_GRID;
    return (x >= 0 ? Math.floor(x + 0.5) : Math.ceil(x - 0.5)) / STATE_GRID;
  }
  function smooth01(t) {
    t = clampf(t, 0, 1);
    return t * t * (3 - 2 * t);
  }

  // ---------------------------------------------------- supersampled canvas
  var cov = new Uint16Array(W * H);
  var SSN = (G.ss || 4) * (G.ss || 4);
  var SS = G.ss || 4;

  // Fixed point, 1/64 px, exactly like the firmware: integer inside tests in
  // both implementations, and every product stays under 2^53 so these doubles
  // are exact integers. Rounding is half-to-even, which is what lrintf does.
  var FX = 64;
  function fxi(v) {
    var x = v * FX;
    var f = Math.floor(x), d = x - f;
    if (d > 0.5) return f + 1;
    if (d < 0.5) return f;
    return (f % 2 === 0) ? f : f + 1;
  }
  function fxSample(cell, sub) { return cell * FX + ((2 * sub + 1) * FX) / (2 * SS); }
  var SS_OFF = [];
  for (var si = 0; si < SS; ++si) SS_OFF.push((si + 0.5) / SS);

  function canvasClear() { cov.fill(0); }

  var soft = new Uint16Array(W * H);
  function softPass() {
    for (var y = 0; y < H; ++y) {
      var row = y * W;
      var prev = cov[row];
      for (var x = 0; x < W; ++x) {
        var cur = cov[row + x];
        var next = cov[row + (x + 1 < W ? x + 1 : x)];
        soft[row + x] = (prev + 6 * cur + next + 4) >> 3;
        prev = cur;
      }
    }
    for (var x2 = 0; x2 < W; ++x2) {
      var prev2 = soft[x2];
      for (var y2 = 0; y2 < H; ++y2) {
        var cur2 = soft[y2 * W + x2];
        var next2 = soft[(y2 + 1 < H ? y2 + 1 : y2) * W + x2];
        cov[y2 * W + x2] = (prev2 + 6 * cur2 + next2 + 4) >> 3;
        prev2 = cur2;
      }
    }
  }
  function coverAdd(x, y, n) {
    if (n <= 0) return;
    var i = y * W + x, v = cov[i] + n;
    cov[i] = v > SSN ? SSN : v;
  }
  function coverSub(x, y, n) {
    if (n <= 0) return;
    var i = y * W + x, v = cov[i] - n;
    cov[i] = v < 0 ? 0 : v;
  }

  function rasterBounds(x0, y0, x1, y1, erase, inside) {
    var ix0 = Math.floor(x0), iy0 = Math.floor(y0);
    var ix1 = Math.ceil(x1), iy1 = Math.ceil(y1);
    if (ix0 < 0) ix0 = 0;
    if (iy0 < 0) iy0 = 0;
    if (ix1 > W - 1) ix1 = W - 1;
    if (iy1 > H - 1) iy1 = H - 1;
    for (var y = iy0; y <= iy1; ++y) {
      for (var x = ix0; x <= ix1; ++x) {
        var hits = 0;
        for (var sy = 0; sy < SS; ++sy) {
          var py = fxSample(y, sy);
          for (var sx = 0; sx < SS; ++sx) {
            if (inside(fxSample(x, sx), py)) ++hits;
          }
        }
        if (erase) coverSub(x, y, hits); else coverAdd(x, y, hits);
      }
    }
  }

  // ------------------------------------------------------------- primitives
  function fillEllipse(cx, cy, rx, ry, erase) {
    
    if (rx <= 0 || ry <= 0) return;
    var cxq = fxi(cx), cyq = fxi(cy);
    var rxq = fxi(rx), ryq = fxi(ry);
    if (rxq <= 0 || ryq <= 0) return;
    var rx2 = rxq * rxq, ry2 = ryq * ryq, lim = rx2 * ry2;
    rasterBounds((cxq - rxq) / FX, (cyq - ryq) / FX, (cxq + rxq) / FX, (cyq + ryq) / FX,
      erase, function (px, py) {
      var dx = px - cxq, dy = py - cyq;
      return dx * dx * ry2 + dy * dy * rx2 <= lim;
    });
  }

  function fillLens(cx, cy, rx, upperR, lowerR, erase) {
    
    if (rx <= 0) return;
    var top = upperR > 0.01 ? upperR : 0.01;
    var bot = lowerR > 0.01 ? lowerR : 0.01;
    var cxq = fxi(cx), cyq = fxi(cy);
    var rxq = fxi(rx), topq = fxi(top), botq = fxi(bot);
    if (rxq <= 0 || topq <= 0 || botq <= 0) return;
    var rx2 = rxq * rxq;
    rasterBounds((cxq - rxq) / FX, (cyq - topq) / FX, (cxq + rxq) / FX, (cyq + botq) / FX,
      erase, function (px, py) {
      var dx = px - cxq, dy = py - cyq;
      var ry = dy < 0 ? topq : botq;
      return dx * dx * ry * ry + dy * dy * rx2 <= rx2 * ry * ry;
    });
  }

  function fillCircle(cx, cy, r, erase) { fillEllipse(cx, cy, r, r, erase); }

  function fillRoundRect(x, y, w, h, r, erase) {
    
    if (w <= 0 || h <= 0) return;
    var rr = clampf(r, 0, 0.5 * (w < h ? w : h));
    var xq = fxi(x), yq = fxi(y), wq = fxi(w), hq = fxi(h), rrq = fxi(rr);
    var cx0 = xq + rrq, cx1 = xq + wq - rrq;
    var cy0 = yq + rrq, cy1 = yq + hq - rrq;
    var rr2 = rrq * rrq;
    rasterBounds(xq / FX, yq / FX, (xq + wq) / FX, (yq + hq) / FX, erase, function (px, py) {
      if (px < xq || px > xq + wq || py < yq || py > yq + hq) return false;
      var qx = px < cx0 ? (cx0 - px) : (px > cx1 ? (px - cx1) : 0);
      var qy = py < cy0 ? (cy0 - py) : (py > cy1 ? (py - cy1) : 0);
      return qx * qx + qy * qy <= rr2;
    });
  }

  function fillPolygon(pts, count, erase) {
    if (count < 3 || count > 16) return;
    var minX = pts[0], maxX = pts[0], minY = pts[1], maxY = pts[1];
    for (var i = 1; i < count; ++i) {
      var px = pts[2 * i], py = pts[2 * i + 1];
      if (px < minX) minX = px;
      if (px > maxX) maxX = px;
      if (py < minY) minY = py;
      if (py > maxY) maxY = py;
    }
    var xs = [], ys = [];
    for (var k = 0; k < count; ++k) { xs.push(fxi(pts[2 * k])); ys.push(fxi(pts[2 * k + 1])); }
    rasterBounds(minX, minY, maxX, maxY, erase, function (qx, qy) {
      var inside = false;
      for (var a = 0, b = count - 1; a < count; b = a++) {
        var xi = xs[a], yi = ys[a], xj = xs[b], yj = ys[b];
        if ((yi > qy) !== (yj > qy)) {
          var lhs = (qx - xi) * (yj - yi);
          var rhs = (qy - yi) * (xj - xi);
          if (yj > yi ? lhs < rhs : lhs > rhs) inside = !inside;
        }
      }
      return inside;
    });
  }

  function strokeCapsule(x0, y0, x1, y1, r, erase) {
    
    if (r <= 0) return;
    var x0q = fxi(x0), y0q = fxi(y0), x1q = fxi(x1), y1q = fxi(y1), rq = fxi(r);
    var dx = x1q - x0q, dy = y1q - y0q;
    var len2 = dx * dx + dy * dy, r2 = rq * rq;
    var bx0 = Math.min(x0q, x1q) - rq, by0 = Math.min(y0q, y1q) - rq;
    var bx1 = Math.max(x0q, x1q) + rq, by1 = Math.max(y0q, y1q) + rq;
    rasterBounds(bx0 / FX, by0 / FX, bx1 / FX, by1 / FX, erase, function (px, py) {
        var vx = px - x0q, vy = py - y0q;
        var vv = vx * vx + vy * vy;
        if (len2 <= 0) return vv <= r2;
        var dot = vx * dx + vy * dy;
        if (dot <= 0) return vv <= r2;
        if (dot >= len2) {
          var wx = px - x1q, wy = py - y1q;
          return wx * wx + wy * wy <= r2;
        }
        return vv * len2 - dot * dot <= r2 * len2;
      });
  }

  function strokeTapered(x0, y0, r0, x1, y1, r1) {
    
    var dx = x1 - x0, dy = y1 - y0;
    var len = Math.sqrt(dx * dx + dy * dy);
    if (len > 0.001) {
      var nx = -dy / len, ny = dx / len;
      fillPolygon([x0 + nx * r0, y0 + ny * r0, x1 + nx * r1, y1 + ny * r1,
                   x1 - nx * r1, y1 - ny * r1, x0 - nx * r0, y0 - ny * r0], 4, false);
    }
    fillCircle(x0, y0, r0, false);
    fillCircle(x1, y1, r1, false);
  }

  function strokeArcSoft(cx, cy, rx, ry, a0, a1, thickness) {
     thickness = f32(thickness);
    if (rx <= 0 || ry <= 0 || thickness <= 0) return;
    var N = 10;
    var rMid = thickness * 0.5;
    var px = cx + rx * Math.cos(a0);
    var py = cy + ry * Math.sin(a0);
    var pr = rMid * 0.55;
    for (var i = 1; i <= N; ++i) {
      var t = i / N;
      var a = a0 + (a1 - a0) * t;
      var x = cx + rx * Math.cos(a);
      var y = cy + ry * Math.sin(a);
      var r = rMid * (0.55 + 0.45 * (4 * t * (1 - t)));
      strokeTapered(px, py, pr, x, y, r);
      px = x; py = y; pr = r;
    }
  }

  function fillHeart(cx, cy, r, erase) {
    fillCircle(cx - r * 0.52, cy - r * 0.34, r * 0.60, erase);
    fillCircle(cx + r * 0.52, cy - r * 0.34, r * 0.60, erase);
    fillPolygon([cx - r * 1.02, cy - r * 0.18,
                 cx + r * 1.02, cy - r * 0.18,
                 cx, cy + r * 1.05], 3, erase);
  }

  // ------------------------------------------------------------- randomness
  var rng = 0x9E3779B9 | 0;
  function rndNext() {
    var x = rng | 0;
    x ^= x << 13; x |= 0;
    x ^= x >>> 17;
    x ^= x << 5; x |= 0;
    rng = x;
    return x >>> 0;
  }
  function rndUnit() { return (rndNext() >>> 8) * (1 / 16777216); }
  function rndRange(a, b) { return a + (b - a) * rndUnit(); }
  function rndChance(p) { return rndUnit() < p; }

  // --------------------------------------------------------------- the face
  function P() {
    return { lidOpen: 1, eyeWidth: 26, gazeX: 0, gazeY: 0, browRaise: 0, browAngle: 0,
             squint: 0, upperLid: 0, pupil: 1, mouthCurve: 0, mouthOpen: 0, mouthWidth: 16, asym: 0 };
  }

  function FaceEngine() {
    this.presets = FW.presets;
    this.byName = {};
    for (var i = 0; i < this.presets.length; i++) this.byName[this.presets[i].name] = i;
    this.reset(0, 0x9E3779B9);
  }

  FaceEngine.prototype.reset = function (nowMs, seed) {
    rng = (seed ? seed : 0x9E3779B9) | 0;
    this.expression = 0;
    this.intensity = 100;
    this.mood = 'Idle';
    this.speechLevel = 0;
    this.speechUntil = 0;
    this.manualGazeUntil = 0;
    this.manualGazeX = 0; this.manualGazeY = 0;
    this.winkLeft = false; this.winkRight = false;
    this.winkUntil = 0;
    this.expressionExpiresAt = 0;
    this.blinkActive = false;
    this.blinkAmount = 0;
    this.blinkSecond = false;
    this.squash = 1; this.squashVel = 0;
    this.bob = 0;
    this.wanderX = 0; this.wanderVelX = 0; this.wanderTargetX = 0;
    this.wanderY = 0; this.wanderVelY = 0; this.wanderTargetY = 0;
    this.microX = 0; this.microY = 0;
    this.squintBlip = 0; this.squintBlipVel = 0; this.squintBlipTarget = 0;
    this.browBlip = 0; this.browBlipVel = 0; this.browBlipTarget = 0;
    this.squintBlipUntil = 0;
    this.browBlipUntil = 0;
    this.breathPhase = 0;
    this.styleChangedAt = nowMs;
    this.mouthStyle = M.NEUTRAL;

    this.base = P();
    this.applyPreset();
    this.cur = Object.assign({}, this.base);
    this.target = Object.assign({}, this.base);
    this.vel = { lidOpen: 0, eyeWidth: 0, gazeX: 0, gazeY: 0, browRaise: 0, browAngle: 0,
                 squint: 0, upperLid: 0, pupil: 0, mouthCurve: 0, mouthOpen: 0, mouthWidth: 0, asym: 0 };

    this.lastUpdate = nowMs;
    this.nextWanderAt = nowMs + 900;
    this.nextMicroAt = nowMs + 500;
    this.nextSquintAt = nowMs + Math.floor(rndRange(6000, 12000));
    this.nextBrowAt = nowMs + Math.floor(rndRange(9000, 18000));
    this.blinkNext = nowMs + Math.floor(rndRange(700, 1800));
    this.initialised = true;
    this.overrides = { flags: 0, until: 0, lid: 1, eyeW: 26, squint: 0, mouthOpen: 0, mouthStyle: M.NEUTRAL };
  };

  FaceEngine.prototype.applyPreset = function () {
    var p = this.presets[this.expression];
    var n = this.presets[0];
    var a = clampf(this.intensity / 100, 0, 1);
    var ai = smooth01(a);
    var mix = function (pv, nv) { return nv + (pv - nv) * ai; };
    var b = this.base;
    b.lidOpen = clampf(mix(p.lidOpen, n.lidOpen) / 100, 0, 1);
    b.eyeWidth = clampf(mix(p.eyeWidth, n.eyeWidth), 14, 32);
    b.gazeX = clampf(mix(p.gazeX, n.gazeX) / 10, -1, 1);
    b.gazeY = clampf(mix(p.gazeY, n.gazeY) / 10, -1, 1);
    b.browRaise = clampf(mix(p.browRaise, n.browRaise) / 10 * 3, -3.6, 3.6);
    b.browAngle = clampf(mix(p.browAngle, n.browAngle) / 10, -1, 1);
    b.squint = clampf(mix(p.squint, n.squint) / 10, 0, 1);
    b.upperLid = clampf(mix(p.upperLid, n.upperLid) / 10, 0, 1);
    b.pupil = clampf(1 + mix(p.pupil, n.pupil) / 10 * 0.45, 0.6, 1.5);
    b.mouthCurve = clampf(mix(p.mouthCurve, n.mouthCurve) / 10, -1, 1);
    b.mouthOpen = clampf(mix(p.mouthOpen, n.mouthOpen) / 10, 0, 1);
    b.mouthWidth = clampf(mix(p.mouthWidth, n.mouthWidth), 9, 26);
    b.asym = clampf(mix(p.asym, n.asym) / 10, 0, 1);
    if (ai > 0.15) {
      if (p.flags & FLAG.WINK_LEFT) this.winkLeft = true;
      if (p.flags & FLAG.WINK_RIGHT) this.winkRight = true;
    }
  };

  FaceEngine.prototype.setExpression = function (index) {
    if (index < 0 || index >= this.presets.length) return false;
    var changed = index !== this.expression;
    this.expression = index;
    this.expressionExpiresAt = 0;
    this.winkLeft = this.winkRight = false;
    this.applyPreset();
    var flags = this.presets[index].flags;
    if (flags & FLAG.WINK_LEFT) this.winkLeft = true;
    if (flags & FLAG.WINK_RIGHT) this.winkRight = true;
    if (this.winkLeft || this.winkRight) {
      this.winkUntil = this.lastUpdate + PH.winkMs;
      this.expressionExpiresAt = this.winkUntil;
    }
    if (changed) {
      this.squashVel -= 0.9;
      this.nextWanderAt = this.lastUpdate + Math.floor(rndRange(900, 2200));
    }
    return true;
  };

  FaceEngine.prototype.setExpressionByName = function (name) {
    var i = this.byName[name];
    if (i === undefined) return false;
    return this.setExpression(i);
  };

  FaceEngine.prototype.setIntensity = function (value) {
    this.intensity = clampf(value, 0, 100) | 0;
    this.applyPreset();
  };

  FaceEngine.prototype.setMood = function (mood) {
    if (MOODS.indexOf(mood) === -1) return false;
    this.mood = mood;
    this.scheduleNextBlink(this.lastUpdate);
    return true;
  };

  FaceEngine.prototype.setSpeechLevel = function (level) {
    this.speechLevel = clampf(level, 0, 100) | 0;
    this.speechUntil = this.lastUpdate + 150;
  };

  FaceEngine.prototype.setGaze = function (x, y) {
    this.manualGazeX = clampf(x / 8, -1, 1);
    this.manualGazeY = clampf(y / 6, -1, 1);
    this.manualGazeUntil = this.lastUpdate + PH.manualGazeMs;
  };

  FaceEngine.prototype.blinkNow = function (doubleBlink) {
    this.startBlink(this.lastUpdate, 200);
    this.blinkSecond = !!doubleBlink;
    this.blinkNext = this.lastUpdate + 4000;
  };

  FaceEngine.prototype.wink = function (leftSide) {
    if (leftSide) this.winkLeft = true; else this.winkRight = true;
    this.winkUntil = this.lastUpdate + PH.winkMs;
  };

  FaceEngine.prototype.blinkBaseInterval = function () {
    var table = { Listening: 2900, Thinking: 4300, Speaking: 3200, Focus: 5200,
                  Music: 3100, Offline: 4200, Error: 3000, Boot: 2600, Idle: 3500 };
    return table[this.mood] !== undefined ? table[this.mood] : 3500;
  };

  FaceEngine.prototype.scheduleNextBlink = function (now) {
    var base = this.blinkBaseInterval();
    var sleepy = (this.target.lidOpen < 0.42) ? 1.8 : 1.0;
    var interval = Math.floor(base * rndRange(0.55, 1.65) * sleepy);
    if (interval < 900) interval = 900;
    this.blinkNext = now + interval;
  };

  FaceEngine.prototype.blinkCurve = function (p) {
    if (p < 0.36) return smooth01(p / 0.36);
    if (p < 0.56) return 1;
    return 1 - smooth01((p - 0.56) / 0.44);
  };

  FaceEngine.prototype.startBlink = function (now, duration) {
    this.blinkActive = true;
    this.blinkStart = now;
    this.blinkDuration = duration;
    this.squashVel -= 0.45;
  };

  // The firmware integrates in float; a double here drifts by a bit and the
  // dither then turns that bit into whole pixels. f32 keeps the port honest.
  var f32 = Math.fround || function (v) { return v; };

  FaceEngine.prototype.springTo = function (key, target, stiffness, damping, dt) {
    var acc = (target - this.cur[key]) * stiffness - this.vel[key] * damping;
    this.vel[key] += acc * dt;
    this.cur[key] += this.vel[key] * dt;
  };

  FaceEngine.prototype.springParams = function (t, dt, stiffness, damping) {
    var c = this.cur, v = this.vel;
    function step(key, target, k, d) {
      var acc = (target - c[key]) * k - v[key] * d;
      v[key] += acc * dt;
      c[key] += v[key] * dt;
    }
    step('lidOpen', t.lidOpen, stiffness, damping);
    step('eyeWidth', t.eyeWidth, stiffness, damping);
    step('gazeX', t.gazeX, stiffness * 1.35, damping * 1.15);
    step('gazeY', t.gazeY, stiffness * 1.35, damping * 1.15);
    step('browRaise', t.browRaise, stiffness, damping);
    step('browAngle', t.browAngle, stiffness, damping);
    step('squint', t.squint, stiffness, damping);
    step('upperLid', t.upperLid, stiffness, damping);
    step('pupil', t.pupil, stiffness, damping);
    step('mouthCurve', t.mouthCurve, stiffness, damping);
    step('mouthOpen', t.mouthOpen, stiffness, damping);
    step('mouthWidth', t.mouthWidth, stiffness, damping);
    step('asym', t.asym, stiffness, damping);
  };

  FaceEngine.prototype.applyOverrides = function (t, now) {
    var o = this.overrides;
    if (o.flags === 0) return;
    if (now >= o.until) { o.flags = 0; return; }
    if (o.flags & 1) t.lidOpen = o.lid;
    if (o.flags & 2) t.eyeWidth = o.eyeW;
    if (o.flags & 4) t.squint = o.squint;
    if (o.flags & 8) t.mouthOpen = o.mouthOpen;
  };

  // Direct parameter control, mirroring EYES / SQUINT / MOUTH on the firmware.
  FaceEngine.prototype.eyes = function (open, width) {
    var o = this.overrides;
    o.flags |= 1;
    o.lid = clampf(open / 100, 0, 1);
    if (width !== undefined && width > 0) { o.flags |= 2; o.eyeW = clampf(width, 14, 32); }
    o.until = this.lastUpdate + 2600;
  };
  FaceEngine.prototype.squint = function (value) {
    var o = this.overrides;
    o.flags |= 4;
    o.squint = clampf(value / 100, 0, 1);
    o.until = this.lastUpdate + 2600;
  };
  FaceEngine.prototype.mouth = function (styleIndex, open) {
    var o = this.overrides;
    o.flags |= 8;
    o.mouthStyle = styleIndex;
    o.mouthOpen = open === undefined ? 0 : clampf(open / 100, 0, 1);
    this.mouthStyle = styleIndex;
    o.until = this.lastUpdate + 2600;
  };

  FaceEngine.prototype.update = function (now) {
    if (!this.initialised) this.reset(now, 0x9E3779B9);
    var dt = (now - this.lastUpdate) / 1000;
    if (dt > PH.maxDt) dt = PH.maxDt;
    if (dt < 0.001) dt = 0.001;
    this.lastUpdate = now;

    if (this.speechLevel !== 0 && now >= this.speechUntil) this.speechLevel = 0;

    if (this.expressionExpiresAt !== 0 && now >= this.expressionExpiresAt) {
      this.expressionExpiresAt = 0;
      this.winkLeft = this.winkRight = false;
      this.setExpressionByName(FW.moodExpressions[this.mood] || 'calm');
    }
    if ((this.winkLeft || this.winkRight) && now >= this.winkUntil) {
      this.winkLeft = this.winkRight = false;
    }

    // blink scheduler
    if (!this.blinkActive && now >= this.blinkNext) {
      var duration = 220;
      if (this.target.lidOpen < 0.42 && rndChance(0.35)) duration = 420;
      else if (rndChance(0.06)) duration = 360;
      this.startBlink(now, duration);
      this.blinkSecond = rndChance(0.08);
    }
    if (this.blinkActive) {
      var elapsed = now - this.blinkStart;
      if (elapsed >= this.blinkDuration) {
        this.blinkActive = false;
        this.blinkAmount = 0;
        if (this.blinkSecond) {
          this.blinkSecond = false;
          this.blinkNext = now + Math.floor(rndRange(130, 240));
        } else {
          this.scheduleNextBlink(now);
        }
      } else {
        this.blinkAmount = this.blinkCurve(elapsed / this.blinkDuration);
      }
    }

    // gaze: idle wander + micro saccades
    if (now >= this.nextWanderAt) {
      var lively = (this.mood === 'Idle' || this.mood === 'Music' || this.mood === 'Listening');
      if (lively) {
        if (rndChance(0.16)) {
          this.wanderTargetX = rndRange(-0.62, 0.62);
          this.wanderTargetY = rndRange(-0.32, 0.36);
        } else {
          this.wanderTargetX = rndRange(-0.26, 0.26);
          this.wanderTargetY = rndRange(-0.18, 0.20);
        }
      } else {
        this.wanderTargetX = 0;
        this.wanderTargetY = 0;
      }
      this.nextWanderAt = now + Math.floor(rndRange(1600, 3900));
    }
    if (now >= this.nextMicroAt) {
      this.microX = rndRange(-0.045, 0.045);
      this.microY = rndRange(-0.03, 0.03);
      this.nextMicroAt = now + Math.floor(rndRange(650, 1750));
    }

    // idle micro expressions
    if (now >= this.nextSquintAt) {
      this.squintBlipTarget = rndRange(0.12, 0.3);
      this.squintBlipUntil = now + 240;
      this.nextSquintAt = now + Math.floor(rndRange(7000, 16000));
    }
    if (this.squintBlipUntil !== 0 && now >= this.squintBlipUntil) {
      this.squintBlipTarget = 0;
      this.squintBlipUntil = 0;
    }
    if (now >= this.nextBrowAt) {
      this.browBlipTarget = rndRange(0.5, 1.6);
      this.browBlipUntil = now + 300;
      this.nextBrowAt = now + Math.floor(rndRange(9000, 20000));
    }
    if (this.browBlipUntil !== 0 && now >= this.browBlipUntil) {
      this.browBlipTarget = 0;
      this.browBlipUntil = 0;
    }

    this.breathPhase += dt;
    var breath = Math.sin(this.breathPhase * 6.28318530718 / PH.breathPeriod);
    this.bob = 0.55 * breath;

    // assemble the frame target
    var t = Object.assign({}, this.base);
    var manual = (this.manualGazeUntil !== 0) && (this.manualGazeUntil > now);
    if (manual) {
      t.gazeX = this.manualGazeX;
      t.gazeY = this.manualGazeY;
      this.wanderTargetX = 0;
      this.wanderTargetY = 0;
    } else {
      t.gazeX = clampf(this.base.gazeX + this.wanderX + this.microX, -1, 1);
      t.gazeY = clampf(this.base.gazeY + this.wanderY + this.microY, -1, 1);
    }
    t.squint = clampf(this.base.squint + this.squintBlip, 0, 1);
    t.browRaise = clampf(this.base.browRaise + this.browBlip, -4.5, 4.5);
    if (this.mood === 'Speaking' && this.speechLevel > 0) {
      var s = this.speechLevel / 100;
      t.mouthOpen = clampf(this.base.mouthOpen + s * 0.95, 0, 1);
      t.mouthCurve = clampf(this.base.mouthCurve + s * 0.15, -1, 1);
      t.eyeWidth = clampf(this.base.eyeWidth + s * 1.5, 14, 32);
    }
    this.applyOverrides(t, now);
    this.target = t;

    // integrate
    var steps = Math.ceil(dt / PH.subStep);
    if (steps < 1) steps = 1;
    if (steps > PH.maxSubSteps) steps = PH.maxSubSteps;
    var h = dt / steps;
    for (var i = 0; i < steps; ++i) {
      this.springParams(t, h, PH.stiffness, PH.damping);
      this.stepAux('wanderX', 'wanderVelX', this.wanderTargetX, 900, 52, h);
      this.stepAux('wanderY', 'wanderVelY', this.wanderTargetY, 900, 52, h);
      this.stepAux('squintBlip', 'squintBlipVel', this.squintBlipTarget, 300, 32, h);
      this.stepAux('browBlip', 'browBlipVel', this.browBlipTarget, 260, 30, h);
      this.stepAux('squash', 'squashVel', 1, 250, 24, h);
    }

    var c = this.cur;
    c.lidOpen = clampf(c.lidOpen, 0, 1);
    c.gazeX = clampf(c.gazeX, -1.05, 1.05);
    c.gazeY = clampf(c.gazeY, -1.05, 1.05);
    c.squint = clampf(c.squint, 0, 1);
    c.upperLid = clampf(c.upperLid, 0, 1);
    c.browAngle = clampf(c.browAngle, -1.1, 1.1);
    c.pupil = clampf(c.pupil, 0.55, 1.55);
    c.mouthCurve = clampf(c.mouthCurve, -1, 1);
    c.mouthOpen = clampf(c.mouthOpen, 0, 1);
    c.mouthWidth = clampf(c.mouthWidth, 8, 27);
    c.eyeWidth = clampf(c.eyeWidth, 13, 33);
    c.asym = clampf(c.asym, 0, 1);
    c.lidOpen = clampf(c.lidOpen * (1 - this.blinkAmount), 0, 1);

    c.lidOpen = qstate(c.lidOpen);
    c.eyeWidth = qstate(c.eyeWidth);
    c.gazeX = qstate(c.gazeX);
    c.gazeY = qstate(c.gazeY);
    c.browRaise = qstate(c.browRaise);
    c.browAngle = qstate(c.browAngle);
    c.squint = qstate(c.squint);
    c.upperLid = qstate(c.upperLid);
    c.pupil = qstate(c.pupil);
    c.mouthCurve = qstate(c.mouthCurve);
    c.mouthOpen = qstate(c.mouthOpen);
    c.mouthWidth = qstate(c.mouthWidth);
    c.asym = qstate(c.asym);
    this.squash = qstate(this.squash);
    this.bob = qstate(this.bob);
    this.wanderX = qstate(this.wanderX);
    this.wanderY = qstate(this.wanderY);
    this.microX = qstate(this.microX);
    this.microY = qstate(this.microY);
    this.squintBlip = qstate(this.squintBlip);
    this.browBlip = qstate(this.browBlip);
    this.blinkAmount = qstate(this.blinkAmount);

    var style = this.presets[this.expression].mouth;
    if (this.mood === 'Speaking' && this.speechLevel > 55) style = M.OPEN;
    if (style !== this.mouthStyle && (now - this.styleChangedAt) >= PH.mouthSwitchMs) {
      this.mouthStyle = style;
      this.styleChangedAt = now;
    }
  };

  FaceEngine.prototype.stepAux = function (valueKey, velKey, target, stiffness, damping, dt) {
    var acc = (target - this[valueKey]) * stiffness - this[velKey] * damping;
    this[velKey] += acc * dt;
    this[valueKey] += this[velKey] * dt;
  };

  // ------------------------------------------------------------- rendering
  function Xf(sx, sy, bob) { this.sx = sx; this.sy = sy; this.bob = bob; }
  Xf.prototype.x = function (v) { return G.pivotX + (v - G.pivotX) * this.sx; };
  Xf.prototype.y = function (v) { return G.pivotY + (v - G.pivotY) * this.sy + this.bob; };
  Xf.prototype.w = function (v) { return v * this.sx; };
  Xf.prototype.h = function (v) { return v * this.sy; };

  function drawOneEye(xf, leftSide, openness, halfW, pupilScale, gx, gy, squint, upperLid,
                      lidSlant, closedHappy, heart) {
    var cxw = G.pivotX + (leftSide ? -G.eyeDx : G.eyeDx);
    var cx = xf.x(cxw);
    var cy = xf.y(G.eyeCy);
    var rx = xf.w(halfW);
    var full = xf.h(G.eyeFullH * 0.5);
    var upper = full * openness * (1 - 0.55 * upperLid);
    var lower = full * openness * (1 - 0.55 * squint);

    if (closedHappy) {
      strokeCapsule(cx - rx * 0.95, cy + xf.h(2.6), cx, cy - xf.h(3.4), 1.8, false);
      strokeCapsule(cx, cy - xf.h(3.4), cx + rx * 0.95, cy + xf.h(2.6), 1.8, false);
      return;
    }
    if (openness <= 0.09) {
      strokeArcSoft(cx, cy - xf.h(1.0), rx * 0.92, xf.h(2.6), 0.30, 2.84, 2.25);
      return;
    }
    if (heart) {
      fillHeart(cx, cy, rx * 0.80, false);
      return;
    }

    fillLens(cx, cy, rx, upper, lower, false);

    if (Math.abs(lidSlant) > 1.3 && upper > xf.h(3.2)) {
      var innerX = cx + (leftSide ? rx : -rx);
      var outerX = cx + (leftSide ? -rx : rx);
      var baseY = cy - upper * 0.58;
      var limit = upper * 0.55;
      var slant = clampf(lidSlant, -limit, limit);
      var innerY = baseY + slant;
      var outerY = baseY - slant * 0.35;
      var pts = new Array(14);
      for (var i = 0; i < 5; ++i) {
        var tt = i / 4;
        pts[2 * i] = lerpf(outerX - 2, innerX + 2, tt);
        pts[2 * i + 1] = lerpf(outerY, innerY, tt) - Math.sin(tt * 3.14159265) * upper * 0.16;
      }
      pts[10] = innerX + 2; pts[11] = innerY - 26;
      pts[12] = outerX - 2; pts[13] = outerY - 26;
      fillPolygon(pts, 7, true);
    }

    var maxPupil = (upper < lower ? upper : lower);
    var pr = xf.h(4.0) * pupilScale;
    if (pr > maxPupil * 0.80) pr = maxPupil * 0.80;
    if (pr > 1.15) {
      var roomX = rx - pr - xf.w(1.6);
      var roomY = maxPupil - pr - xf.h(1.0);
      var px = cx + clampf(gx, -1, 1) * (roomX > 0 ? roomX : 0);
      var py = cy + clampf(gy, -1, 1) * (roomY > 0 ? roomY : 0);
      fillCircle(px, py, pr, true);
      fillCircle(px - pr * 0.30, py - pr * 0.34, (pr * 0.26 > 0.62 ? pr * 0.26 : 0.62), false);
    }
  }

  function drawBrow(xf, leftSide, halfW, eyeUpper, browRaise, browAngle) {
    var cxw = G.pivotX + (leftSide ? -G.eyeDx : G.eyeDx);
    var cx = xf.x(cxw);
    var eyeTop = xf.y(G.eyeCy) - eyeUpper;
    var baseY = eyeTop - xf.h(5.2) - xf.h(browRaise);
    var minY = eyeTop - xf.h(2.6);
    var maxLift = eyeTop - xf.h(11.0);
    if (baseY > minY) baseY = minY;
    if (baseY < maxLift) baseY = maxLift;
    var halfBrow = xf.w(halfW * 0.64);
    var tilt = clampf(browAngle * xf.h(5.0), -xf.h(6.0), xf.h(6.0));
    var innerX = cx + (leftSide ? halfBrow : -halfBrow);
    var outerX = cx + (leftSide ? -halfBrow : halfBrow);
    var innerY0 = baseY - tilt;
    var outerY0 = baseY + tilt * 0.42;
    var browFloor = eyeTop - xf.h(2.6);
    var innerY = innerY0 > browFloor ? browFloor : innerY0;
    var outerY = outerY0 > browFloor ? browFloor : outerY0;
    var snap = (Math.floor(outerY) + 0.5) - outerY;
    var bow = xf.h(1.15);
    var N = 8;
    var px = outerX, py = outerY + snap, pr = xf.h(0.90);
    for (var i = 1; i <= N; ++i) {
      var tt = i / N;
      var x = lerpf(outerX, innerX, tt);
      var arc = 4 * tt * (1 - tt);
      var y = lerpf(outerY, innerY, tt) - arc * bow + snap;
      var r = xf.h(0.90 + 0.45 * arc);
      strokeTapered(px, py, pr, x, y, r);
      px = x; py = y; pr = r;
    }
  }

  function drawMouth(xf, style, curve, open, widthPx) {
    var cx = xf.x(G.pivotX);
    var cy = xf.y(G.mouthCy);
    var halfW = xf.w(widthPx * 0.60);
    var c = Math.abs(curve);
    switch (style) {
      case M.NEUTRAL:
        strokeTapered(cx - halfW * 0.60, cy, xf.h(0.85), cx + halfW * 0.60, cy, xf.h(0.85));
        break;
      case M.FLAT:
        strokeTapered(cx - halfW * 0.80, cy, xf.h(0.80), cx + halfW * 0.80, cy, xf.h(0.80));
        break;
      case M.SMILE: {
        var ryS = xf.h(1.6 + 4.6 * c);
        strokeArcSoft(cx, cy - xf.h(1.0), halfW, ryS, 0.30, 2.84, xf.h(2.30));
        break;
      }
      case M.SMALL_SMILE: {
        var rySS = xf.h(1.0 + 2.2 * c);
        strokeArcSoft(cx, cy - xf.h(0.4), halfW * 0.70, rySS, 0.45, 2.69, xf.h(2.15));
        break;
      }
      case M.FROWN: {
        var ryF = xf.h(1.4 + 3.8 * c);
        strokeArcSoft(cx, cy + ryF, halfW * 0.86, ryF, 3.50, 5.93, xf.h(2.25));
        break;
      }
      case M.OPEN: {
        var ryO = xf.h(1.7 + 5.0 * open);
        fillEllipse(cx, cy, halfW * 0.60, ryO, false);
        break;
      }
      case M.GRIN: {
        var hh = xf.h(3.0 + 3.2 * open);
        fillRoundRect(cx - halfW, cy - hh * 0.5, halfW * 2.0, hh, xf.h(2.2), false);
        strokeCapsule(cx - halfW * 0.66, cy - hh * 0.16, cx + halfW * 0.66, cy - hh * 0.16, xf.h(0.85), true);
        break;
      }
      case M.O_SHAPE: {
        var ryQ = xf.h(2.3 + 2.8 * open);
        var rxQ = halfW * 0.30;
        fillEllipse(cx, cy, rxQ, ryQ, false);
        fillEllipse(cx, cy, rxQ - xf.w(1.5), ryQ - xf.h(1.5), true);
        break;
      }
      case M.WAVE: {
        var rxW = halfW * 0.46;
        strokeArcSoft(cx - rxW * 0.95, cy + xf.h(1.3), rxW, xf.h(1.7), 3.45, 5.98, xf.h(2.15));
        strokeArcSoft(cx + rxW * 0.95, cy - xf.h(1.3), rxW, xf.h(1.7), 0.35, 2.79, xf.h(2.15));
        break;
      }
      case M.SMIRK: {
        strokeArcSoft(cx + halfW * 0.12, cy - xf.h(1.0), halfW * 0.78,
          xf.h(1.4 + 3.4 * c), 0.22, 2.05, xf.h(2.25));
        break;
      }
      default:
        break;
    }
  }

  function composeFrame(out) {
    out.fill(0);
    var bayer = G.bayer;
    for (var y = 0; y < H; ++y) {
      var page = (y >> 3) * W;
      var bit = 1 << (y & 7);
      var row = y * W;
      var brow = (y & 7) * 8;
      for (var x = 0; x < W; ++x) {
        var tone = Math.floor((cov[row + x] * 64) / SSN);
        var on;
        if (tone >= 40) on = true;
        else if (tone <= 12) on = false;
        else on = tone > bayer[brow + (x & 7)];
        if (on) out[page + x] |= bit;
      }
    }
    return out;
  }

  FaceEngine.prototype.render = function (nowMs, out) {
    out = out || new Uint8Array(1024);
    if (!this.initialised) this.update(nowMs);
    canvasClear();

    var breath = this.bob / 0.55;
    var squash = clampf(this.squash, 0.86, 1.14) * (1 + 0.010 * breath);
    var xf = new Xf(1 / Math.sqrt(squash), squash, this.bob);

    var p = this.presets[this.expression];
    var strong = this.intensity > 15;
    var heart = strong && (p.flags & FLAG.HEART);
    var closedHappy = strong && (p.flags & FLAG.CLOSED_HAPPY);

    var openL = this.cur.lidOpen;
    var openR = this.cur.lidOpen;
    if (this.cur.asym > 0.01) {
      openL *= (1 - 0.22 * this.cur.asym);
      openR *= (1 + 0.10 * this.cur.asym);
    }
    if (this.winkLeft) openL = 0;
    if (this.winkRight) openR = 0;

    var halfW = this.cur.eyeWidth * 0.5;
    var fullHalf = G.eyeFullH * 0.5;
    var upperL = fullHalf * openL * (1 - 0.55 * this.cur.upperLid);
    var upperR = fullHalf * openR * (1 - 0.55 * this.cur.upperLid);

    var slant = -this.cur.browAngle * xf.h(3.2);
    drawOneEye(xf, true, openL, halfW, this.cur.pupil, this.cur.gazeX, this.cur.gazeY,
      this.cur.squint, this.cur.upperLid, slant, closedHappy, heart);
    drawOneEye(xf, false, openR, halfW, this.cur.pupil, this.cur.gazeX, this.cur.gazeY,
      this.cur.squint, this.cur.upperLid, slant, closedHappy, heart);
    var browAsym = clampf(this.cur.asym * 1.0, 0, 1);
    drawBrow(xf, true, halfW, xf.h(upperL), this.cur.browRaise + browAsym * 1.2,
      clampf(this.cur.browAngle, -0.9, 0.9));
    drawBrow(xf, false, halfW, xf.h(upperR), this.cur.browRaise + browAsym * 1.2,
      clampf(this.cur.browAngle + browAsym * 0.35, -0.9, 0.9));
    drawMouth(xf, this.mouthStyle, this.cur.mouthCurve, this.cur.mouthOpen, this.cur.mouthWidth);
    softPass();

    return composeFrame(out);
  };

  FaceEngine.prototype.name = function () { return this.presets[this.expression].name; };

  // ------------------------------------------------------------------ views
  var LIT = [246, 236, 208];

  function View(canvas, opts) {
    opts = opts || {};
    this.canvas = canvas;
    this.canvas.width = W;
    this.canvas.height = H;
    this.ctx = canvas.getContext('2d');
    this.engine = new FaceEngine();
    this.frame = new Uint8Array(1024);
    this.image = this.ctx.createImageData(W, H);
    this.last = 0;
    this.running = false;
    this.onFrame = opts.onFrame || null;
    this.animated = opts.animated !== false;
    this.clock = 0;
  }

  View.prototype.paint = function () {
    var out = this.engine.render(this.clock, this.frame);
    var data = this.image.data;
    for (var y = 0; y < H; ++y) {
      var page = (y >> 3) * W;
      for (var x = 0; x < W; ++x) {
        var on = (out[page + x] >> (y & 7)) & 1;
        var o = (y * W + x) * 4;
        if (on) {
          data[o] = LIT[0]; data[o + 1] = LIT[1]; data[o + 2] = LIT[2]; data[o + 3] = 255;
        } else {
          data[o] = 0; data[o + 1] = 0; data[o + 2] = 0; data[o + 3] = 0;
        }
      }
    }
    this.ctx.putImageData(this.image, 0, 0);
  };

  View.prototype.loop = function (ts) {
    if (!this.running) return;
    var dt = this.last ? ts - this.last : 33;
    this.last = ts;
    if (this.animated) {
      this.clock += Math.min(120, Math.max(1, dt));
      this.engine.update(this.clock);
    }
    this.paint();
    if (this.onFrame) this.onFrame(this.engine);
    global.requestAnimationFrame(this.loop.bind(this));
  };

  View.prototype.start = function () {
    if (this.running) return;
    this.running = true;
    this.last = 0;
    global.requestAnimationFrame(this.loop.bind(this));
  };
  View.prototype.stop = function () { this.running = false; };

  // Still frame of one preset, rendered by the same engine (used by the grid).
  function thumbnail(canvas, name, intensity, settleMs) {
    var eng = new FaceEngine();
    eng.reset(0, 7);
    eng.setIntensity(intensity === undefined ? 100 : intensity);
    var index = eng.byName[name];
    if (index === undefined) return;
    eng.setExpression(index);
    var t = 0, until = settleMs === undefined ? 700 : settleMs;
    while (t < until) { t += 33; eng.update(t); }
    for (var guard = 0; guard < 40 && eng.blinkActive; ++guard) { t += 33; eng.update(t); }
    var out = eng.render(t);
    canvas.width = W;
    canvas.height = H;
    var ctx = canvas.getContext('2d');
    var img = ctx.createImageData(W, H);
    for (var y = 0; y < H; ++y) {
      var page = (y >> 3) * W;
      for (var x = 0; x < W; ++x) {
        if (((out[page + x] >> (y & 7)) & 1) === 0) continue;
        var o = (y * W + x) * 4;
        img.data[o] = LIT[0]; img.data[o + 1] = LIT[1]; img.data[o + 2] = LIT[2]; img.data[o + 3] = 255;
      }
    }
    ctx.putImageData(img, 0, 0);
  }

  global.EGOFace = {
    W: W, H: H, MOUTH: M, FLAG: FLAG, MOODS: MOODS,
    FaceEngine: FaceEngine, View: View, thumbnail: thumbnail,
    toXbm: function (frame) { return frame.slice(); }
  };
})(window);
