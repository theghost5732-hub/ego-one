# What is actually tested

Scope note: the MQTT/TLS row below is the **host bridge's** client talking to a local broker that serves a CA-signed certificate. The firmware's own TLS client has never opened a socket to anything. Those are different claims and they are kept apart on purpose.

One table, no adjectives. If a row says "unit tested", a command below runs it and fails when it breaks. If it says "needs hardware", nobody has ever run it.

## Runs on every change (no board needed)

| Area | What is covered | Command |
|---|---|---|
| Core logic | bounded command parser, strict integer parsing, JSON writer overflow, SHA-256 and HMAC against published vectors, constant-time compare, base64, text ring, provider router (select, timeout, overflow, failover, per-provider context), timer store, mood engine, gesture classifier, session lockout | `tests/test_core.cpp` — 430,818 checks incl. 200k fuzz inputs |
| Command authorization | token shape, AUTH2 MAC accept/refuse (wrong key, swapped command, shifted nonce, truncated, non-hex), canonical nonce, 0 of 1000 replays, nonce floor across a reboot, legacy `AUTH` refused off serial, per-source lockout and its backoff, 20k fuzz lines | `tests/test_auth.cpp` — 90 checks |
| Pairing | six-digit window, 60 s expiry, three wrong codes close it, 30 s gap and 10 windows per boot, the token comes only from the device RNG, a paired device refuses to pair again, `restore()` only takes a well-formed token | `tests/test_pairing.cpp` — 108 checks |
| Security properties | SEC-A (a bare claim authorizes nothing, replays, lockout), SEC-T (constant-time compare correctness and a timing smoke test), SEC-O (downgrade, wrong device, forged version, foreign key, tampered image, 12 hostile manifests) | `tests/sec_tests.cpp` — 70 checks |
| Hardening cases | H4 replay floor across a reboot, H4b the measured residual window (64 commands / 30 s), H9 a frame sealed for another boot, H10 stream replay window and truncation, H10b command replay | `tests/attack_hardening.cpp` — 20 checks |
| Signed OTA | manifest parsing (9 malformed shapes), size and hash enforcement, stream overrun, rollback timer incl. `millis()` wrap, and a real RSA-2048 signature made by openssl at test time (good, flipped byte, foreign key, modified image) | `tests/test_ota.cpp` — 93 checks |
| OTA release tool | `tools/ota/sign.py` signs a real image with a key made at test time; the manifest field order, the SHA-256, the 512-character signature and the bound digest (image + version + device) are checked with openssl, and a relabelled version, a foreign device id or a tampered image all fail; the signing key must match the one compiled into the sketch | `tests/test_ota_tool.py` — 8 tests |
| MQTT codec | CONNECT/PUBLISH/SUBSCRIBE round trips, 8 malformed packet shapes refused, CONNACK return codes, backoff to its cap, 200k fuzz inputs | `tests/test_mqtt.cpp` — 15,133 checks |
| WebSocket codec | SHA-1 vectors, the RFC 6455 accept example, masked frame round trip, fragmented/oversized/truncated frames refused, 200k fuzz inputs | `tests/test_ws.cpp` — 14,964 checks |
| Security event log | an event cannot be written before a key is set; the ring keeps the newest 24 and still counts everything; an edited, swapped or forged entry is detected and its index reported; a long detail is truncated, not overflowed; the NVS blob round-trips and a rolled-back one is refused; a counter mismatch is reported as a gap; the JSON render escapes a quote | `tests/test_audit.cpp` — 241 checks |
| OBD-II (ELM327) | the AT setup runs in order and a silent adapter ends in `failed` instead of hanging; PID payloads decode to the OBD-II table values and short/unknown payloads are refused; `NO DATA`, `?`, CAN errors and negative responses are told apart; CAN headers and ISO-TP labels do not confuse the parser; DTCs decode for P/C/B/U; mode 04 is refused until the caller allows it and a new session takes that back; a timeout recovers on the next request; `ATWM`/`ATSW`/`ATMA`/`ATSH` are refused | `tests/test_obd.cpp` — 222 checks |
| Car verdict | nothing read is `unknown`; every fresh value in range is `ok`; a hot engine or a weak battery is `alert` and names the PID; a lamp outranks an alert; a car that stopped answering is `stale`, even with the lamp on; one fresh sample among old ones is enough to say something; a PID the table does not know is ignored | `tests/test_obd.cpp` — 239 checks |
| Face engine | the 50 presets exist, are named and each renders a face; no two presets draw the same frame; the same seed and clock give the same frame; `render()` writes exactly 1024 bytes and never past the buffer; a blink closes and reopens, a wink is asymmetric; intensity, gaze and speech level move the face and settle; nonsense input is refused; every snapshot is finite and in range | `tests/test_faces.cpp` — 7,705 checks |
| Review round two | the AUTH2 fields are shape-checked before any MAC work (client canonical lowercase hex, nonce canonical decimal, MAC exactly 64 hex); the MAC is bound to client, nonce and command; floors are independent per client and survive the client table filling up; a garbage NVS floor string cannot lower a floor; the OBD allow-list cannot be talked around with case, whitespace or a longer frame; every truncation and every single-bit change of a sealed media or speaker frame is refused | `tests/attack_round2.cpp` — 1,221 checks |
| STATUS payload | worst-case JSON fits the firmware buffer (422 of 512 bytes) so a new field cannot break the reply | `tests/test_status_json.cpp` |
| Firmware source | version, no `setInsecure`/`strcpy`/`strcat`/`sprintf`/`gets`, no credentials in the repo, pairing token from `esp_random`, AUTH2 required on UDP/MQTT/WS, OTA aborts before commit, provisioning requires the token, non-blocking loop, 50 presets, face engine present | `python3 -m unittest discover -s tests` + `firmware/EGO_One_Alpha_v0_9_0/test_firmware_regression.py` (60 + 35 tests) |
| Static security checks | S20 bounded parsing, S36 OTA root CA, S37 the token is on no wire (firmware, bridge, Android), S38 every file SECURITY.md cites exists, S39 AUDIOHOST stores the address, S40 the nonce is read before `Preferences` closes, S41 the OTA loop is bounded | `tests/test_sec_static.py` (part of the 60 above) |
| Bridge security | B1..B13: token on every route, `Host`, `Origin` (including another local port), JSON-only POST, oversized body refused before reading, provider allowlist, token files owner-only, robot token not in the config, serial-only endpoint, traversal | `dashboard/tests/test_bridge_sec.py` — 13 tests |
| Browser provider | a real headless Chrome drives a local fake chat: typing, submitting, completion detection (stop button + quiet answer), extraction, chunked streaming; a missing selector fails fast with its name, a closed port is reported as "no browser" | `dashboard/tests/test_browser_provider.py` — 6 tests (skipped without Chrome or websocket-client) |
| Bridge mDNS | the DNS codec (PTR/SRV/A records, compressed names, a truncated record, garbage) and the query/answer loop against a fake responder on loopback | `dashboard/tests/test_bridge_mdns.py` — 8 tests |
| Bridge attacks | 12 hostile request shapes, all blocked, plus the AUTH2 wire check and the "no robot token in an API response" check | `dashboard/tests/test_bridge_attack.py` — 14 tests |
| Firmware build | compiles for ESP32 core 2.0.17 with U8g2, no warnings from this repository's code. v1.6.0 on the stock table: 1,056,845 bytes (80 % of 1.25 MiB), 24 % of RAM; with a `secrets.h` copied from the example: 82 %, 24 % of RAM. The `partitions.csv` layout (56.0 % of 1.875 MiB) is unchanged from 1.5.1 | `arduino-cli compile --fqbn esp32:esp32:esp32` (also in CI); `pio run` for the `partitions.csv` layout |
| Host bridge | 23 tests over the HTTP API, protocol framing, provider handling, and the bridge's MQTT client **over TLS** against a local broker with a CA-signed certificate: one test proves the handshake succeeds with `--mqtt-ca`, another proves it **fails** without it (so verification is not bypassed), and a third reads the status topic through the encrypted link | `python3 -m unittest discover -s dashboard/tests` |
| Dashboard preview | 50/50 stills and 12/12 animation frames identical to `ego_faces.cpp`, generated mirror in sync with the firmware source | `node dashboard/tests/face_parity.mjs`, `python3 dashboard/tools/gen_firmware.py --check` |

