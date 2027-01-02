# Flood limits (v1.7.0, EGO-SEC-005)

A LAN attacker can always send packets faster than the robot reads them. What a
device can do is decide what a flood is allowed to cost. Before v1.7.0 the answer
was "whatever it takes": the loop served packets until it had none, so a stream of
display frames or commands froze the face, and the bridge spawned a thread per
request with no ceiling at all.

## On the device

`ego::limits::TokenBucket` and `ego::limits::SessionTable`
(`firmware/EGO_One_Alpha_v0_9_0/ego_limits.*`), configured in `setup()`:

| channel | rate | burst | why that number |
| --- | --- | --- | --- |
| commands over UDP | 20/s | 40 | a human or a scripted dashboard sends a handful per second; a burst covers a scene change |
| display frames | 30/s | 60 | the face runs at 30 fps, so this is the fastest a legitimate host can usefully draw |
| speaker packets | 120/s | 200 | 320 samples at 16 kHz is 50 packets/s; the burst covers a jittery sender |
| tracked audio peers | 4 sessions | 30 s idle | how many hosts may hold an audio session at once |

A packet over its limit is dropped **before** the expensive work: before the
HMAC for a display frame, before the tag check for a speaker packet. That is the
point of doing it first — a flood then costs a counter, not a hash.

The per-source *lockout* from `ego::auth::SourceLimiter` is unchanged and still
separate: five wrong commands from one address throttle that address, and only
that address.

`STATUS` reports `rate_dropped`, the sum of all three buckets' drops, so a
flood is visible after the fact instead of looking like a slow robot.

## On the bridge

| limit | value | what happens over it |
| --- | --- | --- |
| concurrent HTTP requests | 16 (`--max-requests`) | 503, not queued |
| open `/api/events` streams | 4 | 429 for the fifth |
| robots on the TLS link | 4 (`--link-max-clients`) | the connection is closed before the handshake |
| lines per second per linked robot | 60 | that robot is disconnected |
| idle link | 300 s | the connection is closed |

`BoundedHTTPServer` wraps `ThreadingHTTPServer`, which otherwise spawns a thread
per connection and never refuses. A bounded failure (503) is better than an
unbounded process.

## Tests

- `tests/test_limits.cpp` — 54 checks: burst then rate, refill clamped to the
  burst, wrap-safe across the 49-day `millis()` rollover, the session table's
  capacity, oldest-first eviction, idle expiry and the zero-capacity refusal.
- `dashboard/tests/test_bridge_limits.py` — the real server object: a request
  over the cap gets 503 while two slots are held, and the fifth event stream is
  refused while a freed slot is reused.

## What is not covered

- **Air time is not rationed.** A flood still occupies the Wi-Fi channel; the
  limits bound what the device *does* with a packet, not what the radio hears.
- **The numbers are policy, not physics.** They were chosen from the frame rates
  and packet sizes in this repository. If a future feature needs 60 fps, the
  display bucket has to move with it, and `STATUS` will show drops until it does.
- **No measurement on a board.** Whether 20 commands/s plus 30 frames/s plus a
  16 kHz microphone leaves the loop enough time is arithmetic here, not a
  measurement (see `docs/hardware-verification.md`).
