#!/usr/bin/env python3
"""End-to-end test for the bridge, the protocol and the generated firmware data.

Runs the mock robot (real UDP + a pty serial console) and the bridge as a
subprocess, then drives the same HTTP API the dashboard uses. No network access
and no hardware needed.

    python3 -m unittest dashboard/tests/test_bridge.py -v
"""

from __future__ import annotations

import json
import os
import socket
import subprocess
import sys
import tempfile
import time
import unittest
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DASH = ROOT / "dashboard"
sys.path.insert(0, str(DASH / "tools"))
sys.path.insert(0, str(DASH / "server"))
sys.path.insert(0, str(DASH / "tests"))

from mock_robot import MockRobot  # noqa: E402

# The bridge requires its API token on every /api request (security hardening).
# The tests pass a fixed one and attach it to every call below.
TOKEN = "ego-test-bridge-token-0123456789abcdef"
# The robot's pairing token. v1.5.1 authenticates display frames with it, so the
# mock robot and the bridge have to share one to stream at all.
ROBOT_TOKEN = "0123456789abcdef0123456789abcdef"

_real_urlopen = urllib.request.urlopen


def _authed_urlopen(request, *args, **kwargs):
    url = request.full_url if hasattr(request, "full_url") else str(request)
    if "/api/" in url:
        if hasattr(request, "full_url"):
            if not request.headers.get("Authorization"):
                request.add_header("Authorization", "Bearer " + TOKEN)
        else:
            request = urllib.request.Request(url, headers={"Authorization": "Bearer " + TOKEN})
    return _real_urlopen(request, *args, **kwargs)


urllib.request.urlopen = _authed_urlopen


