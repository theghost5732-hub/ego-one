//! Drawing primitives on the 1-bit framebuffer.
//!
//! These are the operations the firmware gets from U8g2 (`drawRBox`, `drawDisc`,
//! `drawEllipse` with quadrant flags, `drawHLine`, `drawLine`). They are
//! reimplemented here in integer math so every port draws the same shape, and so
//! the same code can run on a host, in C, or in MicroPython.

use crate::fb::Framebuffer;

/// Filled horizontal line.
pub fn hline(fb: &mut Framebuffer, x: i16, y: i16, len: i16, on: bool) {
    for i in 0..len {
        fb.set_pixel(x + i, y, on);
    }
}

/// Filled vertical line.
pub fn vline(fb: &mut Framebuffer, x: i16, y: i16, len: i16, on: bool) {
    for i in 0..len {
        fb.set_pixel(x, y + i, on);
    }
}

/// Bresenham line, the same slope the firmware's `drawLine` produces.
pub fn line(fb: &mut Framebuffer, x0: i16, y0: i16, x1: i16, y1: i16, on: bool) {
    let dx = (x1 - x0).abs();
    let dy = -(y1 - y0).abs();
    let sx = if x0 < x1 { 1 } else { -1 };
    let sy = if y0 < y1 { 1 } else { -1 };
    let mut err = dx + dy;
    let (mut x, mut y) = (x0, y0);
    loop {
        fb.set_pixel(x, y, on);
        if x == x1 && y == y1 {
            break;
        }
        let e2 = 2 * err;
        if e2 >= dy {
            err += dy;
            x += sx;
        }
        if e2 <= dx {
            err += dx;
            y += sy;
        }
    }
}

/// Filled circle (`drawDisc`).
pub fn disc(fb: &mut Framebuffer, cx: i16, cy: i16, r: i16, on: bool) {
    if r < 0 {
        return;
    }
    for dy in -r..=r {
        let span = isqrt(r * r - dy * dy);
        hline(fb, cx - span, cy + dy, 2 * span + 1, on);
    }
}

/// Circle outline (`drawCircle`), midpoint algorithm.
pub fn circle(fb: &mut Framebuffer, cx: i16, cy: i16, r: i16, on: bool) {
    if r < 0 {
        return;
    }
    let (mut x, mut y, mut err) = (r, 0i16, 1 - r);
    while x >= y {
        for (px, py) in [
            (x, y),
            (y, x),
            (-y, x),
            (-x, y),
            (-x, -y),
            (-y, -x),
            (y, -x),
            (x, -y),
        ] {
            fb.set_pixel(cx + px, cy + py, on);
        }
        y += 1;
        if err < 0 {
            err += 2 * y + 1;
        } else {
            x -= 1;
            err += 2 * (y - x) + 1;
        }
    }
}

/// Filled rounded rectangle (`drawRBox`), radius clamped to half the short side.
pub fn rbox(fb: &mut Framebuffer, x: i16, y: i16, w: i16, h: i16, radius: i16, on: bool) {
    if w <= 0 || h <= 0 {
        return;
    }
    let r = radius.clamp(0, w.min(h) / 2);
    for row in 0..h {
        let dy = if row < r {
            r - row
        } else if row >= h - r {
            row - (h - r) + 1
        } else {
            0
        };
        let inset = if dy == 0 { 0 } else { r - isqrt((r * r - dy * dy).max(0)) };
        hline(fb, x + inset, y + row, w - 2 * inset, on);
    }
}

/// Filled axis-aligned rectangle.
pub fn rect(fb: &mut Framebuffer, x: i16, y: i16, w: i16, h: i16, on: bool) {
    for row in 0..h {
        hline(fb, x, y + row, w, on);
    }
}

/// Filled triangle (used for the heart eyes).
pub fn triangle(fb: &mut Framebuffer, p: [(i16, i16); 3], on: bool) {
    let (mut min_x, mut max_x) = (p[0].0, p[0].0);
    let (mut min_y, mut max_y) = (p[0].1, p[0].1);
    for (x, y) in p {
        min_x = min_x.min(x);
        max_x = max_x.max(x);
        min_y = min_y.min(y);
        max_y = max_y.max(y);
    }
    for y in min_y..=max_y {
        let mut left = i16::MAX;
        let mut right = i16::MIN;
        for i in 0..3 {
            let (x0, y0) = p[i];
            let (x1, y1) = p[(i + 1) % 3];
            if (y0 <= y && y1 >= y) || (y1 <= y && y0 >= y) {
                if y0 == y1 {
                    left = left.min(x0.min(x1));
                    right = right.max(x0.max(x1));
                } else {
                    let t = (y - y0) as f32 / (y1 - y0) as f32;
                    let x = x0 as f32 + t * (x1 - x0) as f32;
                    left = left.min(x as i16);
                    right = right.max(x as i16);
                }
            }
        }
        if left <= right {
            hline(fb, left, y, right - left + 1, on);
        }
    }
}

