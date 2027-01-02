# EGO One security notes

This file is the threat model for the EGO One firmware (**v1.7.0**), the host
bridge and the dashboard. It says who the adversary is, what is protected, what
is **not** protected, and what has **not been verified on hardware**.

Every claim in "What is protected" names the test that fails when the control is
removed. If a control has no test, it is listed under "What is not verified"
instead of being claimed here. `tests/test_sec_static.py` checks that every file
named in this document exists, so this page cannot drift back into citing tests
that were never written.

## v1.7.0 breaks the protocol: every host must be updated

Four changes on the wire are **not backward compatible**. A v1.6.0 host talking
to a v1.7.0 device (or the other way round) fails closed: it is refused, not
downgraded. Update the bridge, the Android app and anything else that speaks the
protocol before flashing this firmware.

| change | what a host has to do |
| --- | --- |
| **The boot epoch is inside every AUTH2 MAC.** The message is now `client nonce epoch command`, not `client nonce command`. | Read `EPOCH=<n>` from the device's PONG and put it in the MAC. The bridge sends one PING before its first command when it has not seen a PONG yet; the Android app parses `EPOCH=` during discovery. |
| **The microphone stream is `EGA2`/`EGS2`, not raw `EGA1`.** | Open a session with `AUDIO OPEN <32 hex salt>` over the authenticated command channel, read `AUDIOKEY <deviceSalt> <confirm>`, verify the confirm, and derive `kMic`/`kSpk` with HKDF-SHA256 over the token, both salts and the boot id. `dashboard/server/ego_audio.py` is the reference. |
| **Display and speaker tags are 16 bytes, not 8.** A media frame is 1045 bytes, not 1037. | Truncate the HMAC to 16 and size the buffers for it. |
| **The event stream takes a single-use ticket, not the API token.** `GET /api/events?token=...` is refused with 401. | `POST /api/session` with `Authorization: Bearer <token>`, then `GET /api/events?session=<ticket>`. The ticket is valid for 60 seconds and one use. |

Also new, and optional for a host: `LINK ON <host> <port>` (mutual TLS control
link) and `SERIAL AUTH <token>` (the sensitive serial commands now need it).
Details, and the reasoning for each, are in `docs/protocol-changes.md`,
`docs/security-audio.md` and `docs/control-link.md`.

## What EGO One is

A palm-sized ESP32 companion robot: 128x64 OLED face, one touch pad, I2S
microphone, internal-DAC speaker, Wi-Fi. It talks to a host program on the
owner's PC (audio in/out, commands) and can route text to AI providers through
that host. It has no camera, no motors and no internet account of its own.

## Adversaries we design against

1. **Someone else on the same Wi-Fi/LAN.** Can send UDP/TCP packets, spoof
   source addresses, flood, capture traffic and replay it.
2. **A stranger who finds the device or gets to it first.**
3. **A malicious or compromised host program**, or a malicious web page in the
   owner's browser reaching the host bridge.
4. **An attacker on the path to a cloud endpoint** (MQTT, WebSocket, OTA).
5. **A malicious firmware image** offered as an "update".
6. **A compromised broker or a third-party service** that terminates our TLS.

## What is protected

- **The pairing token never crosses the network.** Every network command is
  `AUTH2 <nonce> <hmac> <command>`, where the MAC is
  `HMAC-SHA256(token, nonce || ' ' || command)` and is compared in constant
  time. A captured packet carries a nonce and a MAC, not the credential, and its
  nonce is spent. The v1.5.1 `AUTH <token> <nonce> <command>` envelope, which put
  the token in every frame, is refused on UDP, MQTT and WebSocket; it survives
  only on USB serial, which is physical access.
  (`tests/test_auth.cpp`: `testTokenIsNotInTheLine`, `testLegacyFormIsSerialOnly`;
  `tests/sec_tests.cpp` SEC-A; `tests/test_sec_static.py` S37 checks the bridge
  and the Android app build the same frame and nothing still sends `AUTH`.)
- **Pairing needs a person at the device.** `PAIR START` opens a 60-second
  window and shows a six-digit code on the display; only `PAIR CONFIRM <code>`
  pairs, three wrong codes close the window, and the 128-bit token is generated
  on the device from `esp_random()`. Nothing about the token is accepted from a
  network message. (`tests/test_pairing.cpp`: 108 checks - the window, the
  expiry, the three-attempt limit, the 30 s gap, 10 windows per boot, and a
  token that only ever comes from the device's own RNG; plus
  `tests/test_firmware_regression.py`: `test_pairing_token_never_compiled_in`,
  `test_udp_commands_require_pairing`. The flow has not run on a board: see
  "What is not verified".)
