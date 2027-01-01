# EGO One control dashboard

A single-page control panel for EGO One, plus a small host bridge that speaks the
robot's real protocol. Black and gold, no build step, no CDN, works offline.

```
python3 dashboard/server/ego_bridge.py --robot 192.168.1.50
# open http://127.0.0.1:8080/
```

## What is actually real

The dashboard has no demo data and no simulated device. Every value on screen comes
from one of three places, and the UI labels which:

| Shown as | Source |
| --- | --- |
| `متصل` / `مش بيرد` / `مش متصل` | `PONG` answer to a `PING` on UDP 4210 |
| MIC / SPK / SEC, version, IP, RTT | the same `PONG` line |
| fw, state, face, heap, uptime, wifi, ip, mic, spk, battery, persona, timers, router | the robot's `STATUS` JSON reply on UDP (polled every PING) |
| STATE, FACE, heap, uptime, Wi-Fi, packets | `INFO` lines on the serial console (bridge only) |
| the 128x64 face preview | `web/gen/firmware.js` (presets, geometry, physics) + `web/face.js`, a verified port of `src/ego_faces.cpp` |

Things the firmware does not have are said out loud instead of faked:

* **Battery** - firmware v0.9.0 has no battery measurement, so the card says so and
  shows no number. Any `batt*` key that arrives later (serial `INFO` or a `STATUS`
  reply) is displayed with its source, automatically.
* **OTA** - firmware 1.2.0 ships signed OTA (`OTA UPDATE <https url>`, `OTA STATUS`,
  `OTA CONFIRM`), so the card shows the robot's real OTA state and the pending-confirm
  flag from STATUS JSON, and can start an update from a signed manifest URL.
* **mDNS** - no `ESPmDNS`, so there is no `ego-one.local`; you enter an IP, or use discovery.
* **UDP telemetry** - only `PING` answers over UDP; everything else is serial-only.

`tools/gen_firmware.py` parses the firmware sources (expression table, timing constants,
state map, capabilities) into `web/gen/firmware.js`. It globs `firmware/**/*.{ino,h,cpp}`,
so the table can move into a header or a `.cpp` (as it did once already) without breaking
the dashboard. `--check` fails when the firmware
changed and the dashboard is stale, and the test suite runs it.

## What you can do

* **Face** - pick any of the 50 presets; the preview is a port of the firmware's own
  engine (v1.0.0: 4x4 supersampled coverage, Bayer dithering, springs, blinks,
  saccades, breathing, squash/stretch, heart eyes, winks). The port is verified
  byte-for-byte against the compiled C++ (`dashboard/tests/face_parity.mjs`), so the
  preview cannot drift from the panel.
  Intensity slider, gaze pad, state buttons, screen switcher.
* **MEDIA frame** - push the current frame to the robot's screen as a real
  1025-byte packet (1 type byte + 1024-byte XBM). The robot switches to the MEDIA screen.
* **MQTT channel** - the bridge can connect to the same broker the robot uses
  (`--mqtt-host/--mqtt-port/--mqtt-user/--mqtt-pass`, TLS by default), subscribe to
  `ego/+/status` and `ego/+/cmd`, show the last message with its timestamp, and publish
  commands to `ego/<id>/cmd` wrapped in `AUTH2`. The UI can send its commands
  over MQTT instead of UDP with one toggle. Plain TCP and unverified TLS exist only for
  a local test broker and are labelled as test in the UI.
* **Robot router** - firmware v1.1.0 has its own model router. The dashboard sends
  `ROUTER LIST / STATUS / FAILOVER / ADD / SELECT` for real, and the chat can stream
  its answer through the robot (`ROUTER ASK` -> `ROUTER DELTA`... -> `ROUTER DONE`), so
  the face goes THINKING/SPEAKING while the reply plays. The bridge honours both
  firmware buffers: 128 bytes per command and 384 bytes of reply, and reports a
  truncation instead of silently cutting the answer.
* **Host model router** - the host brain lives on the PC, not in the firmware. Providers are
  configured in the dashboard and probed for real against their `/models` endpoint;
  the active one is what the chat uses. Nothing is marked "connected" without an answer.
