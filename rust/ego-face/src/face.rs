//! The face engine: the firmware's `renderFace()` plus its animation model.
//!
//! Two halves, matching the sketch:
//! * `draw_face()` is pure: a `FaceFrame` in, pixels out. Same numbers in, same
//!   pixels out, on any host.
//! * `Face` is stateful: it owns the eased frame, blinking, gaze wandering, the
//!   state machine and expression expiry, driven by a millisecond clock.

use crate::draw::{circle, disc, half_ellipse, hline, line, rbox, triangle};
use crate::expr::{find, is_wink, by_index, ExpressionPreset, MouthStyle, NEUTRAL_INDEX};
use crate::fb::Framebuffer;
use ego_proto::EgoState;

/// `FaceFrame` from the firmware, with `f32` fields so easing is smooth.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct FaceFrame {
    pub openness: f32,
    pub eye_width: f32,
    pub gaze_x: f32,
    pub gaze_y: f32,
    pub brow: f32,
    pub asymmetry: f32,
    pub mouth_amount: f32,
    pub mouth: MouthStyle,
}

impl Default for FaceFrame {
    fn default() -> Self {
        // The firmware boots with `{25, 25, 0, 0, 0, 0, 0, NEUTRAL}`.
        FaceFrame {
            openness: 25.0,
            eye_width: 25.0,
            gaze_x: 0.0,
            gaze_y: 0.0,
            brow: 0.0,
            asymmetry: 0.0,
            mouth_amount: 0.0,
            mouth: MouthStyle::Neutral,
        }
    }
}

/// `BLINK_DURATION_MS`
pub const BLINK_DURATION_MS: u32 = 220;
/// `WINK_DURATION_MS`
pub const WINK_DURATION_MS: u32 = 950;
/// `MANUAL_GAZE_HOLD_MS`
pub const MANUAL_GAZE_HOLD_MS: u32 = 2400;
/// `GAZE_MIN_INTERVAL_MS`
pub const GAZE_MIN_INTERVAL_MS: u32 = 1800;
/// `GAZE_MAX_INTERVAL_MS`
pub const GAZE_MAX_INTERVAL_MS: u32 = 4200;
/// `DISPLAY_FPS_MS`
pub const DISPLAY_FPS_MS: u32 = 33;

/// Draw one frame. This is `renderFace()` without the Arduino globals.
pub fn draw_face(fb: &mut Framebuffer, preset: &ExpressionPreset, frame: &FaceFrame, blink: bool) {
    let eye_h = round_to_i16(frame.openness).clamp(5, 30);
    let eye_w = round_to_i16(frame.eye_width).clamp(17, 29);

    let mut left_h = (eye_h - round_to_i16(frame.asymmetry * 0.35)).clamp(5, 30);
    let mut right_h = (eye_h + round_to_i16(frame.asymmetry * 0.35)).clamp(5, 30);
    if preset.name == "wink_left" {
        left_h = 5;
    }
    if preset.name == "wink_right" {
        right_h = 5;
    }
    if blink {
        // `draw_face` only knows "this frame is a closed blink", so it closes both
        // lids; `Face` ramps them over BLINK_DURATION_MS and passes the result in.
        left_h = left_h.min(5);
        right_h = right_h.min(5);
    }

    let left_x = 20;
    let right_x = 128 - 20 - eye_w;
    let left_y = 27 - left_h / 2;
    let right_y = 27 - right_h / 2;
    let gx = round_to_i16(frame.gaze_x);
    let gy = round_to_i16(frame.gaze_y);
    let brow = round_to_i16(frame.brow);

    let left_closed = (blink && left_h <= 5) || preset.name == "wink_left";
    let right_closed = (blink && right_h <= 5) || preset.name == "wink_right";

    draw_eye(fb, left_x, left_y, eye_w, left_h, gx, gy, brow, left_closed, preset.name);
    draw_eye(fb, right_x, right_y, eye_w, right_h, gx, gy, -brow, right_closed, preset.name);

    draw_mouth(fb, frame.mouth, round_to_i16(frame.mouth_amount));
}