All of the C++ suites run under AddressSanitizer and UndefinedBehaviorSanitizer.

## Needs a real board (never run)

| Area | Why it cannot be tested here | What to check on the board |
|---|---|---|
| Display | no OLED in the loop | face draws, no tearing, contrast |
| Touch | TTP223 not simulated | tap / double / triple / long press reach the right handlers |
| Microphone (INMP441) | no I2S device | 16 kHz stream reaches the host, no frame loss |
| Speaker (internal DAC) | nothing plays in CI | TTS audio is intelligible, no pop on start/stop |
| Wi-Fi connect + reconnect | no radio | joins, survives an AP restart, reconnects with backoff |
| Firmware TLS (MQTT, WebSocket) | the device has no certificate store and there is no broker on the LAN here; only the *bridge* side has been exercised over TLS | handshake succeeds against a real broker with the CA from `secrets.h`, fails with a wrong CA, and survives a broker restart |
| OTA | flash write + reboot | image verifies, boots, `OTA CONFIRM` cancels the rollback, a missing confirm rolls back |
| Provisioning | no AP | `PROVISION START` serves the form, wrong token is rejected, right token stores and reboots |
| mDNS | no network | `ego-one.local` resolves from another machine |
| Battery | sense pin disabled (`EGO_BATTERY_SENSE_PIN = -1`) | wire a 1:1 divider to GPIO 35, then `BATTERY` reports a percentage instead of `unknown` |
| Long-run stability | needs hours of uptime | heap flat over 1000 reconnect cycles (MQTT/WS), no watchdog resets |

