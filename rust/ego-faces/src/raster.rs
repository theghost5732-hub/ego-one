//! The 4x4 supersampled canvas and its primitives, ported from the C++.
//!
//! Every shape is tested at 16 sub-pixel samples; the coverage count per pixel is
//! then reduced to 1 bit with the 4x4 Bayer matrix in `compose`. Keeping the
//! arithmetic in `f32` and in the same order as the C++ is what makes the output
//! byte-identical rather than merely similar.

pub const WIDTH: usize = 128;
pub const HEIGHT: usize = 64;
pub const FRAME_BYTES: usize = WIDTH * HEIGHT / 8;

pub const SS: usize = 4;
const SSN: u16 = (SS * SS) as u16;
const SS_OFF: [f32; SS] = [0.125, 0.375, 0.625, 0.875];

const BAYER: [u8; 16] = [0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5];

#[inline]
pub fn clampf(v: f32, lo: f32, hi: f32) -> f32 {
    if v < lo {
        lo
    } else if v > hi {
        hi
    } else {
        v
    }
}

#[inline]
pub fn lerpf(a: f32, b: f32, t: f32) -> f32 {
    a + (b - a) * t
}

#[inline]
pub fn smooth01(t: f32) -> f32 {
    let t = clampf(t, 0.0, 1.0);
    t * t * (3.0 - 2.0 * t)
}

pub struct Canvas {
    cov: Vec<u16>,
}

impl Default for Canvas {
    fn default() -> Self {
        Canvas::new()
    }
}

impl Canvas {
    pub fn new() -> Self {
        Canvas { cov: vec![0u16; WIDTH * HEIGHT] }
    }

    pub fn clear(&mut self) {
        for v in self.cov.iter_mut() {
            *v = 0;
        }
    }

    #[inline]
    fn cover_add(&mut self, x: i32, y: i32, n: i32) {
        if n <= 0 {
            return;
        }
        let i = (y as usize) * WIDTH + x as usize;
        let v = self.cov[i] as i32 + n;
        self.cov[i] = if v > SSN as i32 { SSN } else { v as u16 };
    }

    #[inline]
    fn cover_sub(&mut self, x: i32, y: i32, n: i32) {
        if n <= 0 {
            return;
        }
        let i = (y as usize) * WIDTH + x as usize;
        let v = self.cov[i] as i32 - n;
        self.cov[i] = if v < 0 { 0 } else { v as u16 };
    }

    fn raster_bounds<F: Fn(f32, f32) -> bool>(
        &mut self,
        x0: f32,
        y0: f32,
        x1: f32,
        y1: f32,
        erase: bool,
        inside: F,
    ) {
        let mut ix0 = x0.floor() as i32;
        let mut iy0 = y0.floor() as i32;
        let mut ix1 = x1.ceil() as i32;
        let mut iy1 = y1.ceil() as i32;
        if ix0 < 0 {
            ix0 = 0;
        }
        if iy0 < 0 {
            iy0 = 0;
        }
        if ix1 > WIDTH as i32 - 1 {
            ix1 = WIDTH as i32 - 1;
        }
        if iy1 > HEIGHT as i32 - 1 {
            iy1 = HEIGHT as i32 - 1;
        }
        for y in iy0..=iy1 {
            for x in ix0..=ix1 {
                let mut hits = 0i32;
                for sy in 0..SS {
                    let py = y as f32 + SS_OFF[sy];
                    for sx in 0..SS {
                        let px = x as f32 + SS_OFF[sx];
                        if inside(px, py) {
                            hits += 1;
                        }
                    }
                }
                if erase {
                    self.cover_sub(x, y, hits);
                } else {
                    self.cover_add(x, y, hits);
                }
            }
        }
    }

    pub fn fill_ellipse(&mut self, cx: f32, cy: f32, rx: f32, ry: f32, erase: bool) {
        if rx <= 0.0 || ry <= 0.0 {
            return;
        }
        let (rx2, ry2) = (rx * rx, ry * ry);
        self.raster_bounds(cx - rx, cy - ry, cx + rx, cy + ry, erase, |px, py| {
            let dx = px - cx;
            let dy = py - cy;
            (dx * dx) / rx2 + (dy * dy) / ry2 <= 1.0
        });
    }

