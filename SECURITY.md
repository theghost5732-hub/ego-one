# EGO One security notes

This file is the threat model for the EGO One firmware (v1.5.1), the host
bridge and the dashboard. It says who the adversary is, what is protected, what
is **not** protected, and how to report a problem. Every claim in the
"protected" list below is backed by a test that fails when the control is
removed; the test names are given next to the claim.

## What EGO One is

A palm-sized ESP32 companion robot: 128x64 OLED face, one touch pad, I2S
microphone, internal-DAC speaker, Wi-Fi. It talks to a host program on the
owner's PC (audio in/out, commands) and can route text to AI providers through
that host. It has no camera, no motors and no internet account of its own.

## Adversaries we design against

1. **Someone else on the same Wi-Fi/LAN.** Can send UDP/TCP packets, spoof
   source addresses, flood, and replay captured traffic.
2. **A stranger who finds the device or gets to it first.**
3. **A malicious or compromised host program**, or a malicious web page in the
   owner's browser reaching the host bridge.
4. **An attacker on the path to a cloud endpoint** (MQTT, WebSocket, OTA).
5. **A malicious firmware image** offered as an "update".
6. **A compromised broker or a third-party service** that terminates our TLS.

## What is protected

- **Pairing needs a person at the device.** `PAIR START` opens a 60-second
  window and shows a six-digit code on the display; only `PAIR CONFIRM <code>`
  pairs, three wrong codes close the window, and the 128-bit token is generated
  on the device from `esp_random()`. Nothing about the token is accepted from a
  network message. (`tests/test_auth.cpp`, `sec_tests.cpp` SEC-A: a bare claim
  pairs nothing and authorizes nothing.)
- **One credential, one comparison.** UDP, MQTT and WebSocket all authorize
  through `ego::auth::LanAuth`, which compares a fixed 32-character token with
  `ego::constantTimeEqual`. (`sec_tests.cpp` SEC-A, SEC-T.)
