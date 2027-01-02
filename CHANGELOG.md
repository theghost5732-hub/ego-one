# Changelog

## 1.7.0 — the security review, closed

Nine findings from an external read of the code, and what each one changed. The
short version: the room is no longer audible on the Wi-Fi, commands can travel
over mutual TLS, the sensitive half of the serial console needs the token, the
replay floor is saved on every command inside a two-slot record bound to a boot
epoch, the stream tags are 128 bits, a flood costs a counter instead of a hash,
and the bridge's event stream takes a single-use ticket instead of the API token
in a URL.

- **EGO-SEC-001 — the microphone stream is encrypted.** `AUDIO OPEN`/`AUDIOKEY`
  handshake with a session key from HKDF-SHA256 over the pairing token, both
  salts and the boot id; ChaCha20-Poly1305 (RFC 8439) per 10 ms frame, with a
  fresh 64-bit counter per direction. New modules `ego_aead.*` and `ego_audio.*`,
  host twins `dashboard/server/ego_aead.py` and `ego_audio.py`. `AUDIOBENCH`
  prints the on-device cost. See `docs/security-audio.md`.
- **EGO-SEC-002 — production encryption configuration.** The Arduino core cannot
  enable flash encryption, NVS encryption or secure boot; `tools/production/`
  carries the ESP-IDF configuration and `docs/production-hardening.md` the key
  policy. `SECURE` reports what the chip actually has.
- **EGO-SEC-003 — release signing.** A real keystore outside the repository, a
  Gradle release config with no debug fallback, `docs/release-signing.md`.
- **EGO-SEC-004 — the TLS control link.** `LINK ON <host> <port>`: mutual TLS
  with a pinned CA and a client certificate; a bounded link server in the bridge.
  See `docs/control-link.md`.
- **EGO-SEC-005 — flood limits.** Token buckets for commands, display frames and
  speaker packets, a session table, a bounded HTTP server and a cap on event
  streams. See `docs/flood-limits.md`.
- **EGO-SEC-006 — the serial console needs the token.** `SERIAL AUTH`, five
  minutes, 30 s lockout after three wrong tokens.
- **EGO-SEC-007 — 128-bit tags** on display and speaker frames.
- **EGO-SEC-008 — the replay floor and the boot epoch.** Saved on every accepted
  command in a two-slot CRC-32 record, and the epoch is inside every AUTH2 MAC.
- **EGO-SEC-009 — the event stream takes a ticket**, not the API token in a URL.

Protocol changes (all four are breaking, on purpose) are in
`docs/protocol-changes.md`; what has not run on a board is in
`docs/hardware-verification.md`.


## 1.6.0 — 2027-01-01

**Review round two: two integrity gaps found and closed, and one canonical-form
fix.** The protocol changed, so this is a minor version, not a patch. `tests/attack_round2.cpp` is the suite that found them (1,221 checks).

- **A captured audio packet could be renumbered.** The speaker tag covered the
  counter and the samples but not the `sequence` and `count` in the header, so
  anyone who captured a valid packet could change its sequence number without
  breaking the tag. The tag now covers the header as well:
  `HMAC(key, counter || sequence || count || samples)`. **The wire format
  changed**, so the firmware and the dashboard bridge must be updated together;
  an older bridge's speaker frames are refused as bad tags.
- **A captured display frame could be relabelled.** The media tag did not cover
  the frame type byte, so the renderer could be flipped on a captured frame.
  The tag now covers it: `HMAC(key, counter || type || pixels)`.
- **The client id was accepted in uppercase.** `AUTH2 ABCDEF ...` was valid even
  though the protocol says lowercase hex, which made two spellings of one
  client id. Only lowercase is accepted now; both shipped hosts send lowercase.

- **OBD-II: the device can read a car.** `OBD START` opens an ELM327-compatible
  adapter on a UART (GPIO 16/17 by default, overridable at runtime), runs the AT
  setup, and `OBD POLL ON` reads the live PIDs round robin, four per second,
  without blocking `loop()`. `OBD DTC [STORED|PENDING|PERMANENT]` reads the fault
  codes and prints them with a plain-language line for the common ones,
  `OBD MONITOR` reads the MIL lamp and the stored-code count, and `OBD STATUS`
  returns the state, counters and the last values as JSON. `STATUS` gained
  `obd`.