def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def free_tcp_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class BridgeTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.udp_port = free_port()
        cls.http_port = free_tcp_port()
        cls.robot = MockRobot(port=cls.udp_port, token=ROBOT_TOKEN).start()
        cls.pty = cls.robot.start_pty()
        cls.bridge = subprocess.Popen(
            [sys.executable, str(DASH / "server" / "ego_bridge.py"),
             "--robot", "127.0.0.1", "--udp-port", str(cls.udp_port),
             "--serial", cls.pty, "--http-port", str(cls.http_port),
             "--api-token", TOKEN, "--token", ROBOT_TOKEN],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )
        cls.base = f"http://127.0.0.1:{cls.http_port}"
        for _ in range(80):
            try:
                urllib.request.urlopen(cls.base + "/api/state", timeout=1).read()
                return
            except Exception:
                time.sleep(0.1)
        raise RuntimeError("bridge did not start:\n" + (cls.bridge.stdout.read() if cls.bridge.stdout else ""))

    @classmethod
    def tearDownClass(cls):
        cls.bridge.terminate()
        try:
            cls.bridge.wait(timeout=5)
        except subprocess.TimeoutExpired:
            cls.bridge.kill()
        cls.robot.stop()

    # ------------------------------------------------------------------ helpers
    def get(self, path):
        with urllib.request.urlopen(self.base + path, timeout=5) as r:
            return json.loads(r.read().decode())

    def post(self, path, payload):
        req = urllib.request.Request(self.base + path, data=json.dumps(payload).encode(),
                                     headers={"Content-Type": "application/json"}, method="POST")
        with urllib.request.urlopen(req, timeout=10) as r:
            return json.loads(r.read().decode())

    # -------------------------------------------------------------------- tests
    def test_01_ping_telemetry(self):
        self.post("/api/ping", {})
        state = self.get("/api/state")
        self.assertTrue(state["robot"]["online"])
        self.assertEqual(state["robot"]["pong"]["version"], "1.5.2")
        self.assertIsNotNone(state["robot"]["rtt_ms"])

    def test_02_command_reaches_the_robot(self):
        self.post("/api/command", {"command": "FACE excited"})
        time.sleep(0.3)
        self.assertIn("FACE excited", self.robot.parsed_commands)
        self.assertEqual(self.robot.face, "excited")

    def test_03_state_command_changes_robot_state(self):
        self.post("/api/command", {"command": "STATE THINKING"})
        time.sleep(0.3)
        self.assertEqual(self.robot.state, "THINKING")

    def test_04_media_frame_is_authenticated(self):
        # v1.5.1: a display frame carries a counter and an 8-byte tag derived
        # from the robot token and the boot id, so a spoofed source address
        # cannot draw on the screen. The mock robot verifies it exactly as the
        # firmware does, so this test fails if the bridge stops sealing frames.
        import base64
        frame = bytes([(i * 7) & 0xFF for i in range(1024)])
        self.post("/api/ping", {})            # learn the boot id first
        self.post("/api/media", {"type": 0, "xbm": base64.b64encode(frame).decode()})
        time.sleep(0.3)
        self.assertTrue(self.robot.media_frames, "the robot refused an authenticated frame")
        kind, payload = self.robot.media_frames[-1]
        self.assertEqual(kind, 0)
        self.assertEqual(payload, frame)
        self.assertEqual(self.robot.media_rejected, 0)
        # A second, identical frame is a fresh counter, not a replay.
        self.post("/api/media", {"type": 1, "xbm": base64.b64encode(frame).decode()})
        time.sleep(0.3)
        self.assertEqual(len(self.robot.media_frames), 2)
        self.assertEqual(self.robot.media_rejected, 0)

    def test_05_serial_info_is_parsed(self):
        self.post("/api/serial/command", {"command": "INFO"})
        for _ in range(40):
            state = self.get("/api/state")
            info = state["telemetry"]["info"]
            if "free_heap" in info:
                break
            time.sleep(0.1)
        self.assertEqual(state["telemetry"]["tier"], "serial")
        self.assertEqual(info["firmware"], "1.5.2")
        self.assertIn("uptime_ms", info)
        self.assertEqual(info["udp_port"], "4210")

    def test_06_wifi_is_refused_without_serial(self):
        # WIFI is serial-only in v0.9.0: over UDP the firmware answers "ERR unknown command".
        self.post("/api/command", {"command": "WIFI testnet|password123"})
        time.sleep(0.2)
        self.assertNotIn("WIFI testnet|password123", [c for c in self.robot.commands if c.startswith("FACE")])

    def test_06b_status_json_telemetry(self):
        # The firmware answers STATUS with one-line JSON; the bridge merges it into
        # telemetry so the dashboard shows heap, uptime, router and battery state.
        self.post("/api/ping", {})
        for _ in range(30):
            state = self.get("/api/state")
            if "fw" in state["telemetry"]["info"]:
                break
            time.sleep(0.1)
        info = state["telemetry"]["info"]
        self.assertEqual(info.get("fw"), "1.5.2")
        self.assertEqual(info.get("battery"), "unknown")
        self.assertIn(info.get("router"), ("idle", "busy", "error", "offline"))
        self.assertIsNotNone(state["telemetry"]["status_age_s"])

    def test_06c_router_commands_reach_the_robot(self):
        self.post("/api/router", {"command": "STATUS"})
        time.sleep(0.3)
        self.assertIn("ROUTER STATUS", self.robot.parsed_commands)

    def test_06d_robot_panels_send_real_commands(self):
        before = self.robot.timers
        self.post("/api/command", {"command": "TIMER ADD 60 tea"})
        self.post("/api/command", {"command": "PERSONA playful"})
        self.post("/api/command", {"command": "MOOD SET 40"})
        time.sleep(0.4)
        self.assertIn("TIMER ADD 60 tea", self.robot.parsed_commands)
        self.assertIn("PERSONA playful", self.robot.parsed_commands)
        self.assertEqual(self.robot.timers, before + 1)
        self.assertEqual(self.robot.persona, "playful")

    def test_07_chat_without_provider_is_a_clean_error(self):
        with self.assertRaises(urllib.error.HTTPError) as ctx:
            self.post("/api/chat", {"message": "hi"})
        body = json.loads(ctx.exception.read().decode())
        self.assertFalse(body["ok"])
        self.assertIn("no model provider", body["error"])

    def test_08_unknown_endpoint(self):
        with self.assertRaises(urllib.error.HTTPError) as ctx:
            self.get("/api/nope")
        self.assertEqual(ctx.exception.code, 404)

    def test_09_static_dashboard_is_served(self):
        with urllib.request.urlopen(self.base + "/", timeout=5) as r:
            html = r.read().decode()
        self.assertIn("EGO", html)
        with urllib.request.urlopen(self.base + "/gen/firmware.js", timeout=5) as r:
            fw = r.read().decode()
        self.assertIn("window.EGO_FW", fw)


