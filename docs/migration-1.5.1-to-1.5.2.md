# Migrating from 1.5.1 to 1.5.2

v1.5.2 is a hotfix. One change breaks compatibility, and it is the one that
matters: **the pairing token no longer travels on the network.**

## The envelope changed

```
v1.5.1   AUTH  <token 32 hex> <nonce> <command...>
v1.5.2   AUTH2 <client> <nonce> <hmac> <command...>
```

where

```
hmac = HMAC-SHA256( key     = the 32 ASCII characters of the pairing token,
                    message = client || 0x20 || nonce || 0x20 || command )
```

- `client` is 1 to 8 lowercase hex characters, canonical (no leading zero; `0`
  alone is the serial path). The PC bridge uses `b1`, the Android app `a1`.
- `nonce` is decimal, 1 to 10 digits, no leading zero (`0` itself is allowed),
  and must be strictly greater than the last nonce the device accepted **from
  that client**.
- `hmac` is 64 hex characters. The device compares the 32 raw bytes in constant
  time.
- `command` is everything after the third space, with no trailing newline.

The client id is what lets two hosts share one robot: each has its own replay
floor, so the phone is not refused because the PC's counter is ahead. It is
inside the MAC, so a frame captured from one host cannot be replayed as the
other.

Because the MAC covers the nonce and the command, a captured packet is useless:
it carries no key, and its nonce is spent. In v1.5.1 anyone on the same Wi-Fi
could read the token out of one packet and own the robot.

The old `AUTH` form is still parsed **on USB serial only**, so a line pasted
into the serial console keeps working. On UDP, MQTT and WebSocket it is refused
and counts as a failure against that source address.

## What to update

| Piece | Change |
|---|---|
| Firmware | flash 1.5.2; the token does not change, no re-pairing needed |
| Dashboard bridge | `dashboard/server/ego_bridge.py` builds the frame itself (`auth2_mac`, `auth2_frame`); restart it |
| Android app | `NativeBridge.java` builds the frame itself; **rebuild the APK** (`android/build_apk.sh`). The APK in `android/dist/` is pre-1.5.2 and cannot command a 1.5.2 robot |
| Your own scripts | compute the MAC as above, or keep them on serial |

If you drive the robot with a hand-written script, this is the whole job:

```python
import hashlib, hmac
def frame(token, nonce, command, client="b1"):
    mac = hmac.new(token.encode(), f"{client} {nonce} {command}".encode(),
                   hashlib.sha256).hexdigest()
    return f"AUTH2 {client} {nonce} {mac} {command}"
```

The bridge and the Android app use exactly this, and
`tests/test_auth.cpp` pins the firmware side to the same rule.

## Also fixed in 1.5.2

- `AUDIOHOST` now stores the host address, so `AUDIO START` / `TTS START` and
  the microphone and speaker streams can actually run. They were unreachable in
  1.5.1: the device printed `OK audio host=...` and then refused every command
  with "ERR set AUDIOHOST first".
- The replay floor is restored from NVS at boot again. In 1.5.1 it was read on a
  closed `Preferences` handle, so it was always 0 and the replay window reopened
  on every power cut.
- Five bad commands from a stranger no longer lock the owner out: the lockout is
  per source address.
- The replay floor is per client, not one counter for every host, so the phone
  and the PC bridge can both command the robot.
- An MQTT or WebSocket reconnect no longer stalls the face for 5-6 s: the
  waits are 1.5 s and 2 s, and no handshake is attempted while the microphone
  or the speaker is running.
- `TOKEN ROTATE` rotates the token instead of printing the old one.
- The OTA download stops at the signed size and gives up after 180 s instead of
  holding `loop()` forever.
- `SECURITY.md` cites only tests that exist. The C, Rust and MicroPython ports
  moved to the `archive/polyglot` branch.

## Going back

Flashing 1.5.1 over 1.5.2 works, and the token in NVS is unchanged, so the
device comes back paired. You also have to put the old bridge and APK back,
because 1.5.1 cannot parse `AUTH2`.
