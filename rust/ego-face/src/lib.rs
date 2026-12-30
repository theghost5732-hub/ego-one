//! `ego-face` — the EGO One face engine as a host-side Rust library.
//!
//! * [`fb::Framebuffer`] — 128x64 1-bit buffer in SSD1306 page order.
//! * [`draw`] — the primitives the firmware gets from U8g2, reimplemented in
//!   integer math.
//! * [`expr::EXPRESSIONS`] — the firmware's 50 presets, same numbers.
//! * [`face::Face`] — eased animation, blinking, gaze, speech mouth, state machine.
//! * [`png`] — a PNG writer with no dependencies, for previews and proof frames.
//!
//! The binary (`src/main.rs`) is a thin CLI over these.

pub mod draw;
pub mod expr;
pub mod face;
pub mod fb;
pub mod font;
pub mod png;

pub use expr::{find, ExpressionPreset, MouthStyle, EXPRESSIONS, EXPRESSION_COUNT};
pub use face::{draw_face, render_preset, Face, FaceError, FaceFrame};
pub use fb::{Framebuffer, HEIGHT, PAGES, WIDTH};
