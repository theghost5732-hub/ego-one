# The encrypted audio channel (v1.7.0)

Until v1.6.0 the microphone stream left the robot as raw PCM in a plain UDP
datagram. A tag proved *who* sent a packet, but not *what* was in it: anyone on
the same Wi-Fi with a packet capture could record the room, and the tag was only
8 bytes. This page describes what replaced it, what it costs, and what is still
not true.

Code: `firmware/EGO_One_Alpha_v0_9_0/ego_audio.{h,cpp}` (device),
`dashboard/server/ego_audio.py` (host), on top of `ego_aead.{h,cpp}` and
`dashboard/server/ego_aead.py` (ChaCha20-Poly1305 and HKDF-SHA256).

## The handshake

1. The host sends `AUDIO OPEN <hostSalt>` over the command channel. That channel
   is already authenticated: the line is an `AUTH2` frame whose MAC covers the
   client id, the nonce, the boot epoch and the command. So the device knows the
   sender holds the pairing token before it derives anything.
2. The device makes a fresh 16-byte `deviceSalt` with `esp_random()` and answers
   over UDP with `AUDIOKEY <deviceSalt> <confirm>`, where
   `confirm = HMAC-SHA256(kConfirm, bootId)`. A host without the token cannot
   produce that value, so the device has proved it holds the same token the host
   used, and the host has proved it holds the token by getting this far.
3. Both ends derive 96 bytes with HKDF-SHA256:

   ```
   salt = hostSalt || deviceSalt          (32 bytes, fresh per session)
   ikm  = the 32 ASCII characters of the pairing token
   info = "EGO-AUDIO-2" || bootId (big endian) || 0x00
   out  = kMic (32) || kSpk (32) || kConfirm (32)
   ```

   The host contributes one salt and the device the other, so neither side can
   force a key it knows in advance. The boot id is inside the info string, so a
   frame captured before a reboot does not open after it.

## The frames

```
mic      "EGA2" | seq u16 LE | count u16 LE | counter u64 LE | ciphertext | tag 16
speaker  "EGS2" | seq u16 LE | count u16 LE | counter u64 LE | ciphertext | tag 16
```

The 16-byte header is the AEAD associated data, and the nonce is
`kConfirm[0..3] || counter (64-bit LE)` for the microphone and
`kConfirm[4..7] || counter` for the speaker, so the two directions never share a
(key, nonce) pair. The counter must be strictly fresh per direction, with a
64-frame window so ordinary UDP reordering still plays.

A rejected frame writes nothing into the caller's buffer: `ego::aead::open`
verifies the tag before it decrypts a byte.

## What this costs

Measured with `tests/test_audio.cpp` on an x86-64 Xeon (one 352-byte frame, the
device's 10 ms of 16 kHz mono):

| build | seal, per frame | per second of audio (100 frames) |
| --- | --- | --- |
| `-O2` | 1.05 µs | 0.105 ms (0.01 % of one core) |
| `-Os` | 1.50 µs | 0.150 ms (0.015 % of one core) |

**The ESP32 number is not measured here, because there is no board in this
build.** The Xtensa LX6 runs at 240 MHz against this machine's ~2.5 GHz and has
no wide SIMD, so a portable-C ChaCha20 is roughly 20–60× slower per byte: an
estimate of **20–100 µs per frame**, i.e. **0.2–1 % of one core at 100 frames/s**.
That estimate is a guess and is listed as one; the real figure comes from the
device:

```
AUDIO OPEN <32 hex>
AUDIOBENCH 500
[AUDIOBENCH] {"frames":500,"us_per_frame":...,"us_per_second_of_audio":...}
```

`AUDIOBENCH` times `ego::audio::benchmarkMicSealUs` on the board and prints
microseconds per frame and the CPU time a second of audio costs. Until someone
runs it, treat the ESP32 cost as unverified (see `docs/hardware-verification.md`).

## What is not protected

- **The session keys live in RAM and in the AES-free world of the ESP32.** Anyone
  who can dump the device's memory while a session is open can read the keys.
  That is physical access; flash encryption (see `docs/production-hardening.md`)
  is what raises the bar for the token, not for live RAM.
- **The speaker stream is still on the older tagged path.** It is authenticated
  with a 16-byte HMAC tag over the boot-derived key, but not encrypted: TTS audio
  going *to* the robot is not confidential on the LAN. The microphone stream —
  the room audio — is the one that is encrypted. Moving the speaker to the
  session is a protocol change on the host player, not a device-side gap.
- **The AUDIOKEY reply is not signed.** It does not need to be: it carries no
  secret, and a forged one cannot produce a valid `confirm`, so the host refuses
  it. An attacker can still suppress it (denial of service).
- **No forward secrecy against a stolen token.** The session key is derived from
  the pairing token, so whoever learns the token can open future sessions. Rotate
  the token (`TOKEN ROTATE`) after a device is lost.
- **Replay protection is per session.** A frame from session A cannot be
  replayed into session B because the keys differ, but the device does not keep
  a list of spent sessions: it does not need one, since every session has fresh
  salts and a new key.
