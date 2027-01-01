# EGO One

Firmware for EGO One, a small ESP32 companion robot with an expressive OLED face. Part of the M19 Robotics project in Egypt.

**Status: alpha.** Current release: **1.6.0**. It changed the wire format of the
display and speaker streams (the tag now covers the frame header), so a 1.6.0
robot needs a 1.6.0 host, and it added the OBD-II path and the tamper-evident
`AUDIT` log. Before that, 1.5.2 removed the pairing token from the network
entirely (`AUTH2 <nonce> <hmac> <command>`). Read
`docs/migration-1.5.1-to-1.5.2.md` and `docs/migration-1.4-to-1.5.md` before
flashing a device you already use, and see `CHANGELOG.md`.

The firmware compiles, every native and Python test in the repository passes,
and the source-level regression tests pass. **None of it has run on a physical
board yet**: `docs/hardware-verification.md` is the row-by-row state of that,
and it is the file to read before trusting any feature list below.

> **The Android APK is a 1.5.2 build, and has never run on a phone.**
> `android/dist/` was built on 2026-12-31 from the AUTH2 source, so it speaks
> `AUTH2 a1 <nonce> <hmac> <command>` and keeps the pairing token off the wire,
> but it has **not** been rebuilt for 1.6.0 and nobody has installed it and
> commanded a robot.

## What it does (v0.9.0)

- Draws a face on a 128x64 monochrome SSD1306 OLED (I2C) at about 30 FPS, through the face engine in `firmware/EGO_One_Alpha_v0_9_0/src/ego_faces.cpp` (engine version 1.0.0).
- 50 named expression presets. Eyes have a real moving lid (smooth open and close), a slanted lid for angry and sad looks, a pupil that dilates and carries a catch light, and brows that raise and tilt.
- Life layer on top of the presets: irregular blinks (random interval, occasional double and slow blinks), saccades and idle gaze wander, squint and brow blips, breathing bob, and light squash/stretch on every expression change. Every parameter is a spring, so expression changes ease in instead of snapping.
- Anti-aliased drawing: each frame is rendered at 4x4 supersamples and reduced to 1 bit with an ordered dither, so curved lids, pupils and mouth arcs are smooth on a panel that has no grey levels.
- Touch input on one pad: short tap changes screen, double tap, long press toggles the microphone.
- Wi-Fi with non-blocking reconnect and saved credentials.
- UDP command channel on port 4210 (set expression, intensity, gaze, state, status, ping).
- Microphone capture (INMP441, I2S, 16 kHz) streamed to a paired PC over UDP.
- Speaker playback of host-sent audio (16 kHz) on the classic ESP32 internal DAC (GPIO25), UDP port 4211, with sequence checks and a watchdog.
- Host pairing: the device only accepts commands and audio from the paired host IP, with an optional token.
- Optional passive Wi-Fi management-frame monitor that only listens and raises an alert on bursts of deauth/disassoc frames. It cannot transmit deauthentication frames or jam anything.

Not implemented yet: external I2S amplifier backend, camera, motors, Spotify, desktop action skills.


## Security hardening (v1.5.1)

The security review of 2026-12-31 changed the protocol: commands now carry a
nonce, pairing needs a code from the display, OTA manifests are version 2 and
bound to the device, and the host bridge requires its own token. `SECURITY.md`
is the threat model and `docs/protocol-changes.md` is the migration list.

## Security, router and host bridge (v1.1.0)

- `SECURITY.md` is the threat model: who the adversary is, what is protected, and what is **not** (NVS is not encrypted without a flash-encryption build, serial is a trusted channel, the LAN link is not TLS).
- Pairing: the device generates a 32-hex-character token from the hardware RNG on first boot and stores it in NVS. Since v1.5.2 the token never crosses the network: a control command is `AUTH2 <nonce> <hmac> <command>` with `hmac = HMAC-SHA256(token, nonce || ' ' || command)`, compared in constant time. Failed attempts lock that source address with exponential backoff; the owner's address is not affected.
- Command parsing goes through `ego_core.cpp`: bounded lines (192 bytes), at most 8 arguments, strict integer parsing, no `strcpy`/`strcat`/`sprintf`/`gets`, no `sscanf` on network input.
- New commands: `ROUTER ...` (model router), `TIMER`, `NOTIFY`, `PERSONA`, `MOOD`, `SLEEP`, `WAKE`, `BATTERY`, `TOKEN ROTATE`, `STATUS` (one-line JSON telemetry), `AUDIT` (tamper-evident security event log), `OBD` (read the car through an ELM327), `SELFTEST`, `TEST` (on-device tests).
- `docs/router.md` documents the router protocol, the host bridge, and how to add a provider without touching the firmware.
- Tests: nine native suites under `tests/` (with ASan/UBSan), the Python source and static security checks, and the bridge suites under `dashboard/tests/`. CI in `.github/workflows/build.yml` builds every one of them, then compiles the sketch for ESP32 core 2.0.17.


## Signed OTA (v1.2.0)