#[allow(clippy::too_many_arguments)]
fn draw_eye(
    fb: &mut Framebuffer,
    x: i16,
    y: i16,
    w: i16,
    h: i16,
    gaze_x: i16,
    gaze_y: i16,
    brow: i16,
    closed: bool,
    preset_name: &str,
) {
    if closed {
        hline(fb, x + 2, y + h / 2, w - 4, true);
        hline(fb, x + 5, y + h / 2 + 2, w - 10, true);
        return;
    }

    if preset_name == "love" {
        draw_heart(fb, x + w / 2, y + h / 2, 5);
        if brow != 0 {
            line(fb, x + 2, y - 3 + brow, x + w - 2, y - 3 - brow, true);
        }
        return;
    }

    let radius = w.min(h) / 2;
    rbox(fb, x, y, w, h, radius, true);

    let pupil_r = if h < 13 { 2 } else { 4 };
    let mut px = x + w / 2 + gaze_x;
    let mut py = y + h / 2 + gaze_y;
    // A very flat eye (h = 5, the "very_sleepy" preset) leaves no room for the
    // pupil margins. Arduino's constrain() quietly returns the high bound when
    // low > high, so this helper does the same instead of panicking.
    px = clamp_safe(px, x + pupil_r + 2, x + w - pupil_r - 2);
    py = clamp_safe(py, y + pupil_r + 1, y + h - pupil_r - 1);
    disc(fb, px, py, pupil_r, false);

    if brow != 0 {
        line(fb, x + 2, y - 3 + brow, x + w - 2, y - 3 - brow, true);
    }
}

fn draw_heart(fb: &mut Framebuffer, cx: i16, cy: i16, r: i16) {
    disc(fb, cx - r, cy - r / 2, r, true);
    disc(fb, cx + r, cy - r / 2, r, true);
    triangle(fb, [(cx - 2 * r, cy - r / 2), (cx + 2 * r, cy - r / 2), (cx, cy + 2 * r)], true);
}

/// `drawMouth()`, parameter for parameter.
pub fn draw_mouth(fb: &mut Framebuffer, style: MouthStyle, amount: i16) {
    let cx = 64;
    let cy = 54;
    let width = 8 + amount.abs() * 2;
    match style {
        MouthStyle::Neutral => hline(fb, cx - width / 2 + 2, cy, width - 4, true),
        MouthStyle::Flat => hline(fb, cx - width / 2 - 1, cy, width + 2, true),
        MouthStyle::Smile => {
            let rx = width / 2 + 1;
            let ry = (2 + amount).max(3);
            half_ellipse(fb, cx, cy - 1, rx, ry, false, true);
        }
        MouthStyle::SmallSmile => {
            let rx = width / 2 - 1;
            let ry = (1 + amount / 2).max(2);
            half_ellipse(fb, cx, cy - 1, rx, ry, false, true);
        }
        MouthStyle::Frown => {
            let rx = width / 2 + 1;
            let ry = amount.abs().max(2);
            half_ellipse(fb, cx, cy + 2 + ry, rx, ry, true, true);
        }
        MouthStyle::Open => {
            let rx = (width / 3).max(3);
            let ry = (2 + amount.abs()).max(3);
            // Filled ellipse: the firmware's drawEllipse with all four quadrants.
            for dy in -ry..=ry {
                let span = ((rx as f32)
                    * (1.0 - (dy as f32 / ry as f32).powi(2)).max(0.0).sqrt())
                .round() as i16;
                hline(fb, cx - span, cy + dy, 2 * span + 1, true);
            }
        }
        MouthStyle::OShape => circle(fb, cx, cy, (3 + amount.abs() / 2).max(3), true),
        MouthStyle::Grin => {
            rbox(fb, cx - width / 2, cy - 3, width, 7, 3, true);
            hline(fb, cx - width / 2 + 2, cy - 1, width - 4, false);
        }
        MouthStyle::Wave => {
            let rx = (width / 4).max(3);
            half_ellipse(fb, cx - rx, cy + 2, rx, 2, true, true);
            half_ellipse(fb, cx + rx, cy - 2, rx, 2, false, true);
        }
    }
}

/// `constrain()` from Arduino: when the bounds are crossed, the high bound wins.
fn clamp_safe(v: i16, lo: i16, hi: i16) -> i16 {
    if lo > hi {
        hi
    } else {
        v.clamp(lo, hi)
    }
}

