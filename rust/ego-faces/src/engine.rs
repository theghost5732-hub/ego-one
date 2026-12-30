//! The engine state machine: springs, blink scheduler, saccades, idle life, and
//! the frame pipeline. Ported from `ego_faces.cpp` v1.0.0.

use crate::presets::{find_expression, Mouth, Preset, FLAG_CLOSED_HAPPY, FLAG_HEART_EYES, FLAG_WINK_LEFT, FLAG_WINK_RIGHT, PRESETS};
use crate::raster::{clampf, lerpf, smooth01, Canvas, FRAME_BYTES, HEIGHT, WIDTH};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Mood {
    Boot,
    Idle,
    Listening,
    Thinking,
    Speaking,
    Focus,
    Music,
    Offline,
    Error,
}

impl Mood {
    pub fn name(&self) -> &'static str {
        match self {
            Mood::Boot => "BOOT",
            Mood::Idle => "IDLE",
            Mood::Listening => "LISTENING",
            Mood::Thinking => "THINKING",
            Mood::Speaking => "SPEAKING",
            Mood::Focus => "FOCUS",
            Mood::Music => "MUSIC",
            Mood::Offline => "OFFLINE",
            Mood::Error => "ERROR",
        }
    }

    fn expression_name(&self) -> &'static str {
        match self {
            Mood::Boot => "curious",
            Mood::Listening => "listening",
            Mood::Thinking => "thinking",
            Mood::Speaking => "speaking",
            Mood::Focus => "focused",
            Mood::Music => "happy",
            Mood::Offline => "concerned",
            Mood::Error => "worried",
            Mood::Idle => "calm",
        }
    }

    fn blink_base_interval(&self) -> u32 {
        match self {
            Mood::Listening => 2900,
            Mood::Thinking => 4300,
            Mood::Speaking => 3200,
            Mood::Focus => 5200,
            Mood::Music => 3100,
            Mood::Offline => 4200,
            Mood::Error => 3000,
            Mood::Boot => 2600,
            Mood::Idle => 3500,
        }
    }
}

#[derive(Debug, Clone, Copy, Default, PartialEq)]
pub struct Params {
    pub lid_open: f32,
    pub eye_width: f32,
    pub gaze_x: f32,
    pub gaze_y: f32,
    pub brow_raise: f32,
    pub brow_angle: f32,
    pub squint: f32,
    pub upper_lid: f32,
    pub pupil: f32,
    pub mouth_curve: f32,
    pub mouth_open: f32,
    pub mouth_width: f32,
    pub asym: f32,
}

#[derive(Debug, Clone, Copy)]
pub struct Snapshot {
    pub name: &'static str,
    pub lid_open: f32,
    pub gaze_x: f32,
    pub gaze_y: f32,
    pub brow_raise: f32,
    pub brow_angle: f32,
    pub squint: f32,
    pub upper_lid: f32,
    pub mouth_curve: f32,
    pub mouth_open: f32,
    pub mouth_width: f32,
    pub squash: f32,
    pub blink_amount: f32,
    pub mouth_style: u8,
    pub blinking: bool,
    pub winking_left: bool,
    pub winking_right: bool,
}

pub struct Engine {
    // preset + controls
    pub expression: u8,
    pub intensity: u8,
    mood: Mood,
    speech_level: u8,
    speech_until: u32,
    manual_gaze_x: f32,
    manual_gaze_y: f32,
    manual_gaze_until: u32,
    wink_left: bool,
    wink_right: bool,
    wink_until: u32,
    expression_expires_at: u32,

    // springs
    base: Params,
    target: Params,
    cur: Params,
    vel: Params,
    squash: f32,
    squash_vel: f32,
    bob: f32,
    wander_x: f32,
    wander_vel_x: f32,
    wander_target_x: f32,
    wander_y: f32,
    wander_vel_y: f32,
    wander_target_y: f32,
    micro_x: f32,
    micro_y: f32,
    squint_blip: f32,
    squint_blip_vel: f32,
    squint_blip_target: f32,
    squint_blip_until: u32,
    brow_blip: f32,
    brow_blip_vel: f32,
    brow_blip_target: f32,
    brow_blip_until: u32,
    breath_phase: f32,

    // blink
    blink_active: bool,
    blink_start: u32,
    blink_duration: u32,
    blink_amount: f32,
    blink_second: bool,
    blink_next: u32,

    // scheduling
    last_update: u32,
    next_wander_at: u32,
    next_micro_at: u32,
    next_squint_at: u32,
    next_brow_at: u32,
    mouth_style: Mouth,
    style_changed_at: u32,
    initialised: bool,
    rng: u32,
    canvas: Canvas,
}

impl Default for Engine {
    fn default() -> Self {
        Engine::new(0, 0x9E37_79B9)
    }
}

