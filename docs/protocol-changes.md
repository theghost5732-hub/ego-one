# Protocol changes in v1.5.0 (breaking)

> **Superseded in part by v1.5.2.** The `AUTH <token> <nonce> <command>`
> envelope described below was replaced by
> `AUTH2 <nonce> <hmac> <command>`: the token is no longer sent at all. Read
> `docs/migration-1.5.1-to-1.5.2.md` for the current form. Everything else here
> (pairing on the display, signed OTA v2, the bridge token, the replay floor)
> still applies.

The security review of 2026-12-31 changed the wire protocol in four places and
the host bridge in three. Nothing here is optional: a host built for v1.4.0
cannot command a v1.5.0 device, and the dashboard will not answer without its
token. This file is the migration list.

## 1. Commands need a nonce

```
v1.4.0   AUTH <token> <command>
v1.5.0   AUTH <token 32 hex> <nonce decimal> <command...>
```

The nonce must be strictly greater than the last accepted one since the device
booted. A bridge or script that sends the same nonce twice gets
`refused (replay)`. The bundled bridge starts its counter at the wall clock, so
restarting the bridge or the robot does not produce a lower number.

`ego::auth::LanAuth::authorizeLine()` implements the rule; see
`firmware/EGO_One_Alpha_v0_9_0/ego_auth.h`.

## 2. Pairing replaces the AUDIOHOST handshake

```
v1.4.0   AUDIOHOST <ip> <port> <token>     (first claim won, token from the caller)
v1.5.0   PAIR START                        (device shows a 6-digit code, 60 s)
         PAIR CONFIRM <code>               (device generates the token, prints OK)
         PAIR STATUS
         AUDIOHOST <ip> <port>             (audio destination only, needs AUTH)
```

`PAIRFORGET` (serial only) throws the token away and returns the device to the
unpaired state. `TOKEN ROTATE` is gone: rotating a credential the network could
set was the problem.

The display shows the code while the window is open. A device with no token
answers `PING` and `PAIR` and refuses everything else.

## 3. OTA manifests are version 2

```
EGO-OTA 2
version=1.5.0
size=870085
device=ego-3f2a91          # or * for any device
sha256=<64 hex>
sig=<512 hex>              # RSA-2048 over sha256( sha256(image) || version || device )
```

`tools/ota/sign.py` produces this format (`--device` defaults to `*`). A v1
manifest is rejected with `bad magic`. The device refuses a version below the
running firmware (`version_too_old`) and a manifest for another device
(`device_mismatch`), before it spends time on the signature.

OTA also requires `EGO_OTA_ROOT_CA` in `secrets.h`: the download is TLS with a
verified certificate, and with no CA the command prints
`ERR OTA needs EGO_OTA_ROOT_CA in secrets.h` and stops.

## 4. Provisioning needs a paired device and a password

`PROVISION START` now refuses when the device is unpaired, and the setup AP is
WPA2 with a password generated for that five-minute window (printed on the
console and shown on the display). The form still asks for the pairing token.

## 5. The host bridge requires a token

Every `/api` request needs `Authorization: Bearer <token>`. Since v1.7.0 the
event stream does **not** accept the token in the query string: `POST
/api/session` with the header token returns a single-use ticket, and
`/api/events?session=<ticket>` consumes it. (Historically `?token=` was the
event stream, which `EventSource` cannot put in a header). The token is in
`dashboard/config/api-token`, created on first run with mode 0600 and printed
once at startup:

```
EGO One bridge
  dashboard : http://127.0.0.1:8080/
  api token : 3f9c...            (new, saved)
  token file: .../dashboard/config/api-token
```

The dashboard asks for it on first load and keeps it in `sessionStorage` for the
tab. `--api-token` pins a known value (the test suite uses that).

## 6. Model providers are allowlisted

`POST /api/models` still stores provider objects, but `probe` and `chat` refuse
a `base_url` whose host is not in the built-in list (OpenAI, Anthropic, Google,
OpenRouter, Groq, Mistral, DeepSeek, Together, xAI, Fireworks, Perplexity) or in
`--provider-host`. Plain `http://` is only allowed for loopback. Before this,
any caller could point a provider at their own server and the bridge would send
the owner's API key to it.

