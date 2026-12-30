//! 1-bit 128x64 framebuffer in the SSD1306 page layout.
//!
//! The buffer is stored exactly the way the OLED wants it (8 pages of 128 bytes,
//! bit 0 = top row of the page) so the same bytes a renderer produces can be
//! pushed straight down I2C, and the same bytes can be encoded as a PNG.

pub const WIDTH: usize = 128;
pub const HEIGHT: usize = 64;
pub const PAGES: usize = HEIGHT / 8;
pub const BYTES: usize = WIDTH * PAGES;

/// Anything that can accept a single pixel: lets the font and the sheet builder
/// write into a 128x64 buffer or into a larger preview canvas without duplicating
/// the drawing code.
pub trait Canvas {
    fn put(&mut self, x: i16, y: i16, on: bool);
}

#[derive(Clone)]
pub struct Framebuffer {
    pages: [u8; BYTES],
}

impl Default for Framebuffer {
    fn default() -> Self {
        Framebuffer { pages: [0u8; BYTES] }
    }
}

impl Canvas for Framebuffer {
    fn put(&mut self, x: i16, y: i16, on: bool) {
        self.set_pixel(x, y, on);
    }
}

impl Framebuffer {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn clear(&mut self) {
        self.pages = [0u8; BYTES];
    }

    /// The raw buffer, in the order `sendBuffer()` pushes it to the SSD1306.
    pub fn pages(&self) -> &[u8; BYTES] {
        &self.pages
    }

    #[inline]
    pub fn set_pixel(&mut self, x: i16, y: i16, on: bool) {
        if x < 0 || y < 0 || x as usize >= WIDTH || y as usize >= HEIGHT {
            return;
        }
        let (x, y) = (x as usize, y as usize);
        let idx = (y / 8) * WIDTH + x;
        let bit = 1u8 << (y % 8);
        if on {
            self.pages[idx] |= bit;
        } else {
            self.pages[idx] &= !bit;
        }
    }

    #[inline]
    pub fn pixel(&self, x: i16, y: i16) -> bool {
        if x < 0 || y < 0 || x as usize >= WIDTH || y as usize >= HEIGHT {
            return false;
        }
        let (x, y) = (x as usize, y as usize);
        self.pages[(y / 8) * WIDTH + x] & (1u8 << (y % 8)) != 0
    }

    /// Count of lit pixels: cheap fingerprint for tests and for the CLI's stats.
    pub fn lit(&self) -> usize {
        self.pages.iter().map(|b| b.count_ones() as usize).sum()
    }

    /// Rendered as 2x4 pixel cells in half-block characters, 64x32 characters.
    /// `#` for both halves lit keeps it readable when a terminal renders blocks badly.
    pub fn to_ascii(&self) -> String {
        let mut out = String::new();
        for y in (0..HEIGHT).step_by(2) {
            for x in (0..WIDTH).step_by(2) {
                let top = self.pixel(x as i16, y as i16) || self.pixel(x as i16 + 1, y as i16);
                let bottom =
                    self.pixel(x as i16, y as i16 + 1) || self.pixel(x as i16 + 1, y as i16 + 1);
                out.push(match (top, bottom) {
                    (true, true) => '█',
                    (true, false) => '▀',
                    (false, true) => '▄',
                    (false, false) => ' ',
                });
            }
            out.push('\n');
        }
        out
    }

    /// Grayscale bytes (0 or 255), row-major, for the PNG encoder.
    pub fn to_gray(&self, scale: usize) -> (usize, usize, Vec<u8>) {
        let scale = scale.max(1);
        let (w, h) = (WIDTH * scale, HEIGHT * scale);
        let mut data = vec![0u8; w * h];
        for y in 0..HEIGHT {
            for x in 0..WIDTH {
                if self.pixel(x as i16, y as i16) {
                    for sy in 0..scale {
                        let row = (y * scale + sy) * w;
                        for sx in 0..scale {
                            data[row + x * scale + sx] = 255;
                        }
                    }
                }
            }
        }
        (w, h, data)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn pixel_round_trip_across_page_boundaries() {
        let mut fb = Framebuffer::new();
        for (x, y) in [(0, 0), (127, 63), (64, 8), (63, 7), (1, 31)] {
            fb.set_pixel(x, y, true);
            assert!(fb.pixel(x, y), "({x},{y})");
        }
        assert_eq!(fb.lit(), 5);
    }

    #[test]
    fn out_of_bounds_is_ignored() {
        let mut fb = Framebuffer::new();
        fb.set_pixel(-1, 10, true);
        fb.set_pixel(10, -1, true);
        fb.set_pixel(128, 10, true);
        fb.set_pixel(10, 64, true);
        assert_eq!(fb.lit(), 0);
        assert!(!fb.pixel(999, 999));
    }

    #[test]
    fn page_layout_matches_ssd1306() {
        let mut fb = Framebuffer::new();
        fb.set_pixel(5, 9, true); // page 1, bit 1
        assert_eq!(fb.pages()[WIDTH + 5], 0b0000_0010);
        fb.set_pixel(5, 9, false);
        assert_eq!(fb.pages()[WIDTH + 5], 0);
    }

    #[test]
    fn ascii_preview_has_the_expected_shape() {
        let fb = Framebuffer::new();
        let text = fb.to_ascii();
        assert_eq!(text.lines().count(), 32);
        assert_eq!(text.lines().next().unwrap().chars().count(), 64);
    }

    #[test]
    fn gray_upscale_keeps_the_aspect() {
        let mut fb = Framebuffer::new();
        fb.set_pixel(0, 0, true);
        let (w, h, data) = fb.to_gray(2);
        assert_eq!((w, h), (256, 128));
        assert_eq!(data.len(), w * h);
        assert_eq!(data[0], 255);
        assert_eq!(data[w + 1], 255);
        assert_eq!(data[2], 0);
    }
}