fn round_to_i16(v: f32) -> i16 {
    // Rust rounds half away from zero; the firmware's round() does the same.
    v.round() as i16
}

/// xorshift32: the ports need reproducible "random" behaviour for tests, so the
/// animation never reaches for a system RNG.
#[derive(Debug, Clone)]
pub struct Rng(u32);

impl Default for Rng {
    fn default() -> Self {
        Rng(0x1234_5678)
    }
}

impl Rng {
    pub fn seeded(seed: u32) -> Self {
        Rng(if seed == 0 { 0x9E37_79B9 } else { seed })
    }

    pub fn next_u32(&mut self) -> u32 {
        let mut x = self.0;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        self.0 = x;
        x
    }

    /// Inclusive-exclusive range, like Arduino's `random(min, max)`.
    pub fn range(&mut self, lo: u32, hi: u32) -> u32 {
        if hi <= lo {
            return lo;
        }
        lo + self.next_u32() % (hi - lo)
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum FaceError {
    UnknownExpression(String),
    BadIndex(usize),
}

impl std::fmt::Display for FaceError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            FaceError::UnknownExpression(n) => write!(f, "unknown expression: {n}"),
            FaceError::BadIndex(i) => write!(f, "expression index out of range: {i}"),
        }
    }
}

impl std::error::Error for FaceError {}

/// The stateful face: expression + eased animation + blink/gaze behaviour.
#[derive(Debug, Clone)]
pub struct Face {
    pub state: EgoState,
    pub expression: usize,
    pub intensity: u8,
    pub current: FaceFrame,
    pub target: FaceFrame,
    pub speech_level: u8,
    pub blink_active: bool,
    gaze_offset_x: f32,
    gaze_offset_y: f32,
    gaze_target_x: f32,
    gaze_target_y: f32,
    blink_started_ms: u32,
    next_blink_ms: u32,
    transition_started_ms: u32,
    expression_expires_ms: u32,
    speech_until_ms: u32,
    next_gaze_ms: u32,
    manual_gaze_until_ms: u32,
    last_ms: u32,
    pub rng: Rng,
}

impl Default for Face {
    fn default() -> Self {
        Face::new()
    }
}

impl Face {
    pub fn new() -> Self {
        let mut face = Face {
            state: EgoState::Booting,
            expression: NEUTRAL_INDEX,
            intensity: 100,
            current: FaceFrame::default(),
            target: FaceFrame::default(),
            speech_level: 0,
            blink_active: false,
            gaze_offset_x: 0.0,
            gaze_offset_y: 0.0,
            gaze_target_x: 0.0,
            gaze_target_y: 0.0,
            blink_started_ms: 0,
            next_blink_ms: 0,
            transition_started_ms: 0,
            expression_expires_ms: 0,
            speech_until_ms: 0,
            next_gaze_ms: 0,
            manual_gaze_until_ms: 0,
            last_ms: 0,
            rng: Rng::default(),
        };
        face.apply_state(EgoState::Booting);
        face
    }

    pub fn with_seed(seed: u32) -> Self {
        let mut face = Face::new();
        face.rng = Rng::seeded(seed);
        face
    }

    /// `setState()`: pick the state's expression and intensity.
    pub fn apply_state(&mut self, state: EgoState) {
        self.state = state;
        self.intensity = state.intensity();
        let idx = find(state.expression()).unwrap_or(NEUTRAL_INDEX);
        self.expression = idx;
        self.expression_expires_ms = 0;
        self.apply_preset();
        self.transition_started_ms = self.last_ms;
        self.next_blink_ms = self.last_ms + self.rng.range(2600, 5200);
        self.next_gaze_ms = self.last_ms + self.rng.range(GAZE_MIN_INTERVAL_MS, GAZE_MAX_INTERVAL_MS + 1);
    }

    /// `setExpression()`.
    pub fn set_expression(&mut self, index: usize) -> Result<(), FaceError> {
        let preset = by_index(index).ok_or(FaceError::BadIndex(index))?;
        self.expression = index;
        self.apply_preset();
        self.transition_started_ms = self.last_ms;
        self.expression_expires_ms = 0;
        if is_wink(preset.name) {
            self.expression_expires_ms = self.last_ms + WINK_DURATION_MS;
        }
        Ok(())
    }

