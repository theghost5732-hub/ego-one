# EGO One security notes

This file is the threat model for the EGO One firmware (v1.0.0) and the host
bridge. It says who the adversary is, what is protected, what is **not**
protected, and how to report a problem.

## What EGO One is

A palm-sized ESP32 companion robot: 128x64 OLED face, one touch pad, I2S
microphone, internal-DAC speaker, Wi-Fi. It talks to a host program on the
owner's PC (audio in/out, commands) and can route text to AI providers through
that host. It has no camera, no motors and no internet account of its own.

## Adversaries we design against

1. **Someone else on the same Wi-Fi/LAN.** Can send UDP/TCP packets, spoof
   source addresses, flood, and replay captured traffic.
2. **A malicious or compromised host program.** Can ask the robot for anything
   the protocol allows; it must not get more than the protocol allows.
3. **A stranger who finds the device.** Physical access to the touch pad and
   the USB serial port.
4. **An attacker on the path to a cloud endpoint** (only relevant for the
   optional MQTT/OTA paths).
5. **A malicious firmware image** offered as an "update".

## What is protected

- **Host pairing.** The device only accepts control commands from a paired host
  IP, and once a token exists every command must carry `AUTH <token> <command>`.
  The token is generated from `esp_random()` on first boot, stored in NVS, and
  never compiled into the source.
- **Constant-time token checks.** Token comparison uses `ego::constantTimeEqual`
  so a wrong token does not leak a matching prefix.
- **Bounded parsing.** All command parsing goes through `ego::parseCommand`
  (fixed buffers, maximum 192-byte lines, 8 arguments, no `strcpy`/`strcat`/
  `sprintf`/`gets`, no `sscanf` on network input). Numbers go through
  `ego::parseInt`/`parseUInt`, which reject overflow and out-of-range values.
- **Replay and brute force.** Failed authentications lock the session with
  exponential backoff (`ego::sessionFail`), and a repeated nonce is rejected.
- **No secrets in the repository.** No Wi-Fi credentials, no tokens, no API
  keys. The repo is scanned by the regression tests for hardcoded credentials.
- **Router without API keys.** The default AI path goes through the host
  bridge on `localhost`; the robot itself holds no provider credentials.
- **Fail-safe defaults.** The passive Wi-Fi monitor is off until asked for, the
  battery sense pin is disabled until wired, unknown battery level is reported
  as unknown instead of a made-up number, and the router reports "offline"
  rather than pretending a reply exists.

## What is NOT protected

- **Wi-Fi credentials in NVS are not encrypted by default.** Arduino-ESP32
  2.0.17 stores `Preferences` in the NVS partition. Real encryption needs a
  build with flash encryption + NVS encryption (`CONFIG_FLASH_ENCRYPTION_ENABLED`,
  `CONFIG_NVS_ENCRYPTION`) and an encrypted partition table, which the stock
  Arduino board definition does not provide. Anyone with physical access and a
  flash dump can read the saved SSID and password. **Mitigation:** build with
  flash encryption for a production unit, and treat a lost device as a leaked
  Wi-Fi password.
- **Serial is a trusted channel.** `WIFI`, `TOKEN` and `AUDIOHOST` are accepted
  on USB serial without a token, by design (physical access). Do not expose the
  serial port over a network.
- **No TLS between robot and host on the LAN.** The host link is UDP/TCP on the
  local network with token authentication. Traffic is not confidential against
  a LAN attacker who can sniff. TLS on the device needs a certificate
  provisioning story that does not exist yet; until then, run the host on the
  same machine or a trusted network.
- **The passive Wi-Fi monitor** only counts deauth/disassoc frames for the
  connected BSSID on the current channel. It is a detector, not a defence, and
  it cannot see frames on other channels.
- **Denial of service is not fully preventable.** A LAN attacker can flood the
  device and slow the face down; the loop is non-blocking and packet work per
  pass is bounded, but a flood still costs Wi-Fi airtime.
- **The host bridge's browser path** drives a real browser profile with real
  logins. Its security is the security of that profile: it must stay on
  `localhost`, never bind to `0.0.0.0`, and its token must live outside git.

## Reporting

Open a private security advisory on the repository, or email the maintainer
listed in the repository profile. Please do not open a public issue for a
working exploit. Expect an answer within a week.
