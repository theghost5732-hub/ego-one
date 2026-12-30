"""EGO One face engine in MicroPython.

The same code runs on an ESP32 (MicroPython's `framebuf` module draws) and on
CPython (a pure-Python framebuffer shim with the same tiny API), so behaviour can
be tested and rendered to PNG on a laptop before it is flashed.

Tuning from the REPL is the point of this port: nothing here needs a compile.

    >>> import ego_face
    >>> face = ego_face.Face()
    >>> face.set_expression_by_name("silly")
    >>> face.set_intensity(60)
    >>> face.tick(1000)
"""

try:  # MicroPython
    import framebuf as _framebuf
except ImportError:  # CPython: use the shim below
    _framebuf = None

WIDTH = 128
HEIGHT = 64
PAGES = HEIGHT // 8
BLINK_DURATION_MS = 220
WINK_DURATION_MS = 950
MANUAL_GAZE_HOLD_MS = 2400
GAZE_MIN_INTERVAL_MS = 1800
GAZE_MAX_INTERVAL_MS = 4200
DISPLAY_FPS_MS = 33

MOUTH_NEUTRAL = 0
MOUTH_SMILE = 1
MOUTH_FROWN = 2
MOUTH_OPEN = 3
MOUTH_GRIN = 4
MOUTH_O_SHAPE = 5
MOUTH_SMALL_SMILE = 6
MOUTH_FLAT = 7
MOUTH_WAVE = 8

# name, openness, eye_width, gaze_x, gaze_y, brow, asymmetry, mouth, mouth_amount
EXPRESSIONS = [
    ("neutral", 22, 24, 0, 0, 0, 0, MOUTH_NEUTRAL, 0),
    ("happy", 20, 27, 0, -1, 3, 0, MOUTH_SMILE, 5),
    ("very_happy", 16, 29, 0, -1, 4, 0, MOUTH_GRIN, 5),
    ("excited", 28, 27, 0, -2, 3, 0, MOUTH_OPEN, 4),
    ("delighted", 24, 26, 2, -1, 3, 2, MOUTH_GRIN, 4),
    ("curious", 25, 22, 4, -1, 2, 5, MOUTH_SMALL_SMILE, 2),
    ("very_curious", 29, 24, 5, -3, 3, 7, MOUTH_O_SHAPE, 3),
    ("thinking", 16, 22, 3, -4, -2, 0, MOUTH_FLAT, 0),
    ("deep_thinking", 12, 20, -3, -4, -3, 0, MOUTH_FLAT, -2),
    ("listening", 27, 26, 0, 0, 2, 0, MOUTH_NEUTRAL, 0),
    ("attentive", 26, 25, 2, -1, 3, 0, MOUTH_SMALL_SMILE, 2),
    ("speaking", 22, 24, 0, 0, 0, 0, MOUTH_OPEN, 3),
    ("whispering", 17, 21, 2, 1, -1, 0, MOUTH_O_SHAPE, 1),
    ("confused", 20, 23, -4, 0, 3, 7, MOUTH_WAVE, -3),
    ("very_confused", 14, 22, 4, 1, -4, 7, MOUTH_O_SHAPE, 2),
    ("surprised", 30, 26, 0, -1, 4, 0, MOUTH_O_SHAPE, 5),
    ("shocked", 30, 29, 0, 0, 4, 0, MOUTH_OPEN, 5),
    ("sad", 15, 24, 0, 3, -4, 0, MOUTH_FROWN, -4),
    ("very_sad", 9, 23, -1, 4, -4, 1, MOUTH_FROWN, -5),
    ("worried", 17, 22, 0, 2, 3, 3, MOUTH_FROWN, -3),
    ("concerned", 19, 23, -2, 1, 2, 2, MOUTH_WAVE, -2),
    ("sleepy", 8, 25, 0, 3, -1, 0, MOUTH_NEUTRAL, 0),
    ("very_sleepy", 5, 24, 0, 4, -2, 0, MOUTH_FLAT, -1),
    ("waking_up", 13, 24, 0, 2, 2, 0, MOUTH_O_SHAPE, 2),
    ("focused", 13, 28, 0, 0, -4, 0, MOUTH_FLAT, 0),
    ("determined", 15, 28, 0, -1, -4, 0, MOUTH_FLAT, 2),
    ("playful", 21, 25, 4, -1, 3, 7, MOUTH_SMILE, 4),
    ("mischievous", 14, 26, 5, 1, -2, 6, MOUTH_SMALL_SMILE, 5),
    ("shy", 13, 21, -4, 3, 1, 3, MOUTH_SMALL_SMILE, 2),
    ("proud", 18, 27, 0, -3, 4, 0, MOUTH_GRIN, 4),
    ("love", 24, 26, 0, 0, 2, 0, MOUTH_SMILE, 5),
    ("grateful", 20, 24, 0, 2, 2, 0, MOUTH_SMILE, 4),
    ("relieved", 18, 24, 0, 1, 1, 0, MOUTH_SMALL_SMILE, 3),
    ("bored", 9, 26, 3, 2, -1, 0, MOUTH_FLAT, 0),
    ("unimpressed", 10, 27, -3, 1, -3, 0, MOUTH_FLAT, -1),
    ("annoyed", 13, 25, 0, 0, -3, 0, MOUTH_FROWN, -2),
    ("angry", 12, 27, 0, 1, -4, 0, MOUTH_FROWN, -4),
    ("furious", 10, 29, 0, 1, -4, 1, MOUTH_OPEN, 5),
    ("suspicious", 12, 22, 5, 0, -2, 6, MOUTH_FLAT, -1),
    ("skeptical", 16, 24, 4, 0, 2, 7, MOUTH_WAVE, -1),
    ("embarrassed", 13, 22, -3, 3, 2, 5, MOUTH_SMALL_SMILE, 3),
    ("nervous", 16, 22, -4, -1, 3, 5, MOUTH_WAVE, -3),
    ("scared", 28, 24, 0, 2, 4, 2, MOUTH_O_SHAPE, 4),
    ("tired", 9, 24, 1, 3, -2, 0, MOUTH_FROWN, -1),
    ("calm", 20, 25, 0, 0, 0, 0, MOUTH_SMALL_SMILE, 2),
    ("serious", 17, 22, 0, 0, -2, 0, MOUTH_FLAT, 0),
    ("silly", 24, 24, -4, -2, 3, 7, MOUTH_O_SHAPE, 3),
    ("laughing", 8, 27, 0, 1, 3, 0, MOUTH_GRIN, 5),
    ("wink_left", 24, 26, 0, 0, 2, 0, MOUTH_SMILE, 3),
    ("wink_right", 24, 26, 0, 0, 2, 0, MOUTH_SMILE, 3),
]