    pub fn set_expression_by_name(&mut self, name: &str) -> Result<(), FaceError> {
        let idx = find(name).ok_or_else(|| FaceError::UnknownExpression(name.to_string()))?;
        self.set_expression(idx)
    }

    /// `setExpressionIntensity()`.
    pub fn set_intensity(&mut self, intensity: u8) {
        self.intensity = intensity.min(100);
        self.apply_preset();
        self.transition_started_ms = self.last_ms;
    }

    /// `applyExpressionPreset()`: blend the preset toward neutral by intensity.
    fn apply_preset(&mut self) {
        let p = &crate::expr::EXPRESSIONS[self.expression];
        let n = &crate::expr::EXPRESSIONS[NEUTRAL_INDEX];
        let amount = self.intensity as f32 / 100.0;
        self.target = FaceFrame {
            openness: n.openness as f32 + (p.openness as f32 - n.openness as f32) * amount,
            eye_width: n.eye_width as f32 + (p.eye_width as f32 - n.eye_width as f32) * amount,
            gaze_x: p.gaze_x as f32 * amount,
            gaze_y: p.gaze_y as f32 * amount,
            brow: p.brow as f32 * amount,
            asymmetry: p.asymmetry as f32 * amount,
            mouth: if amount < 0.12 { MouthStyle::Neutral } else { p.mouth },
            mouth_amount: p.mouth_amount as f32 * amount,
        };
    }

    /// `GAZE <x> <y>`: hold a manual gaze for a moment.
    pub fn set_gaze(&mut self, x: i8, y: i8) {
        self.gaze_target_x = x.clamp(-8, 8) as f32;
        self.gaze_target_y = y.clamp(-6, 6) as f32;
        self.manual_gaze_until_ms = self.last_ms + MANUAL_GAZE_HOLD_MS;
    }

    /// `LEVEL <0-100>`: the speech mouth level, decaying after 220 ms.
    pub fn set_level(&mut self, level: u8) {
        self.speech_level = level.min(100);
        self.speech_until_ms = self.last_ms + 220;
    }

    /// `updateFaceAnimation()`.
    pub fn tick(&mut self, now_ms: u32) {
        let mut dt = now_ms.wrapping_sub(self.last_ms);
        self.last_ms = now_ms;
        if dt == 0 {
            dt = DISPLAY_FPS_MS;
        }
        if dt > 100 {
            dt = 100;
        }
        let factor = 1.0 - (-(dt as f32) / 180.0).exp();

        let ease = |cur: f32, target: f32| cur + (target - cur) * factor;
        self.current.openness = ease(self.current.openness, self.target.openness);
        self.current.eye_width = ease(self.current.eye_width, self.target.eye_width);
        self.current.gaze_x = ease(self.current.gaze_x, self.target.gaze_x);
        self.current.gaze_y = ease(self.current.gaze_y, self.target.gaze_y);
        self.current.brow = ease(self.current.brow, self.target.brow);
        self.current.asymmetry = ease(self.current.asymmetry, self.target.asymmetry);
        self.current.mouth_amount = ease(self.current.mouth_amount, self.target.mouth_amount);
        if now_ms.wrapping_sub(self.transition_started_ms) >= 105 {
            self.current.mouth = self.target.mouth;
        }

        // A wink is a gesture: it expires back into the state's own expression.
        if self.expression_expires_ms != 0 && now_ms >= self.expression_expires_ms {
            self.expression_expires_ms = 0;
            let restore = match self.state {
                EgoState::Listening => "listening",
                EgoState::Thinking => "thinking",
                EgoState::Speaking => "speaking",
                EgoState::Focus => "focused",
                EgoState::Music => "happy",
                _ => "calm",
            };
            let idx = find(restore).unwrap_or(NEUTRAL_INDEX);
            self.expression = idx;
            self.apply_preset();
            self.transition_started_ms = now_ms;
        }

        // Idle gaze wander.
        if self.state == EgoState::Idle
            && now_ms >= self.manual_gaze_until_ms
            && now_ms >= self.next_gaze_ms
        {
            self.gaze_target_x = self.rng.range(0, 7) as f32 - 3.0;
            self.gaze_target_y = self.rng.range(0, 5) as f32 - 2.0;
            self.next_gaze_ms = now_ms + self.rng.range(GAZE_MIN_INTERVAL_MS, GAZE_MAX_INTERVAL_MS + 1);
        }
        if now_ms >= self.manual_gaze_until_ms && self.state != EgoState::Idle {
            self.gaze_target_x = 0.0;
            self.gaze_target_y = 0.0;
        }
        self.gaze_offset_x += (self.gaze_target_x - self.gaze_offset_x) * (factor * 0.75);
        self.gaze_offset_y += (self.gaze_target_y - self.gaze_offset_y) * (factor * 0.75);

        // Blinking, including the occasional natural double blink.
        if !self.blink_active && now_ms >= self.next_blink_ms {
            self.blink_active = true;
            self.blink_started_ms = now_ms;
        }
        if self.blink_active && now_ms.wrapping_sub(self.blink_started_ms) >= BLINK_DURATION_MS {
            self.blink_active = false;
            if self.rng.range(0, 100) < 9 {
                self.next_blink_ms = now_ms + 190;
            } else {
                self.next_blink_ms = now_ms + self.blink_interval();
            }
        }

        if self.speech_until_ms != 0 && now_ms >= self.speech_until_ms {
            self.speech_level = 0;
        }
    }