impl Engine {
    pub fn new(now_ms: u32, seed: u32) -> Self {
        let mut engine = Engine {
            expression: 0,
            intensity: 100,
            mood: Mood::Idle,
            speech_level: 0,
            speech_until: 0,
            manual_gaze_x: 0.0,
            manual_gaze_y: 0.0,
            manual_gaze_until: 0,
            wink_left: false,
            wink_right: false,
            wink_until: 0,
            expression_expires_at: 0,
            base: Params::default(),
            target: Params::default(),
            cur: Params::default(),
            vel: Params::default(),
            squash: 1.0,
            squash_vel: 0.0,
            bob: 0.0,
            wander_x: 0.0,
            wander_vel_x: 0.0,
            wander_target_x: 0.0,
            wander_y: 0.0,
            wander_vel_y: 0.0,
            wander_target_y: 0.0,
            micro_x: 0.0,
            micro_y: 0.0,
            squint_blip: 0.0,
            squint_blip_vel: 0.0,
            squint_blip_target: 0.0,
            squint_blip_until: 0,
            brow_blip: 0.0,
            brow_blip_vel: 0.0,
            brow_blip_target: 0.0,
            brow_blip_until: 0,
            breath_phase: 0.0,
            blink_active: false,
            blink_start: 0,
            blink_duration: 0,
            blink_amount: 0.0,
            blink_second: false,
            blink_next: 0,
            last_update: 0,
            next_wander_at: 0,
            next_micro_at: 0,
            next_squint_at: 0,
            next_brow_at: 0,
            mouth_style: Mouth::Neutral,
            style_changed_at: 0,
            initialised: false,
            rng: seed,
            canvas: Canvas::new(),
        };
        engine.reset(now_ms, seed);
        engine
    }

    // --- randomness: the C++ xorshift32, so the sequence matches --------------
    #[inline]
    fn rnd_next(&mut self) -> u32 {
        let mut x = self.rng;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        self.rng = x;
        x
    }

    #[inline]
    fn rnd_unit(&mut self) -> f32 {
        let v = self.rnd_next() >> 8;
        (v as f32) * (1.0 / 16777216.0)
    }

    #[inline]
    fn rnd_range(&mut self, a: f32, b: f32) -> f32 {
        a + (b - a) * self.rnd_unit()
    }

    #[inline]
    fn rnd_chance(&mut self, p: f32) -> bool {
        self.rnd_unit() < p
    }

    // --- lifecycle -----------------------------------------------------------
    pub fn reset(&mut self, now_ms: u32, seed: u32) {
        self.rng = if seed != 0 { seed } else { 0x9E37_79B9 };
        self.expression = 0;
        self.intensity = 100;
        self.mood = Mood::Idle;
        self.speech_level = 0;
        self.speech_until = 0;
        self.manual_gaze_until = 0;
        self.manual_gaze_x = 0.0;
        self.manual_gaze_y = 0.0;
        self.wink_left = false;
        self.wink_right = false;
        self.wink_until = 0;
        self.expression_expires_at = 0;
        self.blink_active = false;
        self.blink_amount = 0.0;
        self.blink_second = false;
        self.squash = 1.0;
        self.squash_vel = 0.0;
        self.bob = 0.0;
        self.wander_x = 0.0;
        self.wander_vel_x = 0.0;
        self.wander_target_x = 0.0;
        self.wander_y = 0.0;
        self.wander_vel_y = 0.0;
        self.wander_target_y = 0.0;
        self.micro_x = 0.0;
        self.micro_y = 0.0;
        self.squint_blip = 0.0;
        self.squint_blip_vel = 0.0;
        self.squint_blip_target = 0.0;
        self.brow_blip = 0.0;
        self.brow_blip_vel = 0.0;
        self.brow_blip_target = 0.0;
        self.squint_blip_until = 0;
        self.brow_blip_until = 0;
        self.breath_phase = 0.0;
        self.style_changed_at = now_ms;
        self.mouth_style = Mouth::Neutral;

        self.apply_preset();
        self.cur = self.base;
        self.target = self.base;
        self.vel = Params::default();

        self.last_update = now_ms;
        self.next_wander_at = now_ms + 900;
        self.next_micro_at = now_ms + 500;
        let squint = self.rnd_range(6000.0, 12000.0) as u32;
        self.next_squint_at = now_ms + squint;
        let brow = self.rnd_range(9000.0, 18000.0) as u32;
        self.next_brow_at = now_ms + brow;
        let blink = self.rnd_range(700.0, 1800.0) as u32;
        self.blink_next = now_ms + blink;
        self.initialised = true;
    }

