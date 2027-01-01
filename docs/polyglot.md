# Polyglot apps: Rust, MicroPython and C

> **Archived in v1.5.2.** The three ports described below were removed from
> `main` at the owner's request: keeping the face engine in four languages cost
> time and served no product goal. They are preserved, unchanged, on the
> `archive/polyglot` branch (the tree of v1.5.1). This document is kept as the
> record of what they were and what they proved; the paths it mentions exist
> only on that branch.

Three ports of EGO One's face engine and wire protocol, next to the Arduino
firmware in `firmware/`. They exist to answer one question: is the behaviour the
firmware encodes actually *the* behaviour, or an accident of one C++ sketch?

Each port reimplements the same 50 expression presets, the same eye and mouth
geometry, the same animation model, and the same UDP command grammar from
`firmware/EGO_One_Alpha_v0_9_0/EGO_One_Alpha_v0_9_0.ino`. Because they are
independent code, any place where two of them disagree is a bug in one of them.

Nothing in `firmware/`, `wokwi/` or `src/` was changed.

## What each one is

| | Rust (`rust/`) | MicroPython (`micropython/`) | C (`c/`) |
|---|---|---|---|
| Face engine | `ego-face` crate | `ego_face.py` | `src/ego_face.c` |
| Protocol | `ego-proto` crate | `ego_proto.py` | `src/ego_proto.c` |
| Host bridge | `ego-router` crate | — | — |
| Runs on | any host with Rust | ESP32 (MicroPython) and CPython | any host with a C11 compiler, and the firmware |
| Output | PNG, ASCII, CLI | SSD1306 over I2C, PNG on a host | PNG, ASCII, CLI |
| Dependencies | none in `ego-face`/`ego-proto`; `ego-router` uses `serde`, `tiny_http`, `ureq` | none beyond MicroPython's `framebuf` | none (`-lm`) |

### Rust

- **`ego-face`** — framebuffer, primitives, the 50 presets, the animator, a
  PNG writer written from scratch (stored deflate blocks, no crates). CLI:
  `list`, `render`, `sheet`, `anim`, `demo`, `bench`.
- **`ego-proto`** — the command grammar, the pairing/`AUTH` state machine, the
  `EGA1`/`EGT1` packet codecs and a sequence tracker, all with tests.
- **`ego-router`** — the host bridge. One `Provider` interface over three kinds
  of model: an OpenAI-compatible HTTP API, a **browser bridge** (no API key: a
  tab on a chat site long-polls the router, types the prompt into the site's own
  composer, waits for the answer and posts it back), and a local mock. A model
  name maps to an ordered chain, so the router falls through to the next provider
  when one is unavailable. With `--robot IP:PORT` it also drives the face:
  `STATE THINKING` while a model works, `STATE SPEAKING` when the answer lands.

The browser bridge is tested with a real browser:
`node ego-router/tests/browser_bridge_e2e.mjs` starts a mock chat site, starts
the router, launches headless Chrome, injects `assets/bridge.js` into the page,
sends a chat completion, and asserts the answer came from the tab.

### MicroPython

Same engine, expressed so it can be edited on the device. `framebuf` draws when
it exists (MicroPython); a pure-Python shim with the same API draws on CPython,
so the same file produces the same pixels in both places. `main.py` drives an
SSD1306 over I2C, listens on UDP 4210 with the firmware's grammar, and exposes
REPL helpers (`set_expression`, `set_intensity`, `set_state`, `info`). The point
is tuning without a compile step.

Not ported: audio (I2S mic, DAC speaker), the passive Wi-Fi security monitor, and
the clock/media screens. Those commands answer
`not supported in the MicroPython port: <NAME>` instead of failing silently.

### C

Pure C11, no Arduino headers, no U8g2. The same source is meant to compile for a
host (tests, PNG previews) and inside the firmware. `ego_face.h` exposes a
128x64 framebuffer in SSD1306 page order plus the animator; `ego_proto.h` exposes
the grammar, pairing and packets. `make test` runs 1841 assertions across the two
test binaries.

## How the ports differ from the firmware, on purpose

| Topic | Firmware | Ports |
|---|---|---|
| Display driver | U8g2, full-buffer I2C | Rust/C write PNGs and ASCII; MicroPython drives SSD1306 directly |
| Shape drawing | `u8g2.drawEllipse` quadrant flags, `drawRBox`, `drawDisc` | same geometry reimplemented with integer math; ellipse arcs are parametric so they never gap |
| Randomness | Arduino `random()` | seeded xorshift32, so a frame sequence is reproducible in tests |
| Time | `millis()` | an explicit `now_ms` parameter, so animation can be tested without waiting |
| Audio, Wi-Fi monitor, touch | implemented | not ported (Rust/MicroPython/C stop at the protocol layer) |
| Command parsing | `strncmp`/`sscanf` on a 128-byte buffer | the same grammar and the same clamps, in each language |

Two deliberate behaviour notes, both copied from the firmware rather than
"fixed":

- `constrain(v, low, high)` with `low > high` returns `high`. A very flat eye
  (`openness = 5`, the `very_sleepy` preset) hits exactly that, so the ports
  clamp the pupil to the high bound instead of panicking or drawing outside.
- A bare `AUTH` with no space is not an auth attempt; it falls through to
  "missing AUTH prefix". `AUTH <token>` with a wrong token is a bad token.

## Verified, and how

Everything below was run in the environment that produced this folder.