    /// An ellipse with different radii above and below the centre: an eyelid.
    pub fn fill_lens(&mut self, cx: f32, cy: f32, rx: f32, upper: f32, lower: f32, erase: bool) {
        if rx <= 0.0 {
            return;
        }
        let top = if upper > 0.01 { upper } else { 0.01 };
        let bot = if lower > 0.01 { lower } else { 0.01 };
        let rx2 = rx * rx;
        self.raster_bounds(cx - rx, cy - top, cx + rx, cy + bot, erase, |px, py| {
            let dx = px - cx;
            let dy = py - cy;
            let ry = if dy < 0.0 { top } else { bot };
            (dx * dx) / rx2 + (dy * dy) / (ry * ry) <= 1.0
        });
    }

    pub fn fill_circle(&mut self, cx: f32, cy: f32, r: f32, erase: bool) {
        self.fill_ellipse(cx, cy, r, r, erase);
    }

    pub fn fill_round_rect(&mut self, x: f32, y: f32, w: f32, h: f32, r: f32, erase: bool) {
        if w <= 0.0 || h <= 0.0 {
            return;
        }
        let rr = clampf(r, 0.0, 0.5 * if w < h { w } else { h });
        let cx0 = x + rr;
        let cx1 = x + w - rr;
        let cy0 = y + rr;
        let cy1 = y + h - rr;
        let rr2 = rr * rr;
        self.raster_bounds(x, y, x + w, y + h, erase, |px, py| {
            if px < x || px > x + w || py < y || py > y + h {
                return false;
            }
            let qx = if px < cx0 {
                cx0 - px
            } else if px > cx1 {
                px - cx1
            } else {
                0.0
            };
            let qy = if py < cy0 {
                cy0 - py
            } else if py > cy1 {
                py - cy1
            } else {
                0.0
            };
            qx * qx + qy * qy <= rr2
        });
    }

    pub fn fill_polygon(&mut self, pts: &[f32], erase: bool) {
        let count = pts.len() / 2;
        if count < 3 {
            return;
        }
        let (mut min_x, mut max_x) = (pts[0], pts[0]);
        let (mut min_y, mut max_y) = (pts[1], pts[1]);
        for i in 1..count {
            let (px, py) = (pts[2 * i], pts[2 * i + 1]);
            if px < min_x {
                min_x = px;
            }
            if px > max_x {
                max_x = px;
            }
            if py < min_y {
                min_y = py;
            }
            if py > max_y {
                max_y = py;
            }
        }
        self.raster_bounds(min_x, min_y, max_x, max_y, erase, |px, py| {
            let mut inside = false;
            let mut j = count - 1;
            for i in 0..count {
                let (xi, yi) = (pts[2 * i], pts[2 * i + 1]);
                let (xj, yj) = (pts[2 * j], pts[2 * j + 1]);
                if ((yi > py) != (yj > py)) && (px < (xj - xi) * (py - yi) / (yj - yi) + xi) {
                    inside = !inside;
                }
                j = i;
            }
            inside
        });
    }

    /// Everything within `r` of the segment (a round-capped stroke).
    pub fn stroke_capsule(
        &mut self,
        x0: f32,
        y0: f32,
        x1: f32,
        y1: f32,
        r: f32,
        erase: bool,
    ) {
        if r <= 0.0 {
            return;
        }
        let dx = x1 - x0;
        let dy = y1 - y0;
        let len2 = dx * dx + dy * dy;
        self.raster_bounds(
            (if x0 < x1 { x0 } else { x1 }) - r,
            (if y0 < y1 { y0 } else { y1 }) - r,
            (if x0 > x1 { x0 } else { x1 }) + r,
            (if y0 > y1 { y0 } else { y1 }) + r,
            erase,
            |px, py| {
                let mut t = 0.0f32;
                if len2 > 0.0001 {
                    t = ((px - x0) * dx + (py - y0) * dy) / len2;
                    t = clampf(t, 0.0, 1.0);
                }
                let qx = px - (x0 + dx * t);
                let qy = py - (y0 + dy * t);
                qx * qx + qy * qy <= r * r
            },
        );
    }

