# Hardware verification status

What has actually been run, and on what. This file exists because the rest of
the repository is written by someone who has a board, a car and a phone on the
bench but has not yet run this firmware on them, and a table is easier to trust
than a sentence.

Status values, used exactly:

- **On a board** — a person ran it on a physical ESP32 with the named part
  attached and watched it work. Nothing in this repository is in this column.
- **Host only** — the same source is compiled and run on a PC, against a real
  library or a fake device, and the behaviour is checked there. It has never
  run on the ESP32.
- **Tests only** — the logic is covered by a unit test that reads source or
  exercises a pure function. No hardware is involved at any point.
- **Not verified** — nothing has run it anywhere.

Evidence is a command in this repository, not a claim. Where a row says "tests
only", the command below it fails when the property breaks. A row with no
evidence says so: `no test found`.

## The table

| Function | Status | Evidence | What would verify it |
|---|---|---|---|
| Face engine (the drawing itself) | Host only | `dashboard/tests/face_parity.mjs` renders every face preset and an animation sequence through the dashboard port and compares them byte for byte with the firmware's own engine; `tests/test_firmware_regression.py` checks the preset table and the engine's presence in the sketch | A board with the SSD1306 attached: the face draws, no tearing, contrast readable in daylight |
| OLED panel (I2C wiring, contrast, refresh) | Not verified | no panel is in the loop anywhere; CI compiles the sketch but never runs it | `arduino-cli upload` and watch the face for a minute |
| Touch pad (TTP223) | Tests only | `tests/test_firmware_regression.py` reads the sketch for the handlers; the gesture classifier is unit tested in `tests/test_core.cpp` | tap, double tap, triple tap and long press on the board, and check the right handler runs |
| Microphone (INMP441, I2S) | Not verified | the capture path compiles; no I2S device exists in CI | record 16 kHz on the board and confirm the host receives every frame |
| Speaker (internal DAC, GPIO25) | Not verified | playback path compiles; `AUDIOHOST` storing the address is checked by `tests/test_sec_static.py` S39, which reads the source | play host audio on the board: intelligible, no pop on start or stop |
| Wi-Fi connect and reconnect | Not verified | no radio in CI; the reconnect state machine is unit tested in `tests/test_core.cpp` | join an AP, restart the AP, watch it come back with backoff |
| UDP command channel (port 4210) | Host only | `tests/test_auth.cpp` (115 checks: AUTH2 accept/refuse, replays, lockout, the boot epoch inside the MAC), `dashboard/tests/test_bridge.py` against `dashboard/tools/mock_robot.py` | send `AUTH2` commands from the bridge to the board |
| Encrypted microphone channel (EGO-SEC-001) | Tests only | `tests/test_audio.cpp` (508 checks: handshake, wrong token, cross-boot, cross-session, replay, reordering, every byte of a frame, fuzz), `tests/test_aead.cpp` (RFC 8439/5869 vectors), `tests/test_audio_interop.py` (Python seals, the device's own C++ opens, and the reverse) | `AUDIO OPEN` then `AUDIOBENCH` on the board, and a real 10 ms frame from the INMP441 opened by the host |
| TLS control link, device side (EGO-SEC-004) | Tests only | `dashboard/tests/test_link_tls.py` runs the real server with real certificates on loopback; `tests/test_link.cpp` (41 checks) covers framing and backoff. The device's own `WiFiClientSecure` client has never completed a handshake | `LINK ON <host> 4243` on the board against the bridge, then `LINK STATUS` |
| Serial console guard (EGO-SEC-006) | Tests only | `tests/test_serial.cpp` (82 checks: the sensitive/benign table, wrong and short and upper-case tokens, the lockout, the millis rollover) | `SERIAL AUTH <token>` on a real USB console, and a refused `WIFI` before it |
| Replay floor and boot epoch record (EGO-SEC-008) | Tests only | `tests/test_nvs.cpp` (4473 checks: a power cut at every byte of a write, 2000 saves with random cuts). The flash is simulated; `Preferences` on a real ESP32 has never been cut | pull power mid-write on a board and compare the floor before and after |
| Boot epoch inside the AUTH2 MAC (EGO-SEC-008) | Tests only | `tests/test_auth.cpp` `testBootEpochIsBoundToTheMac` (13 checks: an epoch-6 frame refused at epoch 7, accepted at epoch 6) | capture a command, reboot the board, replay it, watch it be refused |
| 128-bit stream tags (EGO-SEC-007) | Tests only | `tests/test_stream.cpp` (52 checks), `tests/attack_round2.cpp` (1229 checks over every byte position), `tests/test_stream_interop.py` | a display frame and a speaker packet from the bridge accepted by the board |
| Flood limits, device side (EGO-SEC-005) | Tests only | `tests/test_limits.cpp` (54 checks: burst, refill, the 49-day millis rollover, session capacity and eviction) | flood the board from a PC and watch `STATUS` report `rate_dropped` without the face freezing |
| Flood limits and event-stream tickets, bridge (EGO-SEC-005, EGO-SEC-009) | Host only | `dashboard/tests/test_bridge_limits.py` (503 over the concurrency cap, 429 for the fifth stream), `dashboard/tests/test_bridge_sec.py` B2 (a query token is 401, a fresh ticket is 200, the same ticket twice is 401) | a long session with the dashboard open, and a script that opens streams in a loop |
| Flash encryption, NVS encryption, secure boot (EGO-SEC-002) | Not verified | `tests/test_production_config.py` checks that the options and the partition flags are still in `tools/production/`; nothing has been built with ESP-IDF and no eFuse has been burned | build with `tools/production/`, flash a unit, `tools/production/verify_board.sh`, and `SECURE` printing `flash_enc:true` |
| Android release signing (EGO-SEC-003) | Not verified | `tests/test_release_signing.py` checks the Gradle wiring and that no key is tracked; no release APK has been built (no Android SDK in CI) | `./gradlew assembleRelease`, `apksigner verify --print-certs`, install it on a phone |
| MQTT over TLS (device client) | Not verified | `tests/test_mqtt.cpp` tests the codec on the host; the device's own TLS client has never opened a socket. The **bridge's** MQTT client is tested over TLS against a local broker with a CA-signed certificate (`dashboard/tests/test_bridge.py`) | the board connects to a real broker with the CA from `secrets.h`, and refuses a wrong CA |
| WebSocket over TLS (device client) | Not verified | `tests/test_ws.cpp` tests the codec and handshake math on the host; the device client has never connected | the board opens a `wss://` link and refuses a bad certificate |
| Signed OTA (download, verify, probation, rollback) | Host only | `tests/test_ota.cpp` (93 checks, a real RSA-2048 signature made with openssl at test time); `tests/test_ota_tool.py` signs a real image | flash an image over OTA, confirm it boots, drop the confirm and watch the rollback |
| Pairing (code on the display, token in NVS) | Host only | `tests/test_pairing.cpp` (108 checks: the window, the expiry, the lockout, the token coming only from the device RNG) | pair a real phone or bridge with the code shown on the panel |
| Audio round trip over UDP (speaker down, mic up) | Not verified | the framing and the sealing are tested (`tests/test_audio.cpp`, `tests/test_stream.cpp`); nothing has carried real audio. **The microphone stream is encrypted since v1.7.0**: `EGA2` out, `EGS2` in, both behind the `AUDIO OPEN` handshake | a full round trip: speak into the board, hear it on the PC, and the reverse |
| mDNS (`ego-one.local`) | Host only | the DNS codec and the bridge's responder are tested in `dashboard/tests/test_bridge_mdns.py`; the device side is source-checked only | `ping ego-one.local` from another machine on the LAN |
| Wi-Fi provisioning (open AP and form) | Not verified | `PROVISION` is source-checked by `tests/test_firmware_regression.py`; the AP has never been opened | open the AP from a phone, submit a wrong token, then the right one |
| Battery reading | Not verified | the sense pin is disabled in the shipped build (`EGO_BATTERY_SENSE_PIN = -1`), so `BATTERY` answers `unknown` by design | wire a 1:1 divider to GPIO 35 and set the pin |
| OBD-II (ELM327 over serial) | Host only | `tests/test_obd.cpp` (222 checks) drives a fake adapter through the AT setup, PID decoding, `NO DATA`, CAN errors and DTCs; the car verdict is a pure function (17 more checks) | plug an ELM327 into a car and read `OBD STATUS` on the board |
| Long-run stability | Not verified | nothing has run for hours | leave the board up for a day: heap flat, no watchdog resets |
| Android app | Not verified | the APK in `android/dist/` was built from the AUTH2 source and the dex was inspected; it speaks the v1.6.0 envelope and has not been rebuilt for the v1.7.0 epoch, and no phone has installed it | install a release build and command a robot |
| Dashboard and host bridge | Host only | `python3 -m unittest discover -s dashboard/tests` (107 tests, one skipped without Chrome), including TLS against a local broker and the TLS control link with real certificates | run the bridge against the real board for a session |

## What the tests actually prove

The table above says where each row stands. This section says what the green
checks are worth, so nobody reads "Tests only" as "probably fine".

| what | how |
| --- | --- |
| the firmware compiles for `esp32:esp32:esp32` | `arduino-cli compile --fqbn esp32:esp32:esp32 --warnings all`, 1,069,409 bytes (81 % of flash), 81,580 bytes of static RAM |
| ChaCha20-Poly1305 and HKDF-SHA256 are the real algorithms | RFC 8439 and RFC 5869 vectors, plus three vectors generated with an independent implementation (Python's `cryptography`) |
| the host and the device agree on the audio frames | `tests/test_audio_interop.py` compiles the device's own `ego_audio.cpp` and crosses the boundary in both directions |
| the TLS link really is mutually authenticated | `dashboard/tests/test_link_tls.py` performs real handshakes with real certificates: a device certificate connects, no certificate is refused, another CA is refused, plain TCP gets no answer |
| a torn write cannot roll the replay floor back | `tests/test_nvs.cpp` cuts the simulated write at every byte offset and after 2000 random cuts |
| a command from an earlier boot is refused | `tests/test_auth.cpp` `testBootEpochIsBoundToTheMac` |
| the security documentation cannot cite a file that does not exist | `tests/test_sec_static.py` S38 |

## What this table does not cover

- It says nothing about the quality of the picture on the panel, only whether
  anything has driven one.
- "Host only" is not a weaker version of "works": the ESP32 build differs in
  flash size, RAM, timing and the Arduino core's own behaviour.
- CI runs `arduino-cli compile --fqbn esp32:esp32:esp32` on every push. That
  proves the sketch builds; it proves nothing about what the build does.
- **The cost of the encryption is a PC number.** 1.05 µs to seal a 352-byte
  frame on an x86-64 is not the ESP32 number; the device prints its own with
  `AUDIOBENCH`. Until someone runs it, treat the ESP32 cost as unknown.
- **Flash encryption protects data at rest, not a running device.** Anyone who
  can read RAM while the robot runs sees the token, whatever the eFuse says.

## How to move a row

1. Run it on the board.
2. Write down what you saw, in this file, with the date and the build.
3. Only then change the status.

If a row has no evidence, it stays **Not verified** with `no test found` in the
Evidence column. A guess is not a test.
