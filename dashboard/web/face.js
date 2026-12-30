/* EGO One — face renderer.
 *
 * A direct port of the v0.9.0 firmware face engine (renderFace/drawEye/drawMouth
 * in firmware/EGO_One_Alpha_v0_9_0/*.ino) onto a 128x64 1-bit framebuffer, so the
 * dashboard shows the same pixels the OLED shows: same preset table, same
 * transition easing (tau 180 ms), same blink timing, same gaze wander.
 *
 * Everything it draws comes from web/gen/firmware.js, which is generated from the
 * firmware source by dashboard/tools/gen_firmware.py. If the firmware table
 * changes, regenerate that file: this renderer has no geometry of its own.
 *
 * It is a *local* render. The dashboard labels it as such; only values the robot
 * reports (PONG / serial INFO) are presented as device state.
 */
(function (global) {
  'use strict';

  var FW = global.EGO_FW;
  if (!FW) throw new Error('firmware.js must be loaded before face.js');

  var W = FW.display.width;
  var H = FW.display.height;
  var MOUTH = { NEUTRAL: 0, SMILE: 1, FROWN: 2, OPEN: 3, GRIN: 4, O_SHAPE: 5, SMALL_SMILE: 6, FLAT: 7, WAVE: 8 };

  // ---------------------------------------------------------------- framebuffer
  function Fb() { this.d = new Uint8Array(W * H); }
  Fb.prototype.clear = function () { this.d.fill(0); };
  Fb.prototype.px = function (x, y, c) {
    x |= 0; y |= 0;
    if (x < 0 || y < 0 || x >= W || y >= H) return;
    this.d[y * W + x] = c === undefined ? 1 : c;
  };
  Fb.prototype.hline = function (x, y, w, c) {
    for (var i = 0; i < w; i++) this.px(x + i, y, c);
  };
  Fb.prototype.vline = function (x, y, h, c) {
    for (var i = 0; i < h; i++) this.px(x, y + i, c);
  };
  Fb.prototype.line = function (x0, y0, x1, y1, c) {
    x0 |= 0; y0 |= 0; x1 |= 0; y1 |= 0;
    var dx = Math.abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    var dy = -Math.abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    var err = dx + dy;
    for (;;) {
      this.px(x0, y0, c);
      if (x0 === x1 && y0 === y1) break;
      var e2 = 2 * err;
      if (e2 >= dy) { err += dy; x0 += sx; }
      if (e2 <= dx) { err += dx; y0 += sy; }
    }
  };
  Fb.prototype.disc = function (cx, cy, r, c) {
    cx |= 0; cy |= 0; r = Math.round(r);
    if (r < 0) return;
    for (var dy = -r; dy <= r; dy++) {
      var dx = Math.floor(Math.sqrt(Math.max(0, r * r - dy * dy)));
      this.hline(cx - dx, cy + dy, dx * 2 + 1, c);
    }
  };
  Fb.prototype.circle = function (cx, cy, r, c) {
    var steps = Math.max(24, Math.round(2 * Math.PI * r * 1.6));
    for (var i = 0; i < steps; i++) {
      var a = (i / steps) * Math.PI * 2;
      this.px(Math.round(cx + r * Math.cos(a)), Math.round(cy + r * Math.sin(a)), c);
    }
  };
  Fb.prototype.triangle = function (x0, y0, x1, y1, x2, y2, c) {
    var minX = Math.min(x0, x1, x2), maxX = Math.max(x0, x1, x2);
    var minY = Math.min(y0, y1, y2), maxY = Math.max(y0, y1, y2);
    var d = (y1 - y2) * (x0 - x2) + (x2 - x1) * (y0 - y2);
    if (d === 0) return;
    for (var y = minY; y <= maxY; y++) {
      for (var x = minX; x <= maxX; x++) {
        var a = ((y1 - y2) * (x - x2) + (x2 - x1) * (y - y2)) / d;
        var b = ((y2 - y0) * (x - x2) + (x0 - x2) * (y - y2)) / d;
        var cc = 1 - a - b;
        if (a >= -0.02 && b >= -0.02 && cc >= -0.02) this.px(x, y, c);
      }
    }
  };
  // u8g2 drawRBox: filled rectangle with quarter-circle corners.
  Fb.prototype.rbox = function (x, y, w, h, r, c) {
    x |= 0; y |= 0; w |= 0; h |= 0; r = Math.round(r);
    r = Math.max(0, Math.min(r, Math.floor(Math.min(w, h) / 2)));
    for (var j = 0; j < h; j++) {
      var d = Math.min(j, h - 1 - j);
      var inset = 0;
      if (d < r) {
        var k = r - d;
        inset = r - Math.floor(Math.sqrt(Math.max(0, r * r - k * k)));
      }
      this.hline(x + inset, y + j, w - inset * 2, c);
    }
  };
  // u8g2 drawEllipse(cx, cy, rx, ry, quadrants): outline arcs only.
  // Quadrant flags follow U8g2: 0x01 UR, 0x02 UL, 0x04 LL, 0x08 LR.
  var Q = { UR: 0x01, UL: 0x02, LL: 0x04, LR: 0x08 };
  Fb.prototype.ellipse = function (cx, cy, rx, ry, quads, c) {
    var steps = Math.max(48, Math.round(2 * Math.PI * (Math.abs(rx) + Math.abs(ry)) * 1.5));
    for (var i = 0; i < steps; i++) {
      var a = (i / steps) * Math.PI * 2;
      var sin = Math.sin(a), cos = Math.cos(a);
      var ok = false;
      if (sin >= 0 && cos >= 0) ok = !!(quads & Q.LR);
      else if (sin >= 0 && cos < 0) ok = !!(quads & Q.LL);
      else if (sin < 0 && cos >= 0) ok = !!(quads & Q.UR);
      else ok = !!(quads & Q.UL);
      if (!ok) continue;
      this.px(Math.round(cx + rx * cos), Math.round(cy + ry * sin), c);
    }
  };

  // ------------------------------------------------------------ face engine
  function smoothApproach(cur, target, factor) { return cur + (target - cur) * factor; }

  function FaceEngine() {
    this.byName = {};
    for (var i = 0; i < FW.expressions.length; i++) this.byName[FW.expressions[i].name] = i;
    this.index = 0;
    this.state = 'IDLE';
    this.intensity = 82;
    this.cur = { openness: 25, eyeWidth: 25, gazeX: 0, gazeY: 0, browAngle: 0, asymmetry: 0, mouthAmount: 0, mouth: MOUTH.NEUTRAL };
    this.target = Object.assign({}, this.cur);
    this.mouthSwitchAt = 0;
    this.gazeOffX = 0; this.gazeOffY = 0;
    this.gazeTargetX = 0; this.gazeTargetY = 0;
    this.manualGazeUntil = 0;
    this.blinkActive = false;
    this.blinkStartedAt = 0;
    this.nextBlinkAt = 0;
    this.nextGazeAt = 0;
    this.doubleBlinkPending = false;
    this.speechLevel = 0;
    this.speechLevelUntil = 0;
    this.expressionExpiresAt = 0;
    this.now = 0;
    this.setExpression('calm', 82);
    this.cur = Object.assign({}, this.target);
    this.nextBlinkAt = 2600 + Math.random() * 2100;
    this.nextGazeAt = FW.timing.gazeMinMs + Math.random() * (FW.timing.gazeMaxMs - FW.timing.gazeMinMs);
  }

  FaceEngine.prototype.preset = function (name) {
    var idx = this.byName[name];
    return idx === undefined ? null : FW.expressions[idx];
  };

  FaceEngine.prototype.applyPreset = function (idx) {
    var p = FW.expressions[idx];
    var neutral = FW.expressions[0];
    var amount = this.intensity / 100;
    this.target.openness = neutral.openness + (p.openness - neutral.openness) * amount;
    this.target.eyeWidth = neutral.eyeWidth + (p.eyeWidth - neutral.eyeWidth) * amount;
    this.target.gazeX = p.gazeX * amount;
    this.target.gazeY = p.gazeY * amount;
    this.target.browAngle = p.browAngle * amount;
    this.target.asymmetry = p.asymmetry * amount;
    this.target.mouth = amount < 0.12 ? MOUTH.NEUTRAL : MOUTH[p.mouth];
    this.target.mouthAmount = p.mouthAmount * amount;
  };

  FaceEngine.prototype.setExpression = function (name, intensity) {
    var idx = this.byName[name];
    if (idx === undefined) return false;
    if (intensity !== undefined) this.intensity = Math.max(0, Math.min(100, Math.round(intensity)));
    this.index = idx;
    this.applyPreset(idx);
    this.mouthSwitchAt = this.now + FW.timing.mouthSwitchMs;
    this.expressionExpiresAt = (name === 'wink_left' || name === 'wink_right')
      ? this.now + FW.timing.winkMs : 0;
    return true;
  };

  FaceEngine.prototype.setIntensity = function (v) {
    this.intensity = Math.max(0, Math.min(100, Math.round(v)));
    this.applyPreset(this.index);
    this.mouthSwitchAt = this.now + FW.timing.mouthSwitchMs;
  };

  FaceEngine.prototype.setState = function (state) {
    if (FW.states.indexOf(state) === -1) return false;
    this.state = state;
    var face = FW.stateExpressions[state];
    if (face) this.setExpression(face, state === 'IDLE' ? 82 : this.intensity);
    this.nextBlinkAt = this.now + 2600 + Math.random() * 2100;
    return true;
  };

  FaceEngine.prototype.setGaze = function (x, y) {
    this.gazeTargetX = Math.max(-8, Math.min(8, x));
    this.gazeTargetY = Math.max(-6, Math.min(6, y));
    this.manualGazeUntil = this.now + FW.timing.manualGazeHoldMs;
  };

  FaceEngine.prototype.setSpeechLevel = function (level) {
    this.speechLevel = Math.max(0, Math.min(100, level));
    this.speechLevelUntil = this.now + 220;
  };

  FaceEngine.prototype.blinkInterval = function () {
    var t = FW.timing;
    var ranges = {
      LISTENING: [2100, 3900], THINKING: [3200, 5600], FOCUS: [3800, 6500], SPEAKING: [2600, 4700],
      MUSIC: [2400, 4300], OFFLINE: [3000, 5200], ERROR_STATE: [2200, 3900], IDLE: [2600, 5100], BOOTING: [2600, 5100]
    };
    var r = ranges[this.state] || [2600, 5100];
    return r[0] + Math.random() * (r[1] - r[0]);
  };

  FaceEngine.prototype.update = function (dtMs) {
    this.now += dtMs;
    var dt = Math.min(100, dtMs);
    var factor = 1 - Math.exp(-dt / FW.timing.easeTauMs);
    this.cur.openness = smoothApproach(this.cur.openness, this.target.openness, factor);
    this.cur.eyeWidth = smoothApproach(this.cur.eyeWidth, this.target.eyeWidth, factor);
    this.cur.gazeX = smoothApproach(this.cur.gazeX, this.target.gazeX, factor);
    this.cur.gazeY = smoothApproach(this.cur.gazeY, this.target.gazeY, factor);
    this.cur.browAngle = smoothApproach(this.cur.browAngle, this.target.browAngle, factor);
    this.cur.asymmetry = smoothApproach(this.cur.asymmetry, this.target.asymmetry, factor);
    this.cur.mouthAmount = smoothApproach(this.cur.mouthAmount, this.target.mouthAmount, factor);
    if (this.now >= this.mouthSwitchAt) this.cur.mouth = this.target.mouth;

    if (this.expressionExpiresAt && this.now >= this.expressionExpiresAt) {
      this.expressionExpiresAt = 0;
      var back = { LISTENING: 'listening', THINKING: 'thinking', SPEAKING: 'speaking', FOCUS: 'focused', MUSIC: 'happy' };
      this.setExpression(back[this.state] || 'calm');
    }

    if (this.state === 'IDLE' && this.now >= this.manualGazeUntil && this.now >= this.nextGazeAt) {
      this.gazeTargetX = Math.floor(Math.random() * 7) - 3;
      this.gazeTargetY = Math.floor(Math.random() * 5) - 2;
      this.nextGazeAt = this.now + FW.timing.gazeMinMs + Math.random() * (FW.timing.gazeMaxMs - FW.timing.gazeMinMs);
    }
    if (this.now >= this.manualGazeUntil && this.state !== 'IDLE') {
      this.gazeTargetX = 0; this.gazeTargetY = 0;
    }
    var gzFactor = factor * 0.75;
    this.gazeOffX = smoothApproach(this.gazeOffX, this.gazeTargetX, gzFactor);
    this.gazeOffY = smoothApproach(this.gazeOffY, this.gazeTargetY, gzFactor);

    if (!this.blinkActive && this.now >= this.nextBlinkAt) {
      this.blinkActive = true;
      this.blinkStartedAt = this.now;
      if (this.doubleBlinkPending) this.doubleBlinkPending = false;
    }
    if (this.blinkActive && this.now - this.blinkStartedAt >= FW.timing.blinkMs) {
      this.blinkActive = false;
      if (Math.random() < 0.09) {
        this.doubleBlinkPending = true;
        this.nextBlinkAt = this.now + 190;
      } else {
        this.doubleBlinkPending = false;
        this.nextBlinkAt = this.now + this.blinkInterval();
      }
    }
    if (this.speechLevelUntil && this.now >= this.speechLevelUntil) this.speechLevel = 0;
  };

  FaceEngine.prototype.name = function () { return FW.expressions[this.index].name; };

  FaceEngine.prototype.drawHeart = function (fb, cx, cy, r) {
    fb.disc(cx - r, cy - Math.floor(r / 2), r, 1);
    fb.disc(cx + r, cy - Math.floor(r / 2), r, 1);
    fb.triangle(cx - 2 * r, cy - Math.floor(r / 2), cx + 2 * r, cy - Math.floor(r / 2), cx, cy + 2 * r, 1);
  };

  FaceEngine.prototype.drawEye = function (fb, x, y, w, h, gazeX, gazeY, brow, blink) {
    if (blink) {
      fb.hline(x + 2, y + Math.floor(h / 2), w - 4, 1);
      fb.hline(x + 5, y + Math.floor(h / 2) + 2, w - 10, 1);
      return;
    }
    if (this.name() === 'love') {
      this.drawHeart(fb, x + Math.floor(w / 2), y + Math.floor(h / 2), 5);
      if (brow !== 0) fb.line(x + 2, y - 3 + brow, x + w - 2, y - 3 - brow, 1);
      return;
    }
    var radius = Math.floor(Math.min(h, w) / 2);
    fb.rbox(x, y, w, h, radius, 1);

    var pupilR = h < 13 ? 2 : 4;
    var pupilX = x + Math.floor(w / 2) + gazeX;
    var pupilY = y + Math.floor(h / 2) + gazeY;
    pupilX = Math.max(x + pupilR + 2, Math.min(x + w - pupilR - 2, pupilX));
    pupilY = Math.max(y + pupilR + 1, Math.min(y + h - pupilR - 1, pupilY));
    fb.disc(pupilX, pupilY, pupilR, 0);

    if (brow !== 0) fb.line(x + 2, y - 3 + brow, x + w - 2, y - 3 - brow, 1);
  };

  FaceEngine.prototype.drawMouth = function (fb, style, amount) {
    var cx = 64, cy = 54;
    var width = 8 + Math.abs(amount) * 2;
    var half = Math.floor(width / 2);
    switch (style) {
      case MOUTH.NEUTRAL:
        fb.hline(cx - half + 2, cy, width - 4, 1);
        break;
      case MOUTH.FLAT:
        fb.hline(cx - half - 1, cy, width + 2, 1);
        break;
      case MOUTH.SMILE:
        fb.ellipse(cx, cy - 1, half + 1, Math.max(3, 2 + amount), Q.LL | Q.LR, 1);
        break;
      case MOUTH.SMALL_SMILE:
        fb.ellipse(cx, cy - 1, half - 1, Math.max(2, 1 + Math.floor(amount / 2)), Q.LL | Q.LR, 1);
        break;
      case MOUTH.FROWN: {
        var ry = Math.max(2, Math.abs(amount));
        fb.ellipse(cx, cy + 2 + ry, half + 1, ry, Q.UL | Q.UR, 1);
        break;
      }
      case MOUTH.OPEN:
        fb.ellipse(cx, cy, Math.max(3, Math.floor(width / 3)), Math.max(3, 2 + Math.abs(amount)), Q.UR | Q.UL | Q.LL | Q.LR, 1);
        break;
      case MOUTH.O_SHAPE:
        fb.circle(cx, cy, Math.max(3, 3 + Math.floor(Math.abs(amount) / 2)), 1);
        break;
      case MOUTH.GRIN:
        fb.rbox(cx - half, cy - 3, width, 7, 3, 1);
        fb.hline(cx - half + 2, cy - 1, width - 4, 0);
        break;
      case MOUTH.WAVE: {
        var rx = Math.max(3, Math.floor(width / 4));
        fb.ellipse(cx - rx, cy + 2, rx, 2, Q.UL | Q.UR, 1);
        fb.ellipse(cx + rx, cy - 2, rx, 2, Q.LL | Q.LR, 1);
        break;
      }
    }
  };

  // Port of renderFace(): identical geometry to the firmware.
  FaceEngine.prototype.render = function (fb) {
    fb.clear();
    var eyeH = Math.round(this.cur.openness);
    var eyeW = Math.round(this.cur.eyeWidth);
    eyeH = Math.max(5, Math.min(30, eyeH));
    eyeW = Math.max(17, Math.min(29, eyeW));

    var leftH = Math.max(5, Math.min(30, eyeH - Math.round(this.cur.asymmetry * 0.35)));
    var rightH = Math.max(5, Math.min(30, eyeH + Math.round(this.cur.asymmetry * 0.35)));
    var name = this.name();
    var winkL = name === 'wink_left';
    var winkR = name === 'wink_right';
    if (winkL) leftH = 5;
    if (winkR) rightH = 5;

    if (this.blinkActive) {
      var phase = (this.now - this.blinkStartedAt) / FW.timing.blinkMs;
      var amt = phase < 0.5 ? phase * 2 : (1 - phase) * 2;
      leftH = Math.max(3, leftH - Math.floor(leftH * amt));
      rightH = Math.max(3, rightH - Math.floor(rightH * amt));
    }

    var leftX = 20;
    var rightX = W - 20 - eyeW;
    var leftY = 27 - Math.floor(leftH / 2);
    var rightY = 27 - Math.floor(rightH / 2);
    var gx = Math.round(this.cur.gazeX + this.gazeOffX);
    var gy = Math.round(this.cur.gazeY + this.gazeOffY);
    var brow = Math.round(this.cur.browAngle);

    this.drawEye(fb, leftX, leftY, eyeW, leftH, gx, gy, brow, (this.blinkActive && leftH <= 5) || winkL);
    this.drawEye(fb, rightX, rightY, eyeW, rightH, gx, gy, -brow, (this.blinkActive && rightH <= 5) || winkR);

    var mouthAmount = Math.round(this.cur.mouthAmount);
    var mouthStyle = this.cur.mouth;
    if (this.state === 'SPEAKING' && this.speechLevel > 0) {
      mouthAmount = Math.max(-5, Math.min(9, mouthAmount + Math.floor(this.speechLevel / 22)));
      if (this.speechLevel > 62) mouthStyle = MOUTH.OPEN;
    }
    this.drawMouth(fb, mouthStyle, mouthAmount);
    return fb;
  };

  // ------------------------------------------------------------------ canvas
  var LIT = [246, 236, 208];

  function View(canvas, opts) {
    opts = opts || {};
    this.canvas = canvas;
    this.canvas.width = W;
    this.canvas.height = H;
    this.ctx = canvas.getContext('2d');
    this.engine = new FaceEngine();
    this.fb = new Fb();
    this.image = this.ctx.createImageData(W, H);
    this.last = 0;
    this.running = false;
    this.onFrame = opts.onFrame || null;
    this.animated = opts.animated !== false;
  }

  View.prototype.paint = function () {
    var fb = this.engine.render(this.fb);
    var data = this.image.data;
    for (var i = 0; i < fb.d.length; i++) {
      var o = i * 4;
      if (fb.d[i]) { data[o] = LIT[0]; data[o + 1] = LIT[1]; data[o + 2] = LIT[2]; data[o + 3] = 255; }
      else { data[o] = 0; data[o + 1] = 0; data[o + 2] = 0; data[o + 3] = 0; }
    }
    this.ctx.putImageData(this.image, 0, 0);
  };

  View.prototype.loop = function (ts) {
    if (!this.running) return;
    var dt = this.last ? ts - this.last : FW.timing.fpsMs;
    this.last = ts;
    if (this.animated) this.engine.update(Math.min(120, dt));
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

  // Static thumbnail of one preset: used by the expression grid.
  function thumbnail(canvas, name, intensity) {
    var eng = new FaceEngine();
    eng.intensity = intensity === undefined ? 100 : intensity;
    eng.setExpression(name, eng.intensity);
    eng.cur = Object.assign({}, eng.target);
    eng.cur.mouth = eng.target.mouth;
    eng.blinkActive = false;
    eng.nextBlinkAt = 1e9;
    eng.nextGazeAt = 1e9;
    eng.gazeOffX = eng.gazeOffY = 0;
    var fb = new Fb();
    eng.render(fb);
    canvas.width = W;
    canvas.height = H;
    var ctx = canvas.getContext('2d');
    var img = ctx.createImageData(W, H);
    for (var i = 0; i < fb.d.length; i++) {
      var o = i * 4;
      if (fb.d[i]) { img.data[o] = LIT[0]; img.data[o + 1] = LIT[1]; img.data[o + 2] = LIT[2]; img.data[o + 3] = 255; }
    }
    ctx.putImageData(img, 0, 0);
  }

  // XBM frame for the firmware's MEDIA screen (1025-byte UDP packet: type + 1024).
  function toXbm(fb) {
    var out = new Uint8Array(1024);
    for (var y = 0; y < H; y++) {
      for (var x = 0; x < W; x++) {
        if (!fb.d[y * W + x]) continue;
        var byteIndex = y * 16 + (x >> 3);
        out[byteIndex] |= 1 << (x & 7);
      }
    }
    return out;
  }

  global.EGOFace = {
    W: W, H: H, MOUTH: MOUTH,
    Fb: Fb, FaceEngine: FaceEngine, View: View,
    thumbnail: thumbnail, toXbm: toXbm
  };
})(window);