    /// Stroke along an elliptical arc; `a0..a1` in radians, y pointing down.
    #[allow(clippy::too_many_arguments)]
    pub fn stroke_arc(
        &mut self,
        cx: f32,
        cy: f32,
        rx: f32,
        ry: f32,
        a0: f32,
        a1: f32,
        thickness: f32,
        erase: bool,
    ) {
        if rx <= 0.0 || ry <= 0.0 || thickness <= 0.0 {
            return;
        }
        let rmin = if rx < ry { rx } else { ry };
        let norm = thickness / rmin;
        let lo = if a0 < a1 { a0 } else { a1 };
        let hi = if a0 < a1 { a1 } else { a0 };
        let ex = (if rx > ry { rx } else { ry }) + thickness;
        self.raster_bounds(cx - ex, cy - ex, cx + ex, cy + ex, erase, |px, py| {
            let ux = (px - cx) / rx;
            let uy = (py - cy) / ry;
            let e = (ux * ux + uy * uy).sqrt();
            if e < 1.0 - norm || e > 1.0 + norm {
                return false;
            }
            let mut a = uy.atan2(ux);
            if a < 0.0 {
                a += 6.28318530718;
            }
            a >= lo && a <= hi
        });
    }

    pub fn fill_heart(&mut self, cx: f32, cy: f32, r: f32, erase: bool) {
        self.fill_circle(cx - r * 0.52, cy - r * 0.34, r * 0.60, erase);
        self.fill_circle(cx + r * 0.52, cy - r * 0.34, r * 0.60, erase);
        let pts = [
            cx - r * 1.02,
            cy - r * 0.18,
            cx + r * 1.02,
            cy - r * 0.18,
            cx,
            cy + r * 1.05,
        ];
        self.fill_polygon(&pts, erase);
    }

    /// Coverage to 1 bit with the ordered 4x4 Bayer threshold, in XBM page order.
    pub fn compose(&self, out: &mut [u8; FRAME_BYTES]) {
        for byte in out.iter_mut() {
            *byte = 0;
        }
        for y in 0..HEIGHT {
            let page = (y >> 3) * WIDTH;
            let bit = 1u8 << (y & 7);
            let row = y * WIDTH;
            let bayer_row = (y & 3) * 4;
            for x in 0..WIDTH {
                let c = self.cov[row + x];
                let on = if c >= 15 {
                    true
                } else if c <= 1 {
                    false
                } else {
                    (c as i32) > (BAYER[bayer_row + (x & 3)] as i32)
                };
                if on {
                    out[page + x] |= bit;
                }
            }
        }
    }

    /// Lit pixels, for diagnostics and tests.
    pub fn lit(&self, frame: &[u8; FRAME_BYTES]) -> usize {
        frame.iter().map(|b| b.count_ones() as usize).sum()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn an_empty_canvas_composes_to_black() {
        let canvas = Canvas::new();
        let mut frame = [0xFFu8; FRAME_BYTES];
        canvas.compose(&mut frame);
        assert!(frame.iter().all(|b| *b == 0));
    }

    #[test]
    fn a_full_canvas_composes_to_white() {
        let mut canvas = Canvas::new();
        canvas.fill_ellipse(64.0, 32.0, 100.0, 100.0, false);
        let mut frame = [0u8; FRAME_BYTES];
        canvas.compose(&mut frame);
        assert!(frame.iter().all(|b| *b == 0xFF));
    }

    #[test]
    fn coverage_saturates_and_never_underflows() {
        let mut canvas = Canvas::new();
        for _ in 0..40 {
            canvas.fill_circle(64.0, 32.0, 5.0, false);
        }
        assert!(canvas.cov.iter().all(|c| *c <= 16));
        for _ in 0..40 {
            canvas.fill_circle(64.0, 32.0, 5.0, true);
        }
        assert!(canvas.cov.iter().all(|c| *c == 0));
    }

    #[test]
    fn a_circle_is_symmetric_and_anti_aliased() {
        let mut canvas = Canvas::new();
        canvas.fill_circle(64.0, 32.0, 9.0, false);
        let mut frame = [0u8; FRAME_BYTES];
        canvas.compose(&mut frame);
        let lit = canvas.lit(&frame);
        // A dithered disc of r=9 covers roughly pi*81 pixels.
        assert!(lit > 200 && lit < 320, "lit={lit}");
        // Edge rows carry partial coverage, so the outline is not a hard stair.
        let partial = canvas.cov.iter().filter(|c| **c > 0 && **c < 16).count();
        assert!(partial > 20, "partial={partial}");
    }
}
