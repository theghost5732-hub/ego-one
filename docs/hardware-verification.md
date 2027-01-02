# What has not been verified on real hardware

This file is the honest half of the security work in v1.7.0. Everything here is
code that exists, compiles for the ESP32 (Arduino core 2.0.17) and is covered by
host-side tests — but **no board, no phone and no Android build ran it**. If a
line here says "not verified", treat it as untested, not as "probably fine".

The rule for this file: a control appears under "verified" only when something
actually exercised it. A unit test on a PC is not a board.

## Verified

| what | how |
| --- | --- |
| the firmware compiles for `esp32:esp32:esp32` | `arduino-cli compile --fqbn esp32:esp32:esp32 --warnings all`, 1,068,797 bytes (81 % of flash) |
| ChaCha20-Poly1305 and HKDF-SHA256 | RFC 8439 / RFC 5869 vectors plus three vectors from an independent implementation (`tests/test_aead.cpp`, `dashboard/tests/test_aead.py`) |
| the audio session, its frames and its replay window | `tests/test_audio.cpp` (508 checks) and `tests/test_audio_interop.py` (the device's own C++ opens what Python seals, and the reverse) |
| the TLS link server | `dashboard/tests/test_link_tls.py` runs a real TLS handshake with real certificates on loopback |
| the link framing and reconnect policy | `tests/test_link.cpp` (41 checks) |
| the serial console guard | `tests/test_serial.cpp` (82 checks) |
| the atomic nonce/epoch record | `tests/test_nvs.cpp` (4473 checks, including a power cut at every byte of a write) |
| the 128-bit stream tags | `tests/test_stream.cpp`, `attack_hardening`, `attack_round2`, `tests/test_stream_interop.py` |
| the production configuration | `tests/test_production_config.py` (the options exist; it does not build an IDF image) |
| the release signing configuration | `tests/test_release_signing.py` (the Gradle wiring, not a built APK) |

## Not verified on hardware

### The encrypted microphone channel (EGO-SEC-001)

- The I2S microphone path and the sealing of a real 10 ms frame have never run
  on a board. The measured 1.05 µs per frame is a PC figure; **the ESP32 cost is
  unmeasured**. Run `AUDIO OPEN <salt>` and then `AUDIOBENCH 500` on the device
  and replace the estimate in `docs/security-audio.md` with the number it
  prints.
- The handshake's UDP reply (`AUDIOKEY`) has only been exercised between two
  processes on one machine, never between a robot and a PC over Wi-Fi.
- Whether 100 sealed frames per second at 16 kHz fit the loop's timing budget
  alongside the 30 fps face is unknown; the arithmetic says they should
  (0.2–1 % of one core), and arithmetic is not a measurement.

### Flash encryption, NVS encryption and secure boot (EGO-SEC-002)

- Nothing was built with ESP-IDF and nothing was flashed. `tools/production/` is
  a documented template, not a tested build.
- No eFuse was burned. `tools/production/verify_board.sh` has never run against
  a board.
- `SECURE` on a stock Arduino build is expected to print
  `flash_enc:false, secure_boot:false`; that expectation is from the code, not
  from an observed device.

### The TLS control link (EGO-SEC-004)

- `WiFiClientSecure` with a client certificate on the ESP32 has not completed a
  handshake with the bridge. The certificate chain, the host name check and the
  memory cost of a second TLS client are all untested on the device.
- `LINK ON` has never been issued to a real robot, so the reconnect backoff has
  never actually reconnected anything.

### The serial guard (EGO-SEC-006)

- The five-minute unlock window and the 30-second lockout have never run against
  a real USB console. Whether an Arduino serial monitor keeps the line ending
  the guard expects (`\n`, optional `\r`) is untested end to end.

### The atomic nonce/epoch store (EGO-SEC-008)

- The two-slot record was tested against a simulated flash, not against
  `Preferences` on an ESP32. NVS may itself remap or wear-level a key, which
  would change what a torn write looks like in practice.
- Writing one record per accepted command is a flash write per command. The wear
  arithmetic (NVS wear-levelling, ~100k erase cycles) says it is fine for years
  of ordinary use; nobody has measured it on a device.
- The boot epoch is stored and advertised, but the AUTH2 MAC does **not** bind to
  it yet: that change is still open (see `docs/protocol-changes.md`).

### The Android app (EGO-SEC-003)

- No release APK was built: this environment has no Android SDK and no Gradle.
  The keystore, the fingerprint and the Gradle configuration are real; the build
  and the on-device install are not.
- The committed APK under `android/dist/` is still debug-signed and has never
  commanded a robot.

### Everything else that was already true

The display, the speaker DAC, OTA, pairing and MQTT/WebSocket over TLS were
listed as unverified in v1.5.2 and this change does not alter that. The audio,
OTA, pairing and TLS paths all still need one pass on a real board before a unit
is sold.