    /// `blinkIntervalForState()`.
    pub fn blink_interval(&mut self) -> u32 {
        match self.state {
            EgoState::Listening => self.rng.range(2100, 3900),
            EgoState::Thinking => self.rng.range(3200, 5600),
            EgoState::Focus => self.rng.range(3800, 6500),
            EgoState::Speaking => self.rng.range(2600, 4700),
            EgoState::Music => self.rng.range(2400, 4300),
            EgoState::Offline => self.rng.range(3000, 5200),
            EgoState::Error => self.rng.range(2200, 3900),
            _ => self.rng.range(2600, 5100),
        }
    }

    /// Effective eye heights after blink, wink and asymmetry. Exposed so tests can
    /// assert the arithmetic without reading pixels.
    pub fn eye_heights(&self) -> (i16, i16) {
        let preset = &crate::expr::EXPRESSIONS[self.expression];
        let eye_h = round_to_i16(self.current.openness).clamp(5, 30);
        let mut left = (eye_h - round_to_i16(self.current.asymmetry * 0.35)).clamp(5, 30);
        let mut right = (eye_h + round_to_i16(self.current.asymmetry * 0.35)).clamp(5, 30);
        if self.blink_active {
            let elapsed = self.last_ms.wrapping_sub(self.blink_started_ms);
            let phase = elapsed as f32 / BLINK_DURATION_MS as f32;
            let amount = if phase < 0.5 { phase * 2.0 } else { (1.0 - phase) * 2.0 };
            left = ((left as f32 - left as f32 * amount) as i16).max(3);
            right = ((right as f32 - right as f32 * amount) as i16).max(3);
        }
        if preset.name == "wink_left" {
            left = 5;
        }
        if preset.name == "wink_right" {
            right = 5;
        }
        (left, right)
    }

    /// Render the current frame, applying gaze offset and the speech mouth.
    pub fn render(&self, fb: &mut Framebuffer) {
        let preset = &crate::expr::EXPRESSIONS[self.expression];
        let mut frame = self.current;
        frame.gaze_x += self.gaze_offset_x;
        frame.gaze_y += self.gaze_offset_y;

        if self.state == EgoState::Speaking && self.speech_level > 0 {
            let bump = (self.speech_level / 22) as i16;
            let amount = (round_to_i16(frame.mouth_amount) + bump).clamp(-5, 9);
            frame.mouth_amount = amount as f32;
            if self.speech_level > 62 {
                frame.mouth = MouthStyle::Open;
            }
        }

        let (left, right) = self.eye_heights();
        let blink = self.blink_active;
        draw_face_with(fb, preset, &frame, blink, left, right);
    }