* **Chat** - talks to the active provider (any OpenAI-compatible endpoint: Ollama, LM Studio,
  vLLM, OpenAI...). If the model ends its reply with `[face:happy]`, the bridge strips the
  tag and sends `EMOTION happy 92` to the robot.
* **Logs** - the real protocol stream: outgoing commands, `PONG` replies, raw serial lines.
* **Link** - robot IP, pairing token, LAN discovery by mDNS (`_ego._tcp`) and broadcast `PING`, serial port,
  Wi-Fi credentials (serial-only), signed OTA, battery, firmware capability report.
* **Robot** - SLEEP / WAKE, NOTIFY, TIMER ADD|LIST|CLEAR, PERSONA, MOOD SET, MQTT ON|OFF
  and TOKEN ROTATE (serial-only, with the warning that it evicts every paired host).

## Protocol used (firmware v0.9.0)

| Direction | Wire | Notes |
| --- | --- | --- |
| to robot | `PING` | any sender may ping; robot answers to the sender's port |
| from robot | `PONG EGO_ONE 0.9.0 <ip> MIC=0 SPK=0 SEC=1` | the only UDP reply that exists |
| to robot | `FACE <name>`, `EMOTION <name> [0-100]`, `INTENSITY <0-100>` | |
| to robot | `GAZE <x -8..8> <y -6..6>`, `LEVEL <0-100>` | |
| to robot | `STATE IDLE\|LISTENING\|THINKING\|SPEAKING\|FOCUS\|MUSIC\|OFFLINE\|ERROR` | |
| to robot | `SCREEN FACE\|CLOCK\|STATUS\|MEDIA` | |
| to robot | `SECURITY ON\|OFF\|STATUS\|RESET`, `SECURITY THRESHOLD <1-100>` | |
| to robot | 1025-byte packet: type byte (0 player / 1 lyrics) + 1024-byte XBM | MEDIA frame |
| serial only | `INFO`, `HELP`, `WIFI <ssid>\|<password>`, `WIFI CLEAR` | over UDP these are "ERR unknown command" |
| providers | OpenAI-compatible `base_url` + `api_key_env`, or `"kind": "browser"` to drive a logged-in Chrome over the DevTools port | the bridge builds the request or drives the page; no key in the repository |
| pairing | `AUDIOHOST <ip> <port>`, then `AUTH2 <nonce> <hmac> <command>` | the bridge builds the `AUTH2` MAC when you set a token |
| to robot | `STATUS` (proposed, not in v0.9.0) | the bridge asks every poll; if a firmware answers with JSON it is merged into telemetry and shown in the dashboard with no code change |

Lines are ASCII, no newline needed over UDP (the bridge strips any), and the
firmware's UDP buffer is 128 bytes, so the bridge refuses longer commands instead of
letting the robot drop them.

## Run it

```
python3 dashboard/server/ego_bridge.py --help

  --mqtt-host broker.example --mqtt-port 8883   also mirror/reach the robot over MQTT
  --mqtt-user U --mqtt-pass P                   broker credentials (never in git)
  --mqtt-plain / --mqtt-insecure                local test broker only

  --robot 192.168.1.50      robot IP (or discover it in the dashboard)
  --udp-port 4210           control port
  --token <token>           send commands as AUTH2 <nonce> <hmac> <command>
  --serial COM5             full telemetry + Wi-Fi setup (pyserial on Windows,
                            raw termios on Linux/macOS with no extra packages)
  --bind 0.0.0.0            open the dashboard to your LAN (default 127.0.0.1)
  --http-port 8080
```

The bridge binds to localhost by default on purpose: it can send commands to your
robot, so it should not be open to the network unless you want the phone to reach it.

### Install as an app (PWA)

Open the dashboard in Chrome on Android, menu, "Add to Home screen". `sw.js` caches the
shell so the UI still opens with no network; the live values then show `مش متصل`
rather than stale numbers, because `/api/*` is never cached.

## Tests

```
python3 -m unittest dashboard/tests/test_bridge.py -v        # 10 tests, no hardware
node dashboard/tests/visual_check.mjs http://127.0.0.1:8099/ /tmp/shots
node dashboard/tests/native_mode_check.mjs /tmp/shots
```