- **One credential, one comparison.** UDP, MQTT and WebSocket all authorize
  through `ego::auth::LanAuth`, which compares fixed-size bytes with
  `ego::constantTimeEqual`. (`tests/sec_tests.cpp` SEC-T: a difference at any
  position is found, two differences in one word are not XORed away, and a
  timing smoke test compares differ-at-first with differ-at-last.)
- **The stream is authenticated, not just addressed.** A display frame or a
  speaker packet is accepted only if it carries an 8-byte HMAC-SHA256 tag made
  with a key derived from the pairing token and the device's boot id, over a
  32-bit counter and the payload. Spoofing the host's IP address no longer draws
  on the screen or talks through the speaker, and a frame captured before a
  reboot does not verify after it. (`tests/test_stream.cpp`: 52 checks;
  `tests/attack_hardening.cpp` H9 and H10; `tests/test_stream_interop.py`: the
  Python bridge's frames are accepted by the device's own C++ verifier.)
- **No replays.** Every command carries a nonce that must be strictly greater
  than the last accepted one **from that client**, and the MAC covers the client
  id and the nonce, so a captured frame is refused and cannot be relabelled as
  another host. (`tests/sec_tests.cpp` SEC-A: 0 of 1000 replays accepted;
  `tests/test_auth.cpp`: `testClientsKeepSeparateFloors`;
  `tests/attack_hardening.cpp` H10b for the command channel.)
- **The replay floors survive a reboot.** The device writes every client's
  highest accepted nonce to NVS and restores them in `setup()`, so a frame captured before a power
  cut cannot be replayed after it. The gap between two writes is the residual
  window, and it is bounded: at most **64 accepted commands** or **30 s** of
  accepted traffic are replayable once, immediately after a reboot.
  (`tests/attack_hardening.cpp` H4 blocked, H4b walks 5000 commands through the
  same `ego::auth::nonceSaveDue` rule the sketch uses and measures the bound.)
- **Lockout is per source address.** Five failures from one address start a
  lockout that doubles from 2 s to a 30 s cap, and **that address alone** is
  throttled: a stranger on the LAN cannot lock the owner out of their own robot.
  (`tests/test_auth.cpp`: `testPerSourceLockout`,
  `testSourceTableIsBounded`; the sketch disables `LanAuth`'s shared counter and
  uses one `SourceLimiter` per channel.)
- **Unpaired means nearly mute.** A device with no token answers `PING` and
  accepts `PAIR` only. (`tests/test_auth.cpp`: `testLegacyFormIsSerialOnly`;
  `tests/test_firmware_regression.py`: `test_udp_commands_require_pairing`.)
- **Bounded parsing.** All command parsing goes through `ego::parseCommand`
  (fixed buffers, 192-byte lines, 8 arguments, no `strcpy`/`strcat`/`sprintf`/
  `gets`), and no `sscanf` runs on network input any more. The UDP text buffer is
  256 bytes: 82 for the AUTH2 envelope plus the longest accepted command.
  (`tests/test_sec_static.py` S20; `tests/test_auth.cpp`: `testFuzz`.)
- **Signed OTA, version 2.** The manifest binds the image hash, the version and
  the device id into one RSA-2048 signature, the device refuses a version below
  the running firmware and a manifest meant for another robot, and a failed
  check calls `Update.abort()` before anything bootable is written.
  (`tests/test_ota.cpp`, 93 checks; `tests/test_ota_tool.py` S43 signs a real
  image with `tools/ota/sign.py` and checks the result against the device's own
  rule; `tests/sec_tests.cpp` SEC-O: downgrade,
  wrong device, forged version after signing, a signature from a foreign key, a
  tampered image and 12 hostile manifests, all refused.)
- **The OTA transfer terminates.** The download stops at the size the manifest
  signed, and a stalled connection is cut off after 180 s; a short image is
  refused. Before v1.5.2 the loop ran until the server closed the connection, so
  a keep-alive server froze the face. (`tests/test_sec_static.py` S41.)
- **Each TLS client verifies its own server.** The MQTT broker, the WebSocket
  dashboard host and the OTA host each have their own root CA setting
  (`EGO_MQTT_ROOT_CA`, `EGO_WS_ROOT_CA`, `EGO_OTA_ROOT_CA`); the WebSocket client
  used to be handed the broker's CA, which proves the wrong server.
  (`tests/test_sec_static.py` S36 and S42.)