## Continuous integration

`.github/workflows/build.yml` runs the native suites and the ESP32 compile on every push. **It has never run:** every workflow run in this repository has stayed `queued` with no runner assigned, which points at the account's Actions settings or minutes, not at the workflow. Until that is fixed, the compile evidence in this repository comes from a local PlatformIO build with the same core (2.0.17) and library (U8g2 2.36.18).

## The dashboard's own claim

`dashboard/README.md` has a section that says what the dashboard does (face preview from the firmware's renderer, router, signed OTA, timers, persona, mood, notifications, provisioning window, token rotation, command log with the channel) and what still needs the real board. It is written to match this table; if the two ever disagree, this file wins and the dashboard README is the bug.

## Running everything locally

```bash
# C++ suites
g++ -std=c++11 -fsanitize=address,undefined -o /tmp/test_core tests/test_core.cpp firmware/EGO_One_Alpha_v0_9_0/ego_core.cpp && /tmp/test_core
g++ -std=c++11 -fsanitize=address,undefined -o /tmp/test_ota  tests/test_ota.cpp  firmware/EGO_One_Alpha_v0_9_0/ego_ota.cpp  firmware/EGO_One_Alpha_v0_9_0/ego_core.cpp && /tmp/test_ota
g++ -std=c++11 -fsanitize=address,undefined -o /tmp/test_mqtt tests/test_mqtt.cpp firmware/EGO_One_Alpha_v0_9_0/ego_mqtt.cpp && /tmp/test_mqtt
g++ -std=c++11 -fsanitize=address,undefined -o /tmp/test_ws   tests/test_ws.cpp   firmware/EGO_One_Alpha_v0_9_0/ego_ws.cpp   firmware/EGO_One_Alpha_v0_9_0/ego_core.cpp && /tmp/test_ws
g++ -std=c++11 -fsanitize=address,undefined -o /tmp/test_status tests/test_status_json.cpp firmware/EGO_One_Alpha_v0_9_0/ego_core.cpp && /tmp/test_status
g++ -std=c++11 -fsanitize=address,undefined -o /tmp/test_audit tests/test_audit.cpp firmware/EGO_One_Alpha_v0_9_0/ego_audit.cpp firmware/EGO_One_Alpha_v0_9_0/ego_core.cpp && /tmp/test_audit

# Python suites
python3 -m unittest discover -s tests -p 'test_*.py'
python3 -m unittest firmware/EGO_One_Alpha_v0_9_0/test_firmware_regression.py
python3 -m unittest discover -s dashboard/tests -p 'test_*.py'

# Firmware build
pip install platformio && pio run
```