    fn apply_preset(&mut self) {
        let p: &Preset = &PRESETS[self.expression as usize];
        let n: &Preset = &PRESETS[0];
        let a = clampf(self.intensity as f32 / 100.0, 0.0, 1.0);
        let ai = smooth01(a);
        let mix = |pv: i8, nv: i8| -> f32 { nv as f32 + (pv as f32 - nv as f32) * ai };

        self.base.lid_open = clampf(mix(p.lid_open, n.lid_open) / 100.0, 0.0, 1.0);
        self.base.eye_width = clampf(mix(p.eye_width, n.eye_width), 14.0, 32.0);
        self.base.gaze_x = clampf(mix(p.gaze_x, n.gaze_x) / 10.0, -1.0, 1.0);
        self.base.gaze_y = clampf(mix(p.gaze_y, n.gaze_y) / 10.0, -1.0, 1.0);
        self.base.brow_raise = clampf(mix(p.brow_raise, n.brow_raise) / 10.0 * 3.0, -3.6, 3.6);
        self.base.brow_angle = clampf(mix(p.brow_angle, n.brow_angle) / 10.0, -1.0, 1.0);
        self.base.squint = clampf(mix(p.squint, n.squint) / 10.0, 0.0, 1.0);
        self.base.upper_lid = clampf(mix(p.upper_lid, n.upper_lid) / 10.0, 0.0, 1.0);
        self.base.pupil = clampf(1.0 + mix(p.pupil, n.pupil) / 10.0 * 0.45, 0.6, 1.5);
        self.base.mouth_curve = clampf(mix(p.mouth_curve, n.mouth_curve) / 10.0, -1.0, 1.0);
        self.base.mouth_open = clampf(mix(p.mouth_open, n.mouth_open) / 10.0, 0.0, 1.0);
        self.base.mouth_width = clampf(mix(p.mouth_width, n.mouth_width), 9.0, 26.0);
        self.base.asym = clampf(mix(p.asym, n.asym) / 10.0, 0.0, 1.0);

        if ai > 0.15 {
            if p.flags & FLAG_WINK_LEFT != 0 {
                self.wink_left = true;
            }
            if p.flags & FLAG_WINK_RIGHT != 0 {
                self.wink_right = true;
            }
        }
    }

    // --- public controls -----------------------------------------------------
    pub fn set_expression(&mut self, index: u8) -> bool {
        if index as usize >= PRESETS.len() {
            return false;
        }
        let changed = index != self.expression;
        self.expression = index;
        self.expression_expires_at = 0;
        self.wink_left = false;
        self.wink_right = false;
        self.apply_preset();

        let flags = PRESETS[index as usize].flags;
        if flags & FLAG_WINK_LEFT != 0 {
            self.wink_left = true;
        }
        if flags & FLAG_WINK_RIGHT != 0 {
            self.wink_right = true;
        }
        if self.wink_left || self.wink_right {
            self.wink_until = self.last_update + 900;
            self.expression_expires_at = self.wink_until;
        }
        if changed {
            self.squash_vel -= 0.9;
            let wander = self.rnd_range(900.0, 2200.0) as u32;
            self.next_wander_at = self.last_update + wander;
        }
        true
    }

    pub fn set_expression_by_name(&mut self, name: &str) -> bool {
        match find_expression(name) {
            Some(i) => self.set_expression(i as u8),
            None => false,
        }
    }

    pub fn set_intensity(&mut self, value: u8) {
        self.intensity = clampf(value as f32, 0.0, 100.0) as u8;
        self.apply_preset();
    }

    pub fn set_mood(&mut self, mood: Mood) {
        self.mood = mood;
        self.schedule_next_blink(self.last_update);
    }

    pub fn set_speech_level(&mut self, level: u8) {
        self.speech_level = clampf(level as f32, 0.0, 100.0) as u8;
        self.speech_until = self.last_update + 150;
    }

    pub fn set_gaze(&mut self, x: i8, y: i8) {
        self.manual_gaze_x = clampf(x as f32 / 8.0, -1.0, 1.0);
        self.manual_gaze_y = clampf(y as f32 / 6.0, -1.0, 1.0);
        self.manual_gaze_until = self.last_update + 2400;
    }

    pub fn blink_now(&mut self, double_blink: bool) {
        self.start_blink(self.last_update, 200);
        self.blink_second = double_blink;
        self.blink_next = self.last_update + 4000;
    }

    pub fn wink(&mut self, left_side: bool) {
        if left_side {
            self.wink_left = true;
        } else {
            self.wink_right = true;
        }
        self.wink_until = self.last_update + 900;
    }

    fn schedule_next_blink(&mut self, now: u32) {
        let base = self.mood.blink_base_interval();
        let sleepy = if self.target.lid_open < 0.42 { 1.8 } else { 1.0 };
        let factor = self.rnd_range(0.55, 1.65);
        let mut interval = (base as f32 * factor * sleepy) as u32;
        if interval < 900 {
            interval = 900;
        }
        self.blink_next = now + interval;
    }

    fn start_blink(&mut self, now: u32, duration: u32) {
        self.blink_active = true;
        self.blink_start = now;
        self.blink_duration = duration;
        self.squash_vel -= 0.45;
    }

    fn blink_curve(p: f32) -> f32 {
        if p < 0.36 {
            smooth01(p / 0.36)
        } else if p < 0.56 {
            1.0
        } else {
            1.0 - smooth01((p - 0.56) / 0.44)
        }
    }

    pub fn snapshot(&self) -> Snapshot {
        Snapshot {
            name: crate::presets::expression_name(self.expression),
            lid_open: self.cur.lid_open,
            gaze_x: self.cur.gaze_x,
            gaze_y: self.cur.gaze_y,
            brow_raise: self.cur.brow_raise,
            brow_angle: self.cur.brow_angle,
            squint: self.cur.squint,
            upper_lid: self.cur.upper_lid,
            mouth_curve: self.cur.mouth_curve,
            mouth_open: self.cur.mouth_open,
            mouth_width: self.cur.mouth_width,
            squash: self.squash,
            blink_amount: self.blink_amount,
            mouth_style: self.mouth_style as u8,
            blinking: self.blink_active,
            winking_left: self.wink_left,
            winking_right: self.wink_right,
        }
    }
}