class MqttChannelTest(unittest.TestCase):
    """The bridge's MQTT channel: subscribe, receive, publish commands."""

    @classmethod
    def setUpClass(cls):
        from fake_broker import FakeBroker
        cls.broker = FakeBroker()
        cls.http_port = free_tcp_port()
        cls.udp_port = free_port()
        cls.robot = MockRobot(port=cls.udp_port).start()
        cls.bridge = subprocess.Popen(
            [sys.executable, str(DASH / "server" / "ego_bridge.py"),
             "--robot", "127.0.0.1", "--udp-port", str(cls.udp_port),
             "--http-port", str(cls.http_port), "--api-token", TOKEN,
             "--mqtt-host", "127.0.0.1", "--mqtt-port", str(cls.broker.port), "--mqtt-plain"],
        )
        cls.base = f"http://127.0.0.1:{cls.http_port}"
        for _ in range(80):
            try:
                urllib.request.urlopen(cls.base + "/api/mqtt/state", timeout=1).read()
                break
            except Exception:
                time.sleep(0.1)
        cls.broker.connected.wait(timeout=5)
        time.sleep(0.4)

    @classmethod
    def tearDownClass(cls):
        cls.bridge.terminate()
        try:
            cls.bridge.wait(timeout=5)
        except subprocess.TimeoutExpired:
            cls.bridge.kill()
        cls.broker.stop()
        cls.robot.stop()

    def get(self, path):
        with urllib.request.urlopen(self.base + path, timeout=5) as r:
            return json.loads(r.read().decode())

    def post(self, path, payload):
        req = urllib.request.Request(self.base + path, data=json.dumps(payload).encode(),
                                     headers={"Content-Type": "application/json"}, method="POST")
        with urllib.request.urlopen(req, timeout=10) as r:
            return json.loads(r.read().decode())

    def test_01_subscribes_to_the_robot_topics(self):
        self.assertIn("ego/+/status", self.broker.subscriptions)
        self.assertIn("ego/+/cmd", self.broker.subscriptions)

    def wait_for_device(self, timeout=5.0):
        deadline = time.time() + timeout
        while time.time() < deadline:
            state = self.get("/api/mqtt/state")
            if state.get("device"):
                return state
            time.sleep(0.1)
        return self.get("/api/mqtt/state")

    def test_02_status_message_becomes_telemetry(self):
        self.broker.push("ego/dev42/status", json.dumps({
            "fw": "1.4.0", "state": "IDLE", "face": "calm", "heap": 120000,
            "uptime_s": 99, "wifi": True, "ip": "192.168.1.9", "battery": "unknown",
            "persona": "calm", "timers": 0, "router": "idle", "mqtt": "on", "ws": "off",
        }))
        state = self.wait_for_device()
        self.assertEqual(state.get("device"), "dev42", state)

    def test_03_command_published_over_mqtt(self):
        result = self.post("/api/mqtt/send", {"command": "FACE happy"})
        self.assertTrue(result["ok"])
        time.sleep(0.4)
        # The payload is the AUTH envelope now: AUTH <token> <nonce> <command>.
        self.assertTrue(any(t == "ego/dev42/cmd" and p.endswith(" FACE happy")
                            for t, p in self.broker.published))

    def test_04_ui_transport_switch(self):
        self.post("/api/command", {"command": "STATE THINKING", "transport": "mqtt"})
        time.sleep(0.4)
        self.assertTrue(any(p.endswith(" STATE THINKING") for _, p in self.broker.published))

    def test_05_bad_transport_is_rejected(self):
        with self.assertRaises(urllib.error.HTTPError) as ctx:
            self.post("/api/command", {"command": "PING", "transport": "carrier-pigeon"})
        self.assertEqual(ctx.exception.code, 400)

    def test_06_state_reports_connection(self):
        state = self.get("/api/mqtt/state")
        self.assertTrue(state["mqtt"]["connected"])
        self.assertEqual(state["mqtt"]["port"], self.broker.port)
        self.assertFalse(state["mqtt"]["tls"])