`OTA UPDATE <https url>` downloads `<url>.manifest`, streams the image into `Update` while hashing it, and commits only when the size, the SHA-256 and an RSA-2048 signature over the image all verify against the public key in the sketch. A failure calls `Update.abort()`, so nothing bootable is written. After a successful write the new image is on probation for 90 s: without `OTA CONFIRM` the boot partition is switched back and the device restarts. See `tools/ota/README.md` for key setup and signing (`tools/ota/sign.py`).

## MQTT over TLS (v1.3.0)

`MQTT [ON|OFF]` and the status JSON expose a TLS-only broker link: `WiFiClientSecure` with the root CA from `secrets.h`, CONNECT/SUBSCRIBE/PUBLISH/PINGREQ implemented in `ego_mqtt.cpp` (QoS 0, strict decoding, bounded buffers), exponential backoff on every failure, status published every 30 s and on connect. Commands arriving on `ego/<id>/cmd` must still carry the `AUTH2` envelope, because a broker identity is not the device's pairing. Copy `secrets.h.example` to `secrets.h` (git-ignored) to enable it; without that file the firmware builds and MQTT stays off.

## WebSocket over TLS, mDNS, heartbeat, provisioning (v1.4.0)

- `WS [ON|OFF]`: RFC 6455 text frames over `WiFiClientSecure`, handshake `Sec-WebSocket-Accept` verified, masked client frames, fragmented and oversized frames refused, exponential backoff, the `AUTH2` envelope required on every command frame. Codec and handshake math in `ego_ws.cpp`, tested natively (SHA-1 vectors, the RFC 6455 accept example, frame round trips, 200k fuzz inputs).
- `MDNS`: advertises `ego-one.local` and an `_ego._tcp` service with firmware version and device id, started on every successful Wi-Fi connect.
- Heartbeat in the `STATUS` JSON: `rssi`, `host_last_seen_s`, `commands_ok`, `commands_rejected`, `mqtt`, `ws`, `mdns`, `ota`, `ota_pending`.
- `PROVISION START|STOP|STATUS`: opens an open AP named `EGO-One-XXXX` with a five-minute window and a single form; nothing is stored unless the pairing token matches, and the password is never logged. On success it writes NVS and restarts into station mode.

## Testing

`docs/testing.md` is one table of what is covered by automated tests and what still needs a physical board. `docs/hardware-verification.md` goes further and lists every function with its real state: on a board, host only, tests only, or not verified. Short version: the logic, the crypto, the protocol codecs and the build are tested; the display, touch, microphone, speaker, radio, OTA and provisioning have never run on a board.

## Flashing

`docs/flashing.md` has the two procedures: OTA for firmware-only changes, and a **serial flash** the first time after any change to `partitions.csv` (the partition table is not updated by OTA).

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
- Last verified compile: 65% flash, 21% RAM (the face engine keeps a 16 KB coverage buffer).
- The face engine has no Arduino dependency, so the same file also builds on a PC for the previews below.

## See the face without a board

`preview/` holds a PNG of every expression, rendered by the firmware's own face code, not by a separate drawing:

| | |
|---|---|
| [neutral](preview/expressions/01_neutral_x6.png) | [happy](preview/expressions/02_happy_x6.png) |
| [angry](preview/expressions/37_angry_x6.png) | [laughing](preview/expressions/48_laughing_x6.png) |

- `preview/expressions/` one PNG per expression at 128x64 and at 6x (`*_x6.png`).
- `preview/states/` the face in each firmware state (idle, listening, thinking, speaking, and so on).
- `preview/anim/` film strips of a blink, a double blink, a saccade, an expression transition, a wink, 6 seconds of idle life, and speech.

Regenerate them after any face change:

```
make -C tools/preview
./tools/preview/preview dump preview/raw
python3 tools/preview/render_png.py preview/raw preview
```

`./tools/preview/preview distinct` prints how many pixels differ between the closest expression pairs, which is how the 50 presets are kept visually distinct.

## Simulate it (Wokwi)

No board yet? The `wokwi/` folder runs the firmware in the Wokwi simulator with the OLED on the real pins. See [wokwi/README.md](wokwi/README.md) for the steps and for what the simulator cannot do (touch sensor, microphone, speaker, and most Wi-Fi/UDP paths).

## Tests

`firmware/EGO_One_Alpha_v0_9_0/test_firmware_regression.py` checks the firmware source for known regressions (I2S port split, touch/mic guards, and others). It does not run on the device.

```
python3 -m unittest firmware/EGO_One_Alpha_v0_9_0/test_firmware_regression.py
```

## Not yet verified on the board

Display output, touch, microphone and speaker paths of v0.9.0 have not been confirmed on hardware by the tooling that produced this build. Reports and fixes are welcome.

## Acknowledgements

The face engine is original code. Ideas for mood-driven lids, the auto-blinker and state-driven faces on small panels were taken from two MIT-licensed projects: [FluxGarage/RoboEyes](https://github.com/FluxGarage/RoboEyes) and [78/xiaozhi-esp32](https://github.com/78/xiaozhi-esp32). No code was copied from either.

## License

MIT, copyright Mohamed Rabia. See [LICENSE](LICENSE).