- **OTA verifies the server certificate.** The download uses a
  `WiFiClientSecure` built with `EGO_OTA_ROOT_CA` from `secrets.h`; with no CA
  configured, OTA refuses to start, and plain `http://` is refused outright.
  (`tests/test_sec_static.py` S36.)
- **The host bridge is closed by default.** Every `/api` request needs the
  bridge token (in `dashboard/config/api-token`, mode 0600), the `Host` header
  must name this machine, a browser `Origin` must be local **and on this
  server's own port**, `POST` must be `application/json`, model providers may
  only point at an allowlist of hosts over https, and the robot token lives in
  `config/secrets.json` (0600) rather than the readable config.
  (`dashboard/tests/test_bridge_sec.py` B1..B13;
  `dashboard/tests/test_bridge_attack.py`: 12 attack shapes, 12 blocked,
  including a `Host` suffix trick, `Origin: null`, a body that declares 8 MB,
  path traversal and an SSRF attempt at the cloud metadata address.)
- **The robot token is not in an API response.** A stolen dashboard session
  cannot read the robot's credential out of `/api/state`.
  (`dashboard/tests/test_bridge_attack.py`:
  `test_robot_token_never_appears_in_api_responses`.)
- **Provisioning needs a paired device.** The setup AP is WPA2 with a password
  generated for the window, and the form still requires the pairing token.
  (`tests/test_firmware_regression.py`: `test_mdns_name`,
  `test_udp_commands_require_pairing`.)
- **No secrets in the repository.** No Wi-Fi credentials, no tokens, no API
  keys; `secrets.h` is git-ignored and scanned for by the regression tests.
  (`tests/test_firmware_regression.py`: `test_no_hardcoded_credentials`,
  `test_public_key_only_in_repo`, `test_no_broker_secrets_in_repo`.)
- **The microphone stream is encrypted, not just tagged.** The host opens a
  session with `AUDIO OPEN <hostSalt>` over the authenticated command channel;
  the device answers `AUDIOKEY <deviceSalt> <confirm>` with an HMAC over the
  boot id, and both sides derive `kMic`/`kSpk`/`kConfirm` with HKDF-SHA256 from
  the pairing token, both salts and the boot id. Every 10 ms frame is sealed
  with ChaCha20-Poly1305 (RFC 8439) over its 16-byte header, with a 64-bit
  counter that must be fresh per direction. A captured frame is ciphertext and
  does not open in the next session or after a reboot.
  (`tests/test_aead.cpp`; `tests/test_audio.cpp`, 508 checks;
  `tests/test_audio_interop.py`; `docs/security-audio.md`.)
- **Commands and control can travel over mutual TLS.** `LINK ON <host> <port>`
  makes the robot dial the owner's bridge, verify its certificate against a
  pinned CA and present its own client certificate. Inside the tunnel every
  command still carries AUTH2. The bridge's link server requires a client
  certificate, TLS 1.2+, four robots at most, 192-byte lines, 60 lines per
  second per robot and a 300 s idle timeout.
  (`tests/test_link.cpp`; `dashboard/tests/test_link_tls.py`; `docs/control-link.md`.)
- **The sensitive half of the serial console needs the pairing token.**
  `WIFI`, `TOKEN`, `PAIRFORGET`, `FACTORY`, `AUDIOHOST`, `OTA`, `LINK`, `MQTT`,
  `WS` and the rest of the identity-changing commands are refused until
  `SERIAL AUTH <token>` unlocks the console for five minutes; three wrong tokens
  lock it out for 30 s. `PAIR` stays open, because pairing is how a device gets a
  token. (`tests/test_serial.cpp`, 82 checks.)
- **The replay floor is saved on every command, atomically, and bound to a boot
  epoch.** The floors and a monotonic boot epoch live in a two-slot record with a
  CRC-32: the reader takes the newest record that verifies, the writer always
  overwrites the older slot, and a power cut at any byte of a write cannot roll
  the floor back. The epoch is inside every AUTH2 MAC
  (`client nonce epoch command`), so a command captured before a reboot is
  refused after it even with a fresh nonce.
  (`tests/test_nvs.cpp`, 4473 checks; `tests/test_auth.cpp`
  `testBootEpochIsBoundToTheMac`.)
- **The stream tags are 128 bits.** Display and speaker frames carry 16 bytes of
  HMAC-SHA256, not 8: 64 bits was a birthday bound of 2^32 frames.
  (`tests/test_stream.cpp`; `docs/protocol-changes.md`.)