    /// Render at a given time in one call: `tick` then `render`.
    pub fn render_at(&mut self, fb: &mut Framebuffer, now_ms: u32) {
        self.tick(now_ms);
        fb.clear();
        self.render(fb);
    }
}

/// The same as `draw_face`, but taking the already-computed eye heights so the
/// animation's blink arithmetic is applied exactly once.
fn draw_face_with(
    fb: &mut Framebuffer,
    preset: &ExpressionPreset,
    frame: &FaceFrame,
    blink: bool,
    left_h: i16,
    right_h: i16,
) {
    let eye_w = round_to_i16(frame.eye_width).clamp(17, 29);
    let left_x = 20;
    let right_x = 128 - 20 - eye_w;
    let left_y = 27 - left_h / 2;
    let right_y = 27 - right_h / 2;
    let gx = round_to_i16(frame.gaze_x);
    let gy = round_to_i16(frame.gaze_y);
    let brow = round_to_i16(frame.brow);

    let left_closed = (blink && left_h <= 5) || preset.name == "wink_left";
    let right_closed = (blink && right_h <= 5) || preset.name == "wink_right";

    draw_eye(fb, left_x, left_y, eye_w, left_h, gx, gy, brow, left_closed, preset.name);
    draw_eye(fb, right_x, right_y, eye_w, right_h, gx, gy, -brow, right_closed, preset.name);
    draw_mouth(fb, frame.mouth, round_to_i16(frame.mouth_amount));
}

