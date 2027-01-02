#!/usr/bin/env python3
"""Protocol-accurate EGO One mock, for testing the bridge and dashboard offline.

It implements the same wire behaviour as firmware v0.9.0:
  - UDP 4210: PING -> "PONG EGO_ONE <ver> <ip> MIC=<0|1> SPK=<0|1> SEC=<0|1>"
  - UDP 4210: FACE / EMOTION / INTENSITY / GAZE / LEVEL / STATE / SCREEN / SECURITY ...
  - UDP 4210: a 1025-byte packet is a MEDIA frame (1 type byte + 1024-byte XBM)
  - optional pairing: first AUDIOHOST binds the sender; "AUTH <token> <cmd>" afterwards
  - optional pseudo-terminal that answers INFO/HELP/WIFI like the serial console

This is a test harness. The dashboard never ships it and never talks to it unless
you point it there yourself.

    python3 dashboard/tools/mock_robot.py --pty          # prints the pty path
    python3 dashboard/tools/mock_robot.py --port 4210 --verbose
"""

from __future__ import annotations

import argparse
import hashlib
import hmac
import json
import os
import socket
import sys
import threading
import time

VERSION = "1.6.0"
FACES = [
    "neutral", "happy", "very_happy", "excited", "delighted", "curious", "very_curious",
    "thinking", "deep_thinking", "listening", "attentive", "speaking", "whispering",
    "confused", "very_confused", "surprised", "shocked", "sad", "very_sad", "worried",
    "concerned", "sleepy", "very_sleepy", "waking_up", "focused", "determined", "playful",
    "mischievous", "shy", "proud", "love", "grateful", "relieved", "bored", "unimpressed",
    "annoyed", "angry", "furious", "suspicious", "skeptical", "embarrassed", "nervous",
    "scared", "tired", "calm", "serious", "silly", "laughing", "wink_left", "wink_right",
]
STATES = ["IDLE", "LISTENING", "THINKING", "SPEAKING", "FOCUS", "MUSIC", "OFFLINE", "ERROR"]
STATE_FACE = {
    "IDLE": "calm", "LISTENING": "listening", "THINKING": "thinking", "SPEAKING": "speaking",
    "FOCUS": "focused", "MUSIC": "happy", "OFFLINE": "concerned", "ERROR": "worried",
}


