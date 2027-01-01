# Hardware verification status

What has actually been run, and on what. This file exists because the rest of
the repository is written by someone who has a board, a car and a phone on the
bench but has not yet run this firmware on them, and a table is easier to trust
than a sentence.

Status values, used exactly:

- **On a board** - a person ran it on a physical ESP32 with the named part
  attached and watched it work. Nothing in this repository is in this column.
- **Host only** - the same source is compiled and run on a PC, against a real
  library or a fake device, and the behaviour is checked there. It has never
  run on the ESP32.
- **Tests only** - the logic is covered by a unit test that reads source or
  exercises a pure function. No hardware is involved at any point.
- **Not verified** - nothing has run it anywhere.

Evidence is a command in this repository, not a claim. Where a row says "tests
only", the command below it fails when the property breaks.

| Function | Status | Evidence | What would verify it |
|---|---|---|---|
| Face engine (the drawing itself) | Host only | `dashboard/tests/face_parity.mjs` renders 50 stills and 12 animation frames through the dashboard port and compares them byte for byte with the firmware's own engine; `tests/test_firmware_regression.py` checks the preset table and the engine's presence in the sketch | A board with the SSD1306 attached: the face draws, no tearing, contrast readable in daylight |
| OLED panel (I2C wiring, contrast, refresh) | Not verified | no panel is in the loop anywhere; CI compiles the sketch but never runs it | `arduino-cli upload` and watch the face for a minute |
| Touch pad (TTP223) | Tests only | `tests/test_firmware_regression.py` reads the sketch for the handlers; the gesture classifier is unit tested in `tests/test_core.cpp` | tap, double tap, triple tap and long press on the board, and check the right handler runs |
| Microphone (INMP441, I2S) | Not verified | the capture path compiles; no I2S device exists in CI | record 16 kHz on the board and confirm the host receives every frame |
| Speaker (internal DAC, GPIO25) | Not verified | playback path compiles; `AUDIOHOST` storing the address is checked by `tests/test_sec_static.py` S39, which reads the source | play host audio on the board: intelligible, no pop on start or stop |
| Wi-Fi connect and reconnect | Not verified | no radio in CI; the reconnect state machine is unit tested in `tests/test_core.cpp` | join an AP, restart the AP, watch it come back with backoff |
| UDP command channel (port 4210) | Host only | `tests/test_auth.cpp` (AUTH2 accept/refuse, replays, lockout), `dashboard/tests/test_bridge.py` against `dashboard/tools/mock_robot.py` | send `AUTH2` commands from the bridge to the board |
| MQTT over TLS (device client) | Not verified | `tests/test_mqtt.cpp` tests the codec on the host; the device's own TLS client has never opened a socket. The **bridge's** MQTT client is tested over TLS against a local broker with a CA-signed certificate (`dashboard/tests/test_bridge.py`) | the board connects to a real broker with the CA from `secrets.h`, and refuses a wrong CA |
| WebSocket over TLS (device client) | Not verified | `tests/test_ws.cpp` tests the codec and handshake math on the host; the device client has never connected | the board opens a `wss://` link and refuses a bad certificate |
| Signed OTA (download, verify, probation, rollback) | Host only | `tests/test_ota.cpp` (93 checks, a real RSA-2048 signature made with openssl at test time); `tests/test_ota_tool.py` signs a real image | flash an image over OTA, confirm it boots, drop the confirm and watch the rollback |
| Pairing (code on the display, token in NVS) | Host only | `tests/test_pairing.cpp` (108 checks: the window, the expiry, the lockout, the token coming only from the device RNG) | pair a real phone or bridge with the code shown on the panel |
| Audio over UDP (mic up, speaker down) | Not verified | the framing is unit tested (`tests/test_stream.cpp`, 52 checks); nothing has carried real audio | a full round trip: speak into the board, hear it on the PC, and the reverse |
| mDNS (`ego-one.local`) | Host only | the DNS codec and the bridge's responder are tested in `dashboard/tests/test_bridge_mdns.py`; the device side is source-checked only | `ping ego-one.local` from another machine on the LAN |
| Wi-Fi provisioning (open AP and form) | Not verified | `PROVISION` is source-checked by `tests/test_firmware_regression.py`; the AP has never been opened | open the AP from a phone, submit a wrong token, then the right one |
| Battery reading | Not verified | the sense pin is disabled in the shipped build (`EGO_BATTERY_SENSE_PIN = -1`), so `BATTERY` answers `unknown` by design | wire a 1:1 divider to GPIO 35 and set the pin |
| OBD-II (ELM327 over serial) | Host only | `tests/test_obd.cpp` (222 checks) drives a fake adapter through the AT setup, PID decoding, `NO DATA`, CAN errors and DTCs; the car verdict is a pure function (17 more checks) | plug an ELM327 into a car and read `OBD STATUS` on the board |
| Long-run stability | Not verified | nothing has run for hours | leave the board up for a day: heap flat, no watchdog resets |
| Android app | Not verified | the APK in `android/dist/` was built from the AUTH2 source and the dex was inspected; no phone has installed it | install it and command a robot |
| Dashboard and host bridge | Host only | `python3 -m unittest discover -s dashboard/tests` (89 tests, one skipped without Chrome), including TLS against a local broker | run the bridge against the real board for a session |

## What this table does not cover

- It says nothing about the quality of the picture on the panel, only whether
  anything has driven one.
- "Host only" is not a weaker version of "works": the ESP32 build differs in
  flash size, RAM, timing and the Arduino core's own behaviour.
- CI runs `arduino-cli compile --fqbn esp32:esp32:esp32` on every push. That
  proves the sketch builds; it proves nothing about what the build does.

## How to move a row

1. Run it on the board.
2. Write down what you saw, in this file, with the date and the build.
3. Only then change the status.