## 7. The robot token moved out of `bridge.json`

`bridge.json` keeps `robot_ip`, `udp_port` and the model list. The robot token
lives in `dashboard/config/secrets.json` with mode 0600. Existing installs are
migrated on first start: the old `token` field is read once and rewritten into
the secrets file.

## 8. Every AUTH frame needs a nonce (all clients)

`AUTH <token> <nonce> <command>` is the only accepted form. A two-field
`AUTH <token> <command>` is now `MALFORMED` and counts as a failure, so a client
that was not updated will lock itself out after five frames.

* **Dashboard bridge** (`ego_bridge.py`): the nonce starts at the wall clock in
  seconds, rises by one per frame, and is written to `config/secrets.json` every
  64 frames, so a restart (or a clock that jumps backwards) cannot rewind it into
  the robot's floor.
* **Android app** (`NativeBridge.java`): `max(epoch seconds, last + 1)`.
* Any other client: send a nonce that only ever goes up, and on a `REPLAY`
  answer retry once with a higher value.

Two clients share one counter space. If both send in the same second, the second
frame is refused as a replay and the client retries with a higher nonce. A
per-client nonce space (`AUTH <token> <client> <nonce> <command>`) is the clean
fix if a third client ever appears.

## 9. The device keeps its replay floor across a reboot

The highest accepted nonce is stored in NVS (`ego-auth`/`nonce`) every 30 s or
every 64 accepted commands and restored at boot. `PAIRFORGET` clears it with the
token.

Consequence for a client: after the robot reboots, the first frame must carry a
nonce above the last one the robot accepted before the reboot, not merely above
what the client last sent. Epoch-second seeding does this for free; a client that
counts from zero will be refused until it catches up.

## 10. The bridge pins Origin to its own port

`Origin` must name `127.0.0.1`/`localhost`/the bind address **and the bridge's
own port**. `http://127.0.0.1:3000` (another local dev server) is refused with
403. POST bodies over 256 KB are refused with 413 before they are read, and a
body read times out after 10 s.

## 11. Media and speaker frames carry a tag (breaking)

Before this, the only check on a 1025-byte display frame or a speaker packet was
"it came from the bound host's IP address". An address is not an identity: a
spoofed source could draw on the display or talk through the speaker.

Every frame now carries a counter and an 8-byte HMAC-SHA256 tag over
`counter || payload`, with a key derived as
`HMAC-SHA256(pairing token, boot id big endian)`.

```
media    [type 1][counter 4 BE][bitmap 1024][tag 8]                  = 1037 bytes
speaker  "EGT1"[seq 2 LE][count 2 LE][counter 4 BE][samples count][tag 8]
```

* The counter must be fresh: a sliding window of 64 accepts reordering but
  refuses a replay.
* The boot id is new on every boot, so a frame captured before a reboot does not
  verify after it.
* `PONG` gained a `BOOT=<8 hex>` field. A host that does not have it must send
  `PING` before streaming.
* **A 1.4.0 host cannot draw on the screen or drive the speaker any more.** The
  bridge (`seal_media_frame`, `stream_key`) and the Android app do this; any
  other host has to implement the two lines above.
* Nothing changes for a device with no pairing token: it accepts no stream at
  all, which is the intended state before pairing.

## AUDIT (1.6.0, additive)

`AUDIT` returns one line of JSON:

```
OK {"entries":3,"recorded":3,"keyed":true,"tampered":false,
    "events":[{"e":"boot","t":2,"d":"1.5.2"},
              {"e":"auth_fail","t":31,"d":"192.168.1.7"},
              {"e":"auth_lockout","t":31,"d":"192.168.1.7"}]}
```

`entries` is how many are held (at most 24, oldest dropped), `recorded` how many
have ever been written, `t` is seconds since boot. `AUDIT CLEAR` empties the log.
Both go through the normal `AUTH2` envelope, so a host needs the token like any
other command. `STATUS` gained `audit_events` and `audit_tampered`.

Nothing here is required for a host to keep working: an older bridge simply does
not ask.

## OBD (1.6.0, additive)

