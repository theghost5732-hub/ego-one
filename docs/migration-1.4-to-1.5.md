# Migrating from 1.4.0 to 1.5.1

Read this before flashing. The two sides of the link changed together, and a
1.4.0 host with a 1.5.1 robot looks broken in a specific way: the robot answers
`PING` and `STATUS`, the face still animates, but **nothing you draw on the
screen appears and nothing you play comes out of the speaker**.

That is not a bug. Every display frame and speaker packet is now authenticated
with a tag derived from the pairing token, and a 1.4.0 host does not send one.

## What a 1.4.0 host has to change

| Area | 1.4.0 | 1.5.1 |
| --- | --- | --- |
| Commands | `FACE happy` (no token once paired, or `AUTH <token> FACE happy`) | `AUTH <token> <nonce> <command>`; a two-field AUTH is `MALFORMED` and counts as a failure |
| Nonce | none | strictly increasing, 32-bit; the device keeps the floor across reboots |
| Pairing | first `AUDIOHOST` wins | `PAIR START` → code on the display → `PAIR CONFIRM <code>` |
| Display frame | `[type 1][bitmap 1024]` = 1025 bytes | `[type 1][counter 4 BE][bitmap 1024][tag 8]` = 1037 bytes |
| Speaker packet | `"EGT1"[seq 2][count 2][samples]` | `"EGT1"[seq 2][count 2][counter 4 BE][samples][tag 8]` |
| Boot id | — | `PONG ... BOOT=<8 hex>`; needed to derive the stream key |
| OTA manifest | `EGO-OTA 1` | `EGO-OTA 2` with `device=` and a bound digest; `tools/ota/sign.py --device` |
| Provisioning AP | open | WPA2 with a password printed on the serial console |

The exact frames are in `docs/protocol-changes.md`. In one line each:

```
key = HMAC-SHA256(the 32 token characters, boot id big endian)
tag = HMAC-SHA256(key, counter big endian || payload)[0..7]
```

The counter must be fresh. The device keeps a sliding window of 64, so UDP
reordering plays and a replay does not. The boot id changes on every boot, so a
frame captured before a reboot is useless after it.

## What happens if the host is not updated

- **Display and speaker**: refused, silently, and the counters
  `media_rejected` / `speakerPacketsDropped` go up. The robot is not bricked.
- **Commands**: `AUTH <token> <command>` is `MALFORMED`. Five of those lock the
  channel for 2 s, then 4, 8 … up to 30 s. A 1.4.0 host that keeps retrying
  keeps itself locked out.
- **OTA**: a 1.4.0 manifest (`EGO-OTA 1`) is refused, so a robot on 1.5.1 cannot
  be downgraded by an old tool. Use `tools/ota/sign.py --device <id>`.
- **Dashboard**: an old `bridge.json` with the robot token in it is migrated on
  first start; the API itself now needs the token file, so an old dashboard page
  gets 401 until it is reloaded and the token is entered.

## If you have to go back to 1.4.0

Flashing 1.4.0 over 1.5.1 works — there is no anti-rollback fuse burned by this
release — but you have to do it over serial, because OTA will refuse the older
version by design:

```
esptool.py --port /dev/ttyUSB0 write_flash 0x0 ego-one-1.4.0.bin
```

Two things survive the downgrade and will confuse you:

1. **The NVS layout is the same** (`ego-auth` holds `token` and `nonce`), so the
   pairing token is still there. A 1.4.0 host that knew the token still works.
2. **`nonce` stays in NVS.** 1.4.0 ignores it. If you later come back to 1.5.1,
   the floor is still in place, which is the behaviour you want.

To go back to a clean 1.4.0 device, wipe it first on 1.5.1:
`FACTORY RESET`, then `FACTORY RESET CONFIRM`, then flash 1.4.0.

## Order of operations for a fleet

1. Update the host (bridge / app) first. It is harmless against a 1.4.0 robot:
   the extra fields are ignored by 1.4.0 and the tag simply does not verify —
   which means the display stops working until the robot is updated too.
2. So: update host and robot in the same maintenance window, or update the robot
   first and accept that the display is dark until the host follows.

The second is safer: a robot on 1.5.1 is the one that stops accepting unauthenticated
frames, so it should not be the one left behind.
