#!/usr/bin/env python3
"""EGO One host bridge: serves the dashboard and talks to the robot.

Standard library only. Two jobs:

  1. Serve dashboard/web/ over HTTP and expose a small JSON API.
  2. Speak the EGO One protocol for real:
       - UDP control channel (default port 4210, same as the firmware)
       - PING / PONG telemetry, plus LAN discovery by broadcast PING
       - optional serial link (115200) for the full telemetry and Wi-Fi config,
         because those commands are serial-only in firmware v0.9.0
       - MEDIA frames (1025-byte packet: 1 type byte + 1024-byte XBM)
       - model router + chat through an OpenAI-compatible endpoint you configure

Nothing is simulated. If the robot is not reachable the dashboard says so; if the
firmware does not report a value (battery, for instance) the dashboard says that
too instead of inventing a number.

Usage:
    python3 dashboard/server/ego_bridge.py                       # localhost only
    python3 dashboard/server/ego_bridge.py --robot 192.168.1.50
    python3 dashboard/server/ego_bridge.py --bind 0.0.0.0 --serial COM5
    python3 dashboard/server/ego_bridge.py --token <pairing-token>

Then open http://127.0.0.1:8080/ (or the LAN address the bridge prints).
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import hmac
import json
import os
import queue
import secrets
import socket
import struct
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from collections import deque
from datetime import datetime
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import link_tls
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]          # dashboard/
WEB = ROOT / "web"
CONFIG = ROOT / "config" / "bridge.json"
SECRETS = ROOT / "config" / "secrets.json"       # 0600, never served, never logged
TOKEN_FILE = ROOT / "config" / "api-token"       # 0600, the dashboard access token

# Hosts a model provider may point at without the owner adding one explicitly.
# Anything else needs --provider-host, so a request cannot choose its own
# destination and walk off with the API key.
# A request body larger than this is refused before it is read, so a
# Content-Length lie cannot park a handler thread on a socket read.
MAX_BODY_BYTES = 256 * 1024
BODY_READ_TIMEOUT_S = 10

DEFAULT_PROVIDER_HOSTS = {
    "api.openai.com",
    "api.anthropic.com",
    "generativelanguage.googleapis.com",
    "openrouter.ai",
    "api.groq.com",
    "api.mistral.ai",
    "api.deepseek.com",
    "api.together.xyz",
    "api.x.ai",
    "api.fireworks.ai",
    "api.perplexity.ai",
}


def load_api_token(explicit=None):
    """Return (token, generated). Explicit wins, then the token file, else new."""
    if explicit:
        token = str(explicit).strip()
        if len(token) < 24:
            raise SystemExit("--api-token must be at least 24 characters")
        return token, False
    try:
        if TOKEN_FILE.exists():
            token = TOKEN_FILE.read_text(encoding="utf-8").strip()
            if len(token) >= 24:
                # Re-assert the mode every run: a token file that was copied,
                # restored from a backup or created under a loose umask must not
                # stay world-readable just because it already existed.
                try:
                    os.chmod(TOKEN_FILE, 0o600)
                except Exception:
                    pass
                return token, False
    except Exception:
        pass
    token = secrets.token_hex(32)
    TOKEN_FILE.parent.mkdir(parents=True, exist_ok=True)
    TOKEN_FILE.write_text(token + "\n", encoding="utf-8")
    try:
        os.chmod(TOKEN_FILE, 0o600)
    except Exception:
        pass
    return token, True
try:
    from browser_provider import BrowserProvider, PROFILES as BROWSER_PROFILES, BrowserUnavailable
except ImportError:                                     # run from another cwd
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    from browser_provider import BrowserProvider, PROFILES as BROWSER_PROFILES, BrowserUnavailable

try:
    from mqtt_client import MqttClient
except ImportError:                                     # run from another cwd
    import sys as _sys
    _sys.path.insert(0, str(Path(__file__).resolve().parent))
    from mqtt_client import MqttClient

try:
    from obd import ObdState, ObdLog, Tables, load_tables
except ImportError:                                     # run from another cwd
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    from obd import ObdState, ObdLog, Tables, load_tables

DEFAULT_UDP_PORT = 4210

# ---------------------------------------------------------- stream sealing
# The device authenticates every display frame and speaker packet with a tag
# derived from the robot token and the boot id it advertises in PONG. An IP
# address is not an identity, so the frame itself has to carry proof.
STREAM_TAG_BYTES = 16   # v1.7.0: was 8 (EGO-SEC-007)
MEDIA_PAYLOAD_BYTES = 1024


# ------------------------------------------------------------------- mDNS
# The firmware advertises itself as `_ego._tcp.local` with an `id` TXT record
# (egoMdnsStart() in the sketch). Until v1.5.2 the bridge ignored that and only
# broadcast a PING, which does not cross a subnet and gives no name. This is a
# small DNS codec over the standard mDNS group: no dependency, and the parser is
# tested on its own in dashboard/tests/test_bridge_mdns.py.
MDNS_GROUP = "224.0.0.251"
MDNS_PORT = 5353
MDNS_SERVICE = "_ego._tcp.local"


def build_mdns_query(name=MDNS_SERVICE, txid=0):
    """One PTR question for `name`, with the unicast-response bit set."""
    labels = name.rstrip(".").split(".")
    question = b"".join(bytes([len(label)]) + label.encode("utf-8") for label in labels) + b"\x00"
    # type PTR (12), class IN (1) with the QU bit, so a responder answers us
    # directly instead of multicasting to the whole group.
    question += (12).to_bytes(2, "big") + (0x8001).to_bytes(2, "big")
    header = txid.to_bytes(2, "big") + (0x0000).to_bytes(2, "big")  # flags: standard query
    header += (1).to_bytes(2, "big") + (0).to_bytes(2, "big")       # 1 question
    header += (0).to_bytes(2, "big") + (0).to_bytes(2, "big")       # no answers
    return header + question


def _read_name(data, offset):
    """Decode a DNS name, following compression pointers. Returns (name, next)."""
    labels = []
    jumps = 0
    next_offset = None
    while offset < len(data):
        length = data[offset]
        if length == 0:
            offset += 1
            break
        if length & 0xC0 == 0xC0:
            if offset + 1 >= len(data):
                raise ValueError("truncated pointer")
            pointer = ((length & 0x3F) << 8) | data[offset + 1]
            if next_offset is None:
                next_offset = offset + 2
            jumps += 1
            if jumps > 8:
                raise ValueError("compression loop")
            offset = pointer
            continue
        offset += 1
        if offset + length > len(data):
            raise ValueError("truncated label")
        labels.append(data[offset:offset + length].decode("utf-8", "replace"))
        offset += length
    return ".".join(labels), (next_offset if next_offset is not None else offset)


def parse_mdns_response(data):
    """Every {name, ip, port} the packet describes. Never raises on bad input."""
    hosts = []
    try:
        if len(data) < 12:
            return hosts
        qdcount = int.from_bytes(data[4:6], "big")
        ancount = int.from_bytes(data[6:8], "big")
        offset = 12
        for _ in range(qdcount):
            _, offset = _read_name(data, offset)
            offset += 4
        records = []
        for _ in range(ancount):
            name, offset = _read_name(data, offset)
            if offset + 10 > len(data):
                break
            rtype = int.from_bytes(data[offset:offset + 2], "big")
            offset += 8                       # type, class, ttl
            length = int.from_bytes(data[offset:offset + 2], "big")
            offset += 2
            rdata_offset = offset
            offset += length
            if offset > len(data):
                break
            records.append((name, rtype, rdata_offset, length))
        # A/AAAA give the address; SRV gives the port and the target host.
        addresses = {}
        ports = {}
        for name, rtype, start, length in records:
            if rtype == 1 and length == 4:
                addresses[name.lower()] = ".".join(str(b) for b in data[start:start + 4])
            elif rtype == 28 and length == 16:
                import ipaddress
                addresses[name.lower()] = str(ipaddress.IPv6Address(data[start:start + 16]))
            elif rtype == 33 and length >= 6:
                port = int.from_bytes(data[start + 4:start + 6], "big")
                target, _ = _read_name(data, start + 6)
                ports[target.lower()] = port
        for name in ports:
            if name in addresses:
                hosts.append({"name": name, "ip": addresses[name], "port": ports[name]})
        # An A record with no SRV still names a device.
        for name, ip in addresses.items():
            if not any(h["name"] == name for h in hosts):
                hosts.append({"name": name, "ip": ip, "port": None})
    except (ValueError, IndexError, UnicodeDecodeError):
        return hosts
    return hosts


def mdns_socket():
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    try:
        sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 1)
        sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_LOOP, 1)
    except OSError:
        pass
    return sock


def mdns_discover(timeout=1.5, socket_factory=mdns_socket, group=MDNS_GROUP, port=MDNS_PORT):
    """Ask the mDNS group for `_ego._tcp` and collect what answers."""
    sock = socket_factory()
    found = []
    try:
        sock.sendto(build_mdns_query(), (group, port))
        deadline = time.time() + max(0.1, timeout)
        while True:
            remaining = deadline - time.time()
            if remaining <= 0:
                break
            sock.settimeout(remaining)
            try:
                data, _ = sock.recvfrom(4096)
            except socket.timeout:
                break
            except OSError:
                break
            for host in parse_mdns_response(data):
                if not any(h["ip"] == host["ip"] for h in found):
                    found.append(host)
    finally:
        try:
            sock.close()
        except OSError:
            pass
    return found


def stream_key(robot_token, boot_id):
    """HMAC-SHA256(key=the 32 token characters, message=boot id big endian)."""
    if not robot_token:
        raise ValueError("no robot token: pair the robot first")
    if boot_id is None:
        raise ValueError("boot id unknown: send PING before streaming")
    return hmac.new(str(robot_token).encode("utf-8"),
                    int(boot_id).to_bytes(4, "big"), hashlib.sha256).digest()


# This host's client id. The device keeps one replay floor per client id, and
# the id is inside the MAC, so the phone and the PC no longer share a counter.
CLIENT_ID = "b1"
AUTH2_OVERHEAD = len("AUTH2 ") + 2 + 1 + 10 + 1 + 64 + 1   # 85 bytes before the command


def auth2_mac(robot_token, client, nonce, command, epoch=0):
    """HMAC-SHA256(token, client ' ' nonce ' ' epoch ' ' command), lowercase hex.

    The device computes the same bytes (ego::auth::LanAuth::expectedMac) and
    compares them in constant time. tests/test_auth.cpp pins the device side and
    dashboard/tests/test_bridge_attack.py checks the bridge's own frame.
    """
    if not robot_token:
        raise ValueError("no robot token: pair the robot first")
    # v1.7.0 (EGO-SEC-008): the boot epoch is inside the MAC. The device only
    # accepts a command whose MAC covers the epoch it is running now, so a frame
    # captured before a reboot does not verify after it.
    message = f"{client} {int(nonce)} {int(epoch)} {command}".encode("utf-8")
    return hmac.new(str(robot_token).encode("utf-8"), message, hashlib.sha256).hexdigest()


def auth2_frame(robot_token, nonce, command, client=CLIENT_ID, epoch=0):
    return (f"AUTH2 {client} {int(nonce)} "
            f"{auth2_mac(robot_token, client, nonce, command, epoch)} {command}")


def stream_tag(key, counter, payload):
    message = int(counter).to_bytes(4, "big") + bytes(payload)
    return hmac.new(key, message, hashlib.sha256).digest()[:STREAM_TAG_BYTES]


def seal_media_frame(key, frame_type, counter, xbm):
    if len(xbm) != MEDIA_PAYLOAD_BYTES:
        raise ValueError("media frame must be exactly 1024 bytes")
    counter_bytes = int(counter).to_bytes(4, "big")
    body = bytes([frame_type & 0xFF]) + counter_bytes + bytes(xbm)
    # The tag covers the frame type as well as the pixels (review round two).
    return body + stream_tag(key, counter, bytes([frame_type & 0xFF]) + bytes(xbm))


def seal_speaker_frame(key, sequence, counter, samples):
    if not samples or len(samples) > 320:
        raise ValueError("speaker frame must carry 1..320 samples")
    # The tag covers the sequence and the count as well as the samples: a
    # captured packet must not be renumberable (review round two, finding 1).
    sequence_count = int(sequence & 0xFFFF).to_bytes(2, "little") + \
        len(samples).to_bytes(2, "little")
    header = b"EGT1" + sequence_count + int(counter).to_bytes(4, "big")
    return header + bytes(samples) + stream_tag(key, counter, sequence_count + bytes(samples))


MAX_LOG = 400


def load_firmware():
    """Read the generated firmware data the dashboard uses (same file, one source)."""
    path = WEB / "gen" / "firmware.js"
    text = path.read_text(encoding="utf-8")
    return json.loads(text.split("window.EGO_FW = ", 1)[1].rstrip().rstrip(";"))

# --------------------------------------------------------------------------- log


class Log:
    def __init__(self, size=MAX_LOG):
        self.items = deque(maxlen=size)
        self.lock = threading.Lock()
        self.seq = 0
        self.subscribers = []

    def add(self, source, text, direction=None):
        with self.lock:
            self.seq += 1
            entry = {
                "seq": self.seq,
                "ts": datetime.now().isoformat(timespec="milliseconds"),
                "source": source,             # bridge | udp | serial | model
                "dir": direction,             # tx | rx | info | error
                "text": text,
            }
            self.items.append(entry)
            subs = list(self.subscribers)
        for q in subs:
            q.put(("log", entry))
        return entry

    def tail(self, after=0):
        with self.lock:
            return [e for e in self.items if e["seq"] > after]

    MAX_SUBSCRIBERS = 4   # EGO-SEC-005: one thread per stream, so cap them

    def subscribe(self):
        """A queue for /api/events, or None when the cap is reached."""
        q = queue.Queue(maxsize=256)
        with self.lock:
            if len(self.subscribers) >= self.MAX_SUBSCRIBERS:
                return None
            self.subscribers.append(q)
        return q

    def unsubscribe(self, q):
        with self.lock:
            if q in self.subscribers:
                self.subscribers.remove(q)


# ------------------------------------------------------------------------ serial


class SerialLink:
    """115200 serial link. Uses pyserial when present, raw termios otherwise."""

    def __init__(self, port, baud=115200, log=None):
        self.port = port
        self.baud = baud
        self.log = log
        self.fd = None
        self.ser = None
        self.mode = None
        self.lock = threading.Lock()
        self.running = False
        self.last_error = None
        self.last_line_at = 0.0

    def open(self):
        try:
            import serial  # type: ignore
            self.ser = serial.Serial(self.port, self.baud, timeout=0.2)
            self.mode = "pyserial"
            return True
        except ImportError:
            self.ser = None
        except Exception as exc:                                  # port busy / missing
            self.last_error = f"{type(exc).__name__}: {exc}"
            return False

        if os.name == "nt":
            self.last_error = ("pyserial is required for serial on Windows: "
                               "pip install pyserial")
            return False
        try:
            import termios
            self.fd = os.open(self.port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
            attrs = termios.tcgetattr(self.fd)
            attrs[0] = 0
            attrs[1] = 0
            attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
            attrs[3] = 0
            speed = getattr(termios, f"B{self.baud}")
            attrs[4] = speed
            attrs[5] = speed
            attrs[6][termios.VMIN] = 0
            attrs[6][termios.VTIME] = 1
            termios.tcsetattr(self.fd, termios.TCSANOW, attrs)
            self.mode = "termios"
            return True
        except Exception as exc:
            self.last_error = f"{type(exc).__name__}: {exc}"
            return False

    def write(self, line):
        data = (line.rstrip("\n") + "\n").encode("utf-8", "replace")
        with self.lock:
            try:
                if self.ser is not None:
                    self.ser.write(data)
                elif self.fd is not None:
                    os.write(self.fd, data)
                else:
                    return False
                return True
            except Exception as exc:
                self.last_error = f"{type(exc).__name__}: {exc}"
                return False

    def readline(self):
        if self.ser is not None:
            try:
                raw = self.ser.readline()
            except Exception as exc:
                self.last_error = f"{type(exc).__name__}: {exc}"
                time.sleep(0.3)
                return None
            return raw.decode("utf-8", "replace").strip() if raw else None
        if self.fd is None:
            return None
        buf = getattr(self, "_buf", b"")
        if b"\n" in buf:                       # drain what we already read first
            line, self._buf = buf.split(b"\n", 1)
            return line.decode("utf-8", "replace").strip()
        try:
            chunk = os.read(self.fd, 512)
        except BlockingIOError:
            return None
        except Exception as exc:
            self.last_error = f"{type(exc).__name__}: {exc}"
            time.sleep(0.3)
            return None
        if not chunk:
            return None
        buf += chunk
        if b"\n" not in buf:
            self._buf = buf if len(buf) < 4096 else b""
            return None
        line, self._buf = buf.split(b"\n", 1)
        return line.decode("utf-8", "replace").strip()

    def close(self):
        try:
            if self.ser is not None:
                self.ser.close()
            if self.fd is not None:
                os.close(self.fd)
        except Exception:
            pass


# ------------------------------------------------------------------------ bridge


class Bridge:
    def __init__(self, args):
        self.args = args
        self.log = Log()
        self.lock = threading.RLock()
        self.config = self._load_config()
        self.secrets = self._load_secrets()
        # Every authorized frame carries a nonce that only ever goes up, so a
        # captured frame cannot be replayed. It starts at the wall clock (so it
        # rises across restarts and robot reboots) and never goes below the
        # last value written to the secrets file, so a clock that jumps back
        # cannot rewind it into the robot's replay floor.
        try:
            stored_nonce = int(self.secrets.get("nonce") or 0)
        except (TypeError, ValueError):
            stored_nonce = 0
        self.nonce = max(int(time.time()), stored_nonce + 1)
        self.nonce_saved = self.nonce
        # Independent counter for the authenticated media stream. It starts at
        # one and only goes up while this bridge runs; a reboot of the robot
        # changes the key, so the counter does not need to persist.
        self.media_counter = 0
        self.robot_ip = args.robot or self.config.get("robot_ip") or ""
        self.udp_port = args.udp_port
        self.speaker_port = args.speaker_udp_port
        self.token = (args.token if args.token is not None
                      else (self.secrets.get("robot_token") or self.config.get("token", "")))
        if self.token and not self.secrets.get("robot_token"):
            # Migrate a v1.4.0 config: the token used to sit in bridge.json.
            self.save_secrets()
        self.connected = False
        self.last_pong = 0.0
        self.rtt_ms = None
        self.pong = {}
        self.info = {}
        self.info_at = 0.0
        # Forward compatible: if a future firmware answers a STATUS command on UDP
        # with JSON, it lands here and shows up in the dashboard unchanged.
        self.status = {}
        self.status_at = 0.0
        # OBD: the PID and DTC tables come out of the firmware source, so the
        # dashboard can never describe a PID the robot does not read.
        try:
            self.obd_tables = load_tables()
        except OSError:
            # A bridge installed without the firmware source still has to start:
            # it keeps the state, but it cannot describe a PID it cannot read.
            self.obd_tables = Tables({}, {}, "unavailable")
        self.obd = ObdState(self.obd_tables)
        self.obd_log = ObdLog(CONFIG.parent / "obd.jsonl" if CONFIG else None)
        self.mqtt = None
        self.mqtt_device = None
        self.mqtt_cmd_topic = None
        self.mqtt_status_topic = None
        self.mqtt_messages = deque(maxlen=50)
        self.serial = None
        self.serial_status = "off"
        self.models = self.config.get("models", {"providers": [], "active": None})
        self.chat_history = []
        self.started_at = time.time()
        self.commands_sent = 0
        self.stats = {"sent": 0, "errors": 0, "pongs": 0}

        # Every /api request needs this token; it lives in a 0600 file.
        self.api_token, self.token_generated = load_api_token(getattr(args, "api_token", None))
        # Guards the one PONG lookup _frame() does when it does not know the
        # device's boot epoch yet (EGO-SEC-008).
        self._epoch_lookup = False
        # EGO-SEC-009: a short-lived, single-use ticket for /api/events. The
        # stream used to take ?token=<the API token>, which puts a long-lived
        # credential in a URL: it lands in browser history, in any proxy log and
        # in this process's own request log. A ticket is good for one stream and
        # sixty seconds.
        self._stream_tickets = {}
        # EGO-SEC-004: the TLS control link. Off unless --link is given, because
        # it needs a CA and a server certificate that only the owner can make
        # (dashboard/tools/gen_link_certs.py).
        self.link = None
        extra_hosts = {str(h).strip().lower() for h in (getattr(args, "provider_host", None) or [])}
        self.allowed_provider_hosts = set(DEFAULT_PROVIDER_HOSTS) | extra_hosts
        # The Host header and Origin must name this machine, which stops DNS
        # rebinding and cross-site form posts from reaching the API.
        self.allowed_hosts = {"127.0.0.1", "localhost", "::1", "[::1]"}
        bind = (getattr(args, "bind", "") or "").strip().lower()
        if bind and bind not in ("0.0.0.0", ""):
            self.allowed_hosts.add(bind)

        self.udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.udp.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        self.udp.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.udp.bind(("", 0))
        self.udp.settimeout(0.25)
        self.log.add("bridge", f"UDP control socket bound to local port {self.udp.getsockname()[1]}", "info")

    # ------------------------------------------------------------------ config
    def _load_config(self):
        if CONFIG.exists():
            try:
                return json.loads(CONFIG.read_text(encoding="utf-8"))
            except Exception as exc:
                self.log.add("bridge", f"config unreadable ({exc}); using defaults", "error")
        return {}

    def _load_secrets(self):
        try:
            if SECRETS.exists():
                return json.loads(SECRETS.read_text(encoding="utf-8"))
        except Exception as exc:
            self.log.add("bridge", f"secrets file unreadable ({exc})", "error")
        return {}

    def save_secrets(self):
        SECRETS.parent.mkdir(parents=True, exist_ok=True)
        data = dict(self.secrets or {})
        data["robot_token"] = self.token
        data["nonce"] = int(self.nonce)
        SECRETS.write_text(json.dumps(data, indent=2), encoding="utf-8")
        try:
            os.chmod(SECRETS, 0o600)
        except Exception:
            pass

    def save_config(self):
        data = {
            "robot_ip": self.robot_ip,
            "udp_port": self.udp_port,
            "models": self.models,
        }
        CONFIG.parent.mkdir(parents=True, exist_ok=True)
        CONFIG.write_text(json.dumps(data, indent=2), encoding="utf-8")
        self.save_secrets()

    def check_provider_url(self, url):
        """Empty string when the URL is allowed, else the reason it is not."""
        parsed = urllib.parse.urlparse((url or "").strip())
        host = (parsed.hostname or "").lower()
        if not host:
            return "provider base_url has no host"
        if parsed.scheme == "https":
            pass
        elif parsed.scheme == "http" and host in ("127.0.0.1", "localhost", "::1"):
            pass
        else:
            return f"provider base_url must be https (plain http only for loopback): {url}"
        if host not in self.allowed_provider_hosts:
            return (f"provider host not allowed: {host}. Start the bridge with "
                    f"--provider-host {host} if you trust it")
        return ""

    # --------------------------------------------------------------------- udp
    def _frame(self, command):
        """Wrap one command in the AUTH2 envelope.

        AUTH2 <client> <nonce> <hmac> <command>, where
        hmac = HMAC-SHA256(key = the 32 ASCII characters of the pairing token,
                           message = client ' ' nonce ' ' epoch ' ' command),
        where epoch is the device's boot epoch from PONG (v1.7.0, EGO-SEC-008).

        v1.5.2 sends the token itself nowhere: a LAN sniffer sees a nonce and a
        MAC, and a captured frame cannot be replayed because its nonce is spent.
        The firmware refuses the old AUTH envelope on every network channel.
        """
        # PING is the one command the device answers without a token, and it is
        # what tells us the epoch, so it must not need the epoch to be framed.
        if command == "PING":
            return command
        if self.token:
            self.nonce += 1
            # Keep the replay floor on disk, but not once per frame: every 64
            # frames is enough to survive a restart and costs one small write.
            if self.nonce - self.nonce_saved >= 64:
                self.save_secrets()
                self.nonce_saved = self.nonce
            epoch = (self.pong or {}).get("epoch")
            if epoch is None and not self._epoch_lookup:
                # The MAC binds to the device's boot epoch, and the only place to
                # learn it is PONG. Ask once before the first command rather than
                # guessing zero: a wrong epoch is a MAC the device refuses. The
                # flag stops ping() from recursing through _frame().
                self._epoch_lookup = True
                try:
                    self.ping(probe_status=False)
                finally:
                    self._epoch_lookup = False
                epoch = (self.pong or {}).get("epoch")
            return auth2_frame(self.token, self.nonce, command, epoch=epoch or 0)
        return command

    def send_command(self, command, record=True, transport="udp"):
        """Send one protocol line to the robot. Returns what was sent."""
        if transport == "mqtt":
            return self.mqtt_publish_command(command)
        command = (command or "").strip()
        if not command:
            raise ValueError("empty command")
        if not self.robot_ip:
            raise ValueError("no robot address set")
        wire = self._frame(command)
        if len(wire) >= 256:
            raise ValueError("command is longer than the firmware's 256-byte UDP buffer")
        try:
            self.udp.sendto(wire.encode("utf-8"), (self.robot_ip, self.udp_port))
        except OSError as exc:
            self.stats["errors"] += 1
            self.log.add("udp", f"send failed: {exc}", "error")
            raise
        self.stats["sent"] += 1
        if record:
            self.log.add("udp", f"→ {command}", "tx")
        return command

    def send_media(self, frame_type, xbm):
        if len(xbm) != MEDIA_PAYLOAD_BYTES:
            raise ValueError("media frame must be exactly 1024 bytes")
        if not self.robot_ip:
            raise ValueError("no robot address set")
        boot = (self.pong or {}).get("boot")
        if boot is None:
            self.ping()
            boot = (self.pong or {}).get("boot")
        key = stream_key(self.token, boot)
        self.media_counter += 1
        packet = seal_media_frame(key, frame_type, self.media_counter, xbm)
        self.udp.sendto(packet, (self.robot_ip, self.udp_port))
        self.stats["sent"] += 1
        self.log.add("udp", f"→ MEDIA frame type={frame_type} ({len(packet)} bytes)", "tx")

    def _parse_pong(self, text, rtt):
        # "PONG EGO_ONE 0.9.0 192.168.1.50 MIC=1 SPK=0 SEC=0 BOOT=1a2b3c4d EPOCH=7"
        parts = text.split()
        data = {"raw": text, "version": None, "ip": None, "mic": None, "spk": None,
                "sec": None, "boot": None, "epoch": None}
        if len(parts) >= 3 and parts[0] == "PONG":
            data["device"] = parts[1]
            if len(parts) >= 4:
                data["version"] = parts[2]
                data["ip"] = parts[3]
            for token in parts[4:]:
                if "=" not in token:
                    continue
                k, v = token.split("=", 1)
                k = k.lower()
                if k in ("mic", "spk", "sec"):
                    data[k] = v == "1"
                elif k == "boot":
                    try:
                        data["boot"] = int(v, 16)
                    except ValueError:
                        data["boot"] = None
                elif k == "epoch":
                    # v1.7.0 (EGO-SEC-008): the boot epoch every AUTH2 MAC is
                    # bound to. Without it the bridge cannot build a frame the
                    # device accepts, so it asks for a PONG before the first
                    # command.
                    try:
                        data["epoch"] = int(v, 10)
                    except ValueError:
                        data["epoch"] = None
        with self.lock:
            self.pong = data
            self.last_pong = time.time()
            self.rtt_ms = round(rtt * 1000, 1)
            self.connected = True
            if data.get("ip") and not self.robot_ip:
                self.robot_ip = data["ip"]
            self.stats["pongs"] += 1

    def ping(self, timeout=0.8, probe_status=True):
        if not self.robot_ip:
            return None
        wire = self._frame("PING")
        started = time.time()
        self.udp.sendto(wire.encode("utf-8"), (self.robot_ip, self.udp_port))
        if probe_status:
            # Harmless on v0.9.0 (unknown commands are ignored over UDP) and it is
            # how a future firmware's telemetry reaches the dashboard.
            try:
                self.udp.sendto(self._frame("STATUS").encode("utf-8"), (self.robot_ip, self.udp_port))
            except OSError:
                pass
        deadline = started + timeout
        while time.time() < deadline:
            try:
                data, addr = self.udp.recvfrom(2048)
            except socket.timeout:
                continue
            except OSError:
                break
            text = data.decode("utf-8", "replace").strip()
            if text.startswith("PONG"):
                rtt = time.time() - started
                self._parse_pong(text, rtt)
                self.log.add("udp", f"← {text}  ({round(rtt*1000,1)} ms)", "rx")
                return self.pong
            if text.startswith("{"):
                if self._parse_obd_reply(text):
                    continue
                self._parse_status(text)
            elif text.startswith("STATUS "):
                self._parse_status(text)
            elif text.startswith("OK {"):
                self._parse_obd_reply(text[3:])
        return None

    def _parse_obd_reply(self, text):
        """Takes an OBD STATUS reply (state + pids) and keeps it out of telemetry."""
        try:
            data = json.loads(text)
        except Exception:
            return False
        if not isinstance(data, dict):
            return False
        if "pids" not in data:
            return False
        if not self.obd.ingest_status(data):
            return False
        self.obd_log.record(self.obd.snapshot())
        self.log.add("obd", f"← OBD {data.get('state')} pids={len(data.get('pids') or [])}", "rx")
        return True

    def _parse_status(self, text):
        """A STATUS reply is optional in firmware v0.9.0; accept it if it appears."""
        payload = text[7:].strip() if text.startswith("STATUS ") else text
        try:
            data = json.loads(payload)
        except Exception:
            return False
        if not isinstance(data, dict):
            return False
        with self.lock:
            self.status = {str(k): v for k, v in data.items()}
            self.status_at = time.time()
        self.log.add("udp", f"← STATUS {payload}", "rx")
        return True

    def discover(self, seconds=2.0, mdns=True):
        """Find robots by mDNS and by broadcast PING, and merge the answers.

        mDNS gives a name (`ego-one.local`) and works across a routed network
        where broadcast does not; the PING sweep still catches a robot whose
        mDNS failed to start or a network that drops multicast.
        """
        found = {}
        if mdns:
            try:
                for host in mdns_discover(timeout=min(1.5, seconds / 2.0)):
                    found[host["ip"]] = {
                        "ip": host["ip"],
                        "version": None,
                        "name": host.get("name"),
                        "port": host.get("port"),
                        "source": "mdns",
                        "raw": None,
                    }
                    self.log.add("mdns", f"← {host.get('name')} at {host['ip']}", "rx")
            except OSError as exc:
                self.log.add("mdns", f"mDNS query failed: {exc}", "error")
        self.udp.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        try:
            self.udp.sendto(b"PING", ("255.255.255.255", self.udp_port))
        except OSError as exc:
            self.log.add("udp", f"broadcast failed: {exc}", "error")
        deadline = time.time() + seconds
        while time.time() < deadline:
            try:
                data, addr = self.udp.recvfrom(2048)
            except socket.timeout:
                continue
            except OSError:
                break
            text = data.decode("utf-8", "replace").strip()
            if text.startswith("PONG"):
                parts = text.split()
                existing = found.get(addr[0], {})
                found[addr[0]] = {
                    "ip": addr[0],
                    "version": parts[2] if len(parts) > 2 else None,
                    "name": existing.get("name"),
                    "port": existing.get("port"),
                    "source": "mdns+ping" if existing else "ping",
                    "raw": text,
                }
                self.log.add("udp", f"← {text} from {addr[0]}", "rx")
        return list(found.values())

    # ------------------------------------------------------------------ serial
    def start_serial(self, port):
        link = SerialLink(port, 115200, self.log)
        if not link.open():
            self.serial_status = f"error: {link.last_error}"
            self.log.add("serial", f"open {port} failed: {link.last_error}", "error")
            return False
        self.serial = link
        self.serial_status = f"open ({link.mode})"
        self.log.add("serial", f"opened {port} at 115200 ({link.mode})", "info")
        threading.Thread(target=self._serial_reader, daemon=True).start()
        threading.Thread(target=self._serial_info_poll, daemon=True).start()
        return True

    def _serial_reader(self):
        link = self.serial
        while link is not None and link is self.serial:
            line = link.readline()
            if line is None:
                time.sleep(0.02)
                continue
            if not line:
                continue
            link.last_line_at = time.time()
            self._handle_serial_line(line)

    def _handle_serial_line(self, line):
        # Real firmware output: key=value (INFO), [STATE]/[FACE]/[TOUCH] events, OK/ERR replies.
        if "=" in line and " " not in line.split("=", 1)[0]:
            key, value = line.split("=", 1)
            with self.lock:
                self.info[key.strip()] = value.strip()
                self.info_at = time.time()
            self.log.add("serial", line, "rx")
            return
        self.log.add("serial", line, "rx")
        if line.startswith("[STATE]"):
            with self.lock:
                self.info["state"] = line.split("]", 1)[1].strip()
                self.info_at = time.time()
        elif line.startswith("[FACE]"):
            with self.lock:
                self.info["expression"] = line.split("]", 1)[1].strip().split(" ")[0]
                self.info_at = time.time()
        elif line.startswith("[OBD] dtc "):
            # "[OBD] dtc P0133 - oxygen sensor slow response, bank 1 sensor 1"
            rest = line[len("[OBD] dtc "):].strip()
            code = rest.split(" ", 1)[0].upper()
            if code:
                self.obd.ingest_dtcs([code])
                self.log.add("obd", f"dtc {code}", "rx")
        elif line.startswith("OK {"):
            self._parse_obd_reply(line[3:])

    def _serial_info_poll(self):
        link = self.serial
        while link is not None and link is self.serial:
            if link.write("INFO"):
                pass
            time.sleep(3.0)

    # ------------------------------------------------------------------ models
    def _provider(self, pid=None):
        providers = self.models.get("providers", [])
        target = pid or self.models.get("active")
        for p in providers:
            if p.get("id") == target:
                return p
        return None

    def probe_provider(self, provider):
        if (provider.get("kind") or "").lower() == "browser":
            from browser_provider import available
            port = int(provider.get("debug_port") or 9222)
            ok = available(port)
            return {"ok": ok, "transport": "browser", "debug_port": port,
                    "error": None if ok else f"no browser on 127.0.0.1:{port}"}
        base = (provider.get("base_url") or "").rstrip("/")
        if not base:
            return {"ok": False, "error": "no base_url configured"}
        problem = self.check_provider_url(base)
        if problem:
            return {"ok": False, "error": problem}
        url = base + (provider.get("models_path") or "/models")
        req = urllib.request.Request(url, headers=self._auth_headers(provider))
        started = time.time()
        try:
            with urllib.request.urlopen(req, timeout=6) as resp:
                body = resp.read(65536).decode("utf-8", "replace")
            models = []
            try:
                parsed = json.loads(body)
                for item in parsed.get("data", []) if isinstance(parsed, dict) else []:
                    if isinstance(item, dict) and item.get("id"):
                        models.append(item["id"])
            except Exception:
                pass
            return {"ok": True, "ms": round((time.time() - started) * 1000),
                    "models": models[:50], "count": len(models)}
        except urllib.error.HTTPError as exc:
            return {"ok": False, "error": f"HTTP {exc.code} {exc.reason}"}
        except Exception as exc:
            return {"ok": False, "error": f"{type(exc).__name__}: {exc}"}

    def _auth_headers(self, provider):
        headers = {"Content-Type": "application/json"}
        env = provider.get("api_key_env")
        if env and os.environ.get(env):
            headers["Authorization"] = "Bearer " + os.environ[env]
        return headers

    def _chat_through_browser(self, provider, message):
        """The no-API-key path: drive the website the owner is signed into.

        docs/router.md section 3 is the specification; browser_provider.py is
        the implementation. A browser provider names a profile from PROFILES and
        the DevTools port of a Chrome the owner started, so no key and no login
        lives in this repository.
        """
        profile_name = provider.get("profile") or "generic"
        profile = BROWSER_PROFILES.get(profile_name)
        if profile is None:
            raise ValueError(f"unknown browser profile: {profile_name}")
        port = int(provider.get("debug_port") or 9222)
        started = time.time()
        try:
            reply = BrowserProvider(profile, port=port).ask(message)
        except BrowserUnavailable as exc:
            self.log.add("model", f"browser provider unavailable: {exc}", "error")
            raise ValueError(f"browser provider unavailable: {exc}") from exc
        elapsed = round((time.time() - started) * 1000)
        if not reply.strip():
            raise ValueError("the browser provider returned an empty answer")
        face = None
        marker = "[face:"
        if marker in reply:
            start = reply.rindex(marker)
            end = reply.find("]", start)
            if end > start:
                face = reply[start + len(marker):end].strip()
                reply = (reply[:start] + reply[end + 1:]).strip()
        self.chat_history.append({"role": "user", "content": message})
        self.chat_history.append({"role": "assistant", "content": reply})
        self.log.add("model", f"{provider.get('label') or provider.get('id')} (browser) "
                              f"replied in {elapsed} ms", "info")
        return {"reply": reply, "face": face, "provider": provider.get("id"), "ms": elapsed,
                "transport": "browser"}

    def chat(self, message):
        provider = self._provider()
        if not provider:
            raise ValueError("no model provider configured; add one in the dashboard")
        if (provider.get("kind") or "").lower() == "browser":
            return self._chat_through_browser(provider, message)
        base = (provider.get("base_url") or "").rstrip("/")
        if not base:
            raise ValueError("active provider has no base_url")
        problem = self.check_provider_url(base)
        if problem:
            raise ValueError(problem)
        if not provider.get("system_prompt"):
            faces = ", ".join(f["name"] for f in load_firmware()["expressions"])
            system = (
                "You are the host brain of EGO One, a small ESP32 companion robot with a 128x64 OLED face. "
                "Answer in the user's language, short and warm. You may choose the robot's face by ending "
                "your reply with one tag like [face:happy]. Valid faces: " + faces + "."
            )
        else:
            system = provider["system_prompt"]
        messages = [{"role": "system", "content": system}]
        messages += self.chat_history[-8:]
        messages.append({"role": "user", "content": message})
        payload = json.dumps({
            "model": provider.get("model") or "default",
            "messages": messages,
            "stream": False,
            "temperature": provider.get("temperature", 0.7),
        }).encode("utf-8")
        url = base + (provider.get("chat_path") or "/chat/completions")
        req = urllib.request.Request(url, data=payload, headers=self._auth_headers(provider), method="POST")
        started = time.time()
        with urllib.request.urlopen(req, timeout=60) as resp:
            body = json.loads(resp.read().decode("utf-8", "replace"))
        elapsed = round((time.time() - started) * 1000)
        try:
            reply = body["choices"][0]["message"]["content"] or ""
        except Exception:
            raise ValueError("provider reply had no choices[0].message.content")
        face = None
        marker = "[face:"
        if marker in reply:
            start = reply.rindex(marker)
            end = reply.find("]", start)
            if end > start:
                face = reply[start + len(marker):end].strip()
                reply = (reply[:start] + reply[end + 1:]).strip()
        self.chat_history.append({"role": "user", "content": message})
        self.chat_history.append({"role": "assistant", "content": reply})
        self.log.add("model", f"{provider.get('label') or provider.get('id')} replied in {elapsed} ms", "info")
        return {"reply": reply, "face": face, "provider": provider.get("id"), "ms": elapsed}

    def _merged_info(self):
        """Serial INFO and STATUS JSON overlap; the newer report wins per key."""
        status = {k: str(v) for k, v in self.status.items()}
        if self.status_at and self.status_at >= (self.info_at or 0):
            return {**self.info, **status}
        return {**status, **self.info}

    # ------------------------------------------------------------------ mqtt
    def start_mqtt(self, host, port, user, password, use_tls, insecure, ca_file):
        def on_message(topic, payload):
            self.mqtt_messages.append({"topic": topic, "payload": payload,
                                       "ts": datetime.now().isoformat(timespec="seconds")})
            self.log.add("mqtt", f"\u2190 {topic}: {payload}", "rx")
            parts = topic.split("/")
            if len(parts) >= 3 and parts[0] == "ego":
                self.mqtt_device = parts[1]
                self.mqtt_cmd_topic = f"ego/{parts[1]}/cmd"
                self.mqtt_status_topic = f"ego/{parts[1]}/status"
            if topic.endswith("/status"):
                self._parse_status(payload)
            elif topic.endswith("/cmd"):
                # A command someone else published: mirror it, the robot already has it.
                # AUTH2 <client> <nonce> <mac> <command> / legacy AUTH <token> <nonce> <command>
                if payload.startswith("AUTH2 "):
                    fields = payload.split(" ", 4)
                    body = fields[4] if len(fields) == 5 else payload
                else:
                    fields = payload.split(" ", 3)
                    body = fields[3] if len(fields) == 4 and fields[0] == "AUTH" else payload
                self.log.add("mqtt", f"command seen on the broker: {body}", "info")

        client = MqttClient(host, port, client_id="ego-bridge",
                            user=user or None, password=password or None,
                            use_tls=use_tls, ca_file=ca_file, insecure=insecure,
                            on_message=on_message, log=self.log.add)
        try:
            client.connect()
        except Exception as exc:
            self.mqtt = client
            client.last_error = f"{type(exc).__name__}: {exc}"
            self.log.add("mqtt", f"connect failed: {client.last_error}", "error")
            return False
        client.subscribe("ego/+/status")
        client.subscribe("ego/+/cmd")
        self.mqtt = client
        self.log.add("mqtt", f"connected to {host}:{port} (tls={'on' if use_tls else 'off'})", "info")
        return True

    def mqtt_publish_command(self, command):
        if not self.mqtt or not self.mqtt.connected:
            raise ValueError("MQTT is not connected")
        if not self.mqtt_cmd_topic:
            raise ValueError("no robot on the broker yet (no ego/<id>/status message seen)")
        payload = self._frame(command) if self.token else command
        self.mqtt.publish(self.mqtt_cmd_topic, payload)
        self.log.add("mqtt", f"\u2192 {self.mqtt_cmd_topic}: {command}", "tx")
        return self.mqtt_cmd_topic

    # ---------------------------------------------------------- robot router
    def router_status(self):
        """Ask the robot for its router state; the reply lands in the serial log."""
        try:
            self.send_command("ROUTER STATUS")
        except Exception:
            return None
        return True

    def speak_through_robot(self, text, chunk=48, delay=0.05):
        """Drive the firmware's router: ASK -> DELTA... -> DONE.

        The firmware keeps a 384-byte reply buffer and rejects an overflow, so the
        bridge stops at that limit and says so instead of silently truncating.
        """
        limit = 384                      # the firmware's reply buffer
        max_wire = 128                   # the firmware's UDP command buffer
        body = " ".join(text.split())
        # send_command refuses a wire length >= 128, so leave one byte of headroom.
        ask_room = max_wire - 1 - len(self._frame("ROUTER ASK "))
        chunk = max(1, min(chunk, max_wire - 1 - len(self._frame("ROUTER DELTA "))))
        self.send_command("ROUTER ASK " + body[:ask_room])
        sent = 0
        for i in range(0, len(body), chunk):
            piece = body[i:i + chunk]
            if sent + len(piece) > limit:
                break
            self.send_command("ROUTER DELTA " + piece)
            sent += len(piece)
            time.sleep(delay)
        self.send_command("ROUTER DONE")
        return {"sent_bytes": sent, "truncated": sent < len(body), "limit": limit}

    # ------------------------------------------------------------------- state
    STREAM_TICKET_TTL_S = 60

    def issue_stream_ticket(self):
        """A single-use ticket for one event stream (EGO-SEC-009)."""
        ticket = secrets.token_hex(32)
        now = time.time()
        # Drop expired tickets on every issue: the dict must not grow.
        for key, expires in list(self._stream_tickets.items()):
            if expires < now:
                del self._stream_tickets[key]
        self._stream_tickets[ticket] = now + self.STREAM_TICKET_TTL_S
        return ticket, self.STREAM_TICKET_TTL_S

    def consume_stream_ticket(self, ticket):
        """True once per ticket, and only inside its lifetime."""
        if not ticket:
            return False
        expires = self._stream_tickets.pop(ticket, None)
        if expires is None:
            return False
        return expires >= time.time()

    def snapshot(self):
        now = time.time()
        with self.lock:
            online = bool(self.last_pong) and (now - self.last_pong) < 6.0
            if not online and self.connected:
                self.connected = False
            info_age = round(now - self.info_at, 1) if self.info_at else None
            serial_live = bool(self.info_at) and (now - self.info_at) < 8.0
            return {
                "bridge": {
                    "auth_required": True,
                    "token_generated": self.token_generated,
                    "uptime_s": round(now - self.started_at),
                    "stats": dict(self.stats),
                    "serial_status": self.serial_status,
                    "config_path": str(CONFIG),
                },
                "robot": {
                    "ip": self.robot_ip,
                    "udp_port": self.udp_port,
                    "token_set": bool(self.token),
                    "link": (self.link.snapshot() if self.link else {"listening": False}),
                    "online": online,
                    "last_pong_age_s": round(now - self.last_pong, 1) if self.last_pong else None,
                    "rtt_ms": self.rtt_ms,
                    "pong": self.pong,
                },
                "telemetry": {
                    "tier": "serial" if serial_live else ("udp" if online else "none"),
                    "info": self._merged_info(),
                    "status_age_s": round(now - self.status_at, 1) if self.status_at else None,
                    "info_age_s": info_age,
                },
                "obd": self.obd.snapshot(),
                "mqtt": self.mqtt.state() if self.mqtt else {"enabled": False},
                "mqtt_device": self.mqtt_device,
                "mqtt_cmd_topic": self.mqtt_cmd_topic,
                "mqtt_status_topic": self.mqtt_status_topic,
                "models": {
                    "active": self.models.get("active"),
                    "providers": [
                        {"id": p.get("id"), "label": p.get("label"), "kind": p.get("kind"),
                         "base_url": p.get("base_url"), "model": p.get("model"),
                         "api_key_env": p.get("api_key_env")}
                        for p in self.models.get("providers", [])
                    ],
                },
                "chat_len": len(self.chat_history),
            }


# ------------------------------------------------------------------------ http


class BodyTooLarge(Exception):
    """A declared body too big to be read at all."""


class BoundedHTTPServer(ThreadingHTTPServer):
    """ThreadingHTTPServer with a ceiling on concurrent requests.

    EGO-SEC-005: ThreadingHTTPServer spawns a thread per connection and never
    says no, so anything on the machine (or the LAN, if the bridge is exposed)
    can exhaust it. Over the ceiling the request is refused with 503 instead of
    being queued: a bounded failure beats an unbounded process.
    """

    daemon_threads = True

    def __init__(self, address, handler, max_concurrent=16):
        self.max_concurrent = max(1, int(max_concurrent))
        self._slots = threading.BoundedSemaphore(self.max_concurrent)
        self.refused = 0
        super().__init__(address, handler)

    def process_request(self, request, client_address):
        if not self._slots.acquire(blocking=False):
            self.refused += 1
            try:
                request.sendall(b"HTTP/1.1 503 Service Unavailable\r\n"
                                b"Content-Length: 0\r\nConnection: close\r\n\r\n")
            except OSError:
                pass
            try:
                self.shutdown_request(request)
            except OSError:
                pass
            return
        try:
            super().process_request(request, client_address)
        except Exception:
            self._slots.release()
            raise

    def process_request_thread(self, request, client_address):
        try:
            super().process_request_thread(request, client_address)
        finally:
            self._slots.release()


class Handler(BaseHTTPRequestHandler):
    bridge: Bridge = None
    server_version = "EGO-Bridge/1.0"

    def log_message(self, fmt, *args):        # keep the console readable
        if not self.bridge.args.verbose:
            return
        # EGO-SEC-009: never write a query string to the log. A ticket or, before
        # this change, a token, would sit in it.
        text = fmt % args
        if "?" in text:
            head, tail = text.split("?", 1)
            text = head + "?" + tail.split(" ", 1)[-1] if " " in tail else head
        sys.stderr.write("  http %s\n" % text)

    # -- helpers
    def _json(self, obj, status=200):
        body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def _error(self, message, status=400):
        self._json({"ok": False, "error": str(message)}, status)

    def _client_host_ok(self):
        host = (self.headers.get("Host") or "").split(":")[0].strip().lower()
        return host in getattr(self.bridge, "allowed_hosts", {"127.0.0.1", "localhost"})

    def _origin_ok(self):
        origin = self.headers.get("Origin")
        if not origin:
            return True          # not a browser request: curl, tests, scripts
        parsed = urllib.parse.urlparse(origin)
        host = (parsed.hostname or "").lower()
        if host not in getattr(self.bridge, "allowed_hosts", {"127.0.0.1", "localhost"}):
            return False
        # The port must be this server's own port: another local web app on a
        # different port is a different origin and must not drive the bridge.
        try:
            port = parsed.port
        except ValueError:
            return False
        return port in (None, self.server.server_address[1])

    def _token_ok(self):
        supplied = ""
        header = self.headers.get("Authorization") or ""
        if header.lower().startswith("bearer "):
            supplied = header[7:].strip()
        if not supplied:
            supplied = (self.headers.get("X-EGO-Token") or "").strip()
        # v1.7.0 (EGO-SEC-009): a token in the query string is refused. A URL
        # ends up in logs, in history and in Referer headers; the API token is
        # long-lived, so it must never be one. /api/events takes a ticket instead.
        expected = getattr(self.bridge, "api_token", "")
        return bool(supplied) and bool(expected) and hmac.compare_digest(supplied, expected)

    def _guard(self, method):
        if not self._client_host_ok():
            self._error("host not allowed", 403)
            return False
        if not self._token_ok():
            self._json({"ok": False, "error": "unauthorized",
                        "hint": "send Authorization: Bearer <token>; the token is in dashboard/config/api-token"},
                       401)
            return False
        if method == "POST":
            if not self._origin_ok():
                self._error("origin not allowed", 403)
                return False
            ctype = (self.headers.get("Content-Type") or "").split(";")[0].strip().lower()
            if ctype != "application/json":
                self._error("Content-Type must be application/json", 415)
                return False
        return True

    def _body(self):
        try:
            length = int(self.headers.get("Content-Length") or 0)
        except ValueError:
            raise ValueError("bad Content-Length")
        if not length:
            return {}
        if length > MAX_BODY_BYTES:
            raise BodyTooLarge(f"body larger than {MAX_BODY_BYTES} bytes")
        # A client that promises a body and then stalls must not hold the thread.
        try:
            self.connection.settimeout(BODY_READ_TIMEOUT_S)
        except OSError:
            pass
        raw = self.rfile.read(length)
        try:
            return json.loads(raw.decode("utf-8"))
        except Exception:
            raise ValueError("body must be JSON")

    def _static(self, path):
        if path in ("/", ""):
            path = "/index.html"
        if path in ("/obd", "/obd/"):
            path = "/obd.html"
        rel = path.lstrip("/")
        if ".." in rel:
            self._error("bad path", 403)
            return
        target = (WEB / rel).resolve()
        if not str(target).startswith(str(WEB.resolve())) or not target.is_file():
            self._error("not found", 404)
            return
        ctype = {
            ".html": "text/html; charset=utf-8",
            ".css": "text/css; charset=utf-8",
            ".js": "application/javascript; charset=utf-8",
            ".json": "application/json; charset=utf-8",
            ".svg": "image/svg+xml",
            ".png": "image/png",
            ".webmanifest": "application/manifest+json",
        }.get(target.suffix, "application/octet-stream")
        data = target.read_bytes()
        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-cache")
        self.end_headers()
        self.wfile.write(data)

    # -- routes
    def do_GET(self):
        path = self.path.split("?", 1)[0]
        b = self.bridge
        try:
            if path == "/api/events":
                # The ticket is the credential here: EventSource cannot set a
                # header, and the query string must not carry the API token.
                if not self._client_host_ok():
                    return self._error("host not allowed", 403)
                return self._sse()
            if path.startswith("/api/") and not self._guard("GET"):
                return
            if path == "/api/state":
                return self._json(b.snapshot())
            if path == "/api/logs":
                after = 0
                if "?" in self.path:
                    for pair in self.path.split("?", 1)[1].split("&"):
                        if pair.startswith("after="):
                            after = int(pair.split("=", 1)[1] or 0)
                return self._json({"logs": b.log.tail(after), "seq": b.log.seq})
            if path == "/api/obd":
                return self._json({"ok": True, "obd": b.obd.snapshot(),
                                   "history": b.obd_log.tail(240)})
            if path == "/api/mqtt/state":
                return self._json({"ok": True, "mqtt": b.mqtt.state() if b.mqtt else {"enabled": False},
                                   "device": b.mqtt_device,
                                   "cmd_topic": b.mqtt_cmd_topic,
                                   "status_topic": b.mqtt_status_topic,
                                   "recent": list(b.mqtt_messages)})
            if path == "/api/events":
                return self._sse()
            if path.startswith("/api/"):
                return self._error("unknown endpoint", 404)
            return self._static(path)
        except BrokenPipeError:
            pass
        except Exception as exc:
            self._error(f"{type(exc).__name__}: {exc}", 500)

    def _sse(self):
        b = self.bridge
        ticket = ""
        if "?" in self.path:
            for pair in self.path.split("?", 1)[1].split("&"):
                if pair.startswith("session="):
                    ticket = urllib.parse.unquote(pair.split("=", 1)[1])
                    break
        if not b.consume_stream_ticket(ticket):
            # A missing, expired or already-used ticket: ask for a new one.
            return self._json({"ok": False, "error": "session ticket required",
                               "hint": "POST /api/session with the token in the "
                                       "Authorization header"}, 401)
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream; charset=utf-8")
        self.send_header("Cache-Control", "no-cache")
        self.send_header("Connection", "keep-alive")
        self.end_headers()
        q = b.log.subscribe()
        if q is None:
            # EGO-SEC-005: a page that opens stream after stream must not hold a
            # thread per stream until the process dies.
            self._error("too many event streams open", 429)
            return
        try:
            self.wfile.write(b"retry: 2000\n\n")
            self.wfile.flush()
            last_state = 0
            while True:
                try:
                    kind, entry = q.get(timeout=1.0)
                    payload = json.dumps({"kind": kind, "entry": entry}, ensure_ascii=False)
                    self.wfile.write(f"data: {payload}\n\n".encode("utf-8"))
                except queue.Empty:
                    pass
                now = time.time()
                if now - last_state > 2.0:
                    last_state = now
                    payload = json.dumps({"kind": "state", "state": b.snapshot()}, ensure_ascii=False)
                    self.wfile.write(f"data: {payload}\n\n".encode("utf-8"))
                self.wfile.flush()
        except (BrokenPipeError, ConnectionResetError, OSError):
            pass
        finally:
            b.log.unsubscribe(q)

    def do_POST(self):
        path = self.path.split("?", 1)[0]
        b = self.bridge
        try:
            if not self._guard("POST"):
                return
            body = self._body()
            if path == "/api/session":
                # Exchange the API token (in a header, where it belongs) for a
                # single-use ticket the browser's EventSource can carry in a URL.
                ticket, ttl = b.issue_stream_ticket()
                return self._json({"ok": True, "ticket": ticket, "expires_in": ttl})
            if path == "/api/link/send":
                if not b.link or not b.link.connections():
                    return self._json({"ok": False, "error": "no robot on the link"}, 409)
                command = str(body.get("command", "")).strip()
                if not command or len(command) > 150:
                    return self._error("command must be 1..150 characters")
                # Same AUTH2 envelope as the UDP path: TLS protects the transport,
                # the pairing token still authorizes the command.
                framed = b._frame(command) if b.token else command
                sent = b.link.send_all(framed)
                b.log.add("link", f"sent {command!r} to {sent} robot(s)", "info")
                return self._json({"ok": sent > 0, "sent": sent})
            if path == "/api/command":
                cmd = body.get("command", "")
                transport = (body.get("transport") or "udp").lower()
                if transport not in ("udp", "mqtt"):
                    return self._error("transport must be udp or mqtt")
                sent = b.send_command(cmd, transport=transport)
                return self._json({"ok": True, "sent": sent, "transport": transport})
            if path == "/api/mqtt/send":
                cmd = (body.get("command") or "").strip()
                if not cmd:
                    return self._error("command required")
                topic = b.mqtt_publish_command(cmd)
                return self._json({"ok": True, "topic": topic, "sent": cmd})
            if path == "/api/obd/command":
                # The same relay as /api/command, with the OBD vocabulary checked
                # here so the UI cannot send anything the firmware would refuse.
                action = (body.get("action") or "").strip().upper()
                allowed = {
                    "START": "OBD START",
                    "STOP": "OBD STOP",
                    "POLL_ON": "OBD POLL ON",
                    "POLL_OFF": "OBD POLL OFF",
                    "STATUS": "OBD STATUS",
                    "MONITOR": "OBD MONITOR",
                    "DTC_STORED": "OBD DTC STORED",
                    "DTC_PENDING": "OBD DTC PENDING",
                    "DTC_PERMANENT": "OBD DTC PERMANENT",
                    "CLEAR_ARM": "OBD CLEAR",
                }
                if action == "CLEAR_CONFIRM":
                    # Clearing codes is the only write to the car's bus. The two
                    # steps stay two steps: the UI arms, then confirms.
                    if not body.get("confirm"):
                        return self._error("clear needs confirm: true", 400)
                    command = "OBD CLEAR CONFIRM"
                elif action in allowed:
                    command = allowed[action]
                else:
                    return self._error("unknown obd action", 400)
                transport = (body.get("transport") or "udp").lower()
                if transport not in ("udp", "mqtt"):
                    return self._error("transport must be udp or mqtt")
                sent = b.send_command(command, transport=transport)
                b.log.add("obd", f"→ {command}", "tx")
                return self._json({"ok": True, "sent": sent, "command": command,
                                   "transport": transport})
            if path == "/api/commands":
                results = []
                for cmd in body.get("commands", [])[:20]:
                    try:
                        b.send_command(cmd)
                        results.append({"command": cmd, "ok": True})
                    except Exception as exc:
                        results.append({"command": cmd, "ok": False, "error": str(exc)})
                return self._json({"ok": True, "results": results})
            if path == "/api/ping":
                pong = b.ping()
                return self._json({"ok": bool(pong), "pong": pong, "rtt_ms": b.rtt_ms})
            if path == "/api/discover":
                return self._json({"ok": True, "devices": b.discover(float(body.get("seconds", 2.0)))})
            if path == "/api/robot":
                ip = (body.get("ip") or "").strip()
                if ip:
                    b.robot_ip = ip
                if body.get("token") is not None:
                    b.token = body["token"]
                b.save_config()
                b.log.add("bridge", f"robot set to {b.robot_ip}:{b.udp_port}", "info")
                return self._json({"ok": True, "robot": b.robot_ip})
            if path == "/api/serial/command":
                if not b.serial:
                    return self._error("no serial link open (this command is serial-only in v0.9.0)", 409)
                cmd = (body.get("command") or "").strip()
                if not cmd:
                    return self._error("command required")
                if not b.serial.write(cmd):
                    return self._error(f"serial write failed: {b.serial.last_error}", 500)
                b.log.add("serial", f"→ {cmd if not cmd.startswith('WIFI ') else 'WIFI <redacted>'}", "tx")
                return self._json({"ok": True, "sent": cmd if not cmd.startswith("WIFI ") else "WIFI <redacted>"})
            if path == "/api/serial":
                port = (body.get("port") or "").strip()
                if not port:
                    return self._error("port required")
                ok = b.start_serial(port)
                return self._json({"ok": ok, "status": b.serial_status}, 200 if ok else 400)
            if path == "/api/media":
                raw = base64.b64decode(body.get("xbm", ""))
                b.send_media(int(body.get("type", 0)), raw)
                return self._json({"ok": True, "bytes": len(raw)})
            if path == "/api/models/probe":
                provider = b._provider(body.get("id"))
                if not provider:
                    return self._error("unknown provider", 404)
                return self._json({"ok": True, "probe": b.probe_provider(provider)})
            if path == "/api/models/active":
                pid = body.get("id")
                if not b._provider(pid):
                    return self._error("unknown provider", 404)
                b.models["active"] = pid
                b.save_config()
                b.log.add("model", f"active provider -> {pid}", "info")
                return self._json({"ok": True, "active": pid})
            if path == "/api/models":
                b.models = body.get("models", b.models)
                b.save_config()
                return self._json({"ok": True, "models": b.models})
            if path == "/api/chat":
                message = (body.get("message") or "").strip()
                if not message:
                    return self._error("message required")
                result = b.chat(message)
                sent = []
                if result.get("face"):
                    try:
                        b.send_command(f"EMOTION {result['face']} 92")
                        sent.append(f"EMOTION {result['face']} 92")
                    except Exception as exc:
                        result["face_error"] = str(exc)
                if body.get("via") == "robot":
                    try:
                        result["robot_route"] = b.speak_through_robot(result["reply"])
                        sent.append("ROUTER ASK/DELTA/DONE")
                    except Exception as exc:
                        result["robot_route_error"] = str(exc)
                result["sent"] = sent
                return self._json({"ok": True, **result})
            if path == "/api/router":
                command = (body.get("command") or "").strip()
                if not command:
                    return self._error("command required")
                if not command.upper().startswith("ROUTER"):
                    command = "ROUTER " + command
                b.send_command(command)
                return self._json({"ok": True, "sent": command})
            return self._error("unknown endpoint", 404)
        except BodyTooLarge as exc:
            return self._error(exc, 413)
        except ValueError as exc:
            return self._error(exc, 400)
        except urllib.error.URLError as exc:
            return self._error(f"provider unreachable: {exc.reason}", 502)
        except Exception as exc:
            return self._error(f"{type(exc).__name__}: {exc}", 500)


# ------------------------------------------------------------------------ main


def _on_link_line(bridge, connection, line):
    """A line arrived from a robot over the TLS link: log it, and answer PING.

    The device sends unsolicited status JSON and the answers to commands sent
    with /api/link/send. Nothing here executes the line: the device is the one
    that authorizes commands, and the host is the one that sends them.
    """
    bridge.log.add("link", f"{connection.peer_name}: {line[:200]}", "info")


def main(argv=None):
    ap = argparse.ArgumentParser(description="EGO One host bridge + dashboard")
    ap.add_argument("--robot", help="robot IPv4 address (or use discovery in the dashboard)")
    ap.add_argument("--udp-port", type=int, default=DEFAULT_UDP_PORT)
    ap.add_argument("--speaker-udp-port", type=int, default=4211)
    ap.add_argument("--link", action="store_true",
                    help="also accept TLS control links from robots (needs --link-ca, "
                         "--link-cert and --link-key; see docs/control-link.md)")
    ap.add_argument("--link-bind", default="0.0.0.0",
                    help="address the TLS control link listens on (default 0.0.0.0)")
    ap.add_argument("--link-port", type=int, default=4243,
                    help="port for the TLS control link (default 4243)")
    ap.add_argument("--link-ca", help="CA that signs the robot certificates")
    ap.add_argument("--link-cert", help="this bridge's TLS certificate")
    ap.add_argument("--link-key", help="this bridge's TLS private key")
    ap.add_argument("--max-requests", type=int, default=16,
                    help="how many HTTP requests may be in flight at once (default 16)")
    ap.add_argument("--link-max-clients", type=int, default=4,
                    help="how many robots may hold a link at once (default 4)")
    ap.add_argument("--token", help="pairing token; commands are sent as 'AUTH <token> <command>'")
    ap.add_argument("--serial", help="serial port for full telemetry and Wi-Fi setup (e.g. COM5, /dev/ttyUSB0)")
    ap.add_argument("--bind", default="127.0.0.1", help="HTTP bind address (0.0.0.0 to open the dashboard to your LAN)")
    ap.add_argument("--http-port", type=int, default=8080)
    ap.add_argument("--api-token", help="token required on every /api request "
                    "(default: dashboard/config/api-token, generated on first run)")
    ap.add_argument("--provider-host", action="append", metavar="HOST",
                    help="allow this host for a model provider base_url (repeatable)")
    ap.add_argument("--mqtt-host", help="MQTT broker host (the robot connects out to the same broker)")
    ap.add_argument("--mqtt-port", type=int, default=8883)
    ap.add_argument("--mqtt-user")
    ap.add_argument("--mqtt-pass")
    ap.add_argument("--mqtt-ca", help="CA file for the broker certificate")
    ap.add_argument("--mqtt-insecure", action="store_true",
                    help="do not verify the broker certificate (test brokers only)")
    ap.add_argument("--mqtt-plain", action="store_true",
                    help="plain TCP instead of TLS (local test broker only)")
    ap.add_argument("--verbose", action="store_true")
    args = ap.parse_args(argv)

    bridge = Bridge(args)
    if args.serial:
        bridge.start_serial(args.serial)
    if args.mqtt_host:
        bridge.start_mqtt(args.mqtt_host, args.mqtt_port, args.mqtt_user, args.mqtt_pass,
                          not args.mqtt_plain, args.mqtt_insecure, args.mqtt_ca)

    if args.link:
        if not (args.link_ca and args.link_cert and args.link_key):
            raise SystemExit("--link needs --link-ca, --link-cert and --link-key "
                             "(python3 dashboard/tools/gen_link_certs.py makes them)")
        bridge.link = link_tls.LinkServer(
            args.link_bind, args.link_port, args.link_ca, args.link_cert, args.link_key,
            on_line=lambda connection, line: _on_link_line(bridge, connection, line),
            on_connect=lambda connection: bridge.log.add(
                "link", f"{connection.peer_name} connected from {connection.address[0]}", "info"),
            on_disconnect=lambda connection: bridge.log.add(
                "link", f"{connection.peer_name} disconnected", "info"),
            max_connections=args.link_max_clients,
        )
        bridge.link.start()
        bridge.log.add("link", f"listening on {args.link_bind}:{bridge.link.port} (mutual TLS)", "info")

    Handler.bridge = bridge
    httpd = BoundedHTTPServer((args.bind, args.http_port), Handler,
                              max_concurrent=args.max_requests)
    httpd.daemon_threads = True

    print("EGO One bridge")
    print(f"  dashboard : http://{'127.0.0.1' if args.bind in ('0.0.0.0', '') else args.bind}:{args.http_port}/")
    if args.bind == "0.0.0.0":
        print(f"  LAN       : http://<this-PC-IP>:{args.http_port}/  (open to the network)")
    print(f"  robot     : {bridge.robot_ip or '(not set, use discovery)'}:{bridge.udp_port}")
    print(f"  serial    : {bridge.serial_status}")
    print(f"  api token : {bridge.api_token}" + ("  (new, saved)" if bridge.token_generated else ""))
    print(f"  token file: {TOKEN_FILE}")
    print("  Ctrl+C to stop")

    # keep the console honest about connection state
    def pinger():
        while True:
            try:
                if bridge.robot_ip:
                    if not bridge.ping(timeout=0.7):
                        with bridge.lock:
                            if bridge.connected and time.time() - bridge.last_pong > 6:
                                bridge.connected = False
            except Exception as exc:
                bridge.log.add("udp", f"ping failed: {exc}", "error")
            time.sleep(1.5)

    threading.Thread(target=pinger, daemon=True).start()

    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        print("\nstopping")
    finally:
        httpd.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