| Check | Command | Result |
|---|---|---|
| Rust tests | `cargo test` in `rust/` | 87 tests pass (34 `ego-face`, 27 `ego-proto`, 25 `ego-router`, 1 doctest) |
| Rust build | `cargo build --release` | clean, no warnings |
| Browser bridge end to end | `node ego-router/tests/browser_bridge_e2e.mjs` | PASS: request → router → headless Chrome tab → answer → HTTP 200 in ~2.2 s |
| C tests | `make test` in `c/` | 1760 checks (`test_face`) + 81 checks (`test_proto`), 0 failures |
| MicroPython tests | `python3 -m unittest discover -s tests` in `micropython/` | 13 tests pass |
| MicroPython frames | `python3 tools/simulate.py --outdir frames` | 57 PNGs (50 presets + an IDLE animation) |
| Cross-port parity | `ego-face sheet --all` vs `./build/ego-face-c sheet` | same 50 faces, pixel for pixel by eye |

The Wokwi MicroPython project in `micropython/wokwi/` is prepared but was **not**
run: the simulator needs an interactive browser session, which this build did not
use. Everything the simulator would show (the face, the animation, the SSD1306
driver) is covered by the CPython runs above.

## Try it

```sh
# Rust
cd rust && cargo test && cargo run -p ego-face -- sheet --out /tmp/faces.png --all --scale 2

# The router, with a local mock and no keys
cd rust && cargo run -p ego-router -- selftest
cargo run -p ego-router -- serve --config <(cargo run -q -p ego-router -- example-config)

# C
cd c && make && make test && ./build/ego-face-c render love --ascii

# MicroPython (on a laptop)
cd micropython && python3 -m unittest discover -s tests && python3 tools/simulate.py --outdir frames
```

## Licences

The ports are original code, MIT like the rest of the repository. `ego-router`
links crates.io crates (MIT/Apache-2.0 dual licensed: `serde`, `serde_json`,
`tiny_http`, `ureq`), which is compatible with this repository's MIT licence.
No source was copied from GPL/AGPL projects.

# v1.0.0 engine: the second-generation ports

The ports above track firmware v0.9.0. The firmware has since gained a real engine,
`src/ego_faces.cpp` v1.0.0: 4x4 supersampled coverage with ordered 4x4 Bayer
dithering, springs instead of lerps, real eyelids with slant, a pupil that moves and
dilates, brows with height and tilt, saccades, breathing and squash/stretch. Those
ports were re-done against it.

| v1.0.0 port | Where |
|---|---|
| Rust | `rust/ego-faces` (`engine.rs`, `raster.rs`, `presets.rs`, CLI) |
| C | `c/include/ego_faces_v2.h`, `c/src/ego_faces_v2.c`, `c/tests/harness_v2.c` |
| MicroPython | `micropython/ego_face2.py`, `micropython/tools/parity2.py` |

## How parity is proved

The C++ engine is compiled on the host and renders the same scene as each port:

- **50 presets**: seed 1, expression set, 180 update steps of 33 ms, then one render.
- **240 animation frames**: seed 7, a fixed script (blink, double blink, gaze,
  speaking, thinking, wink, back to idle), one frame per 33 ms.

Each frame is an XBM 128x64 page-major buffer of 1024 bytes, exactly what
`u8g2.drawXBMP()` consumes. Comparison is byte-for-byte, reported as an FNV-1a hash
and as a count of differing pixels out of 8192.

### Results

| Port | Presets identical | Animation frames identical | Differing pixels |
|---|---|---|---|
| Rust (`ego-faces`) | 50 / 50 | 240 / 240 | 0 |
| C (`ego_faces_v2`) | 50 / 50 | 240 / 240 | 0 |
| MicroPython (`ego_face2`) | 50 / 50 | 240 / 240 | 0 |

The C and Rust ports also reproduce every float parameter `snapshot()` exposes, to
four decimals, for all 50 presets.

Two things worth stating plainly:

- **49 unique preset frames, not 50.** `wink_left` and `wink_right` settle to the
  same face: a wink is a 900 ms gesture and the harness hashes the frame after ~6 s.
  That is the C++ engine's own behaviour, reproduced by the ports.
- **MicroPython matched on CPython**, whose floats are 64-bit, although the C++ uses
  32-bit floats. The values are small and the dither thresholds have enough margin
  that the extra precision never flipped a pixel across these 290 frames. MicroPython
  on the ESP32 uses single-precision floats like the C++, so the ESP32 path is the
  closer one and the CPython result is the stricter test. A frame sitting exactly on
  a threshold could still differ, which is why the measurement is a pixel count and
  not a permanent claim of bit-exactness.

## Speed, honestly

The MicroPython port is a tuning tool, not a 30 FPS renderer. On CPython it draws a
frame in about 20 ms; on an ESP32 the same pure-Python rasterizer is far slower than
the C++ engine, so expect a few frames per second. Its value is that behaviour can be
changed from the REPL with no compile step. Where frame rate matters on the device,
the C core (`c/src/ego_faces_v2.c`) is the one to compile into the firmware.

## Reproduce

```sh
# C++ reference frames
g++ -std=c++17 -O2 -I. -o dump dump.cpp ego_faces.cpp -lm && ./dump /tmp/cpp_frames

# Rust
cd rust && cargo test -p ego-faces
cd rust && ./target/debug/ego-faces compare /tmp/cpp_presets.txt

# C
cd c && make v2 && ./build/harness_v2 presets | diff - /tmp/cpp_presets.txt && echo identical

# MicroPython
cd micropython && python3 tools/parity2.py --frames /tmp/cpp_frames
```