- **The car's bus is write-protected by design.** The firmware can send only an
  explicit allow-list: AT setup lines, mode 01/02/09 and 03/07/0A reads, and
  mode 04 (clear codes) behind `OBD CLEAR` + `OBD CLEAR CONFIRM` within 60 s.
  `ATWM`, `ATSW`, `ATMA`, `ATSH` and `ATPP` are refused by name. `docs/obd.md`
  has the wiring, the command list and the PID table.
- **The bridge reads the car too.** `dashboard/server/obd.py` takes the PID and
  DTC tables out of the firmware source rather than keeping a copy, decodes
  `OBD STATUS` into values with units, ages and range flags, keeps a rolling
  JSONL of the drive, and answers `GET /api/obd` and `POST /api/obd/command`
  (including the two-step `CLEAR_ARM` / `CLEAR_CONFIRM`). An OBD reply is routed
  away from the router telemetry, so the two JSON shapes cannot be confused.
- **Android Auto is documented as not possible, not promised.** `android/carapp/`
  holds the smallest Car App Library skeleton and a README that says plainly why
  live car diagnostics is not a category the car screen supports, that sideloading
  and developer mode do not change that, and that a desktop head unit run would
  prove nothing. Nothing there is built or run.
- **A screen for the car.** `/obd` (or `/obd.html`) is a page built for a tablet
  on the dash: engine speed and road speed as the two large numbers, the rest as
  a grid, an alert strip when a value leaves its range, the fault codes with
  their plain-language line, and the controls (start, live on/off, read codes,
  MIL, clear). Dark by default with a daylight toggle, no build step and no
  framework, and every value is written with `textContent` because a fault code
  comes off a bus we do not control. Clearing codes is two taps in the page as
  well: arm, then confirm. The page is Arabic (Egyptian) and right to left by
  default, with the sensor names, alerts, buttons and fault-code descriptions
  translated; numbers and units stay Latin and are isolated from the sentence
  direction, because "1726 rpm" read right to left is not a number. A toggle
  switches to English for anyone else in the car, and the choice is remembered.
  The Arabic face is **Cairo**, bundled in `dashboard/web/fonts/` as two woff2
  subsets (Arabic and Latin, ~64 KB together, SIL Open Font License 1.1 with the
  licence text beside them): a tablet on a dash may have no internet, and a
  system Arabic font is not readable at arm's length.

- **The device now keeps a tamper-evident record of what happened to it.**
  `AUDIT` prints the last 24 security events (failed and locked-out commands with
  the source address, pairing windows opened and confirmed, token rotations, OTA
  starts and outcomes, Wi-Fi changes, factory resets, boots). Each entry is
  chained to the one before it with HMAC-SHA256 keyed by the pairing token, so a
  log that was edited, reordered or forged by someone without the token fails to
  verify, and `AUDIT` names the first entry that does not add up. The ring is
  saved in NVS with a separate counter, so entries removed behind the device's
  back show up as a gap on the next boot. NVS writes are throttled to one per
  10 s except for urgent events, so a flood of refused commands cannot wear the
  flash. `STATUS` gained `audit_events` and `audit_tampered`.
  `SECURITY.md` states exactly what the chain does not prove.

## 1.5.2 — 2026-12-31

A hotfix release after the owner read the code behind 1.5.1. Three defects were
confirmed on `b92a47a`, plus one design change and a pile of clean-up.

**The host has to be updated with the device, again.** The command envelope
changed from `AUTH <token> <nonce> <command>` to
`AUTH2 <nonce> <hmac> <command>`. A 1.5.1 bridge or APK cannot command a 1.5.2
robot, and a 1.5.2 host cannot command a 1.5.1 robot.

Fixed:

- **`AUDIOHOST` never stored the host address.** The branch parsed the address,
  saved only the port, and printed `OK audio host=<ip>:<port>`. `audioHostIp`
  stayed `0.0.0.0`, so `AUDIO START`, `TTS START` and every microphone, speaker
  and display packet were refused with "ERR set AUDIOHOST first" while the
  device said it had accepted the command. One line: `audioHostIp = requested;`.
