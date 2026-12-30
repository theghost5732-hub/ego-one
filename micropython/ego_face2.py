"""EGO One face engine v1.0.0 in MicroPython.

A port of `firmware/EGO_One_Alpha_v0_9_0/src/ego_faces.cpp`: 4x4 supersampled
coverage, ordered 4x4 Bayer dithering, springs, eyelids, saccades and breathing.

CPython runs this file unchanged (its float is double, MicroPython on ESP32 uses
single precision), which is how the port is measured against the C++ engine:
`tools/parity2.py` renders the same 50 presets and counts differing pixels.
"""

import math

W = 128
H = 64
FRAME_BYTES = W * H // 8
SS = 4
SS_OFF = (0.125, 0.375, 0.625, 0.875)
BAYER = (0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5)

M_NEUTRAL, M_FLAT, M_SMILE, M_SMALL_SMILE, M_FROWN, M_OPEN, M_GRIN, M_O_SHAPE, M_WAVE, M_SMIRK = range(10)

PF_HEART = 0x01
PF_CLOSED_HAPPY = 0x02
PF_WINK_LEFT = 0x04
PF_WINK_RIGHT = 0x08

# name, lidOpen, eyeWidth, gazeX, gazeY, browRaise, browAngle, squint, upperLid,
# pupil, mouthCurve, mouthOpen, mouthWidth, asym, flags, mouth
PRESETS = [
    ("neutral", 84, 26, 0, 0, 0, 0, 0, 0, 0, 0, 0, 16, 0, 0, M_NEUTRAL),
    ("happy", 74, 28, 0, -1, 4, 1, 2, 0, 2, 6, 1, 19, 0, 0, M_SMILE),
    ("very_happy", 62, 30, 0, -1, 6, 2, 3, 0, 3, 8, 2, 21, 1, 0, M_GRIN),
    ("excited", 100, 28, 0, -2, 7, 2, 0, 0, 5, 7, 3, 19, 1, 0, M_OPEN),
    ("delighted", 84, 28, 3, -1, 6, 2, 2, 0, 3, 7, 2, 19, 3, 0, M_GRIN),
    ("curious", 94, 24, 5, -1, 5, 3, 1, 0, 2, 4, 0, 16, 4, 0, M_SMALL_SMILE),
    ("very_curious", 100, 26, 7, -3, 7, 4, 0, 0, 4, 0, 3, 13, 5, 0, M_O_SHAPE),
    ("thinking", 62, 23, 4, -4, 2, -2, 2, 1, 0, 0, 0, 15, 2, 0, M_FLAT),
    ("deep_thinking", 46, 21, -4, -4, -1, -3, 4, 2, -2, -2, 0, 14, 1, 0, M_FLAT),
    ("listening", 98, 27, 0, 0, 4, 0, 0, 0, 3, 1, 0, 16, 0, 0, M_NEUTRAL),
    ("attentive", 96, 26, 2, -1, 5, 1, 1, 0, 2, 3, 0, 16, 1, 0, M_SMALL_SMILE),
    ("speaking", 84, 26, 0, 0, 1, 0, 0, 0, 0, 3, 3, 15, 0, 0, M_OPEN),
    ("whispering", 58, 22, 2, 1, 0, -1, 2, 1, -1, 2, 1, 12, 1, 0, M_O_SHAPE),
    ("confused", 74, 24, -5, 0, 6, 4, 1, 0, 0, -3, 0, 16, 6, 0, M_WAVE),
    ("very_confused", 54, 23, 5, 1, -3, -4, 4, 2, 2, 0, 2, 13, 7, 0, M_O_SHAPE),
    ("surprised", 100, 28, 0, -1, 8, 3, 0, 0, 6, 2, 3, 14, 0, 0, M_O_SHAPE),
    ("shocked", 100, 31, 0, 0, 9, 4, 0, 0, 7, 0, 4, 16, 0, 0, M_OPEN),
    ("sad", 58, 25, 0, 3, -6, -3, 3, 2, -2, -6, 0, 16, 1, 0, M_FROWN),
    ("very_sad", 40, 24, -1, 4, -8, -4, 5, 3, -3, -8, 0, 16, 2, 0, M_FROWN),
    ("worried", 66, 23, 0, 2, 4, 3, 3, 1, -1, -4, 0, 14, 2, 0, M_FROWN),
    ("concerned", 74, 24, -2, 1, 3, 2, 2, 1, -1, -3, 0, 15, 2, 0, M_WAVE),
    ("sleepy", 24, 26, 0, 3, -2, -1, 6, 4, -2, 0, 0, 13, 0, 0, M_NEUTRAL),
    ("very_sleepy", 8, 25, 0, 4, -4, -2, 8, 6, -2, -1, 0, 13, 0, 0, M_FLAT),
    ("waking_up", 48, 25, 0, 2, 3, 1, 3, 2, 2, 0, 2, 13, 0, 0, M_O_SHAPE),
    ("focused", 56, 29, 0, 0, -6, -5, 3, 2, 2, 0, 0, 14, 0, 0, M_FLAT),
    ("determined", 64, 29, 0, -1, -6, -6, 2, 1, 2, 2, 0, 16, 0, 0, M_FLAT),
    ("playful", 80, 26, 5, -1, 5, 2, 1, 0, 3, 6, 1, 17, 4, 0, M_SMILE),
    ("mischievous", 52, 27, 6, 1, -2, 3, 4, 2, 2, 5, 1, 16, 6, 0, M_SMIRK),
    ("shy", 48, 22, -5, 3, 2, 2, 3, 1, 0, 4, 0, 13, 3, 0, M_SMALL_SMILE),
    ("proud", 72, 28, 0, -3, 6, 1, 1, 0, 3, 7, 2, 19, 0, 0, M_GRIN),
    ("love", 84, 27, 0, 0, 4, 1, 1, 0, 4, 7, 1, 19, 0, PF_HEART, M_SMILE),
    ("grateful", 76, 25, 0, 2, 3, 1, 2, 0, 1, 6, 1, 16, 0, 0, M_SMILE),
    ("relieved", 66, 25, 0, 1, 2, 1, 3, 1, 1, 5, 0, 16, 0, 0, M_SMALL_SMILE),
    ("bored", 38, 27, 3, 2, -2, -1, 5, 3, -1, 0, 0, 14, 0, 0, M_FLAT),
    ("unimpressed", 46, 28, -3, 1, -4, -5, 4, 3, 0, -1, 0, 16, 0, 0, M_FLAT),
    ("annoyed", 58, 26, 0, 0, -5, -6, 3, 2, 1, -3, 0, 14, 0, 0, M_FROWN),
    ("angry", 62, 28, 0, 1, -8, -8, 3, 2, 2, -4, 0, 14, 0, 0, M_FROWN),
    ("furious", 54, 31, 0, 1, -9, -9, 3, 3, 3, 0, 4, 15, 1, 0, M_OPEN),
    ("suspicious", 50, 23, 6, 0, -3, 2, 4, 2, 1, 0, 0, 13, 5, 0, M_FLAT),
    ("skeptical", 52, 25, 5, 0, 3, 3, 3, 1, 1, -1, 0, 14, 7, 0, M_WAVE),
    ("embarrassed", 44, 23, -4, 3, 3, 2, 3, 1, 0, 4, 1, 14, 5, 0, M_SMALL_SMILE),
    ("nervous", 56, 23, -5, -1, 4, 2, 3, 1, 1, -2, 1, 14, 5, 0, M_WAVE),
    ("scared", 98, 25, 0, 2, 7, 4, 0, 0, 6, 2, 3, 13, 2, 0, M_O_SHAPE),
    ("tired", 36, 25, 1, 3, -3, -1, 6, 4, -2, -2, 0, 14, 1, 0, M_FROWN),
    ("calm", 86, 26, 0, 0, 1, 0, 1, 0, 0, 2, 0, 15, 0, 0, M_SMALL_SMILE),
    ("serious", 66, 23, 0, 0, -3, -4, 2, 1, 0, 0, 0, 14, 0, 0, M_FLAT),
    ("silly", 92, 25, -5, -2, 5, 3, 1, 0, 3, 5, 2, 14, 6, 0, M_O_SHAPE),
    ("laughing", 26, 28, 0, 1, 6, 2, 0, 0, 3, 8, 4, 22, 0, PF_CLOSED_HAPPY, M_GRIN),
    ("wink_left", 78, 27, 0, 0, 4, 1, 1, 0, 2, 6, 1, 16, 0, PF_WINK_LEFT, M_SMILE),
    ("wink_right", 78, 27, 0, 0, 4, 1, 1, 0, 2, 6, 1, 16, 0, PF_WINK_RIGHT, M_SMILE),
]