- **The stream is authenticated, not just addressed.** A display frame or a
  speaker packet is accepted only if it carries an 8-byte HMAC-SHA256 tag made
  with a key derived from the pairing token and the device's boot id, over a
  32-bit counter and the payload. Spoofing the host's IP address no longer draws
  on the screen or talks through the speaker, and a frame captured before a
  reboot does not verify after it. (`test_stream.cpp`: 52 checks; H9, H10 in
  `attack_hardening.cpp`; `test_stream_interop.py`: the Python bridge's frames
  are accepted by the device's own C++ verifier.)
- **No replays.** Every command carries a nonce that must be strictly greater
  than the last accepted one: `AUTH <token> <nonce> <command>`. A captured frame
  is refused. (`sec_tests.cpp` SEC-A: 0 of 1000 replays accepted; the v1.4.0
  logic accepted 1000 of 1000.)
- **The replay floor survives a reboot.** The device writes the highest accepted
  nonce to NVS every 30 s, or every 64 accepted commands, and restores it in
  `setup()`, so a frame captured before a power cut cannot be replayed after it.
  The gap between two writes is the residual window: at most 64 frames or 30 s
  of accepted traffic are replayable once, immediately after a reboot.
  (`attack_hardening.cpp` H4 blocked, H4b measures the bound; before the fix H4
  broke through.)
- **Failed authentication locks the channel.** Five failures start a lockout
  that doubles from 2 s to a 30 s cap. (`sec_tests.cpp` SEC-A.)
- **Unpaired means nearly mute.** A device with no token answers `PING` and
  accepts `PAIR` only.
- **Bounded parsing.** All command parsing goes through `ego::parseCommand`
  (fixed buffers, 192-byte lines, 8 arguments, no `strcpy`/`strcat`/`sprintf`/
  `gets`), and no `sscanf` runs on network input any more.
  (`tests/test_sec_static.py` S20.)
- **Signed OTA, version 2.** The manifest binds the image hash, the version and
  the device id into one RSA-2048 signature, the device refuses a version below
  the running firmware and a manifest meant for another robot, and a failed
  check calls `Update.abort()` before anything bootable is written.
  (`tests/test_ota.cpp`, `sec_tests.cpp` SEC-O: downgrade, wrong device, forged
  version, foreign key and 12 hostile manifests all refused.)
- **OTA verifies the server certificate.** The download uses a
  `WiFiClientSecure` built with `EGO_OTA_ROOT_CA` from `secrets.h`; with no CA
  configured, OTA refuses to start. (`tests/test_sec_static.py` S36.)
- **The host bridge is closed by default.** Every `/api` request needs the
  bridge token (in `dashboard/config/api-token`, mode 0600), the `Host` header
  must name this machine, a browser `Origin` must be local, `POST` must be
  `application/json`, model providers may only point at an allowlist of hosts,
  and the robot token lives in `config/secrets.json` (0600) rather than the
  readable config. (`tests/test_bridge_sec.py` B1..B13.)
- **Provisioning needs a paired device.** The setup AP is WPA2 with a password
  generated for the window, and the form still requires the pairing token.
- **No secrets in the repository.** No Wi-Fi credentials, no tokens, no API
  keys; `secrets.h` is git-ignored and scanned for by the regression tests.
- **Fail-safe defaults.** The passive Wi-Fi monitor is off until asked for, the
  battery sense pin is disabled until wired, unknown battery level is reported
  as unknown instead of a made-up number, and the router reports "offline"
  rather than pretending a reply exists.

## What is NOT protected

- **Wi-Fi credentials and the pairing token in NVS are not encrypted by
  default.** Arduino-ESP32 2.0.17 stores `Preferences` in the NVS partition.
  Real encryption needs a build with flash encryption + NVS encryption and an
  encrypted partition table, which the stock Arduino board definition does not
  provide. Anyone with physical access and a flash dump can read the saved SSID,
  password and token. **Mitigation:** build with flash encryption for a
  production unit (see the ESP32-S31 notes in the security report), and treat a
  lost device as a leaked Wi-Fi password.
- **Serial is a trusted channel.** `WIFI`, `TOKEN`, `PAIRFORGET` and
  `AUDIOHOST` are accepted on USB serial without a token, by design (physical
  access). Do not expose the serial port over a network.
- **The stream key is only as good as the token.** The media and speaker tags
  are derived from the pairing token, so anyone who learns the token can compute
  valid tags for the current boot. The token is 128 bits and never crosses the
  network in clear on the UDP path any more, but it does travel in the MQTT
  payload (see below).
- **No TLS between robot and host on the LAN.** The host link is UDP with token
  authentication and a nonce. Traffic is not confidential against a LAN
  attacker who can sniff, which means the microphone stream is readable on the
  network. TLS on the device needs a certificate provisioning story that does
  not exist yet; until then, run the host on the same machine or put the robot
  on a network you trust, and treat room audio as exposed.
- **The dashboard bridge trusts the token, not the network.** It requires a
  32-byte API token on every `/api` call (header, or `?token=` for the event
  stream), checks `Host` and `Origin` against `127.0.0.1`/`localhost` **on its
  own port**, requires `application/json` on POST, and refuses a declared body
  over 256 KB before reading it. Another local web app on a different port is a
  different origin and is refused. (`test_bridge_attack.py` H10–H20: 12 of 12
  blocked.) A local process that can read the token file can still use the API;
  the token is a door key, not a sandbox.
- **The Android app is signed with a debug key.** `android/build_apk.sh` signs
  with the well-known Android debug keystore and the built APK is committed under
  `android/dist/`. Anyone can build an APK with the same signing identity, so the
  signature proves nothing and Android will happily install a replacement. This
  is an **open item**: a release build needs a release keystore, which belongs to
  the account owner and is not in this repository. Until then, treat the APK as a
  development artifact and install it only on your own phone.
- **OTA and pairing are untested on hardware.** The signed-OTA logic, the TLS
  root CA path and the pairing flow are covered by host-side tests only. No board
  has run an OTA or a pairing in this release. Treat both as unverified until a
  bench run says otherwise.
- **The MQTT broker sees the device token.** TLS ends at the broker, and the
  command payload carries `AUTH <token> ...`. Use a broker you control, or move
  to per-device certificates before pointing the robot at a hosted broker.
- **The passive Wi-Fi monitor** only counts deauth/disassoc frames for the
  connected BSSID on the current channel. It is a detector, not a defence.
- **Denial of service is not fully preventable.** A LAN attacker can flood the
  device and slow the face down; packet work per pass is bounded, but a flood
  still costs Wi-Fi airtime.
- **The host bridge drives real credentials.** Its security is the security of
  the machine it runs on: keep it on `127.0.0.1` unless you mean to expose it,
  and keep the token out of screenshots and chat.

## Reporting

Open a private security advisory on the repository, or email the maintainer
listed in the repository profile. Please do not open a public issue for a
working exploit. Expect an answer within a week.

## Release note: audio in 1.4.0

Version **1.4.0, which is published, sends room audio over plain UDP with no
encryption**: anyone on the same Wi-Fi can record the room. Version **1.5.1 does
not change that** — the audio path in this branch is still unencrypted (see "What
is NOT protected"). Encrypting it needs a protocol decision (DTLS, or a session
key taken from pairing) and is **not in any released version**.