/// One spring step, exactly as `springTo()` in the C++.
#[inline]
fn spring_to(v: &mut f32, vel: &mut f32, target: f32, stiffness: f32, damping: f32, dt: f32) {
    let acc = (target - *v) * stiffness - *vel * damping;
    *vel += acc * dt;
    *v += *vel * dt;
}

fn spring_params(cur: &mut Params, vel: &mut Params, t: &Params, dt: f32, stiffness: f32, damping: f32) {
    spring_to(&mut cur.lid_open, &mut vel.lid_open, t.lid_open, stiffness, damping, dt);
    spring_to(&mut cur.eye_width, &mut vel.eye_width, t.eye_width, stiffness, damping, dt);
    spring_to(&mut cur.gaze_x, &mut vel.gaze_x, t.gaze_x, stiffness * 1.35, damping * 1.15, dt);
    spring_to(&mut cur.gaze_y, &mut vel.gaze_y, t.gaze_y, stiffness * 1.35, damping * 1.15, dt);
    spring_to(&mut cur.brow_raise, &mut vel.brow_raise, t.brow_raise, stiffness, damping, dt);
    spring_to(&mut cur.brow_angle, &mut vel.brow_angle, t.brow_angle, stiffness, damping, dt);
    spring_to(&mut cur.squint, &mut vel.squint, t.squint, stiffness, damping, dt);
    spring_to(&mut cur.upper_lid, &mut vel.upper_lid, t.upper_lid, stiffness, damping, dt);
    spring_to(&mut cur.pupil, &mut vel.pupil, t.pupil, stiffness, damping, dt);
    spring_to(&mut cur.mouth_curve, &mut vel.mouth_curve, t.mouth_curve, stiffness, damping, dt);
    spring_to(&mut cur.mouth_open, &mut vel.mouth_open, t.mouth_open, stiffness, damping, dt);
    spring_to(&mut cur.mouth_width, &mut vel.mouth_width, t.mouth_width, stiffness, damping, dt);
    spring_to(&mut cur.asym, &mut vel.asym, t.asym, stiffness, damping, dt);
}

#[allow(dead_code)]
const _W: usize = WIDTH;
#[allow(dead_code)]
const _H: usize = HEIGHT;
#[allow(dead_code)]
const _B: usize = FRAME_BYTES;
#[allow(dead_code)]
fn _lerp(a: f32, b: f32, t: f32) -> f32 {
    lerpf(a, b, t)
}

// ------------------------------ render layer -------------------------------
const PIVOT_X: f32 = 64.0;
const PIVOT_Y: f32 = 34.0;
const EYE_CY: f32 = 26.0;
const EYE_DX: f32 = 21.0;
const MOUTH_CY: f32 = 52.0;
const EYE_FULL_H: f32 = 24.0;

/// Squash/stretch and breathing, applied about the face pivot.
struct Xf {
    sx: f32,
    sy: f32,
    bob: f32,
}

impl Xf {
    fn x(&self, v: f32) -> f32 {
        PIVOT_X + (v - PIVOT_X) * self.sx
    }
    fn y(&self, v: f32) -> f32 {
        PIVOT_Y + (v - PIVOT_Y) * self.sy + self.bob
    }
    fn w(&self, v: f32) -> f32 {
        v * self.sx
    }
    fn h(&self, v: f32) -> f32 {
        v * self.sy
    }
}

