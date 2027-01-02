# The TLS control link (v1.7.0)

Until v1.6.0 a command reached the robot one of three ways: a plain UDP
datagram, an MQTT publish through a broker, or a WebSocket to a dashboard host.
All three carried an `AUTH2` envelope, so the token never crossed the wire, but
the *command text itself* was readable on the LAN, and a command that moved the
face, changed Wi-Fi or started the microphone was visible to anyone sniffing.

EGO-SEC-004 adds a fourth path and makes it the recommended one: a TLS
connection from the robot out to the owner's bridge, with a certificate on both
ends.

## What both sides prove

| side | proof |
| --- | --- |
| the robot | the bridge's certificate chains to `EGO_LINK_ROOT_CA` (from `secrets.h`) and its subject/SAN matches the host it dialled |
| the bridge | the robot presents `EGO_LINK_CLIENT_CERT`, signed by the same CA, with the device id as its common name |
| the command | `AUTH2 <client> <nonce> <hmac> <command>` inside the tunnel: TLS protects the transport, the pairing token still authorizes the command |

A stolen client certificate alone cannot command a robot, and a stolen token
alone does not help an attacker who cannot complete a TLS handshake with the
bridge. That is the point of keeping both.

## Setting it up

```bash
# 1. certificates (never in the repository)
python3 dashboard/tools/gen_link_certs.py --out ~/.ego-link --device-id ego-one-01

# 2. paste the printed block into firmware/EGO_One_Alpha_v0_9_0/secrets.h
#    (git-ignored): EGO_LINK_ENABLED, EGO_LINK_HOST, EGO_LINK_PORT,
#    EGO_LINK_ROOT_CA, EGO_LINK_CLIENT_CERT, EGO_LINK_CLIENT_KEY

# 3. start the bridge with the link
python3 dashboard/server/ego_bridge.py \
  --link --link-port 4243 \
  --link-ca ~/.ego-link/ca.pem \
  --link-cert ~/.ego-link/host.pem \
  --link-key ~/.ego-link/host-key.pem

# 4. on the robot, once the certificates are compiled in
LINK ON <bridge-host> 4243
LINK STATUS
```

`LINK ON` refuses to start without the three PEM blocks, and
`ego::link::configValid` refuses a non-TLS configuration outright: there is no
"temporary plaintext mode" to forget to turn off.

## Using it

- `POST /api/link/send {"command": "STATUS"}` on the bridge sends one command to
  every robot on the link, framed as `AUTH2` exactly like the UDP path, and
  returns how many robots it reached.
- The robot answers `OK <command>`, or the status JSON for `STATUS`, or the
  `PONG ... BOOT=<hex>` line for `PING`. Those lines land in the bridge log and
  in `/api/state` under `link`.
- `LINK STATUS` on the device prints configured/enabled/connected, the host, and
  the connect/failure/command counters.

## The limits, and why they are there

The bridge's link server is reachable by anything on the LAN, so it is bounded:

| limit | value | why |
| --- | --- | --- |
| concurrent robots | 4 (`--link-max-clients`) | a flood cannot grow the process |
| line length | 192 bytes | the same ceiling the command parser has; a longer line is dropped whole, never truncated |
| lines per second per robot | 60 | a robot that floods is disconnected |
| idle timeout | 300 s | a dead connection does not hold a slot forever |
| TLS version | 1.2 minimum | TLS 1.0/1.1 are gone |
| client certificate | required | the handshake fails without one |

`tests/test_link.cpp` covers the framing and the backoff (41 checks, including a
192-byte line, a NUL-smuggling attempt and the millis rollover).
`dashboard/tests/test_link_tls.py` starts the real server with real certificates
and proves: a device certificate connects and gets an answer, no certificate is
refused, a certificate from another CA is refused, plain TCP gets nothing, an
overlong line is dropped, a flooding client is disconnected, and the fifth
connection is refused.

## What is not protected

- **The link is optional.** A device with no `secrets.h` still accepts commands
  over UDP (with AUTH2). Closing UDP entirely is a product decision, not a bug:
  the dashboard's discovery and `AUDIOHOST` flow assume it.
- **The bridge is the trust anchor.** Whoever holds `host-key.pem` can
  impersonate the bridge to a robot. It is a file on the owner's PC, protected by
  file permissions and nothing else.
- **No certificate revocation.** Rotating a device certificate means generating
  a new CA set and reflashing `secrets.h`; there is no CRL and no OCSP.
- **The device certificate's private key sits in the robot's flash**, which is
  only encrypted once flash encryption is on (`docs/production-hardening.md`).
- **Nothing here has run on a board.** The host server, the certificates and the
  framing are tested; the device's `WiFiClientSecure` handshake is not
  (`docs/hardware-verification.md`).