`face_parity.mjs` compiles the firmware's `ego_faces.cpp`, renders 50 stills plus a
12-frame animation through both the C++ and `web/face.js`, and fails on any pixel that
differs. `test_bridge.py` also covers the MQTT channel against `tests/fake_broker.py`: subscribe,
status-to-telemetry, publishing, the transport switch, and **TLS** - a self-signed broker
certificate is generated with openssl, the bridge verifies it against the CA it is given,
and a bridge started without that CA is proven to refuse the handshake instead of
connecting anyway. A public broker is still untested.

`test_bridge.py` runs `tools/mock_robot.py` (a protocol-accurate fake with a pty
serial console) and drives the bridge's API. The two Node scripts drive real Chrome
over CDP: they click controls, capture screenshots, fail on any console error, and the
native one injects a stub `EgoNative` so the APK's code path is exercised too.

## Layout

```
dashboard/
  server/ego_bridge.py     host bridge: HTTP + UDP + serial + model router
  web/index.html|app.js|style.css|face.js|sw.js|manifest.webmanifest
  web/gen/firmware.js      generated from the firmware (do not edit)
  web/icons/               generated by tools/make_icons.py
  tools/gen_firmware.py    firmware -> JSON extractor (+ --check)
  tools/mock_robot.py      protocol-accurate mock for tests
  tools/make_icons.py      PNG icon generator (PWA + Android)
  tests/                   python API tests + two CDP browser checks
```

## Known limits

* The face preview is a local render, not a screen capture from the robot. The firmware
  has no way to read back what the OLED shows, so the dashboard says which it is.
* A command over UDP gets no acknowledgement in v0.9.0. "أُرسل · غير مؤكد" is the
  honest state until the serial `INFO` line confirms the expression.
* Discovery asks mDNS for `_ego._tcp.local` and also broadcasts a `PING`; a network that blocks multicast and broadcast, or a robot that
  is already paired to another host, will not answer.

## What this dashboard does, and what still needs the real board

It gives you one place to drive EGO One: the face (all 50 presets, live preview, gestures),
the robot's own model router, signed OTA, timers, persona, mood, notifications, the Wi-Fi
provisioning window, pairing-token rotation, and the command log with the channel each
command left on (UDP, serial, or MQTT). The face preview is the firmware's own renderer,
verified byte-for-byte, so what you see is what the panel draws.

None of it has driven a real EGO One yet. Everything above was verified against a
protocol-accurate mock robot, a local MQTT broker, and the compiled face engine. On a real
board, these are still unproven: that the firmware accepts the commands as sent, real PONG
latency, serial `INFO` parsing on the actual console, a MEDIA frame on the actual OLED,
`OTA UPDATE` against a real manifest URL, the provisioning AP window, token pairing end to
end, and MQTT to a real broker (a public broker was unreachable from the build
environment: the TLS handshake completed, but it never answered the CONNECT). The APK is
built and signed but has not been installed on a phone.

## The car screen (`/obd`)

`web/obd.html` is the OBD page: a tablet-sized readout of the car with the
engine speed and road speed as the two big numbers, the rest of the live PIDs in
a grid, an alert strip when a value leaves its range, the fault codes with their
description, and the controls. Dark by default; the ☾/☀ button switches to a
daylight theme and remembers the choice.

The Arabic face is Cairo, self-hosted from `web/fonts/` (two woff2 subsets,
Arabic and Latin, OFL 1.1 — the licence text is in the same folder). Nothing is
fetched from the internet, so the page works on a tablet with no connection.

The page is Arabic and right to left by default; the `EN` button switches to
English and remembers the choice. Sensor names, alerts, buttons and fault-code
descriptions are translated in the page, and `dashboard/tests/test_obd.py` fails
if a PID or a fault code the firmware knows is missing its Arabic line. Numbers
and units stay Latin, in their own `dir="ltr"` spans, so a right-to-left sentence
cannot reorder "1726 rpm" or the range "60–110".

It reads `GET /api/obd` once a second and sends `POST /api/obd/command`. The
tables behind it come from the firmware source (`server/obd.py` parses
`ego_obd.cpp`), so a PID the robot does not read cannot appear on the screen.
Clearing codes takes two taps, because it is the only command that writes to the
car.