#[allow(clippy::too_many_arguments)]
fn draw_one_eye(
    canvas: &mut Canvas,
    xf: &Xf,
    left_side: bool,
    openness: f32,
    half_w: f32,
    pupil_scale: f32,
    gx: f32,
    gy: f32,
    squint: f32,
    upper_lid: f32,
    lid_slant: f32,
    closed_happy: bool,
    heart: bool,
) {
    let cxw = PIVOT_X + if left_side { -EYE_DX } else { EYE_DX };
    let cx = xf.x(cxw);
    let cy = xf.y(EYE_CY);
    let rx = xf.w(half_w);
    let full = xf.h(EYE_FULL_H * 0.5);
    let upper = full * openness * (1.0 - 0.55 * upper_lid);
    let lower = full * openness * (1.0 - 0.55 * squint);

    if closed_happy {
        canvas.stroke_capsule(cx - rx * 0.95, cy + xf.h(2.6), cx, cy - xf.h(3.4), 1.8, false);
        canvas.stroke_capsule(cx, cy - xf.h(3.4), cx + rx * 0.95, cy + xf.h(2.6), 1.8, false);
        return;
    }
    if openness <= 0.09 {
        canvas.stroke_arc(cx, cy - xf.h(1.0), rx * 0.92, xf.h(2.6), 0.30, 2.84, 1.85, false);
        return;
    }
    if heart {
        canvas.fill_heart(cx, cy, rx * 0.80, false);
        return;
    }

    canvas.fill_lens(cx, cy, rx, upper, lower, false);

    // Slanted upper lid: the corner nearer the nose drops (angry) or rises (sad).
    if lid_slant.abs() > 1.3 && upper > xf.h(3.2) {
        let inner_x = cx + if left_side { rx } else { -rx };
        let outer_x = cx + if left_side { -rx } else { rx };
        let base_y = cy - upper * 0.58;
        let limit = upper * 0.55;
        let slant = clampf(lid_slant, -limit, limit);
        let inner_y = base_y + slant;
        let outer_y = base_y - slant * 0.35;
        let mut pts = [0.0f32; 14];
        for i in 0..5 {
            let t = i as f32 / 4.0;
            pts[2 * i] = lerpf(outer_x - 2.0, inner_x + 2.0, t);
            pts[2 * i + 1] = lerpf(outer_y, inner_y, t) - (t * 3.14159265).sin() * upper * 0.16;
        }
        pts[10] = inner_x + 2.0;
        pts[11] = inner_y - 26.0;
        pts[12] = outer_x - 2.0;
        pts[13] = outer_y - 26.0;
        canvas.fill_polygon(&pts, true);
    }

    let max_pupil = if upper < lower { upper } else { lower };
    let mut pr = xf.h(4.0) * pupil_scale;
    if pr > max_pupil * 0.80 {
        pr = max_pupil * 0.80;
    }
    if pr > 1.15 {
        let room_x = rx - pr - xf.w(1.6);
        let room_y = max_pupil - pr - xf.h(1.0);
        let px = cx + clampf(gx, -1.0, 1.0) * (if room_x > 0.0 { room_x } else { 0.0 });
        let py = cy + clampf(gy, -1.0, 1.0) * (if room_y > 0.0 { room_y } else { 0.0 });
        canvas.fill_circle(px, py, pr, true);
        let glare = if pr * 0.26 > 0.62 { pr * 0.26 } else { 0.62 };
        canvas.fill_circle(px - pr * 0.30, py - pr * 0.34, glare, false);
    }
}

fn draw_brow(
    canvas: &mut Canvas,
    xf: &Xf,
    left_side: bool,
    half_w: f32,
    eye_upper: f32,
    brow_raise: f32,
    brow_angle: f32,
) {
    let cxw = PIVOT_X + if left_side { -EYE_DX } else { EYE_DX };
    let cx = xf.x(cxw);
    let eye_top = xf.y(EYE_CY) - eye_upper;
    let mut base_y = eye_top - xf.h(5.2) - xf.h(brow_raise);
    let min_y = eye_top - xf.h(2.6);
    if base_y > min_y {
        base_y = min_y;
    }
    let half_brow = xf.w(half_w * 0.80);
    let tilt = brow_angle * xf.h(3.4);
    let inner_x = cx + if left_side { half_brow } else { -half_brow };
    let outer_x = cx + if left_side { -half_brow } else { half_brow };
    let inner_y = base_y - tilt;
    let outer_y = base_y + tilt * 0.42;
    let mid_x = (outer_x + inner_x) * 0.5;
    let mid_y = (outer_y + inner_y) * 0.5 - xf.h(0.4);
    canvas.stroke_capsule(outer_x, outer_y, mid_x, mid_y, xf.h(1.6), false);
    canvas.stroke_capsule(mid_x, mid_y, inner_x, inner_y, xf.h(1.3), false);
}

fn draw_mouth(canvas: &mut Canvas, xf: &Xf, style: Mouth, curve: f32, open: f32, width_px: f32) {
    let cx = xf.x(PIVOT_X);
    let cy = xf.y(MOUTH_CY);
    let half_w = xf.w(width_px * 0.62);
    let c = curve.abs();
    match style {
        Mouth::Neutral => {
            canvas.stroke_capsule(cx - half_w * 0.62, cy, cx + half_w * 0.62, cy, xf.h(1.35), false)
        }
        Mouth::Flat => {
            canvas.stroke_capsule(cx - half_w * 0.82, cy, cx + half_w * 0.82, cy, xf.h(1.20), false)
        }
        Mouth::Smile => {
            let ry = xf.h(1.6 + 4.6 * c);
            canvas.stroke_arc(cx, cy - xf.h(1.0), half_w, ry, 0.30, 2.84, xf.h(1.55), false);
        }
        Mouth::SmallSmile => {
            let ry = xf.h(1.0 + 2.2 * c);
            canvas.stroke_arc(cx, cy - xf.h(0.4), half_w * 0.70, ry, 0.45, 2.69, xf.h(1.40), false);
        }
        Mouth::Frown => {
            let ry = xf.h(1.4 + 3.8 * c);
            canvas.stroke_arc(cx, cy + ry, half_w * 0.86, ry, 3.50, 5.93, xf.h(1.50), false);
        }
        Mouth::Open => {
            let ry = xf.h(1.8 + 5.4 * open);
            canvas.fill_ellipse(cx, cy, half_w * 0.60, ry, false);
        }
        Mouth::Grin => {
            let h = xf.h(3.4 + 3.6 * open);
            canvas.fill_round_rect(cx - half_w, cy - h * 0.5, half_w * 2.0, h, xf.h(2.2), false);
            canvas.stroke_capsule(
                cx - half_w * 0.66,
                cy - h * 0.16,
                cx + half_w * 0.66,
                cy - h * 0.16,
                xf.h(0.85),
                true,
            );
        }
        Mouth::OShape => {
            let ry = xf.h(2.7 + 3.2 * open);
            let rx = half_w * 0.34;
            canvas.fill_ellipse(cx, cy, rx, ry, false);
            canvas.fill_ellipse(cx, cy, rx - xf.w(1.5), ry - xf.h(1.5), true);
        }
        Mouth::Wave => {
            let rx = half_w * 0.46;
            canvas.stroke_arc(cx - rx * 0.95, cy + xf.h(1.3), rx, xf.h(1.7), 3.45, 5.98, xf.h(1.30), false);
            canvas.stroke_arc(cx + rx * 0.95, cy - xf.h(1.3), rx, xf.h(1.7), 0.35, 2.79, xf.h(1.30), false);
        }
        Mouth::Smirk => {
            canvas.stroke_arc(
                cx + half_w * 0.12,
                cy - xf.h(1.0),
                half_w * 0.78,
                xf.h(1.4 + 3.4 * c),
                0.22,
                2.05,
                xf.h(1.55),
                false,
            );
        }
    }
}