/// Convenience: a static face for one preset at full intensity.
pub fn render_preset(fb: &mut Framebuffer, name: &str) -> Result<(), FaceError> {
    let idx = find(name).ok_or_else(|| FaceError::UnknownExpression(name.to_string()))?;
    let mut face = Face::new();
    face.intensity = 100;
    face.expression = idx;
    face.apply_preset();
    face.current = face.target;
    fb.clear();
    face.render(fb);
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::expr::EXPRESSIONS;

    fn frame_of(name: &str) -> Framebuffer {
        let mut fb = Framebuffer::new();
        render_preset(&mut fb, name).unwrap();
        fb
    }

    #[test]
    fn every_preset_renders_something() {
        for p in &EXPRESSIONS {
            let fb = frame_of(p.name);
            assert!(fb.lit() > 40, "{} drew only {} pixels", p.name, fb.lit());
            assert!(fb.lit() < 3000, "{} drew {} pixels (too solid)", p.name, fb.lit());
        }
    }

    #[test]
    fn presets_are_visually_distinct() {
        let mut seen: Vec<(String, Vec<u8>)> = Vec::new();
        for p in &EXPRESSIONS {
            let fb = frame_of(p.name);
            let bytes = fb.pages().to_vec();
            for (other_name, other) in &seen {
                let diff = bytes.iter().zip(other).filter(|(a, b)| a != b).count();
                assert!(diff > 0, "{} and {} render identically", p.name, other_name);
            }
            seen.push((p.name.to_string(), bytes));
        }
    }

    #[test]
    fn rendering_is_deterministic() {
        let a = frame_of("silly");
        let b = frame_of("silly");
        assert_eq!(a.pages(), b.pages());
    }

    #[test]
    fn intensity_blends_toward_neutral() {
        let mut face = Face::new();
        face.set_expression_by_name("furious").unwrap();
        face.current = face.target;
        let full = face.target.openness;
        let neutral = EXPRESSIONS[NEUTRAL_INDEX].openness as f32;
        assert!((full - neutral).abs() > 1.0, "furious should differ from neutral");

        face.set_intensity(0);
        let none = face.target.openness;
        assert!((none - neutral).abs() < 0.001, "intensity 0 should be neutral");

        face.set_intensity(50);
        let half = face.target.openness;
        // Half intensity sits between neutral and the full preset.
        assert!((half - (neutral + full) / 2.0).abs() < 0.001, "half={half}");
        assert!(half < neutral.max(full) && half > neutral.min(full));
    }

    #[test]
    fn a_blink_closes_both_eyes_then_opens_them() {
        let mut face = Face::with_seed(7);
        face.apply_state(EgoState::Idle);
        face.current = face.target;
        // Force the next blink to be immediate.
        face.next_blink_ms = 100;
        face.tick(100);
        assert!(face.blink_active);
        // Halfway through the blink the lids meet: the firmware ramps 0 -> 1 -> 0.
        face.tick(100 + BLINK_DURATION_MS / 2);
        let (l, r) = face.eye_heights();
        assert!(l <= 5 && r <= 5, "blink should close both eyes, got {l}/{r}");
        face.tick(100 + BLINK_DURATION_MS + 1);
        assert!(!face.blink_active);
    }

    #[test]
    fn a_wink_closes_one_eye_and_expires() {
        let mut face = Face::with_seed(3);
        face.apply_state(EgoState::Idle);
        face.tick(10);
        face.set_expression_by_name("wink_left").unwrap();
        face.current = face.target;
        let (l, _r) = face.eye_heights();
        assert_eq!(l, 5);
        // After the gesture window the face falls back to the state expression.
        face.tick(10 + WINK_DURATION_MS + 1);
        assert_eq!(EXPRESSIONS[face.expression].name, "calm");
    }

    #[test]
    fn states_pull_their_expression_and_intensity() {
        for state in [
            EgoState::Idle,
            EgoState::Listening,
            EgoState::Thinking,
            EgoState::Speaking,
            EgoState::Focus,
            EgoState::Music,
            EgoState::Offline,
            EgoState::Error,
        ] {
            let mut face = Face::new();
            face.apply_state(state);
            assert_eq!(EXPRESSIONS[face.expression].name, state.expression());
            assert_eq!(face.intensity, state.intensity());
        }
    }

    #[test]
    fn speech_level_opens_the_mouth_only_while_speaking() {
        let mut face = Face::new();
        face.apply_state(EgoState::Speaking);
        face.current = face.target;
        face.tick(1);
        face.set_level(80);
        let mut loud = Framebuffer::new();
        face.render(&mut loud);
        face.set_level(0);
        let mut quiet = Framebuffer::new();
        face.render(&mut quiet);
        assert!(loud.lit() > quiet.lit(), "loud mouth should cover more pixels");
    }

    #[test]
    fn manual_gaze_moves_the_pupils() {
        let mut face = Face::new();
        face.apply_state(EgoState::Idle);
        face.current = face.target;
        face.tick(1);
        let mut centred = Framebuffer::new();
        face.render(&mut centred);
        face.set_gaze(6, 0);
        for t in 2..40 {
            face.tick(t * 33);
        }
        let mut shifted = Framebuffer::new();
        face.render(&mut shifted);
        assert_ne!(centred.pages(), shifted.pages());
    }

    #[test]
    fn animation_sequence_is_reproducible_for_a_seed() {
        let run = |seed: u32| {
            let mut face = Face::with_seed(seed);
            face.apply_state(EgoState::Idle);
            let mut hashes = Vec::new();
            // Ten seconds: long enough for blinks and idle gaze to fire, which
            // are the only RNG-driven events.
            for i in 1..300 {
                let mut fb = Framebuffer::new();
                face.render_at(&mut fb, i * 33);
                hashes.push(fb.lit());
            }
            hashes
        };
        assert_eq!(run(42), run(42));
        assert_ne!(run(42), run(99));
    }

    #[test]
    fn unknown_expression_is_an_error() {
        let mut face = Face::new();
        assert_eq!(
            face.set_expression_by_name("nope").unwrap_err(),
            FaceError::UnknownExpression("nope".into())
        );
        assert_eq!(face.set_expression(999).unwrap_err(), FaceError::BadIndex(999));
    }

    #[test]
    fn love_preset_draws_hearts_instead_of_pupils() {
        // A normal eye is a white pill with a black pupil punched at its centre;
        // a heart eye is solid ink there. Same coordinates, opposite pixel.
        let love = frame_of("love");
        let calm = frame_of("calm");
        let love_centre = (20 + 26 / 2, 27);
        let calm_centre = (20 + 25 / 2, 27);
        assert!(love.pixel(love_centre.0, love_centre.1), "heart eye should be solid at its centre");
        assert!(!calm.pixel(calm_centre.0, calm_centre.1), "pupil should be dark at the eye centre");
    }
}