/// Half of an ellipse, drawn as a dense parametric arc so it never has gaps.
///
/// `upper` picks the half above `cy` (a frown) or below it (a smile), matching
/// U8g2's `U8G2_DRAW_UPPER_*` / `U8G2_DRAW_LOWER_*` flags in the firmware.
pub fn half_ellipse(
    fb: &mut Framebuffer,
    cx: i16,
    cy: i16,
    rx: i16,
    ry: i16,
    upper: bool,
    on: bool,
) {
    if rx <= 0 || ry <= 0 {
        return;
    }
    let steps = (4 * (rx + ry)).max(16) as i32;
    let mut last: Option<(i16, i16)> = None;
    for i in 0..=steps {
        // 0..pi
        let t = std::f32::consts::PI * (i as f32) / (steps as f32);
        let x = cx + (rx as f32 * t.cos()).round() as i16;
        let dy = (ry as f32 * t.sin()).round() as i16;
        let y = if upper { cy - dy } else { cy + dy };
        if let Some((lx, ly)) = last {
            line(fb, lx, ly, x, y, on);
        }
        last = Some((x, y));
    }
}

/// Integer square root, exact for the ranges this renderer uses.
pub fn isqrt(n: i16) -> i16 {
    if n <= 0 {
        return 0;
    }
    let mut x = n;
    let mut y = (x + 1) / 2;
    while y < x {
        x = y;
        y = (x + n / x) / 2;
    }
    x
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn isqrt_is_exact_for_the_renderer_range() {
        assert_eq!(isqrt(0), 0);
        assert_eq!(isqrt(1), 1);
        assert_eq!(isqrt(24), 4);
        assert_eq!(isqrt(25), 5);
        assert_eq!(isqrt(900), 30);
        for n in 0..=400i16 {
            let r = isqrt(n);
            assert!(r * r <= n && (r + 1) * (r + 1) > n, "n={n} r={r}");
        }
    }

    #[test]
    fn hline_and_line_are_bounded() {
        let mut fb = Framebuffer::new();
        hline(&mut fb, -5, 3, 200, true);
        assert_eq!(fb.lit(), 128);
        let mut fb2 = Framebuffer::new();
        line(&mut fb2, 0, 0, 127, 63, true);
        assert!(fb2.pixel(0, 0) && fb2.pixel(127, 63));
        assert!(fb2.lit() >= 64);
    }

    #[test]
    fn disc_area_is_close_to_pi_r_squared() {
        let mut fb = Framebuffer::new();
        disc(&mut fb, 64, 32, 10, true);
        let area = fb.lit() as f32;
        let expected = std::f32::consts::PI * 100.0;
        assert!((area - expected).abs() / expected < 0.15, "area={area}");
    }

    #[test]
    fn rbox_is_symmetric_and_inside_its_box() {
        let mut fb = Framebuffer::new();
        rbox(&mut fb, 20, 20, 40, 12, 6, true);
        // Corners of the bounding box stay clear because of the radius.
        assert!(!fb.pixel(20, 20));
        assert!(!fb.pixel(59, 31));
        // A pill (radius = half the height) has no full-width row: every row is
        // inset by the corner arc, and the middle row is inset by one pixel.
        assert!(fb.pixel(21, 26) && fb.pixel(58, 26));
        assert!(!fb.pixel(20, 26));
        // Left and right halves mirror.
        for y in 20..32 {
            for x in 20..40 {
                assert_eq!(fb.pixel(x, y), fb.pixel(79 - x, y), "({x},{y})");
            }
        }
    }

    #[test]
    fn half_ellipse_arcs_go_the_right_way() {
        let mut fb = Framebuffer::new();
        half_ellipse(&mut fb, 64, 40, 10, 4, false, true);
        // Lower arc: the ends sit at cy, the middle hangs below it.
        assert!(fb.pixel(54, 40) || fb.pixel(55, 40) || fb.pixel(53, 40));
        assert!(fb.pixel(64, 44));
        assert!(!fb.pixel(64, 36));

        let mut fb2 = Framebuffer::new();
        half_ellipse(&mut fb2, 64, 40, 10, 4, true, true);
        assert!(fb2.pixel(64, 36));
        assert!(!fb2.pixel(64, 44));
    }

    #[test]
    fn triangle_fills_its_interior() {
        let mut fb = Framebuffer::new();
        triangle(&mut fb, [(10, 10), (30, 10), (20, 30)], true);
        assert!(fb.pixel(20, 11));
        assert!(fb.pixel(20, 25));
        assert!(!fb.pixel(11, 25));
    }
}