impl Engine {
    pub fn update(&mut self, now_ms: u32) {
        if !self.initialised {
            self.reset(now_ms, 0x9E37_79B9);
        }
        let mut dt = (now_ms.wrapping_sub(self.last_update)) as f32 * 0.001;
        if dt > 0.09 {
            dt = 0.09;
        }
        if dt < 0.001 {
            dt = 0.001;
        }
        self.last_update = now_ms;

        if self.speech_level != 0 && (now_ms as i32 - self.speech_until as i32) >= 0 {
            self.speech_level = 0;
        }
        if self.expression_expires_at != 0
            && (now_ms as i32 - self.expression_expires_at as i32) >= 0
        {
            self.expression_expires_at = 0;
            self.wink_left = false;
            self.wink_right = false;
            let name = self.mood.expression_name();
            self.set_expression_by_name(name);
        }
        if (self.wink_left || self.wink_right)
            && (now_ms as i32 - self.wink_until as i32) >= 0
        {
            self.wink_left = false;
            self.wink_right = false;
        }

        // ---- blink scheduler --------------------------------------------------
        if !self.blink_active && (now_ms as i32 - self.blink_next as i32) >= 0 {
            let mut duration = 220u32;
            if self.target.lid_open < 0.42 && self.rnd_chance(0.35) {
                duration = 420;
            } else if self.rnd_chance(0.06) {
                duration = 360;
            }
            self.start_blink(now_ms, duration);
            self.blink_second = self.rnd_chance(0.08);
        }
        if self.blink_active {
            let elapsed = now_ms.wrapping_sub(self.blink_start);
            if elapsed >= self.blink_duration {
                self.blink_active = false;
                self.blink_amount = 0.0;
                if self.blink_second {
                    self.blink_second = false;
                    let gap = self.rnd_range(130.0, 240.0) as u32;
                    self.blink_next = now_ms + gap;
                } else {
                    self.schedule_next_blink(now_ms);
                }
            } else {
                self.blink_amount = Self::blink_curve(elapsed as f32 / self.blink_duration as f32);
            }
        }

        // ---- gaze: wander plus micro-saccades ---------------------------------
        if (now_ms as i32 - self.next_wander_at as i32) >= 0 {
            let lively = matches!(self.mood, Mood::Idle | Mood::Music | Mood::Listening);
            if lively {
                if self.rnd_chance(0.16) {
                    self.wander_target_x = self.rnd_range(-0.62, 0.62);
                    self.wander_target_y = self.rnd_range(-0.32, 0.36);
                } else {
                    self.wander_target_x = self.rnd_range(-0.26, 0.26);
                    self.wander_target_y = self.rnd_range(-0.18, 0.20);
                }
            } else {
                self.wander_target_x = 0.0;
                self.wander_target_y = 0.0;
            }
            let next = self.rnd_range(1600.0, 3900.0) as u32;
            self.next_wander_at = now_ms + next;
        }
        if (now_ms as i32 - self.next_micro_at as i32) >= 0 {
            self.micro_x = self.rnd_range(-0.045, 0.045);
            self.micro_y = self.rnd_range(-0.03, 0.03);
            let next = self.rnd_range(650.0, 1750.0) as u32;
            self.next_micro_at = now_ms + next;
        }

        // ---- idle micro-expressions -------------------------------------------
        if (now_ms as i32 - self.next_squint_at as i32) >= 0 {
            self.squint_blip_target = self.rnd_range(0.12, 0.3);
            self.squint_blip_until = now_ms + 240;
            let next = self.rnd_range(7000.0, 16000.0) as u32;
            self.next_squint_at = now_ms + next;
        }
        if self.squint_blip_until != 0
            && (now_ms as i32 - self.squint_blip_until as i32) >= 0
        {
            self.squint_blip_target = 0.0;
            self.squint_blip_until = 0;
        }
        if (now_ms as i32 - self.next_brow_at as i32) >= 0 {
            self.brow_blip_target = self.rnd_range(0.5, 1.6);
            self.brow_blip_until = now_ms + 300;
            let next = self.rnd_range(9000.0, 20000.0) as u32;
            self.next_brow_at = now_ms + next;
        }
        if self.brow_blip_until != 0 && (now_ms as i32 - self.brow_blip_until as i32) >= 0 {
            self.brow_blip_target = 0.0;
            self.brow_blip_until = 0;
        }

        self.breath_phase += dt;
        let breath = (self.breath_phase * 6.28318530718 / 4.6).sin();
        self.bob = 0.55 * breath;

        // ---- assemble this frame's target -------------------------------------
        let mut t = self.base;
        let manual = self.manual_gaze_until != 0
            && (self.manual_gaze_until as i32 - now_ms as i32) > 0;
        if manual {
            t.gaze_x = self.manual_gaze_x;
            t.gaze_y = self.manual_gaze_y;
            self.wander_target_x = 0.0;
            self.wander_target_y = 0.0;
        } else {
            t.gaze_x = clampf(self.base.gaze_x + self.wander_x + self.micro_x, -1.0, 1.0);
            t.gaze_y = clampf(self.base.gaze_y + self.wander_y + self.micro_y, -1.0, 1.0);
        }
        t.squint = clampf(self.base.squint + self.squint_blip, 0.0, 1.0);
        t.brow_raise = clampf(self.base.brow_raise + self.brow_blip, -4.5, 4.5);
        if self.mood == Mood::Speaking && self.speech_level > 0 {
            let s = self.speech_level as f32 / 100.0;
            t.mouth_open = clampf(self.base.mouth_open + s * 0.95, 0.0, 1.0);
            t.mouth_curve = clampf(self.base.mouth_curve + s * 0.15, -1.0, 1.0);
            t.eye_width = clampf(self.base.eye_width + s * 1.5, 14.0, 32.0);
        }
        self.target = t;

        // ---- integrate ---------------------------------------------------------
        let mut steps = (dt / 0.016).ceil() as i32;
        if steps < 1 {
            steps = 1;
        }
        if steps > 6 {
            steps = 6;
        }
        let h = dt / steps as f32;
        for _ in 0..steps {
            spring_params(&mut self.cur, &mut self.vel, &t, h, 330.0, 34.0);
            spring_to(&mut self.wander_x, &mut self.wander_vel_x, self.wander_target_x, 900.0, 52.0, h);
            spring_to(&mut self.wander_y, &mut self.wander_vel_y, self.wander_target_y, 900.0, 52.0, h);
            spring_to(&mut self.squint_blip, &mut self.squint_blip_vel, self.squint_blip_target, 300.0, 32.0, h);
            spring_to(&mut self.brow_blip, &mut self.brow_blip_vel, self.brow_blip_target, 260.0, 30.0, h);
            spring_to(&mut self.squash, &mut self.squash_vel, 1.0, 250.0, 24.0, h);
        }

        self.cur.lid_open = clampf(self.cur.lid_open, 0.0, 1.0);
        self.cur.gaze_x = clampf(self.cur.gaze_x, -1.05, 1.05);
        self.cur.gaze_y = clampf(self.cur.gaze_y, -1.05, 1.05);
        self.cur.squint = clampf(self.cur.squint, 0.0, 1.0);
        self.cur.upper_lid = clampf(self.cur.upper_lid, 0.0, 1.0);
        self.cur.brow_angle = clampf(self.cur.brow_angle, -1.1, 1.1);
        self.cur.pupil = clampf(self.cur.pupil, 0.55, 1.55);
        self.cur.mouth_curve = clampf(self.cur.mouth_curve, -1.0, 1.0);
        self.cur.mouth_open = clampf(self.cur.mouth_open, 0.0, 1.0);
        self.cur.mouth_width = clampf(self.cur.mouth_width, 8.0, 27.0);
        self.cur.eye_width = clampf(self.cur.eye_width, 13.0, 33.0);
        self.cur.asym = clampf(self.cur.asym, 0.0, 1.0);
        self.cur.lid_open = clampf(self.cur.lid_open * (1.0 - self.blink_amount), 0.0, 1.0);

        // ---- mouth style (110 ms hysteresis) -----------------------------------
        let mut style = PRESETS[self.expression as usize].mouth;
        if self.mood == Mood::Speaking && self.speech_level > 55 {
            style = Mouth::Open;
        }
        if style != self.mouth_style && now_ms.wrapping_sub(self.style_changed_at) >= 110 {
            self.mouth_style = style;
            self.style_changed_at = now_ms;
        }
    }

