# Changelog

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