STATE_EXPRESSION = {
    "BOOTING": "curious", "IDLE": "calm", "LISTENING": "listening",
    "THINKING": "thinking", "SPEAKING": "speaking", "FOCUS": "focused",
    "MUSIC": "happy", "OFFLINE": "concerned", "ERROR": "worried",
}
STATE_INTENSITY = {
    "BOOTING": 100, "IDLE": 82, "LISTENING": 92, "THINKING": 92, "SPEAKING": 100,
    "FOCUS": 88, "MUSIC": 100, "OFFLINE": 90, "ERROR": 100,
}


def find_expression(name):
    for i, preset in enumerate(EXPRESSIONS):
        if preset[0] == name:
            return i
    return -1


class CpuFrame:
    """A framebuffer with the slice of the `framebuf` API this engine uses.

    Bit layout matches framebuf.MONO_VLSB and the SSD1306: 8 pages of 128 bytes,
    bit 0 of each byte is the top row of that page.
    """

    def __init__(self, buffer, width, height):
        self.buffer = buffer
        self.width = width
        self.height = height

    def fill(self, color):
        value = 0xFF if color else 0x00
        for i in range(len(self.buffer)):
            self.buffer[i] = value

    def pixel(self, x, y, color=None):
        if x < 0 or y < 0 or x >= self.width or y >= self.height:
            return None
        index = (y // 8) * self.width + x
        bit = 1 << (y % 8)
        if color is None:
            return 1 if self.buffer[index] & bit else 0
        if color:
            self.buffer[index] |= bit
        else:
            self.buffer[index] &= 0xFF ^ bit
        return None

    def hline(self, x, y, w, color):
        for i in range(w):
            self.pixel(x + i, y, color)

    def vline(self, x, y, h, color):
        for i in range(h):
            self.pixel(x, y + i, color)

    def line(self, x0, y0, x1, y1, color):
        dx = abs(x1 - x0)
        dy = -abs(y1 - y0)
        sx = 1 if x0 < x1 else -1
        sy = 1 if y0 < y1 else -1
        err = dx + dy
        while True:
            self.pixel(x0, y0, color)
            if x0 == x1 and y0 == y1:
                break
            e2 = 2 * err
            if e2 >= dy:
                err += dy
                x0 += sx
            if e2 <= dx:
                err += dx
                y0 += sy

    def fill_rect(self, x, y, w, h, color):
        for row in range(h):
            self.hline(x, y + row, w, color)


def new_framebuffer():
    """A framebuffer for this display: hardware on MicroPython, shim on CPython."""
    buffer = bytearray(WIDTH * PAGES)
    if _framebuf is not None:
        return _framebuf.FrameBuffer(buffer, WIDTH, HEIGHT, _framebuf.MONO_VLSB)
    return CpuFrame(buffer, WIDTH, HEIGHT)


def _isqrt(n):
    if n <= 0:
        return 0
    x = n
    y = (x + 1) // 2
    while y < x:
        x = y
        y = (x + n // x) // 2
    return x


def _clamp(value, low, high):
    if low > high:
        return high  # Arduino constrain(): the high bound wins
    return low if value < low else (high if value > high else value)


def _hline(fb, x, y, w, color):
    fb.hline(x, y, w, color)


def disc(fb, cx, cy, r, color):
    if r < 0:
        return
    for dy in range(-r, r + 1):
        span = _isqrt(r * r - dy * dy)
        fb.hline(cx - span, cy + dy, 2 * span + 1, color)


def circle(fb, cx, cy, r, color):
    if r < 0:
        return
    x, y, err = r, 0, 1 - r
    while x >= y:
        for px, py in ((x, y), (y, x), (-y, x), (-x, y), (-x, -y), (-y, -x), (y, -x), (x, -y)):
            fb.pixel(cx + px, cy + py, color)
        y += 1
        if err < 0:
            err += 2 * y + 1
        else:
            x -= 1
            err += 2 * (y - x) + 1


def rbox(fb, x, y, w, h, radius, color):
    if w <= 0 or h <= 0:
        return
    r = _clamp(radius, 0, min(w, h) // 2)
    for row in range(h):
        if row < r:
            dy = r - row
        elif row >= h - r:
            dy = row - (h - r) + 1
        else:
            dy = 0
        inset = 0 if dy == 0 else r - _isqrt(max(0, r * r - dy * dy))
        fb.hline(x + inset, y + row, w - 2 * inset, color)


def half_ellipse(fb, cx, cy, rx, ry, upper, color):
    if rx <= 0 or ry <= 0:
        return
    steps = max(16, 4 * (rx + ry))
    last = None
    for i in range(steps + 1):
        angle = 3.141592653589793 * i / steps
        x = cx + int(round(rx * _cos(angle)))
        dy = int(round(ry * _sin(angle)))
        y = cy - dy if upper else cy + dy
        if last is not None:
            fb.line(last[0], last[1], x, y, color)
        last = (x, y)


def _cos(angle):
    # Chebyshev-free: MicroPython has math.cos, but this module also runs where
    # only the essentials exist. math is present everywhere, so use it.
    import math
    return math.cos(angle)


def _sin(angle):
    import math
    return math.sin(angle)


def _draw_heart(fb, cx, cy, r, color=1):
    disc(fb, cx - r, cy - r // 2, r, color)
    disc(fb, cx + r, cy - r // 2, r, color)
    top = cy - r // 2
    bottom = cy + 2 * r
    for y in range(top, bottom + 1):
        t = y - top
        span = int(round(2.0 * r * (1.0 - t / float(2 * r + r // 2))))
        if span >= 0:
            fb.hline(cx - span, y, 2 * span + 1, color)


def _draw_eye(fb, x, y, w, h, gx, gy, brow, closed, preset_name):
    if closed:
        fb.hline(x + 2, y + h // 2, w - 4, 1)
        fb.hline(x + 5, y + h // 2 + 2, w - 10, 1)
        return
    if preset_name == "love":
        _draw_heart(fb, x + w // 2, y + h // 2, 5)
        if brow:
            fb.line(x + 2, y - 3 + brow, x + w - 2, y - 3 - brow, 1)
        return
    radius = min(w, h) // 2
    rbox(fb, x, y, w, h, radius, 1)
    pupil_r = 2 if h < 13 else 4
    px = x + w // 2 + gx
    py = y + h // 2 + gy
    px = _clamp(px, x + pupil_r + 2, x + w - pupil_r - 2)
    py = _clamp(py, y + pupil_r + 1, y + h - pupil_r - 1)
    disc(fb, px, py, pupil_r, 0)
    if brow:
        fb.line(x + 2, y - 3 + brow, x + w - 2, y - 3 - brow, 1)


def draw_mouth(fb, style, amount):
    cx, cy = 64, 54
    width = 8 + abs(amount) * 2
    if style == MOUTH_NEUTRAL:
        fb.hline(cx - width // 2 + 2, cy, width - 4, 1)
    elif style == MOUTH_FLAT:
        fb.hline(cx - width // 2 - 1, cy, width + 2, 1)
    elif style == MOUTH_SMILE:
        half_ellipse(fb, cx, cy - 1, width // 2 + 1, max(3, 2 + amount), False, 1)
    elif style == MOUTH_SMALL_SMILE:
        half_ellipse(fb, cx, cy - 1, width // 2 - 1, max(2, 1 + amount // 2), False, 1)
    elif style == MOUTH_FROWN:
        ry = max(2, abs(amount))
        half_ellipse(fb, cx, cy + 2 + ry, width // 2 + 1, ry, True, 1)
    elif style == MOUTH_OPEN:
        rx, ry = max(3, width // 3), max(3, 2 + abs(amount))
        for dy in range(-ry, ry + 1):
            k = 1.0 - float(dy * dy) / float(ry * ry)
            span = int(round(rx * (k if k > 0 else 0.0) ** 0.5))
            fb.hline(cx - span, cy + dy, 2 * span + 1, 1)
    elif style == MOUTH_O_SHAPE:
        circle(fb, cx, cy, max(3, 3 + abs(amount) // 2), 1)
    elif style == MOUTH_GRIN:
        rbox(fb, cx - width // 2, cy - 3, width, 7, 3, 1)
        fb.hline(cx - width // 2 + 2, cy - 1, width - 4, 0)
    elif style == MOUTH_WAVE:
        rx = max(3, width // 4)
        half_ellipse(fb, cx - rx, cy + 2, rx, 2, True, 1)
        half_ellipse(fb, cx + rx, cy - 2, rx, 2, False, 1)


def draw_face(fb, preset, frame, blink):
    """Render one frame. `preset` is an EXPRESSIONS tuple, `frame` a dict of floats."""
    name = preset[0]
    eye_h = _clamp(int(round(frame["openness"])), 5, 30)
    eye_w = _clamp(int(round(frame["eye_width"])), 17, 29)
    asym = int(round(frame["asymmetry"] * 0.35))
    left_h = _clamp(eye_h - asym, 5, 30)
    right_h = _clamp(eye_h + asym, 5, 30)
    if name == "wink_left":
        left_h = 5
    if name == "wink_right":
        right_h = 5
    if blink:
        left_h = min(left_h, 5)
        right_h = min(right_h, 5)

    left_x = 20
    right_x = WIDTH - 20 - eye_w
    left_y = 27 - left_h // 2
    right_y = 27 - right_h // 2
    gx = int(round(frame["gaze_x"]))
    gy = int(round(frame["gaze_y"]))
    brow = int(round(frame["brow"]))

    _draw_eye(fb, left_x, left_y, eye_w, left_h, gx, gy, brow,
              (blink and left_h <= 5) or name == "wink_left", name)
    _draw_eye(fb, right_x, right_y, eye_w, right_h, gx, gy, -brow,
              (blink and right_h <= 5) or name == "wink_right", name)
    draw_mouth(fb, frame["mouth"], int(round(frame["mouth_amount"])))


class Face:
    """Stateful face: expression, eased animation, blinking, gaze, speech mouth."""

    def __init__(self, seed=0x12345678):
        self.rng = seed or 0x9E3779B9
        self.state = "BOOTING"
        self.expression = 0
        self.intensity = 100
        self.current = {"openness": 25.0, "eye_width": 25.0, "gaze_x": 0.0, "gaze_y": 0.0,
                        "brow": 0.0, "asymmetry": 0.0, "mouth_amount": 0.0, "mouth": MOUTH_NEUTRAL}
        self.target = dict(self.current)
        self.speech_level = 0
        self.blink_active = False
        self.gaze_offset_x = 0.0
        self.gaze_offset_y = 0.0
        self.gaze_target_x = 0.0
        self.gaze_target_y = 0.0
        self.blink_started_ms = 0
        self.next_blink_ms = 0
        self.transition_started_ms = 0
        self.expression_expires_ms = 0
        self.speech_until_ms = 0
        self.next_gaze_ms = 0
        self.manual_gaze_until_ms = 0
        self.last_ms = 0
        self.set_state("BOOTING")

    # --- rng -----------------------------------------------------------
    def _next_u32(self):
        x = self.rng & 0xFFFFFFFF
        x ^= (x << 13) & 0xFFFFFFFF
        x ^= x >> 17
        x ^= (x << 5) & 0xFFFFFFFF
        self.rng = x
        return x

    def _range(self, lo, hi):
        if hi <= lo:
            return lo
        return lo + self._next_u32() % (hi - lo)

    # --- expression ----------------------------------------------------
    def _apply_preset(self):
        p = EXPRESSIONS[self.expression]
        n = EXPRESSIONS[0]
        amount = self.intensity / 100.0
        self.target["openness"] = n[1] + (p[1] - n[1]) * amount
        self.target["eye_width"] = n[2] + (p[2] - n[2]) * amount
        self.target["gaze_x"] = p[3] * amount
        self.target["gaze_y"] = p[4] * amount
        self.target["brow"] = p[5] * amount
        self.target["asymmetry"] = p[6] * amount
        self.target["mouth"] = MOUTH_NEUTRAL if amount < 0.12 else p[7]
        self.target["mouth_amount"] = p[8] * amount

    def set_state(self, state):
        self.state = state
        self.intensity = STATE_INTENSITY.get(state, 100)
        index = find_expression(STATE_EXPRESSION.get(state, "calm"))
        self.expression = index if index >= 0 else 0
        self.expression_expires_ms = 0
        self._apply_preset()
        self.transition_started_ms = self.last_ms
        self.next_blink_ms = self.last_ms + self._range(2600, 5200)
        self.next_gaze_ms = self.last_ms + self._range(GAZE_MIN_INTERVAL_MS, GAZE_MAX_INTERVAL_MS + 1)

    def set_expression(self, index):
        if index < 0 or index >= len(EXPRESSIONS):
            return False
        self.expression = index
        self._apply_preset()
        self.transition_started_ms = self.last_ms
        self.expression_expires_ms = 0
        if EXPRESSIONS[index][0] in ("wink_left", "wink_right"):
            self.expression_expires_ms = self.last_ms + WINK_DURATION_MS
        return True

    def set_expression_by_name(self, name):
        return self.set_expression(find_expression(name))

    def set_intensity(self, intensity):
        self.intensity = _clamp(intensity, 0, 100)
        self._apply_preset()
        self.transition_started_ms = self.last_ms

    def set_gaze(self, x, y):
        self.gaze_target_x = float(_clamp(x, -8, 8))
        self.gaze_target_y = float(_clamp(y, -6, 6))
        self.manual_gaze_until_ms = self.last_ms + MANUAL_GAZE_HOLD_MS

    def set_level(self, level):
        self.speech_level = _clamp(level, 0, 100)
        self.speech_until_ms = self.last_ms + 220

    # --- animation -----------------------------------------------------
    def _ease(self, key, factor):
        self.current[key] += (self.target[key] - self.current[key]) * factor

    def tick(self, now_ms):
        dt = now_ms - self.last_ms
        self.last_ms = now_ms
        if dt <= 0:
            dt = DISPLAY_FPS_MS
        if dt > 100:
            dt = 100
        import math
        factor = 1.0 - math.exp(-dt / 180.0)
        for key in ("openness", "eye_width", "gaze_x", "gaze_y", "brow", "asymmetry", "mouth_amount"):
            self._ease(key, factor)
        if now_ms - self.transition_started_ms >= 105:
            self.current["mouth"] = self.target["mouth"]

        if self.expression_expires_ms and now_ms >= self.expression_expires_ms:
            self.expression_expires_ms = 0
            restore = STATE_EXPRESSION.get(self.state, "calm")
            if self.state not in ("LISTENING", "THINKING", "SPEAKING", "FOCUS", "MUSIC"):
                restore = "calm"
            index = find_expression(restore)
            self.expression = index if index >= 0 else 0
            self._apply_preset()
            self.transition_started_ms = now_ms

        if (self.state == "IDLE" and now_ms >= self.manual_gaze_until_ms
                and now_ms >= self.next_gaze_ms):
            self.gaze_target_x = float(self._range(0, 7) - 3)
            self.gaze_target_y = float(self._range(0, 5) - 2)
            self.next_gaze_ms = now_ms + self._range(GAZE_MIN_INTERVAL_MS, GAZE_MAX_INTERVAL_MS + 1)
        if now_ms >= self.manual_gaze_until_ms and self.state != "IDLE":
            self.gaze_target_x = 0.0
            self.gaze_target_y = 0.0
        self.gaze_offset_x += (self.gaze_target_x - self.gaze_offset_x) * (factor * 0.75)
        self.gaze_offset_y += (self.gaze_target_y - self.gaze_offset_y) * (factor * 0.75)

        if not self.blink_active and now_ms >= self.next_blink_ms:
            self.blink_active = True
            self.blink_started_ms = now_ms
        if self.blink_active and now_ms - self.blink_started_ms >= BLINK_DURATION_MS:
            self.blink_active = False
            self.next_blink_ms = now_ms + self._blink_interval()

        if self.speech_until_ms and now_ms >= self.speech_until_ms:
            self.speech_level = 0

    def _blink_interval(self):
        return {
            "LISTENING": self._range(2100, 3900),
            "THINKING": self._range(3200, 5600),
            "FOCUS": self._range(3800, 6500),
            "SPEAKING": self._range(2600, 4700),
            "MUSIC": self._range(2400, 4300),
            "OFFLINE": self._range(3000, 5200),
            "ERROR": self._range(2200, 3900),
        }.get(self.state, self._range(2600, 5100))

    def eye_heights(self):
        preset = EXPRESSIONS[self.expression]
        eye_h = _clamp(int(round(self.current["openness"])), 5, 30)
        asym = int(round(self.current["asymmetry"] * 0.35))
        left = _clamp(eye_h - asym, 5, 30)
        right = _clamp(eye_h + asym, 5, 30)
        if self.blink_active:
            phase = (self.last_ms - self.blink_started_ms) / float(BLINK_DURATION_MS)
            if phase > 1.0:
                phase = 1.0
            amount = phase * 2.0 if phase < 0.5 else (1.0 - phase) * 2.0
            left = max(3, int(left - left * amount))
            right = max(3, int(right - right * amount))
        if preset[0] == "wink_left":
            left = 5
        if preset[0] == "wink_right":
            right = 5
        return left, right

    # --- output --------------------------------------------------------
    def render(self, fb):
        preset = EXPRESSIONS[self.expression]
        frame = dict(self.current)
        frame["gaze_x"] += self.gaze_offset_x
        frame["gaze_y"] += self.gaze_offset_y
        if self.state == "SPEAKING" and self.speech_level > 0:
            amount = _clamp(int(round(frame["mouth_amount"])) + self.speech_level // 22, -5, 9)
            frame["mouth_amount"] = amount
            if self.speech_level > 62:
                frame["mouth"] = MOUTH_OPEN
        left_h, right_h = self.eye_heights()
        eye_w = _clamp(int(round(frame["eye_width"])), 17, 29)
        left_x, right_x = 20, WIDTH - 20 - eye_w
        gx = int(round(frame["gaze_x"]))
        gy = int(round(frame["gaze_y"]))
        brow = int(round(frame["brow"]))
        name = preset[0]
        _draw_eye(fb, left_x, 27 - left_h // 2, eye_w, left_h, gx, gy, brow,
                  (self.blink_active and left_h <= 5) or name == "wink_left", name)
        _draw_eye(fb, right_x, 27 - right_h // 2, eye_w, right_h, gx, gy, -brow,
                  (self.blink_active and right_h <= 5) or name == "wink_right", name)
        draw_mouth(fb, frame["mouth"], int(round(frame["mouth_amount"])))

    def render_at(self, fb, now_ms):
        self.tick(now_ms)
        fb.fill(0)
        self.render(fb)
        return fb


def render_preset(fb, name):
    """Draw one preset at full intensity into `fb`."""
    fb.fill(0)
    index = find_expression(name)
    if index < 0:
        return False
    preset = EXPRESSIONS[index]
    frame = {"openness": float(preset[1]), "eye_width": float(preset[2]),
             "gaze_x": float(preset[3]), "gaze_y": float(preset[4]),
             "brow": float(preset[5]), "asymmetry": float(preset[6]),
             "mouth": preset[7], "mouth_amount": float(preset[8])}
    draw_face(fb, preset, frame, False)
    return True