    pub fn render(&mut self, now_ms: u32, out: &mut [u8; FRAME_BYTES]) {
        if !self.initialised {
            self.update(now_ms);
        }
        self.canvas.clear();

        let breath = self.bob / 0.55;
        let squash = clampf(self.squash, 0.86, 1.14) * (1.0 + 0.010 * breath);
        let xf = Xf { sy: squash, sx: 1.0 / squash.sqrt(), bob: self.bob };

        let preset = &PRESETS[self.expression as usize];
        let strong = self.intensity > 15;
        let heart = strong && (preset.flags & FLAG_HEART_EYES != 0);
        let closed_happy = strong && (preset.flags & FLAG_CLOSED_HAPPY != 0);

        let mut open_l = self.cur.lid_open;
        let mut open_r = self.cur.lid_open;
        if self.cur.asym > 0.01 {
            open_l *= 1.0 - 0.22 * self.cur.asym;
            open_r *= 1.0 + 0.10 * self.cur.asym;
        }
        if self.wink_left {
            open_l = 0.0;
        }
        if self.wink_right {
            open_r = 0.0;
        }

        let half_w = self.cur.eye_width * 0.5;
        let full_half = EYE_FULL_H * 0.5;
        let upper_l = full_half * open_l * (1.0 - 0.55 * self.cur.upper_lid);
        let upper_r = full_half * open_r * (1.0 - 0.55 * self.cur.upper_lid);
        let slant = -self.cur.brow_angle * xf.h(3.2);

        let cur = self.cur;
        draw_one_eye(&mut self.canvas, &xf, true, open_l, half_w, cur.pupil, cur.gaze_x, cur.gaze_y,
                     cur.squint, cur.upper_lid, slant, closed_happy, heart);
        draw_one_eye(&mut self.canvas, &xf, false, open_r, half_w, cur.pupil, cur.gaze_x, cur.gaze_y,
                     cur.squint, cur.upper_lid, slant, closed_happy, heart);
        draw_brow(&mut self.canvas, &xf, true, half_w, xf.h(upper_l), cur.brow_raise, cur.brow_angle);
        draw_brow(&mut self.canvas, &xf, false, half_w, xf.h(upper_r), cur.brow_raise, cur.brow_angle);
        draw_mouth(&mut self.canvas, &xf, self.mouth_style, cur.mouth_curve, cur.mouth_open, cur.mouth_width);

        self.canvas.compose(out);
    }