- **A flood costs a counter, not a hash.** Commands are limited to 20/s (burst
  40), display frames to 30/s (burst 60) and speaker packets to 120/s (burst
  200), checked before the HMAC or the tag; at most four audio sessions are
  tracked. The bridge refuses the request over its concurrency ceiling with 503
  and the fifth event stream with 429. (`tests/test_limits.cpp`;
  `dashboard/tests/test_bridge_limits.py`; `docs/flood-limits.md`.)
- **The event stream takes a single-use ticket, not the API token.**
  `POST /api/session` exchanges the header token for a 60-second, one-use
  ticket; `?token=` in a URL is refused, and the bridge's request log never
  records a query string. (`dashboard/tests/test_bridge_sec.py` B2.)
- **A production unit can encrypt its flash and its NVS, and boot signed.**
  `tools/production/` carries the ESP-IDF configuration (flash encryption, NVS
  encryption, secure boot v2, an encrypted partition table) and
  `docs/production-hardening.md` the key policy. The Arduino core cannot apply
  them, which is stated there; `SECURE` prints what the chip actually has.
  (`tests/test_production_config.py`.)
- **A release build is signed with a real key.** `android/app/build.gradle`
  fails a release build with no keystore instead of falling back to the debug
  key, and the key lives outside the repository.
  (`tests/test_release_signing.py`; `docs/release-signing.md`.)
- **Fail-safe defaults.** The passive Wi-Fi monitor is off until asked for, the
  battery sense pin is disabled until wired, unknown battery level is reported
  as unknown instead of a made-up number, and the router reports "offline"
  rather than pretending a reply exists.
  (`tests/test_firmware_regression.py`: `test_security_monitor_is_receive_only`,
  `test_no_deauth_transmitter`.)

## Stream frames

Display and speaker packets carry an 8-byte tag:
`HMAC-SHA256(key, counter || header || payload)`, with the key derived from the
pairing token and the boot id, and a sliding replay window per stream. The header
is inside the tag, so a captured frame cannot be relabelled (display) or
renumbered (audio) without breaking it. Review round two found both of those
holes; `tests/attack_round2.cpp` now checks every byte position.

## The security event log

The firmware keeps the last 24 security events in a ring: refused and
locked-out commands (with the source address), pairing windows opened and
confirmed, token rotations, OTA starts and outcomes, Wi-Fi changes, factory
resets and boots. `AUDIT` prints them as JSON; `STATUS` reports `audit_events`
and `audit_tampered`.

Each entry is chained to the one before it with HMAC-SHA256 keyed by the pairing
token, and the chain is anchored on a value derived from the same token. The log
holds no secrets, so anyone holding the token can read it, but only a holder of
the token can produce a chain that verifies. Editing an entry, swapping two,
inserting one, or writing a whole log under a key you chose all fail to verify,
and `AUDIT` names the first entry that does not add up.

What this does **not** prove, so nobody trusts it further than it goes:

- **Deleting entries from the end** leaves a shorter chain that still verifies.
  The total is kept in a second NVS key, so the device reports a gap on the next
  boot, but not while it is running.
- **A token rotation starts a new chain**, because the old links cannot be
  recomputed without the old token. The rotation itself is the first entry of the
  new chain.
- **`t` is seconds since boot, not wall-clock time.** There is no RTC, and the
  device does not trust network time.
- **It is a record, not a defence.** It tells the owner what happened after the
  fact; it does not stop the attempt.

## What is NOT protected

- **Wi-Fi credentials and the pairing token in NVS are not encrypted by
  default.** Arduino-ESP32 2.0.17 stores `Preferences` in the NVS partition.
  Real encryption needs a build with flash encryption + NVS encryption and an
  encrypted partition table, which the stock Arduino board definition does not
  provide. Anyone with physical access and a flash dump can read the saved SSID,
  password and token. **The configuration and the key policy now exist**
  (`tools/production/`, `docs/production-hardening.md`), and `SECURE` reports
  the real state — but a unit built by CI is still unencrypted. Treat a lost
  device as a leaked Wi-Fi password until a production unit is built.
- **Serial is a physical channel, and a physical attacker still wins.** The
  sensitive commands need `SERIAL AUTH <token>` since v1.7.0, which stops a
  shared KVM, a serial-over-IP bridge or a phone tether from driving the robot —
  but whoever holds the token can unlock it, and a reflash clears it. Do not
  expose the serial port over a network. `TOKEN ROTATE` prints the new token to
  serial by design: the owner has to type it into the host.
