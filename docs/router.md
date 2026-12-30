# EGO One model router

EGO One does not talk to an AI vendor directly. The robot speaks one small
protocol to a **host bridge** on the owner's computer, and the bridge owns the
provider list. Adding a provider is a host-side change: the firmware does not
need a new build.

```
robot (ESP32)  --UDP 4210 / serial-->  host bridge (localhost)  -->  provider
     face, mouth, state                  routing, timeouts,           web session
     ROUTER commands                     fallback, context            (no API key)
                                                                  or  HTTP API
                                                                      (with a key)
```

## 1. Firmware side (implemented, v1.1.0)

Commands arrive on the same channel as the rest of the protocol (UDP 4210 with
`AUTH <token> <command>` once paired, or USB serial) and are parsed by the
bounded parser in `ego_core.cpp`. Nothing is accepted without a matching token.

| Command | Meaning | Reply |
|---|---|---|
| `ROUTER LIST` | list known providers | human-readable lines |
| `ROUTER ADD <id> <model> <needsKey 0/1> <available 0/1>` | register a provider (max 6) | `OK provider added` |
| `ROUTER SELECT <id> [model]` | pick the active provider, optionally override the model | `OK provider=<id>` |
| `ROUTER ASK <text>` | start a request; face goes to THINKING | `OK router busy provider=<id>` |
| `ROUTER DELTA <text>` | append a streamed chunk; face goes to SPEAKING | `OK` / `ERR delta rejected` |
| `ROUTER DONE` | finish; reply is echoed and stored as context | `OK reply=<text>` |
| `ROUTER ERROR <text>` | provider failed | `ERR <reason>` |
| `ROUTER FAILOVER` | move to the next available provider | `OK provider=<id>` |
| `ROUTER STATUS` | one-line JSON state | `OK {"status":...}` |

`ROUTER STATUS` JSON:

```json
{"status":"idle|busy|error|offline","providers":3,"provider":"web","model":"claude-web",
 "requests":12,"failures":1,"fallbacks":1,"elapsed_ms":0}
```

Limits that are enforced in code, not by convention:

- reply buffer 384 bytes; an overflow is a hard error (`ERR delta rejected`), never a truncated answer;
- request timeout 25 s, checked every loop pass; on timeout the router fails and the face shows the error state;
- at most 6 providers, at most 4 context entries per provider (`TextRing`);
- streaming is bounded per loop pass, so a fast host cannot starve the display.

`STATUS` (separate command) returns robot telemetry as one JSON line over UDP:
`fw, state, face, heap, uptime_s, wifi, ip, mic, spk, battery, persona, timers, router`.

## 2. Host side

`dashboard/server/ego_bridge.py` (standard library only) is the bridge that
ships with the repo today:

- serves the dashboard and a JSON API on localhost;
- speaks the robot protocol: UDP 4210 control, PING/PONG telemetry, LAN discovery by broadcast PING, MEDIA frames, optional serial;
- wraps every command in `AUTH <token> <command>` when a pairing token is configured;
- keeps a provider list in `dashboard/config/bridge.json` (git-ignored, because it holds the robot IP and token) and chats through an OpenAI-compatible endpoint.

Run it:

```bash
python3 dashboard/server/ego_bridge.py --robot 192.168.1.50 --token <pairing-token>
# then open http://127.0.0.1:8080/
```

## 3. The no-API-key path (the primary path for M19)

The intended default is the M19 Console idea: a small local app that drives the
**websites** the owner already signed into, instead of paying per API call.

1. One Chrome profile per site, created once by the bridge (`--profile-dir`), logged in once by the owner ("Continue with Google").
2. The bridge opens that profile with automation, types the prompt into the site's composer, waits for the answer to finish streaming, and reads the text back.
3. It then streams that text to the robot as `ROUTER DELTA` chunks and closes with `ROUTER DONE`.
4. If a site changes its UI or the session expires, the provider is marked unavailable (`ROUTER ADD ... 0`) and the router fails over to the next one.

Status: **not implemented in this repo yet.** The bridge currently speaks an
OpenAI-compatible HTTP API (a key path). The protocol above is what the browser
path has to emit, and it needs no firmware change.

## 4. Adding a provider (host only)

1. Implement `start(prompt) -> iterator of chunks` in the bridge for the new site or API.
2. Register it with `ROUTER ADD <id> <model> <needsKey> <available>`.
3. On first use call `ROUTER SELECT <id>`, then stream `ROUTER DELTA`, then `ROUTER DONE`.
4. On failure call `ROUTER ERROR <reason>` then `ROUTER FAILOVER`.

The firmware never learns a vendor name; it only knows "a provider is busy,
a provider failed, or no provider is available".

## 5. Security rules for the bridge

- Bind to `127.0.0.1` by default. `--bind 0.0.0.0` is an explicit choice and should be paired with the token.
- The pairing token lives in `dashboard/config/bridge.json` or an environment variable, never in git (`.gitignore` covers the config path).
- Provider credentials, if any, stay in the bridge's local config or the OS keychain. The robot holds none.
- The browser profile is a real logged-in profile: treat its directory like a password.

## 6. What is verified and what is not

Verified: the firmware compiles for ESP32 core 2.0.17 (`pio run`, RAM 21.9 %, flash 66.4 %), the router state machine, timers, gestures, parser and crypto pass 430,818 native checks under AddressSanitizer/UBSan, and the source regression tests pass.

Not verified: no part of this has run on a physical board; the browser-automation provider does not exist yet; the bridge has not been exercised against a real robot by me.