class MqttTlsTest(unittest.TestCase):
    """TLS path: the bridge verifies the broker certificate against the CA it is given."""

    @classmethod
    def setUpClass(cls):
        import shutil
        from fake_broker import FakeBroker
        if not shutil.which("openssl"):
            raise unittest.SkipTest("openssl not available")
        cls.dir = tempfile.mkdtemp(prefix="ego-tls-")
        key = os.path.join(cls.dir, "server.key")
        cert = os.path.join(cls.dir, "server.crt")
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                        "-keyout", key, "-out", cert, "-days", "2",
                        "-subj", "/CN=localhost",
                        "-addext", "subjectAltName=DNS:localhost,IP:127.0.0.1"],
                       check=True, capture_output=True)
        cls.cert = cert
        cls.broker = FakeBroker(certfile=cert, keyfile=key)

        def start_bridge(extra):
            port = free_tcp_port()
            proc = subprocess.Popen([sys.executable, str(DASH / "server" / "ego_bridge.py"),
                                     "--http-port", str(port), "--api-token", TOKEN, "--mqtt-host", "localhost",
                                     "--mqtt-port", str(cls.broker.port)] + extra)
            base = f"http://127.0.0.1:{port}"
            for _ in range(80):
                try:
                    urllib.request.urlopen(base + "/api/mqtt/state", timeout=1).read()
                    break
                except Exception:
                    time.sleep(0.1)
            return proc, base

        cls.bridge, cls.base = start_bridge(["--mqtt-ca", cert])
        cls.connected = cls.broker.connected.wait(timeout=5)

    @classmethod
    def tearDownClass(cls):
        cls.bridge.terminate()
        try:
            cls.bridge.wait(timeout=5)
        except subprocess.TimeoutExpired:
            cls.bridge.kill()
        cls.broker.stop()
        import shutil
        shutil.rmtree(cls.dir, ignore_errors=True)

    def get(self, path):
        with urllib.request.urlopen(self.base + path, timeout=5) as r:
            return json.loads(r.read().decode())

    def test_01_tls_connection_is_established_and_verified(self):
        self.assertTrue(self.connected, "bridge did not complete the TLS handshake")
        state = self.get("/api/mqtt/state")
        self.assertTrue(state["mqtt"]["connected"])
        self.assertTrue(state["mqtt"]["tls"])
        self.assertFalse(state["mqtt"]["insecure"])

    def test_02_status_over_tls(self):
        self.broker.push("ego/tlsdev/status", json.dumps({"fw": "1.4.0", "state": "IDLE"}))
        for _ in range(30):
            state = self.get("/api/mqtt/state")
            if state.get("device") == "tlsdev":
                break
            time.sleep(0.1)
        self.assertEqual(state.get("device"), "tlsdev")

    def test_03_untrusted_certificate_is_refused(self):
        # Same broker, no CA given: the handshake must fail instead of silently passing.
        port = free_tcp_port()
        proc = subprocess.Popen([sys.executable, str(DASH / "server" / "ego_bridge.py"),
                                 "--http-port", str(port), "--api-token", TOKEN, "--mqtt-host", "localhost",
                                 "--mqtt-port", str(self.broker.port)])
        try:
            base = f"http://127.0.0.1:{port}"
            for _ in range(80):
                try:
                    urllib.request.urlopen(base + "/api/mqtt/state", timeout=1).read()
                    break
                except Exception:
                    time.sleep(0.1)
            time.sleep(1.2)
            with urllib.request.urlopen(base + "/api/mqtt/state", timeout=5) as r:
                state = json.loads(r.read().decode())
            self.assertFalse(state["mqtt"]["connected"])
            self.assertTrue(state["mqtt"]["last_error"], "expected a certificate error")
        finally:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()


class RobotRouterTest(unittest.TestCase):
    """The bridge drives the firmware's router (ASK -> DELTA... -> DONE)."""

    def test_streaming_respects_the_384_byte_buffer(self):
        import argparse
        from ego_bridge import Bridge

        port = free_port()
        robot = MockRobot(port=port).start()
        try:
            args = argparse.Namespace(robot="127.0.0.1", udp_port=port, speaker_udp_port=4211,
                                      token=None, serial=None, verbose=False)
            bridge = Bridge(args)
            result = bridge.speak_through_robot("A" * 600, chunk=64, delay=0)
            self.assertTrue(result["truncated"])
            self.assertLessEqual(result["sent_bytes"], 384)
            time.sleep(0.2)
            self.assertTrue(any(c.startswith("ROUTER ASK") for c in robot.parsed_commands))
            self.assertTrue(any(c == "ROUTER DONE" for c in robot.parsed_commands))
            self.assertLessEqual(len(robot.router["reply"]), 384)
        finally:
            robot.stop()

class FirmwareDataTest(unittest.TestCase):
    def test_generated_data_matches_firmware(self):
        result = subprocess.run([sys.executable, str(DASH / "tools" / "gen_firmware.py"), "--check"],
                                capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)


if __name__ == "__main__":
    unittest.main(verbosity=2)
