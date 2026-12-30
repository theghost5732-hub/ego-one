//! PNG output, reusing the dependency-free writer from the `ego-face` crate.
//! v1.0.0 frames are XBM page-major, so they are unpacked to grayscale here.

pub use ego_face::png::{encode_gray, write_gray};

use crate::raster::{FRAME_BYTES, HEIGHT, WIDTH};

/// Unpack an XBM frame (page-major, LSB = top) into 8-bit grayscale pixels.
pub fn frame_to_gray(frame: &[u8; FRAME_BYTES], scale: usize) -> (usize, usize, Vec<u8>) {
    let scale = scale.max(1);
    let (w, h) = (WIDTH * scale, HEIGHT * scale);
    let mut data = vec![0u8; w * h];
    for y in 0..HEIGHT {
        for x in 0..WIDTH {
            let on = frame[(y >> 3) * WIDTH + x] & (1u8 << (y & 7)) != 0;
            if !on {
                continue;
            }
            for sy in 0..scale {
                let row = (y * scale + sy) * w;
                for sx in 0..scale {
                    data[row + x * scale + sx] = 255;
                }
            }
        }
    }
    (w, h, data)
}

/// ASCII preview: two vertical pixels per cell.
pub fn frame_to_ascii(frame: &[u8; FRAME_BYTES]) -> String {
    let mut out = String::new();
    for y in (0..HEIGHT).step_by(2) {
        for x in (0..WIDTH).step_by(2) {
            let px = |xx: usize, yy: usize| frame[(yy >> 3) * WIDTH + xx] & (1u8 << (yy & 7)) != 0;
            let top = px(x, y) || px(x + 1, y);
            let bottom = px(x, y + 1) || px(x + 1, y + 1);
            out.push(match (top, bottom) {
                (true, true) => '#',
                (true, false) => '\'',
                (false, true) => '.',
                (false, false) => ' ',
            });
        }
        out.push('\n');
    }
    out
}