`OBD STATUS` returns one line of JSON; `OBD START`, `OBD POLL ON|OFF`, `OBD DTC
[STORED|PENDING|PERMANENT]`, `OBD MONITOR`, `OBD CLEAR` / `OBD CLEAR CONFIRM` and
`OBD STOP` drive it. `STATUS` gained an `obd` field with the adapter state.
Everything goes through the normal `AUTH2` envelope. Clearing codes needs two
commands within 60 s, and is recorded in the security event log as `obd_clear`.
`docs/obd.md` is the reference.

## Stream tags cover the header (1.6.0, breaking for host audio and display)

The tag on a sealed frame is now

```
media:   HMAC-SHA256(key, counter(4, BE) || type(1) || pixels(1024))[0..7]
speaker: HMAC-SHA256(key, counter(4, BE) || sequence(2, LE) || count(2, LE) || samples)[0..7]
```

Before this, the frame type and the speaker sequence sat outside the tag, so a
captured packet could be relabelled or renumbered without breaking it. A host
built for 1.5.2 computes the old tag and its frames are refused; update the
bridge with the firmware. `dashboard/server/ego_bridge.py` and
`dashboard/tools/mock_robot.py` implement the new rule, and
`tests/attack_round2.cpp` checks that a flipped byte anywhere in a frame is
refused.

## v1.7.0 — the tag grows to 16 bytes

`ego::stream::kTagLength` is now 16 instead of 8 (EGO-SEC-007). The tag is still
`HMAC-SHA256(key, counter || header || payload)`, still keyed from the pairing
token and the boot id; only the truncation changed.

- A media frame is 1045 bytes instead of 1037, a speaker packet carries 8 more
  bytes (336 -> 344 for 320 samples).
- **The CPU cost does not change.** HMAC-SHA256 produces a full 32-byte digest
  either way; truncating to 16 instead of 8 is a `memcpy` difference, so the
  measured 53 us per 1024-byte media frame on a PC stays the same.
- 64 bits was a birthday bound of 2^32 frames. At 30 fps that is about four and a
  half years of continuous traffic, but a LAN attacker only needs one forgery to
  draw on the display or talk through the speaker, and 128 bits removes the
  question entirely.
- Both ends moved together: `dashboard/server/ego_bridge.py`
  (`STREAM_TAG_BYTES`), `dashboard/tools/mock_robot.py` and the interop test. A
  v1.6.0 host and a v1.7.0 device refuse each other's frames, which is the safe
  direction to fail.

## v1.7.0 — the microphone stream is encrypted

New magic: `EGA2` (device to host) and `EGS2` (host to device), with an
`AUDIO OPEN` / `AUDIOKEY` handshake. See `docs/security-audio.md`. A v1.6.0
`EGA1` packet is refused: the magic differs, so an old host fails closed rather
than streaming plaintext.

## v1.7.0 — the TLS control link

`LINK ON <host> <port>` opens a mutual-TLS control channel to the bridge. See
`docs/control-link.md`. The UDP channel still works; nothing about it changed.

## v1.7.0 — the boot epoch is inside the AUTH2 MAC

The MAC message grew one field:

```
before   client || ' ' || nonce || ' ' || command
after    client || ' ' || nonce || ' ' || epoch || ' ' || command
```

`epoch` is decimal, no leading zeros, and is the device's own boot epoch: a
counter in the two-slot NVS record that goes up once per boot
(`docs/security-notes` -> `ego_nvs.h`). It is **not** on the wire in the AUTH2
line; both ends already know it.

- The device takes it from its record in `setup()` and advertises it as
  `EPOCH=<n>` in PONG and `boot_epoch` in STATUS.
- The bridge reads it from PONG and, if it has not seen one yet, sends a PING
  before its first command rather than guessing zero. PING itself is never
  framed (it is the one command an unpaired device answers), so there is no
  circular dependency.
- The Android app parses `EPOCH=` during discovery and binds its MACs to it.
- A command captured in boot N and replayed in boot N+1 is refused with
  `BAD_MAC`, even with a nonce that would otherwise be fresh. Combined with
  saving the nonce floor on every accepted command, the post-reboot replay
  window is closed rather than merely narrowed.
- A v1.6.0 host and a v1.7.0 device refuse each other, which is the safe
  direction to fail. Both sides must be updated together.