- **The stream key is only as good as the token.** The media and speaker tags
  are derived from the pairing token, so anyone who learns the token can compute
  valid tags for the current boot. The token is 128 bits and no longer crosses
  the network in clear on any channel, but it is still stored in plaintext in
  the bridge's `secrets.json` and in NVS.
- **The default UDP command channel is not confidential, only authenticated.**
  A command sent over UDP carries AUTH2 (a MAC and a nonce) but its text is
  readable on the LAN. `LINK ON` puts the same commands inside mutual TLS; until
  a device is using it, treat command traffic as visible. The microphone stream
  is encrypted either way.
- **The dashboard bridge trusts the token, not the network.** It requires a
  32-byte API token on every `/api` call (header, or `?token=` for the event
  stream), checks `Host` and `Origin`, requires `application/json` on POST, and
  refuses a declared body over 256 KB before reading it. A local process that
  can read the token file can still use the API; the token is a door key, not a
  sandbox.
- **The committed APK is still debug-signed.** `android/dist/` holds a
  development artifact: install it only on your own phone. A release key now
  exists and `android/app/build.gradle` uses it, with no fallback to the debug
  key (`docs/release-signing.md`), but no release APK has been built or installed
  here, and the app has still never commanded a robot.
- **The MQTT broker sees the command traffic.** TLS ends at the broker. Since
  v1.5.2 the payload carries a nonce and a MAC rather than the token, so the
  broker cannot impersonate the host or the robot with what it sees; it can
  still drop, delay or replay-deny traffic (a replay is refused by the device).
  Use a broker you control, or move to per-device certificates.
- **The passive Wi-Fi monitor** only counts deauth/disassoc frames for the
  connected BSSID on the current channel. It is a detector, not a defence.
- **Denial of service is not fully preventable.** A LAN attacker can flood the
  device and slow the face down; packet work per pass is bounded and the lockout
  is per address, but a flood still costs Wi-Fi airtime.
- **A browser provider's Chrome profile is a credential.** The no-API-key path
  drives a logged-in Chrome; its `--user-data-dir` holds live session cookies
  for the sites the owner is signed into. Keep it outside the repository, and
  treat a copy of it like a password.
- **The host bridge drives real credentials.** Its security is the security of
  the machine it runs on: keep it on `127.0.0.1` unless you mean to expose it,
  and keep the token out of screenshots and chat.

## What is not verified on hardware

This list is the honest half of the file. None of it is a test failure; it is
work that needs a board, a phone or a signing key that the person writing the
code did not have.

- **Audio.** The I2S microphone path, the internal-DAC speaker path and the
  host audio binding (`AUDIOHOST`, `AUDIO START`, `TTS START`) have never run on
  a real board. v1.5.2 fixes a defect that made them impossible to reach
  (`AUDIOHOST` parsed the address and never stored it, so every later command
  was refused with "ERR set AUDIOHOST first"), but the fix itself is only
  covered by `tests/test_sec_static.py` S39, which reads the source.
- **The display.** The 128x64 OLED face is exercised in the Wokwi simulation and
  in the browser preview, not on the board in this release.
- **OTA and pairing.** The signed-OTA logic, the TLS root CA path and the
  pairing flow are covered by host-side tests only. No board has run an OTA or a
  pairing in this release.
- **The Android app on a device.** The AUTH2 change compiles (the APK in
  `android/dist/` was built from it and the dex carries the new frame), but no
  phone has installed it and commanded a robot yet.
- **MQTT and WebSocket over TLS.** Covered by host tests and the fake broker;
  not exercised against a hosted broker with a real certificate chain on the
  device.
- **The polyglot ports.** The C, Rust and MicroPython ports of the face engine
  were removed from `main` in v1.5.2 (they are on the `archive/polyglot` branch).
  They were never the shipping path and are not covered by this document.

## Reporting

Open a private security advisory on the repository, or email the maintainer
listed in the repository profile. Please do not open a public issue for a
working exploit. Expect an answer within a week.

## Release notes that changed this model

- **1.4.0** sends room audio over plain UDP with no encryption: anyone on the
  same Wi-Fi can record the room. **1.5.1 and 1.5.2 do not change that** — the
  audio path is still unencrypted (see "What is NOT protected").
- **1.5.1** authenticated the display and speaker streams and added the nonce to
  the command envelope.
- **1.5.2** removes the token from the network entirely (`AUTH2`), fixes the
  replay floor that was always read as zero after a reboot, makes the lockout
  per source address, bounds the OTA transfer, and replaces the test citations
  in this file with tests that exist.
