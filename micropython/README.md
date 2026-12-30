# EGO One face — MicroPython port

The firmware's face engine and wire protocol, rewritten in MicroPython so the
behaviour can be changed from the REPL instead of recompiled.

| File | What it is |
|---|---|
| `ego_face.py` | 128x64 1-bit engine: 50 expression presets, blink, wink, gaze, speech mouth, eased transitions |
| `ego_proto.py` | The firmware's command grammar, `AUTH`/pairing rules, and the `EGA1` / `EGT1` UDP packets |
| `ssd1306.py` | Minimal SSD1306 I2C driver: the framebuffer goes out in one transaction |
| `main.py` | ESP32 entry point: face loop, UDP command channel, REPL helpers |
| `config.py` | Pins, FPS, Wi-Fi, starting expression — edit and reset, no build step |
| `tools/simulate.py` | Runs the same engine on CPython and writes PNG proof frames |
| `tools/png.py` | Dependency-free PNG writer used by the simulator |
| `tests/test_ego_face.py` | 13 unit tests, run on CPython |
| `wokwi/` | Diagram and steps for a Wokwi MicroPython project |

## Run it on a laptop

```sh
python3 -m unittest discover -s tests -v
python3 tools/simulate.py --outdir frames --state IDLE --seconds 3 --fps 10
```

`framebuf` is used when it exists (MicroPython, real speed); otherwise a
pure-Python shim with the same API draws, so identical code produces identical
pixels on both.

## Run it on the board

Copy `main.py`, `config.py`, `ego_face.py`, `ego_proto.py`, `ssd1306.py` to the
board, set `WIFI_SSID`/`WIFI_PASSWORD` in `config.py` if you want UDP, then reset.

From the REPL:

```python
import ego
ego.set_expression("silly")
ego.set_intensity(60)
ego.set_state("THINKING")
ego.info()
```

## What this port does not do

Audio (I2S microphone, DAC speaker), the passive Wi-Fi security monitor and the
clock/media screens are firmware-only. The port answers those commands with
`not supported in the MicroPython port: <NAME>` rather than pretending. See
`../docs/polyglot.md` for the full comparison.
