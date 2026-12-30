//! `ego-faces` — a Rust port of the EGO One face engine v1.0.0
//! (`firmware/EGO_One_Alpha_v0_9_0/src/ego_faces.cpp`).
//!
//! The port follows the C++ line by line, including operation order and f32
//! arithmetic, because the goal is not "a similar face" but the same 1024 bytes
//! the firmware draws. `cargo run --bin ego-faces -- hash` prints one FNV-1a hash
//! per preset and per animation frame; `cargo run --bin ego-faces -- compare <file>`
//! diffs them against the C++ harness output.

pub mod engine;
pub mod presets;
pub mod raster;
pub mod png;

pub use engine::{Engine, Mood, Snapshot};
pub use presets::Mouth;
pub use presets::{Preset, PRESETS, PRESET_COUNT};
pub use raster::{Canvas, FRAME_BYTES, HEIGHT, WIDTH};
