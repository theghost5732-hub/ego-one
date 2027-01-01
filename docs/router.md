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

## 1. Firmware side (implemented, v1.4.0)

Commands arrive on the same channel as the rest of the protocol (UDP 4210 with
the `AUTH2` envelope once paired, or USB serial) and are parsed by the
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

## 2. Host side: what `dashboard/server/ego_bridge.py` actually does

The bridge in this repository is the implemented half. Standard library only,
binds `127.0.0.1` by default, one JSON API and one protocol client.

**Robot side (implemented):**
- UDP control channel on 4210 (`PING`/`PONG` telemetry, LAN discovery by broadcast `PING`, command send);
- every command wrapped in `AUTH2 <nonce> <hmac> <command>` when a pairing token is configured;
- `MEDIA` frames (1 type byte + 1024-byte XBM) to the screen;
- optional serial link at 115200 for the commands UDP does not carry;
- `STATUS` JSON parsed into the dashboard when the firmware answers it.

**HTTP API (implemented, all on localhost):**

| Route | Purpose |
|---|---|
| `GET /api/state`, `/api/logs`, `/api/events` | current robot state, log tail, server-sent events |
| `POST /api/command`, `/api/commands` | send one command / a batch |
| `POST /api/ping`, `/api/discover` | liveness, LAN discovery |
| `POST /api/robot`, `/api/serial`, `/api/serial/command` | switch transport, serial passthrough |
| `POST /api/media` | push a 1024-byte frame |
| `POST /api/models`, `/api/models/active`, `/api/models/probe` | provider list, active provider, reachability probe |
| `POST /api/chat`, `/api/router` | chat through the active provider, router control |

**Providers (implemented):** a list in `dashboard/config/bridge.json` under
`models.providers`, each entry `{id, base_url, model, api_key_env}`. `base_url`
is any OpenAI-compatible endpoint and `api_key_env` names the environment
variable holding the key, so no key is ever written into the repository or the
config file. `probe_provider` reports whether the endpoint answers.

## 3. The no-API-key path: built (host side)

The intended default (the M19 Console idea) drives the **websites** the owner is
already signed into instead of paying per API call. Since v1.5.2 that path
exists: `dashboard/server/browser_provider.py`, wired into `/api/chat` as a
provider with `"kind": "browser"`. It drives a Chrome the owner started with
`--remote-debugging-port=9222` over the DevTools protocol.

```json
{"id": "web", "kind": "browser", "profile": "generic", "debug_port": 9222, "model": "-"}
```

`profile` names an entry in `PROFILES` (one selector table per site); a new site
is one line there. The provider needs `websocket-client` (`pip install
websocket-client`); without it the bridge reports the provider unavailable
instead of breaking.

What the browser provider has to do, in the order the bridge needs it:

1. **Profile per site.** One Chrome profile directory per site, created once and logged in once by the owner. It must live outside the repository (it is a real logged-in profile) and be referenced by path in `bridge.json`.
2. **Prompt injection into the page.** Open the site, find the composer, type the prompt, submit. Selectors per site, kept in one place so a site change is a one-line edit.
3. **Completion detection.** Wait until the site stops streaming: a stop button disappearing, a stable token count for N seconds, or a "copy" button appearing. This is the fragile part and the reason the provider needs a per-site timeout.
4. **Extraction.** Read the finished answer as text (the copy button is the most stable source when it exists).
5. **Stream to the robot.** Emit `ROUTER DELTA <chunk>` as text arrives if the page allows it, otherwise chunk the finished answer; close with `ROUTER DONE`, or `ROUTER ERROR <reason>` then `ROUTER FAILOVER`.
6. **Health.** Mark the provider unavailable (`ROUTER ADD <id> <model> 0 0`) when a selector or the session breaks, so the router moves on instead of hanging.

What is verified, and what is not:

- **Verified:** the whole flow runs against a real headless Chrome in
  `dashboard/tests/test_browser_provider.py` - a local page with a composer, a
  send button, a stop button and a streaming answer stands in for a web chat,
  and the provider types the prompt, submits, detects completion, extracts the
  text and streams it in chunks. A missing selector fails fast with the reason,
  and no browser on the port is reported as such.
- **Not verified:** any real site. There is one generic profile; a real site
  needs its own selectors, added after the owner logs in once. Streaming the
  answer to the robot as it arrives (`ROUTER DELTA`) is still the chat path's
  job, not the provider's: the provider returns the finished text.
- **The Chrome profile is a credential.** It is a logged-in session; keep its
  directory outside the repository and treat it like a password.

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