MOODS = ("BOOT", "IDLE", "LISTENING", "THINKING", "SPEAKING", "FOCUS", "MUSIC", "OFFLINE", "ERROR")
MOOD_EXPRESSION = {"BOOT": "curious", "IDLE": "calm", "LISTENING": "listening", "THINKING": "thinking",
                   "SPEAKING": "speaking", "FOCUS": "focused", "MUSIC": "happy", "OFFLINE": "concerned",
                   "ERROR": "worried"}
MOOD_BLINK_BASE = {"BOOT": 2600, "IDLE": 3500, "LISTENING": 2900, "THINKING": 4300, "SPEAKING": 3200,
                   "FOCUS": 5200, "MUSIC": 3100, "OFFLINE": 4200, "ERROR": 3000}


def clampf(v, lo, hi):
    return lo if v < lo else (hi if v > hi else v)


def lerpf(a, b, t):
    return a + (b - a) * t


def smooth01(t):
    t = clampf(t, 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def find_expression(name):
    for i, p in enumerate(PRESETS):
        if p[0] == name:
            return i
    return -1


class Canvas:
    def __init__(self):
        self.cov = [0] * (W * H)

    def clear(self):
        self.cov = [0] * (W * H)

    def _add(self, x, y, n):
        if n <= 0:
            return
        i = y * W + x
        v = self.cov[i] + n
        self.cov[i] = 16 if v > 16 else v

    def _sub(self, x, y, n):
        if n <= 0:
            return
        i = y * W + x
        v = self.cov[i] - n
        self.cov[i] = 0 if v < 0 else v

    def _raster(self, x0, y0, x1, y1, erase, inside):
        ix0 = int(math.floor(x0))
        iy0 = int(math.floor(y0))
        ix1 = int(math.ceil(x1))
        iy1 = int(math.ceil(y1))
        if ix0 < 0:
            ix0 = 0
        if iy0 < 0:
            iy0 = 0
        if ix1 > W - 1:
            ix1 = W - 1
        if iy1 > H - 1:
            iy1 = H - 1
        for y in range(iy0, iy1 + 1):
            for x in range(ix0, ix1 + 1):
                hits = 0
                for sy in range(SS):
                    py = y + SS_OFF[sy]
                    for sx in range(SS):
                        if inside(x + SS_OFF[sx], py):
                            hits += 1
                if erase:
                    self._sub(x, y, hits)
                else:
                    self._add(x, y, hits)

    def fill_ellipse(self, cx, cy, rx, ry, erase):
        if rx <= 0.0 or ry <= 0.0:
            return
        rx2 = rx * rx
        ry2 = ry * ry

        def inside(px, py):
            dx = px - cx
            dy = py - cy
            return (dx * dx) / rx2 + (dy * dy) / ry2 <= 1.0

        self._raster(cx - rx, cy - ry, cx + rx, cy + ry, erase, inside)

    def fill_lens(self, cx, cy, rx, upper, lower, erase):
        if rx <= 0.0:
            return
        top = upper if upper > 0.01 else 0.01
        bot = lower if lower > 0.01 else 0.01
        rx2 = rx * rx

        def inside(px, py):
            dx = px - cx
            dy = py - cy
            ry = top if dy < 0.0 else bot
            return (dx * dx) / rx2 + (dy * dy) / (ry * ry) <= 1.0

        self._raster(cx - rx, cy - top, cx + rx, cy + bot, erase, inside)

    def fill_circle(self, cx, cy, r, erase):
        self.fill_ellipse(cx, cy, r, r, erase)

    def fill_round_rect(self, x, y, w, h, r, erase):
        if w <= 0.0 or h <= 0.0:
            return
        rr = clampf(r, 0.0, 0.5 * (w if w < h else h))
        cx0 = x + rr
        cx1 = x + w - rr
        cy0 = y + rr
        cy1 = y + h - rr
        rr2 = rr * rr

        def inside(px, py):
            if px < x or px > x + w or py < y or py > y + h:
                return False
            qx = (cx0 - px) if px < cx0 else ((px - cx1) if px > cx1 else 0.0)
            qy = (cy0 - py) if py < cy0 else ((py - cy1) if py > cy1 else 0.0)
            return qx * qx + qy * qy <= rr2

        self._raster(x, y, x + w, y + h, erase, inside)

    def fill_polygon(self, pts, erase):
        count = len(pts) // 2
        if count < 3:
            return
        xs = pts[0::2]
        ys = pts[1::2]

        def inside(px, py):
            inside_flag = False
            j = count - 1
            for i in range(count):
                xi = xs[i]
                yi = ys[i]
                xj = xs[j]
                yj = ys[j]
                if ((yi > py) != (yj > py)) and (px < (xj - xi) * (py - yi) / (yj - yi) + xi):
                    inside_flag = not inside_flag
                j = i
            return inside_flag

        self._raster(min(xs), min(ys), max(xs), max(ys), erase, inside)

    def stroke_capsule(self, x0, y0, x1, y1, r, erase):
        if r <= 0.0:
            return
        dx = x1 - x0
        dy = y1 - y0
        len2 = dx * dx + dy * dy

        def inside(px, py):
            t = 0.0
            if len2 > 0.0001:
                t = ((px - x0) * dx + (py - y0) * dy) / len2
                t = clampf(t, 0.0, 1.0)
            qx = px - (x0 + dx * t)
            qy = py - (y0 + dy * t)
            return qx * qx + qy * qy <= r * r

        self._raster(min(x0, x1) - r, min(y0, y1) - r, max(x0, x1) + r, max(y0, y1) + r, erase, inside)

    def stroke_arc(self, cx, cy, rx, ry, a0, a1, thickness, erase):
        if rx <= 0.0 or ry <= 0.0 or thickness <= 0.0:
            return
        norm = thickness / (rx if rx < ry else ry)
        lo = a0 if a0 < a1 else a1
        hi = a1 if a0 < a1 else a0

        def inside(px, py):
            ux = (px - cx) / rx
            uy = (py - cy) / ry
            e = math.sqrt(ux * ux + uy * uy)
            if e < 1.0 - norm or e > 1.0 + norm:
                return False
            a = math.atan2(uy, ux)
            if a < 0.0:
                a += 6.28318530718
            return lo <= a <= hi

        ex = (rx if rx > ry else ry) + thickness
        self._raster(cx - ex, cy - ex, cx + ex, cy + ex, erase, inside)

    def fill_heart(self, cx, cy, r, erase):
        self.fill_circle(cx - r * 0.52, cy - r * 0.34, r * 0.60, erase)
        self.fill_circle(cx + r * 0.52, cy - r * 0.34, r * 0.60, erase)
        self.fill_polygon([cx - r * 1.02, cy - r * 0.18, cx + r * 1.02, cy - r * 0.18,
                           cx, cy + r * 1.05], erase)

    def compose(self):
        out = bytearray(FRAME_BYTES)
        for y in range(H):
            page = (y >> 3) * W
            bit = 1 << (y & 7)
            row = y * W
            brow = (y & 3) * 4
            for x in range(W):
                c = self.cov[row + x]
                if c >= 15:
                    on = True
                elif c <= 1:
                    on = False
                else:
                    on = c > BAYER[brow + (x & 3)]
                if on:
                    out[page + x] |= bit
        return out


PIVOT_X = 64.0
PIVOT_Y = 34.0
EYE_CY = 26.0
EYE_DX = 21.0
MOUTH_CY = 52.0
EYE_FULL_H = 24.0

PARAM_KEYS = ("lid_open", "eye_width", "gaze_x", "gaze_y", "brow_raise", "brow_angle", "squint",
              "upper_lid", "pupil", "mouth_curve", "mouth_open", "mouth_width", "asym")


def _params(**kw):
    p = dict((k, 0.0) for k in PARAM_KEYS)
    p.update(kw)
    return p


class Xf:
    __slots__ = ("sx", "sy", "bob")

    def __init__(self, sx, sy, bob):
        self.sx = sx
        self.sy = sy
        self.bob = bob

    def x(self, v):
        return PIVOT_X + (v - PIVOT_X) * self.sx

    def y(self, v):
        return PIVOT_Y + (v - PIVOT_Y) * self.sy + self.bob

    def w(self, v):
        return v * self.sx

    def h(self, v):
        return v * self.sy


def draw_one_eye(cv, xf, left_side, openness, half_w, pupil_scale, gx, gy, squint, upper_lid,
                 lid_slant, closed_happy, heart):
    cxw = PIVOT_X + (-EYE_DX if left_side else EYE_DX)
    cx = xf.x(cxw)
    cy = xf.y(EYE_CY)
    rx = xf.w(half_w)
    full = xf.h(EYE_FULL_H * 0.5)
    upper = full * openness * (1.0 - 0.55 * upper_lid)
    lower = full * openness * (1.0 - 0.55 * squint)

    if closed_happy:
        cv.stroke_capsule(cx - rx * 0.95, cy + xf.h(2.6), cx, cy - xf.h(3.4), 1.8, False)
        cv.stroke_capsule(cx, cy - xf.h(3.4), cx + rx * 0.95, cy + xf.h(2.6), 1.8, False)
        return
    if openness <= 0.09:
        cv.stroke_arc(cx, cy - xf.h(1.0), rx * 0.92, xf.h(2.6), 0.30, 2.84, 1.85, False)
        return
    if heart:
        cv.fill_heart(cx, cy, rx * 0.80, False)
        return

    cv.fill_lens(cx, cy, rx, upper, lower, False)

    if abs(lid_slant) > 1.3 and upper > xf.h(3.2):
        inner_x = cx + (rx if left_side else -rx)
        outer_x = cx + (-rx if left_side else rx)
        base_y = cy - upper * 0.58
        limit = upper * 0.55
        slant = clampf(lid_slant, -limit, limit)
        inner_y = base_y + slant
        outer_y = base_y - slant * 0.35
        pts = []
        for i in range(5):
            t = i / 4.0
            pts.append(lerpf(outer_x - 2.0, inner_x + 2.0, t))
            pts.append(lerpf(outer_y, inner_y, t) - math.sin(t * 3.14159265) * upper * 0.16)
        pts.extend([inner_x + 2.0, inner_y - 26.0, outer_x - 2.0, outer_y - 26.0])
        cv.fill_polygon(pts, True)

    max_pupil = upper if upper < lower else lower
    pr = xf.h(4.0) * pupil_scale
    if pr > max_pupil * 0.80:
        pr = max_pupil * 0.80
    if pr > 1.15:
        room_x = rx - pr - xf.w(1.6)
        room_y = max_pupil - pr - xf.h(1.0)
        px = cx + clampf(gx, -1.0, 1.0) * (room_x if room_x > 0.0 else 0.0)
        py = cy + clampf(gy, -1.0, 1.0) * (room_y if room_y > 0.0 else 0.0)
        cv.fill_circle(px, py, pr, True)
        cv.fill_circle(px - pr * 0.30, py - pr * 0.34, (pr * 0.26 if pr * 0.26 > 0.62 else 0.62), False)


def draw_brow(cv, xf, left_side, half_w, eye_upper, brow_raise, brow_angle):
    cxw = PIVOT_X + (-EYE_DX if left_side else EYE_DX)
    cx = xf.x(cxw)
    eye_top = xf.y(EYE_CY) - eye_upper
    base_y = eye_top - xf.h(5.2) - xf.h(brow_raise)
    min_y = eye_top - xf.h(2.6)
    if base_y > min_y:
        base_y = min_y
    half_brow = xf.w(half_w * 0.80)
    tilt = brow_angle * xf.h(3.4)
    inner_x = cx + (half_brow if left_side else -half_brow)
    outer_x = cx + (-half_brow if left_side else half_brow)
    inner_y = base_y - tilt
    outer_y = base_y + tilt * 0.42
    mid_x = (outer_x + inner_x) * 0.5
    mid_y = (outer_y + inner_y) * 0.5 - xf.h(0.4)
    cv.stroke_capsule(outer_x, outer_y, mid_x, mid_y, xf.h(1.6), False)
    cv.stroke_capsule(mid_x, mid_y, inner_x, inner_y, xf.h(1.3), False)


def draw_mouth(cv, xf, style, curve, open_amount, width_px):
    cx = xf.x(PIVOT_X)
    cy = xf.y(MOUTH_CY)
    half_w = xf.w(width_px * 0.62)
    c = abs(curve)
    if style == M_NEUTRAL:
        cv.stroke_capsule(cx - half_w * 0.62, cy, cx + half_w * 0.62, cy, xf.h(1.35), False)
    elif style == M_FLAT:
        cv.stroke_capsule(cx - half_w * 0.82, cy, cx + half_w * 0.82, cy, xf.h(1.20), False)
    elif style == M_SMILE:
        cv.stroke_arc(cx, cy - xf.h(1.0), half_w, xf.h(1.6 + 4.6 * c), 0.30, 2.84, xf.h(1.55), False)
    elif style == M_SMALL_SMILE:
        cv.stroke_arc(cx, cy - xf.h(0.4), half_w * 0.70, xf.h(1.0 + 2.2 * c), 0.45, 2.69,
                      xf.h(1.40), False)
    elif style == M_FROWN:
        ry = xf.h(1.4 + 3.8 * c)
        cv.stroke_arc(cx, cy + ry, half_w * 0.86, ry, 3.50, 5.93, xf.h(1.50), False)
    elif style == M_OPEN:
        cv.fill_ellipse(cx, cy, half_w * 0.60, xf.h(1.8 + 5.4 * open_amount), False)
    elif style == M_GRIN:
        h = xf.h(3.4 + 3.6 * open_amount)
        cv.fill_round_rect(cx - half_w, cy - h * 0.5, half_w * 2.0, h, xf.h(2.2), False)
        cv.stroke_capsule(cx - half_w * 0.66, cy - h * 0.16, cx + half_w * 0.66, cy - h * 0.16,
                          xf.h(0.85), True)
    elif style == M_O_SHAPE:
        ry = xf.h(2.7 + 3.2 * open_amount)
        rx = half_w * 0.34
        cv.fill_ellipse(cx, cy, rx, ry, False)
        cv.fill_ellipse(cx, cy, rx - xf.w(1.5), ry - xf.h(1.5), True)
    elif style == M_WAVE:
        rx = half_w * 0.46
        cv.stroke_arc(cx - rx * 0.95, cy + xf.h(1.3), rx, xf.h(1.7), 3.45, 5.98, xf.h(1.30), False)
        cv.stroke_arc(cx + rx * 0.95, cy - xf.h(1.3), rx, xf.h(1.7), 0.35, 2.79, xf.h(1.30), False)
    elif style == M_SMIRK:
        cv.stroke_arc(cx + half_w * 0.12, cy - xf.h(1.0), half_w * 0.78, xf.h(1.4 + 3.4 * c),
                      0.22, 2.05, xf.h(1.55), False)


class Engine:
    def __init__(self, now_ms=0, seed=0x9E3779B9):
        self.canvas = Canvas()
        self.reset(now_ms, seed)

    # --- rng ---------------------------------------------------------------
    def _next(self):
        x = self.rng & 0xFFFFFFFF
        x ^= (x << 13) & 0xFFFFFFFF
        x ^= x >> 17
        x ^= (x << 5) & 0xFFFFFFFF
        self.rng = x
        return x

    def _unit(self):
        return (self._next() >> 8) * (1.0 / 16777216.0)

    def _range(self, a, b):
        return a + (b - a) * self._unit()

    def _chance(self, p):
        return self._unit() < p

    # --- lifecycle ---------------------------------------------------------
    def reset(self, now_ms=0, seed=0x9E3779B9):
        self.rng = seed if seed else 0x9E3779B9
        self.expression = 0
        self.intensity = 100
        self.mood = "IDLE"
        self.speech_level = 0
        self.speech_until = 0
        self.manual_gaze_x = 0.0
        self.manual_gaze_y = 0.0
        self.manual_gaze_until = 0
        self.wink_left = False
        self.wink_right = False
        self.wink_until = 0
        self.expression_expires_at = 0
        self.base = _params()
        self.target = _params()
        self.cur = _params()
        self.vel = _params()
        self.squash = 1.0
        self.squash_vel = 0.0
        self.bob = 0.0
        self.wander_x = 0.0
        self.wander_vel_x = 0.0
        self.wander_target_x = 0.0
        self.wander_y = 0.0
        self.wander_vel_y = 0.0
        self.wander_target_y = 0.0
        self.micro_x = 0.0
        self.micro_y = 0.0
        self.squint_blip = 0.0
        self.squint_blip_vel = 0.0
        self.squint_blip_target = 0.0
        self.squint_blip_until = 0
        self.brow_blip = 0.0
        self.brow_blip_vel = 0.0
        self.brow_blip_target = 0.0
        self.brow_blip_until = 0
        self.breath_phase = 0.0
        self.blink_active = False
        self.blink_start = 0
        self.blink_duration = 0
        self.blink_amount = 0.0
        self.blink_second = False
        self.blink_next = 0
        self.last_update = now_ms
        self.next_wander_at = now_ms + 900
        self.next_micro_at = now_ms + 500
        self.mouth_style = M_NEUTRAL
        self.style_changed_at = now_ms
        self.initialised = True
        self.apply_preset()
        self.cur = dict(self.base)
        self.target = dict(self.base)
        self.vel = _params()
        self.next_squint_at = now_ms + int(self._range(6000.0, 12000.0))
        self.next_brow_at = now_ms + int(self._range(9000.0, 18000.0))
        self.blink_next = now_ms + int(self._range(700.0, 1800.0))

    def apply_preset(self):
        p = PRESETS[self.expression]
        n = PRESETS[0]
        a = clampf(self.intensity / 100.0, 0.0, 1.0)
        ai = smooth01(a)

        def mix(pv, nv):
            return nv + (pv - nv) * ai

        self.base["lid_open"] = clampf(mix(p[1], n[1]) / 100.0, 0.0, 1.0)
        self.base["eye_width"] = clampf(mix(p[2], n[2]), 14.0, 32.0)
        self.base["gaze_x"] = clampf(mix(p[3], n[3]) / 10.0, -1.0, 1.0)
        self.base["gaze_y"] = clampf(mix(p[4], n[4]) / 10.0, -1.0, 1.0)
        self.base["brow_raise"] = clampf(mix(p[5], n[5]) / 10.0 * 3.0, -3.6, 3.6)
        self.base["brow_angle"] = clampf(mix(p[6], n[6]) / 10.0, -1.0, 1.0)
        self.base["squint"] = clampf(mix(p[7], n[7]) / 10.0, 0.0, 1.0)
        self.base["upper_lid"] = clampf(mix(p[8], n[8]) / 10.0, 0.0, 1.0)
        self.base["pupil"] = clampf(1.0 + mix(p[9], n[9]) / 10.0 * 0.45, 0.6, 1.5)
        self.base["mouth_curve"] = clampf(mix(p[10], n[10]) / 10.0, -1.0, 1.0)
        self.base["mouth_open"] = clampf(mix(p[11], n[11]) / 10.0, 0.0, 1.0)
        self.base["mouth_width"] = clampf(mix(p[12], n[12]), 9.0, 26.0)
        self.base["asym"] = clampf(mix(p[13], n[13]) / 10.0, 0.0, 1.0)
        if ai > 0.15:
            if p[14] & PF_WINK_LEFT:
                self.wink_left = True
            if p[14] & PF_WINK_RIGHT:
                self.wink_right = True

    def set_expression(self, index):
        if index < 0 or index >= len(PRESETS):
            return False
        changed = index != self.expression
        self.expression = index
        self.expression_expires_at = 0
        self.wink_left = self.wink_right = False
        self.apply_preset()
        flags = PRESETS[index][14]
        if flags & PF_WINK_LEFT:
            self.wink_left = True
        if flags & PF_WINK_RIGHT:
            self.wink_right = True
        if self.wink_left or self.wink_right:
            self.wink_until = self.last_update + 900
            self.expression_expires_at = self.wink_until
        if changed:
            self.squash_vel -= 0.9
            self.next_wander_at = self.last_update + int(self._range(900.0, 2200.0))
        return True

    def set_expression_by_name(self, name):
        return self.set_expression(find_expression(name))

    def set_intensity(self, value):
        self.intensity = int(clampf(value, 0.0, 100.0))
        self.apply_preset()

    def set_mood(self, mood):
        self.mood = mood
        self.schedule_next_blink(self.last_update)

    def set_speech_level(self, level):
        self.speech_level = int(clampf(level, 0.0, 100.0))
        self.speech_until = self.last_update + 150

    def set_gaze(self, x, y):
        self.manual_gaze_x = clampf(x / 8.0, -1.0, 1.0)
        self.manual_gaze_y = clampf(y / 6.0, -1.0, 1.0)
        self.manual_gaze_until = self.last_update + 2400

    def blink_now(self, double_blink=False):
        self.start_blink(self.last_update, 200)
        self.blink_second = double_blink
        self.blink_next = self.last_update + 4000

    def wink(self, left_side):
        if left_side:
            self.wink_left = True
        else:
            self.wink_right = True
        self.wink_until = self.last_update + 900

    def schedule_next_blink(self, now):
        base = MOOD_BLINK_BASE.get(self.mood, 3500)
        sleepy = 1.8 if self.target["lid_open"] < 0.42 else 1.0
        interval = int(base * self._range(0.55, 1.65) * sleepy)
        if interval < 900:
            interval = 900
        self.blink_next = now + interval

    def start_blink(self, now, duration):
        self.blink_active = True
        self.blink_start = now
        self.blink_duration = duration
        self.squash_vel -= 0.45

    @staticmethod
    def blink_curve(p):
        if p < 0.36:
            return smooth01(p / 0.36)
        if p < 0.56:
            return 1.0
        return 1.0 - smooth01((p - 0.56) / 0.44)

    def _spring(self, key, target, k, d, h):
        acc = (target - self.cur[key]) * k - self.vel[key] * d
        self.vel[key] += acc * h
        self.cur[key] += self.vel[key] * h

    def update(self, now_ms):
        dt = (now_ms - self.last_update) * 0.001
        if dt > 0.09:
            dt = 0.09
        if dt < 0.001:
            dt = 0.001
        self.last_update = now_ms

        if self.speech_level != 0 and now_ms >= self.speech_until:
            self.speech_level = 0
        if self.expression_expires_at != 0 and now_ms >= self.expression_expires_at:
            self.expression_expires_at = 0
            self.wink_left = self.wink_right = False
            self.set_expression_by_name(MOOD_EXPRESSION.get(self.mood, "calm"))
        if (self.wink_left or self.wink_right) and now_ms >= self.wink_until:
            self.wink_left = self.wink_right = False

        if not self.blink_active and now_ms >= self.blink_next:
            duration = 220
            if self.target["lid_open"] < 0.42 and self._chance(0.35):
                duration = 420
            elif self._chance(0.06):
                duration = 360
            self.start_blink(now_ms, duration)
            self.blink_second = self._chance(0.08)
        if self.blink_active:
            elapsed = now_ms - self.blink_start
            if elapsed >= self.blink_duration:
                self.blink_active = False
                self.blink_amount = 0.0
                if self.blink_second:
                    self.blink_second = False
                    self.blink_next = now_ms + int(self._range(130.0, 240.0))
                else:
                    self.schedule_next_blink(now_ms)
            else:
                self.blink_amount = self.blink_curve(elapsed / float(self.blink_duration))

        if now_ms >= self.next_wander_at:
            lively = self.mood in ("IDLE", "MUSIC", "LISTENING")
            if lively:
                if self._chance(0.16):
                    self.wander_target_x = self._range(-0.62, 0.62)
                    self.wander_target_y = self._range(-0.32, 0.36)
                else:
                    self.wander_target_x = self._range(-0.26, 0.26)
                    self.wander_target_y = self._range(-0.18, 0.20)
            else:
                self.wander_target_x = 0.0
                self.wander_target_y = 0.0
            self.next_wander_at = now_ms + int(self._range(1600.0, 3900.0))
        if now_ms >= self.next_micro_at:
            self.micro_x = self._range(-0.045, 0.045)
            self.micro_y = self._range(-0.03, 0.03)
            self.next_micro_at = now_ms + int(self._range(650.0, 1750.0))
        if now_ms >= self.next_squint_at:
            self.squint_blip_target = self._range(0.12, 0.3)
            self.squint_blip_until = now_ms + 240
            self.next_squint_at = now_ms + int(self._range(7000.0, 16000.0))
        if self.squint_blip_until != 0 and now_ms >= self.squint_blip_until:
            self.squint_blip_target = 0.0
            self.squint_blip_until = 0
        if now_ms >= self.next_brow_at:
            self.brow_blip_target = self._range(0.5, 1.6)
            self.brow_blip_until = now_ms + 300
            self.next_brow_at = now_ms + int(self._range(9000.0, 20000.0))
        if self.brow_blip_until != 0 and now_ms >= self.brow_blip_until:
            self.brow_blip_target = 0.0
            self.brow_blip_until = 0

        self.breath_phase += dt
        self.bob = 0.55 * math.sin(self.breath_phase * 6.28318530718 / 4.6)

        t = dict(self.base)
        manual = self.manual_gaze_until != 0 and self.manual_gaze_until > now_ms
        if manual:
            t["gaze_x"] = self.manual_gaze_x
            t["gaze_y"] = self.manual_gaze_y
            self.wander_target_x = 0.0
            self.wander_target_y = 0.0
        else:
            t["gaze_x"] = clampf(self.base["gaze_x"] + self.wander_x + self.micro_x, -1.0, 1.0)
            t["gaze_y"] = clampf(self.base["gaze_y"] + self.wander_y + self.micro_y, -1.0, 1.0)
        t["squint"] = clampf(self.base["squint"] + self.squint_blip, 0.0, 1.0)
        t["brow_raise"] = clampf(self.base["brow_raise"] + self.brow_blip, -4.5, 4.5)
        if self.mood == "SPEAKING" and self.speech_level > 0:
            s = self.speech_level / 100.0
            t["mouth_open"] = clampf(self.base["mouth_open"] + s * 0.95, 0.0, 1.0)
            t["mouth_curve"] = clampf(self.base["mouth_curve"] + s * 0.15, -1.0, 1.0)
            t["eye_width"] = clampf(self.base["eye_width"] + s * 1.5, 14.0, 32.0)
        self.target = t

        steps = int(math.ceil(dt / 0.016))
        if steps < 1:
            steps = 1
        if steps > 6:
            steps = 6
        h = dt / steps
        for _ in range(steps):
            for key in PARAM_KEYS:
                k = 330.0
                d = 34.0
                if key in ("gaze_x", "gaze_y"):
                    k *= 1.35
                    d *= 1.15
                self._spring(key, t[key], k, d, h)
            self._spring_scalar("wander_x", self.wander_target_x, 900.0, 52.0, h)
            self._spring_scalar("wander_y", self.wander_target_y, 900.0, 52.0, h)
            self._spring_scalar("squint_blip", self.squint_blip_target, 300.0, 32.0, h)
            self._spring_scalar("brow_blip", self.brow_blip_target, 260.0, 30.0, h)
            acc = (1.0 - self.squash) * 250.0 - self.squash_vel * 24.0
            self.squash_vel += acc * h
            self.squash += self.squash_vel * h

        c = self.cur
        c["lid_open"] = clampf(c["lid_open"], 0.0, 1.0)
        c["gaze_x"] = clampf(c["gaze_x"], -1.05, 1.05)
        c["gaze_y"] = clampf(c["gaze_y"], -1.05, 1.05)
        c["squint"] = clampf(c["squint"], 0.0, 1.0)
        c["upper_lid"] = clampf(c["upper_lid"], 0.0, 1.0)
        c["brow_angle"] = clampf(c["brow_angle"], -1.1, 1.1)
        c["pupil"] = clampf(c["pupil"], 0.55, 1.55)
        c["mouth_curve"] = clampf(c["mouth_curve"], -1.0, 1.0)
        c["mouth_open"] = clampf(c["mouth_open"], 0.0, 1.0)
        c["mouth_width"] = clampf(c["mouth_width"], 8.0, 27.0)
        c["eye_width"] = clampf(c["eye_width"], 13.0, 33.0)
        c["asym"] = clampf(c["asym"], 0.0, 1.0)
        c["lid_open"] = clampf(c["lid_open"] * (1.0 - self.blink_amount), 0.0, 1.0)

        style = PRESETS[self.expression][15]
        if self.mood == "SPEAKING" and self.speech_level > 55:
            style = M_OPEN
        if style != self.mouth_style and now_ms - self.style_changed_at >= 110:
            self.mouth_style = style
            self.style_changed_at = now_ms

    def _spring_scalar(self, name, target, k, d, h):
        # Attribute names follow the C++ order: wander_vel_x, squint_blip_vel...
        vel_name = name.replace("_x", "_vel_x").replace("_y", "_vel_y") if name.startswith("wander") else name + "_vel"
        acc = (target - getattr(self, name)) * k - getattr(self, vel_name) * d
        setattr(self, vel_name, getattr(self, vel_name) + acc * h)
        setattr(self, name, getattr(self, name) + getattr(self, vel_name) * h)

    def render(self, now_ms=0):
        if not self.initialised:
            self.update(now_ms)
        self.canvas.clear()

        breath = self.bob / 0.55
        squash = clampf(self.squash, 0.86, 1.14) * (1.0 + 0.010 * breath)
        xf = Xf(1.0 / math.sqrt(squash), squash, self.bob)

        p = PRESETS[self.expression]
        strong = self.intensity > 15
        heart = strong and (p[14] & PF_HEART) != 0
        closed_happy = strong and (p[14] & PF_CLOSED_HAPPY) != 0

        cur = self.cur
        open_l = cur["lid_open"]
        open_r = cur["lid_open"]
        if cur["asym"] > 0.01:
            open_l *= 1.0 - 0.22 * cur["asym"]
            open_r *= 1.0 + 0.10 * cur["asym"]
        if self.wink_left:
            open_l = 0.0
        if self.wink_right:
            open_r = 0.0

        half_w = cur["eye_width"] * 0.5
        full_half = EYE_FULL_H * 0.5
        upper_l = full_half * open_l * (1.0 - 0.55 * cur["upper_lid"])
        upper_r = full_half * open_r * (1.0 - 0.55 * cur["upper_lid"])
        slant = -cur["brow_angle"] * xf.h(3.2)

        draw_one_eye(self.canvas, xf, True, open_l, half_w, cur["pupil"], cur["gaze_x"], cur["gaze_y"],
                     cur["squint"], cur["upper_lid"], slant, closed_happy, heart)
        draw_one_eye(self.canvas, xf, False, open_r, half_w, cur["pupil"], cur["gaze_x"], cur["gaze_y"],
                     cur["squint"], cur["upper_lid"], slant, closed_happy, heart)
        draw_brow(self.canvas, xf, True, half_w, xf.h(upper_l), cur["brow_raise"], cur["brow_angle"])
        draw_brow(self.canvas, xf, False, half_w, xf.h(upper_r), cur["brow_raise"], cur["brow_angle"])
        draw_mouth(self.canvas, xf, self.mouth_style, cur["mouth_curve"], cur["mouth_open"],
                   cur["mouth_width"])
        return self.canvas.compose()