- **The replay floor was lost on every reboot.** `setup()` called
  `preferences.end()` and then read the nonce on the closed handle, which returns
  0 every time. The NVS write happened; the restore did not. The floor is now
  read before `end()`, and `tests/attack_hardening.cpp` H4/H4b check both the
  block and the residual window.
- **`SECURITY.md` cited six test files that did not exist.** `test_auth.cpp`,
  `sec_tests.cpp`, `attack_hardening.cpp`, `test_sec_static.py`,
  `test_bridge_sec.py` and `test_bridge_attack.py` are now real, they run in CI,
  and `tests/test_sec_static.py` fails if the document ever names a file that is
  not in the tree.
- **The token crossed the network in clear.** Every command frame carried the
  32-character pairing token, so anyone on the same Wi-Fi could read it from one
  packet and own the robot. Now:
  `AUTH2 <nonce> <hmac> <command>` with
  `hmac = HMAC-SHA256(token, nonce || ' ' || command)`, compared in constant
  time. Firmware, dashboard bridge and Android app changed together. The old
  `AUTH` form is still parsed on USB serial only.
- **Five bad commands from a stranger locked out the owner.** The lockout was
  one global counter. It is now a per-source table (`ego::auth::SourceLimiter`),
  used per client address on UDP and WebSocket.
- **`TOKEN ROTATE` printed the old token and changed nothing.** It now generates
  a new 128-bit token, stores it, re-derives the stream keys and prints the new
  value on serial.
- **The OTA download loop could hang `loop()` forever.** It ran until the server
  closed the connection. It now stops at the size the manifest signed, refuses a
  short image, and gives up after 180 s.
- **One nonce counter for every host.** The PC bridge and the Android app shared
  one replay floor, so whichever was behind had its commands refused. The floor
  is now per client (`AUTH2 <client> <nonce> <hmac> <command>`), and the client
  id is inside the MAC, so a frame cannot be relabelled as another host.
- **An MQTT or WebSocket reconnect froze the face for 5-6 s.** The connect
  timeout is 2 s, the CONNACK and handshake waits are 1.5 s and 2 s, and no
  handshake is attempted while the microphone or speaker is running. A TLS
  `connect()` still blocks for up to 2 s: a fully non-blocking client needs a
  different TLS stack.
- **The bridge ignored mDNS.** The robot advertises `_ego._tcp.local` (with an
  `id` TXT record and no version), but `discover()` only broadcast a `PING`, so
  a name never appeared and multicast-only networks found nothing. Discovery now
  asks mDNS first and merges the PING sweep, with a small DNS codec and no new
  dependency.
- **The WebSocket client verified its host with the MQTT broker's root CA.**
  The dashboard host and the broker are different servers. `EGO_WS_ROOT_CA` is
  now its own setting and falls back to `EGO_MQTT_ROOT_CA` when you leave it
  undefined, so existing `secrets.h` files keep working.
- **`test_stream.cpp` did not compile without `<ctime>`.** Added.
- **`.gitignore` had committed merge-conflict markers.** Cleaned; the polyglot
  build directories are gone with the ports.

Removed:

- **The C, Rust and MicroPython ports** (`c/`, `rust/`, `micropython/`). Keeping
  the face engine in four languages cost time and served no product goal. The
  tree of v1.5.1 is preserved on the `archive/polyglot` branch; `docs/polyglot.md`
  now says so at the top.

`tools/ota/sign.py` now refuses to sign with a key whose public half is not the
`EGO_OTA_PUBLIC_KEY` in the sketch, which turns a silent OTA failure (image
downloads, signature fails, robot keeps the old firmware) into a build error.