    pub fn render_at(&mut self, now_ms: u32, out: &mut [u8; FRAME_BYTES]) {
        self.update(now_ms);
        self.render(now_ms, out);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::presets::PRESETS;

    fn hash(frame: &[u8; FRAME_BYTES]) -> u32 {
        let mut h: u32 = 2166136261;
        for b in frame {
            h ^= *b as u32;
            h = h.wrapping_mul(16777619);
        }
        h
    }

    fn settled(index: u8) -> u32 {
        let mut e = Engine::new(0, 1);
        e.set_expression(index);
        let mut t = 0;
        for _ in 0..180 {
            t += 33;
            e.update(t);
        }
        let mut frame = [0u8; FRAME_BYTES];
        e.render(t, &mut frame);
        hash(&frame)
    }

    #[test]
    fn every_preset_renders_and_differs() {
        let mut hashes = Vec::new();
        for i in 0..PRESETS.len() as u8 {
            let h = settled(i);
            hashes.push(h);
        }
        let unique: std::collections::HashSet<u32> = hashes.iter().copied().collect();
        // 49, not 50: wink_left and wink_right settle to the same face because a
        // wink is a 900 ms gesture and the harness hashes the frame after 180
        // frames (~6 s). That is the C++ engine's own behaviour, matched here.
        assert_eq!(unique.len(), 49);
        let wink_l = crate::presets::find_expression("wink_left").unwrap();
        let wink_r = crate::presets::find_expression("wink_right").unwrap();
        assert_eq!(hashes[wink_l], hashes[wink_r]);
    }

    #[test]
    fn the_engine_is_deterministic_for_a_seed() {
        assert_eq!(settled(1), settled(1));
    }

    #[test]
    fn neutral_matches_the_cpp_reference_hash() {
        // From harness.cpp run against the C++ engine (v1.0.0, seed 1, 180 frames).
        assert_eq!(settled(0), 0x4c072469); // neutral
        assert_eq!(settled(1), 0x07d7b228); // happy
        assert_eq!(settled(2), 0x5c955250); // very_happy
        assert_eq!(settled(30), 0x285559d8); // love
    }

    #[test]
    fn animation_frames_match_the_cpp_reference() {
        let mut e = Engine::new(0, 7);
        e.set_mood(Mood::Idle);
        let mut t = 0u32;
        let mut frame = [0u8; FRAME_BYTES];
        let mut first = 0u32;
        for i in 0..240 {
            t += 33;
            match i {
                20 => e.blink_now(false),
                40 => e.blink_now(true),
                60 => e.set_gaze(3, -2),
                80 => e.set_mood(Mood::Speaking),
                90 => e.set_speech_level(80),
                120 => e.set_mood(Mood::Thinking),
                160 => e.wink(true),
                200 => e.set_mood(Mood::Idle),
                _ => {}
            }
            e.update(t);
            e.render(t, &mut frame);
            if i == 0 {
                first = hash(&frame);
            }
        }
        assert_eq!(first, 0xd78a87db);
    }
}