class MockRobot:
    def __init__(self, port=4210, token=None, host="127.0.0.1", verbose=False, log_path=None):
        self.port = port
        self.token = token or ""
        self.last_nonce = {}       # client id -> highest AUTH2 nonce, like the device
        self.boot_epoch = 1        # v1.7.0: the epoch every MAC is bound to
        self.host = host
        self.verbose = verbose
        self.log_path = log_path
        self.commands = []          # every raw line received, in order
        self.parsed_commands = []   # the command inside the AUTH envelope
        self.media_frames = []      # (type, bitmap) of frames that passed the tag check
        self.media_rejected = 0     # frames refused: bad tag, replay, or untagged 1.4.0
        self._media_counter = 0
        self.boot_id = int.from_bytes(os.urandom(4), "big")
        self.bound_host = None
        self.face = "curious"
        self.state = "BOOTING"
        self.intensity = 100
        self.screen = "FACE"
        self.mic = False
        self.spk = False
        self.sec = False
        self.sec_threshold = 10
        self.persona = "calm"
        self.timers = 0
        self.notify = ""
        self.sock = None
        self.thread = None
        self.running = False
        self.pty_master = None
        self.pty_path = None

    # ------------------------------------------------------------------ setup
    def start(self):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("0.0.0.0", self.port))
        self.sock.settimeout(0.2)
        self.running = True
        self.thread = threading.Thread(target=self._loop, daemon=True)
        self.thread.start()
        return self

    def start_pty(self):
        """Serial console emulation: answers INFO/HELP like the firmware."""
        master, slave = os.openpty()
        self.pty_master = master
        self.pty_path = os.ttyname(slave)
        os.set_blocking(master, False)
        threading.Thread(target=self._pty_loop, daemon=True).start()
        return self.pty_path

    def stop(self):
        self.running = False
        if self.sock:
            self.sock.close()
        if self.pty_master is not None:
            try:
                os.close(self.pty_master)
            except OSError:
                pass

    def _stream_tag(self, counter, payload):
        # counter || header || payload, where the header is the frame type for a
        # media frame and "sequence || count" for a speaker packet. Same rule as
        # firmware/ego_stream.cpp after review round two.
        key = hmac.new(self.token.encode(), self.boot_id.to_bytes(4, "big"),
                       hashlib.sha256).digest()
        return hmac.new(key, counter.to_bytes(4, "big") + bytes(payload),
                        hashlib.sha256).digest()[:16]

    # ------------------------------------------------------------------- loop
    def _note(self, line):
        self.commands.append(line)
        if self.verbose:
            print(f"[mock] {line}", flush=True)
        if self.log_path:
            with open(self.log_path, "a", encoding="utf-8") as fh:
                fh.write(line + "\n")

    def _loop(self):
        while self.running:
            try:
                data, addr = self.sock.recvfrom(4096)
            except socket.timeout:
                continue
            except OSError:
                break
            if len(data) == 1045:
                # v1.7.0: [type 1][counter 4][bitmap 1024][tag 16] (EGO-SEC-007)
                frame_type = data[0]
                counter = int.from_bytes(data[1:5], "big")
                bitmap = data[5:5 + 1024]
                tag = data[5 + 1024:]
                expected = self._stream_tag(counter, bytes([frame_type]) + bitmap)
                if self.token and hmac.compare_digest(tag, expected) and counter > self._media_counter:
                    self._media_counter = counter
                    self.media_frames.append((frame_type, bitmap))
                    self._note(f"MEDIA type={frame_type} bytes=1024 counter={counter}")
                    self.screen = "MEDIA"
                else:
                    self.media_rejected += 1
                    self._note("MEDIA rejected: bad tag or replay")
                continue
            if len(data) in (1025, 1037):
                self.media_rejected += 1
                self._note("MEDIA rejected: untagged 1.4.0 frame or an 8-byte v1.6.0 tag")
                continue
            line = data.decode("utf-8", "replace").strip()
            self._note(line)
            reply = self._handle(line, addr)
            if reply:
                self.sock.sendto(reply.encode("utf-8"), addr)

    def _handle(self, line, addr):
        authenticated = False
        if line.startswith("AUTH2 "):
            # v1.5.2: AUTH2 <client> <nonce> <hmac> <command>; no token on the wire.
            fields = line[6:].split(" ", 3)
            if len(fields) < 4 or not fields[1].isdigit():
                self._note("ERR malformed AUTH2")
                return None
            client, nonce, mac, command = fields[0], fields[1], fields[2], fields[3]
            if not client or len(client) > 8 or any(c not in "0123456789abcdef" for c in client):
                self._note("ERR bad client id")
                return None
            if nonce != str(int(nonce)) or len(nonce) > 10:
                self._note("ERR non-canonical nonce")
                return None
            if self.token:
                # v1.7.0 (EGO-SEC-008): the MAC covers the boot epoch, which the
                # mock advertises in its own PONG.
                expected = hmac.new(
                    self.token.encode(),
                    (client + " " + nonce + " " + str(self.boot_epoch) + " " + command).encode(),
                    hashlib.sha256).hexdigest()
                if not hmac.compare_digest(mac, expected):
                    self._note("ERR bad MAC")
                    return None
                floor = self.last_nonce.get(client, -1)
                if int(nonce) <= floor:
                    self._note("ERR replay")
                    return None
                self.last_nonce[client] = int(nonce)
            line = command
            authenticated = True
        elif line.startswith("AUTH "):
            # v1.5.1 envelope. The firmware refuses this on the network; the mock
            # keeps parsing it only so a test can prove the bridge no longer
            # sends it.
            self._note("ERR legacy AUTH envelope (removed in v1.5.2)")
            return None
        if authenticated or not self.token:
            self.parsed_commands.append(line)
        if line == "STATUS":
            # Not in firmware v0.9.0 yet: this is the proposed UDP telemetry shape
            # the bridge already understands, so the feature can be tested early.
            # Same shape as the firmware's STATUS reply (v1.1.0).
            return json.dumps({
                "fw": VERSION, "state": self.state, "face": self.face,
                "heap": 148512, "uptime_s": 42, "wifi": True, "ip": self.host,
                "mic": self.mic, "spk": self.spk, "battery": "unknown",
                "persona": self.persona, "timers": self.timers, "router": "idle",
                "ota": "idle", "ota_pending": False, "mdns": True, "rssi": -57,
                "host_last_seen_s": 1, "commands_ok": len(self.commands),
                "commands_rejected": 0, "mqtt": "off", "ws": "off",
            })
        if line == "PING":
            return (f"PONG EGO_ONE {VERSION} {self.host} "
                    f"MIC={1 if self.mic else 0} SPK={1 if self.spk else 0} "
                    f"SEC={1 if self.sec else 0} BOOT={self.boot_id:08x} "
                    f"EPOCH={self.boot_epoch}")
        # pairing model of v0.9.0
        if self.bound_host and addr[0] != self.bound_host and not line.startswith("PING"):
            return None
        if self.token and not authenticated and not line.startswith("AUDIOHOST "):
            self._note("ERR missing AUTH")
            return None
        if line.startswith("AUDIOHOST "):
            self.bound_host = addr[0]
            return None
        if line.startswith("FACE "):
            name = line[5:].strip()
            if name not in FACES:
                return None
            self.face = name
            return None
        if line.startswith("EMOTION "):
            parts = line.split()
            if len(parts) >= 2 and parts[1] in FACES:
                self.face = parts[1]
                if len(parts) > 2:
                    self.intensity = max(0, min(100, int(parts[2])))
            return None
        if line.startswith("INTENSITY "):
            self.intensity = max(0, min(100, int(line.split()[1])))
            return None
        if line.startswith("GAZE "):
            return None
        if line.startswith("LEVEL "):
            return None
        if line.startswith("STATE "):
            name = line[6:].strip()
            if name in STATES:
                self.state = name
                self.face = STATE_FACE.get(name, self.face)
            return None
        if line.startswith("SCREEN "):
            name = line[7:].strip()
            if name in ("FACE", "CLOCK", "STATUS", "MEDIA"):
                self.screen = name
            return None
        if line == "SECURITY ON":
            self.sec = True
            return None
        if line == "SECURITY OFF":
            self.sec = False
            return None
        if line.startswith("SECURITY THRESHOLD "):
            self.sec_threshold = int(line.split()[2])
            return None
        if line.startswith("TIMER "):
            rest = line[6:]
            if rest.startswith("ADD"):
                self.timers += 1
            elif rest.startswith("CLEAR"):
                self.timers = 0
            return None
        if line.startswith("PERSONA"):
            arg = line[8:].strip()
            if arg:
                self.persona = arg
            return None
        if line.startswith("MOOD ") or line.startswith("NOTIFY ") or line in ("SLEEP", "WAKE"):
            return None
        if line.startswith("PROVISION") or line.startswith("MDNS"):
            return None
        if line.startswith("MQTT") or line.startswith("OTA"):
            return None
        if line.startswith("ROUTER "):
            self._router(line[7:])
            return None
        if line in ("BLINK", "BLINK2"):
            self._note("gesture " + line)
            return None
        if line.startswith("WINK "):
            return None
        if line.startswith("EYES ") or line.startswith("SQUINT ") or line.startswith("MOUTH "):
            return None
        if line == "AUDIO START":
            self.mic = True
            return None
        if line == "AUDIO STOP":
            self.mic = False
            return None
        if line == "TTS START":
            self.spk = True
            return None
        if line == "TTS END" or line == "TTS ABORT":
            self.spk = False
            return None
        return None

    # -------------------------------------------------------------- serial side
    def _router(self, rest):
        """Minimal firmware-v1.1.0 router model, enough for bridge tests."""
        if not hasattr(self, "router"):
            self.router = {"status": "idle", "providers": [], "provider": None,
                           "model": None, "requests": 0, "reply": "", "deltas": 0}
        parts = rest.split(" ", 3)
        head = parts[0]
        if head == "ADD" and len(parts) >= 4:
            pid, model, needs_key, available = parts[1], parts[2], parts[3].split(" ")[0], ""
            self.router["providers"].append({"id": pid, "model": model, "needs_key": needs_key})
            if self.router["provider"] is None:
                self.router["provider"] = pid
                self.router["model"] = model
        elif head == "SELECT" and len(parts) >= 2:
            self.router["provider"] = parts[1]
            if len(parts) >= 3:
                self.router["model"] = parts[2]
        elif head == "ASK":
            self.router["status"] = "busy"
            self.router["requests"] += 1
            self.router["reply"] = rest[4:] if len(rest) > 4 else ""
        elif head == "DELTA":
            chunk = rest[6:] if len(rest) > 6 else ""
            if len(self.router["reply"]) + len(chunk) > 384:
                self._note("ERR delta rejected")
            else:
                self.router["reply"] += chunk
                self.router["deltas"] += 1
        elif head == "DONE":
            self.router["status"] = "idle"
        elif head == "ERROR":
            self.router["status"] = "error"
        elif head == "FAILOVER":
            ids = [p["id"] for p in self.router["providers"]]
            if ids:
                idx = ids.index(self.router["provider"]) if self.router["provider"] in ids else -1
                self.router["provider"] = ids[(idx + 1) % len(ids)]
        elif head == "STATUS":
            self._note("ROUTER STATUS " + json.dumps({
                "status": self.router["status"], "providers": len(self.router["providers"]),
                "provider": self.router["provider"], "model": self.router["model"],
                "requests": self.router["requests"],
            }))

    def _pty_loop(self):
        buf = b""
        while self.running and self.pty_master is not None:
            try:
                chunk = os.read(self.pty_master, 512)
            except (BlockingIOError, OSError):
                time.sleep(0.05)
                continue
            if not chunk:
                time.sleep(0.05)
                continue
            buf += chunk
            while b"\n" in buf:
                raw, buf = buf.split(b"\n", 1)
                line = raw.decode("utf-8", "replace").strip()
                if line:
                    self._note("serial: " + line)
                    self._serial_reply(line)

    def _write_serial(self, text):
        try:
            os.write(self.pty_master, (text + "\r\n").encode("utf-8"))
        except OSError:
            pass

    def _serial_reply(self, line):
        if line == "INFO":
            for k, v in [
                ("firmware", VERSION), ("state", self.state), ("screen", self.screen),
                ("expression", self.face), ("intensity", self.intensity),
                ("expression_count", len(FACES)),
                ("wifi", "CONNECTED"), ("ip", self.host), ("udp_port", 4210),
                ("speaker_port", 4211), ("mic", "STREAMING" if self.mic else "STOPPED"),
                ("audio_packets", 0), ("speaker", "PLAYING" if self.spk else "STOPPED"),
                ("unpaired_commands_dropped", 0), ("host_paired", "YES"),
                ("free_heap", 148512), ("uptime_ms", 42000),
                ("security_monitor", "ON" if self.sec else "OFF"),
                ("deauth_total", 0), ("disassoc_total", 0), ("security_alerts", 0),
                ("media_frame", "PLAYER" if self.media_frames else "NONE"),
                ("chip_target", "classic_esp32_with_internal_dac"),
            ]:
                self._write_serial(f"{k}={v}")
        elif line == "HELP":
            self._write_serial("FACE <name> | EMOTION <name> [0-100] | INTENSITY <0-100>")
        elif line.startswith("WIFI "):
            self._write_serial("OK Wi-Fi saved; connecting")
        elif line.startswith("FACE "):
            name = line[5:].strip()
            if name in FACES:
                self.face = name
                self._write_serial(f"[FACE] {name} intensity={self.intensity}")
            else:
                self._write_serial("ERR unknown expression")
        else:
            self._write_serial("ERR unknown command; send HELP")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=4210)
    ap.add_argument("--token", default=None)
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--pty", action="store_true", help="also expose a serial console on a pty")
    ap.add_argument("--log", default=None)
    ap.add_argument("--verbose", action="store_true")
    args = ap.parse_args()
    robot = MockRobot(args.port, args.token, args.host, args.verbose, args.log).start()
    print(f"mock EGO One on udp/{args.port}", flush=True)
    if args.pty:
        print(f"pty {robot.start_pty()}", flush=True)
    try:
        while True:
            time.sleep(1)
    except KeyboardInterrupt:
        robot.stop()


if __name__ == "__main__":
    main()