Tests added in this release: `tests/test_pairing.cpp` (108 checks: the pairing
window, expiry, attempt limit, rate limit and that the token only ever comes
from the device RNG) and `tests/test_ota_tool.py` (5 tests: `tools/ota/sign.py`
produces a manifest that verifies under the device's own rule).

The Android controller is rebuilt from this source (`android/dist/`), so the APK
that ships with the branch speaks AUTH2. It is still debug-signed and has not
been run against a robot.

The **no-API-key path is built**: `dashboard/server/browser_provider.py` drives a
Chrome the owner started with `--remote-debugging-port` over the DevTools
protocol (open the page, type the prompt, submit, wait for the site to stop
generating, read the answer, stream it in chunks), and `/api/chat` accepts a
provider with `"kind": "browser"`. It is tested against a real headless Chrome;
no real site has been driven yet, and the Chrome profile is a credential that
stays outside the repository.

Tooling:

- **CI runs every native test and every Python test**, not just `test_core`:
  `test_auth`, `sec_tests`, `attack_hardening`, `test_stream`, `test_ota`,
  `test_mqtt`, `test_ws`, `test_status_json`, plus the bridge suites and the
  source regression tests, with the Python suite run once from the repo root and
  once for `dashboard/tests`.

## 1.5.1 — 2026-12-31

**The host has to be updated with the device.** If you flash 1.5.1 and keep a
1.4.0 host (dashboard bridge or Android app), the robot still answers PING and
STATUS, but **the display and the speaker stop working**: every frame is now
authenticated with a tag derived from the pairing token, and a 1.4.0 host does
not send one. Pairing itself also changed: a command is
`AUTH <token> <nonce> <command>`, and the old two-field form is refused.

What changed, in the order a person meets it:

- **One credential.** UDP, MQTT and WebSocket authorize through
  `ego::auth::LanAuth`: a 32-character token generated on the device, compared
  with a constant-time comparison, with an exponential lockout after five
  failures. The separate, optional `audioHostToken` is gone.
- **Pairing is a code on the display.** `PAIR START` opens a 60 s window and
  shows six digits; `PAIR CONFIRM <code>` pairs; three wrong codes close the
  window. Nothing about the token is accepted from the network. An unpaired
  device answers PING and PAIR only.
- **No replays.** Every command carries a nonce that must be strictly greater
  than the last accepted one, and the highest accepted nonce is written to NVS
  (every 30 s or every 64 commands) so it survives a reboot. The residual window
  is at most 64 frames or 30 s, once, right after a power cut.
- **The display and speaker streams are authenticated.** A frame carries a
  counter and an 8-byte HMAC-SHA256 tag over it, keyed by the pairing token and
  the boot id, so a spoofed source address can no longer draw on the screen or
  talk through the speaker. `PONG` gained `BOOT=<8 hex>`; the wire formats are in
  `docs/protocol-changes.md`.
- **Signed OTA, version 2.** The manifest binds the image hash, the version and
  the device id in one signature, refuses a lower version and refuses another
  device's manifest. TLS to the OTA server uses an explicit root CA
  (`EGO_OTA_ROOT_CA`) instead of the library's insecure default.
- **The dashboard bridge needs a token.** Every `/api` route requires a 32-byte
  API token (0600 file), `Host` and `Origin` are checked against the bridge's own
  port, POST bodies must be JSON and are capped at 256 KB, and the robot token
  moved out of `bridge.json` into `secrets.json`.
- **New serial command: `FACTORY RESET`.** Two lines (`FACTORY RESET`, then
  `FACTORY RESET CONFIRM` within 60 s) erase Wi-Fi credentials, the pairing
  token, the nonce floor and preferences, then restart the device unpaired.
  Serial only, because it is physical access.
- **mDNS no longer advertises the firmware version.** The service record keeps
  the device id, which discovery needs.
- **`SECURITY.md` was rewritten.** Every claim is mapped to a test, and the list
  of things that are *not* protected is explicit.

### Migration

See `docs/migration-1.4-to-1.5.md`.

### Known gaps in this release

- Audio between robot and host is still plain UDP: authenticated, but not
  encrypted. Anyone on the same Wi-Fi can record the room. (F9 in the security
  review; it needs a protocol decision.)
- NVS is not encrypted on a stock ESP32 build, so a flash dump yields the Wi-Fi
  password and the pairing token. `docs/manufacturing-checklist.md` covers the
  build that closes it.
- The MQTT payload still carries the token, so a broker that terminates TLS can
  read it.
- OTA over TLS and the pairing flow have **not been run on real hardware**; only
  the host-side logic is tested.
- The Android app is updated for the new frame formats but **has not been
  compiled**: there is no Android SDK on the machine that made the change. Build
  an APK and send one real command before shipping it.
