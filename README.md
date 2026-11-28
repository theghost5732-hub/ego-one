# EGO One

Firmware for EGO One, a small ESP32 companion robot with an expressive OLED face. Part of the M19 Robotics project in Egypt.

**Status: alpha.** The firmware compiles and its source-level regression tests pass. The author is testing it on real hardware now, so expect rough edges.

## What it does (v0.9.0)

- Draws a face on a 128x64 monochrome SSD1306 OLED (I2C) at about 30 FPS.
- 50 named expression presets, with smooth transitions, idle gaze wandering, natural and double blinks, winks, heart eyes for "love", and a speech-mouth level.
- Touch input on one pad: short tap changes screen, double tap, long press toggles the microphone.
- Wi-Fi with non-blocking reconnect and saved credentials.
- UDP command channel on port 4210 (set expression, intensity, gaze, state, status, ping).
- Microphone capture (INMP441, I2S, 16 kHz) streamed to a paired PC over UDP.
- Speaker playback of host-sent audio (16 kHz) on the classic ESP32 internal DAC (GPIO25), UDP port 4211, with sequence checks and a watchdog.
- Host pairing: the device only accepts commands and audio from the paired host IP, with an optional token.
- Optional passive Wi-Fi management-frame monitor that only listens and raises an alert on bursts of deauth/disassoc frames. It cannot transmit deauthentication frames or jam anything.

Not implemented yet: external I2S amplifier backend, camera, motors, Spotify, desktop action skills. The OLED is 1-bit, so smoothness comes from arcs, rounded shapes and slower motion, not anti-aliasing.

## Hardware

| Part | Pin (ESP32) |
|---|---|
| SSD1306 128x64 OLED, I2C | SDA 21, SCL 22 |
| TTP223-style touch sensor | GPIO 4 |
| INMP441 mic, I2S | BCLK 32, WS 33, SD 34 |
| Speaker output (internal DAC) | GPIO 25 |

Target board: classic ESP32 (not S2/S3/C3). Pins are constants at the top of the `.ino`.

## Build

- Arduino-ESP32 core **2.0.17** (ESP-IDF 4.4.7), board `esp32:esp32:esp32`.
- Library: U8g2 (built with 2.36.19).
- The `.ino` must sit in a folder with the same name (as in this repo).
- Last verified compile: 62% flash, 15% RAM.

## Simulate it (Wokwi)

No board yet? The `wokwi/` folder runs the firmware in the Wokwi simulator with the OLED on the real pins. See [wokwi/README.md](wokwi/README.md) for the steps and for what the simulator cannot do (touch sensor, microphone, speaker, and most Wi-Fi/UDP paths).

## Tests

`firmware/EGO_One_Alpha_v0_9_0/test_firmware_regression.py` checks the firmware source for known regressions (I2S port split, touch/mic guards, and others). It does not run on the device.

```
python3 -m unittest firmware/EGO_One_Alpha_v0_9_0/test_firmware_regression.py
```

## Not yet verified on the board

Display output, touch, microphone and speaker paths of v0.9.0 have not been confirmed on hardware by the tooling that produced this build. Reports and fixes are welcome.

## License

MIT, copyright Mohamed Rabia. See [LICENSE](LICENSE).
