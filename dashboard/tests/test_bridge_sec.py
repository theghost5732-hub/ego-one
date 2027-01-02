#!/usr/bin/env python3
"""Bridge security tests (B1..B13 in SECURITY.md).

Starts the mock robot and the real bridge as a subprocess, then sends the
requests a hostile local process or a malicious web page would send. No network
access beyond 127.0.0.1, no hardware.

    python3 -m unittest dashboard/tests/test_bridge_sec.py -v
"""
from __future__ import annotations

import http.client
import json
import os
import socket
import stat
import subprocess
import sys
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DASH = ROOT / "dashboard"
sys.path.insert(0, str(DASH / "tools"))
sys.path.insert(0, str(DASH / "server"))

from mock_robot import MockRobot  # noqa: E402

API_TOKEN = "ego-bridge-sec-test-token-0123456789abcdef"
ROBOT_TOKEN = "0123456789abcdef0123456789abcdef"


def free_udp_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def free_tcp_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class BridgeSecurityTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.udp_port = free_udp_port()
        cls.http_port = free_tcp_port()
        # Snapshot the bridge's runtime config: these tests point it at hostile
        # providers, and the next suite must not inherit that.
        cls.config_dir = DASH / "config"
        cls.config_backup = {}
        for name in ("bridge.json", "secrets.json", "api-token"):
            path = cls.config_dir / name
            cls.config_backup[name] = path.read_bytes() if path.exists() else None
        cls.robot = MockRobot(port=cls.udp_port, token=ROBOT_TOKEN).start()
        # First-run path: no --api-token, so the bridge generates one and writes
        # it to config/api-token. B10 checks the mode of the file it wrote.
        token_file = DASH / "config" / "api-token"
        if token_file.exists():
            token_file.unlink()
        cls.bridge = subprocess.Popen(
            [sys.executable, str(DASH / "server" / "ego_bridge.py"),
             "--robot", "127.0.0.1", "--udp-port", str(cls.udp_port),
             "--http-port", str(cls.http_port),
             "--token", ROBOT_TOKEN],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )
        for _ in range(100):
            if token_file.exists() and token_file.read_text().strip():
                break
            time.sleep(0.05)
        cls.api_token = token_file.read_text().strip()
        for _ in range(80):
            try:
                cls.request("GET", "/api/state")
                return
            except Exception:
                time.sleep(0.1)
        raise RuntimeError("bridge did not start:\n" +
                           (cls.bridge.stdout.read() if cls.bridge.stdout else ""))

    @classmethod
    def tearDownClass(cls):
        cls.bridge.terminate()
        try:
            cls.bridge.wait(timeout=5)
        except subprocess.TimeoutExpired:
            cls.bridge.kill()
        cls.robot.stop()

        for name, data in getattr(cls, "config_backup", {}).items():
            path = cls.config_dir / name
            try:
                if data is None:
                    if path.exists():
                        path.unlink()
                else:
                    path.write_bytes(data)
            except OSError:
                pass


    # ------------------------------------------------------------------ helpers
    @classmethod
    def request(cls, method, path, body=None, headers=None, token="__default__"):
        if token == "__default__":
            token = cls.api_token
        """Raw HTTP so the test controls Host, Origin and Content-Type exactly."""
        connection = http.client.HTTPConnection("127.0.0.1", cls.http_port, timeout=10)
        sent = {"Host": f"127.0.0.1:{cls.http_port}"}
        if token is not None:
            sent["Authorization"] = "Bearer " + token
        if body is not None:
            sent["Content-Type"] = "application/json"
        sent.update(headers or {})
        payload = None if body is None else json.dumps(body).encode()
        connection.request(method, path, body=payload, headers=sent)
        response = connection.getresponse()
        data = response.read()
        connection.close()
        return response.status, data

    # -------------------------------------------------------------- B1 / B2
    def test_b1_token_required_on_every_api_call(self):
        status, _ = self.request("GET", "/api/state", token=None)
        self.assertEqual(status, 401)
        status, _ = self.request("GET", "/api/state", token="wrong-token-wrong-token")
        self.assertEqual(status, 401)
        status, _ = self.request("POST", "/api/command", {"command": "FACE HAPPY"}, token=None)
        self.assertEqual(status, 401)
        status, _ = self.request("GET", "/api/state")
        self.assertEqual(status, 200)

    def test_b2_events_stream_needs_a_ticket_not_the_token(self):
        # v1.7.0 (EGO-SEC-009): the API token is long-lived and must never appear
        # in a URL, so the stream takes a single-use ticket instead.
        connection = http.client.HTTPConnection("127.0.0.1", self.http_port, timeout=5)
        connection.request("GET", f"/api/events?token={self.api_token}",
                           headers={"Host": f"127.0.0.1:{self.http_port}"})
        response = connection.getresponse()
        self.assertEqual(response.status, 401)
        response.read()
        connection.close()

        status, body = self.request("POST", "/api/session", {})
        self.assertEqual(status, 200)
        ticket = json.loads(body)["ticket"]
        connection = http.client.HTTPConnection("127.0.0.1", self.http_port, timeout=5)
        connection.request("GET", f"/api/events?session={ticket}",
                           headers={"Host": f"127.0.0.1:{self.http_port}"})
        response = connection.getresponse()
        self.assertEqual(response.status, 200)
        self.assertIn("text/event-stream", response.getheader("Content-Type"))
        connection.close()

        # The ticket is single use: the same one again is refused.
        connection = http.client.HTTPConnection("127.0.0.1", self.http_port, timeout=5)
        connection.request("GET", f"/api/events?session={ticket}",
                           headers={"Host": f"127.0.0.1:{self.http_port}"})
        self.assertEqual(connection.getresponse().status, 401)
        connection.close()

    # ------------------------------------------------------------------- B3
    def test_b3_host_header_must_be_local(self):
        status, body = self.request("GET", "/api/state", headers={"Host": "evil.example"})
        self.assertEqual(status, 403)
        self.assertIn(b"host not allowed", body)

    # --------------------------------------------------------------- B4 / B5
    def test_b4_foreign_origin_is_refused_on_post(self):
        status, body = self.request("POST", "/api/command", {"command": "FACE HAPPY"},
                                    headers={"Origin": "http://evil.example"})
        self.assertEqual(status, 403)
        self.assertIn(b"origin not allowed", body)

    def test_b5_other_local_port_is_a_different_origin(self):
        # A different local web app is still a different origin.
        status, _ = self.request("POST", "/api/command", {"command": "FACE HAPPY"},
                                 headers={"Origin": f"http://127.0.0.1:{self.http_port + 1}"})
        self.assertEqual(status, 403)
        status, _ = self.request("POST", "/api/command", {"command": "FACE HAPPY"},
                                 headers={"Origin": f"http://127.0.0.1:{self.http_port}"})
        self.assertEqual(status, 200)

    # ------------------------------------------------------------------- B6
    def test_b6_post_requires_json_content_type(self):
        connection = http.client.HTTPConnection("127.0.0.1", self.http_port, timeout=5)
        connection.request("POST", "/api/command", body=b"command=FACE+HAPPY",
                           headers={"Host": f"127.0.0.1:{self.http_port}",
                                    "Authorization": "Bearer " + self.api_token,
                                    "Content-Type": "application/x-www-form-urlencoded"})
        response = connection.getresponse()
        self.assertEqual(response.status, 415)
        response.read()
        connection.close()

    # ------------------------------------------------------------------- B7
    def test_b7_oversized_body_is_refused_before_reading(self):
        connection = http.client.HTTPConnection("127.0.0.1", self.http_port, timeout=10)
        connection.putrequest("POST", "/api/command")
        connection.putheader("Host", f"127.0.0.1:{self.http_port}")
        connection.putheader("Authorization", "Bearer " + self.api_token)
        connection.putheader("Content-Type", "application/json")
        connection.putheader("Content-Length", str(1024 * 1024))
        connection.endheaders()
        # Promise a megabyte and send nothing: the bridge must answer 413 without
        # waiting for the body.
        response = connection.getresponse()
        self.assertEqual(response.status, 413)
        response.read()
        connection.close()

    # --------------------------------------------------------------- B8 / B9
    def _use_provider(self, base_url):
        """Point the bridge at a provider and try to use it. Returns the reply."""
        models = {"active": "probe", "providers": [
            {"id": "probe", "kind": "openai", "label": "probe",
             "base_url": base_url, "model": "m"}]}
        status, _ = self.request("POST", "/api/models", {"models": models})
        self.assertEqual(status, 200)
        return self.request("POST", "/api/chat", {"message": "hello"})

    def test_b8_provider_must_be_https_or_loopback(self):
        status, body = self._use_provider("http://evil.example/v1")
        self.assertEqual(status, 400)
        self.assertIn(b"https", body.lower())

    def test_b9_provider_host_allowlist(self):
        status, body = self._use_provider("https://not-allowed.example/v1")
        self.assertEqual(status, 400)
        self.assertIn(b"not allowed", body)

    # ------------------------------------------------------------------ B10
    def test_b10_token_files_are_owner_only(self):
        config = DASH / "config"
        api_token = config / "api-token"
        secrets = config / "secrets.json"
        self.assertTrue(api_token.exists(), "api-token file was not written")
        self.assertTrue(secrets.exists(), "secrets file was not written")
        # Some filesystems (a network or FUSE mount that forces 0755) cannot
        # express 0600. Detect that instead of reporting a false pass or a false
        # failure: on a normal filesystem this test enforces the mode.
        probe = config / ".mode-probe"
        probe.write_text("x")
        os.chmod(probe, 0o600)
        honours_modes = stat.S_IMODE(os.stat(probe).st_mode) == 0o600
        probe.unlink()
        if not honours_modes:
            self.skipTest("this filesystem ignores chmod; run the mode check on a normal checkout")
        for path in (api_token, secrets):
            mode = stat.S_IMODE(os.stat(path).st_mode)
            self.assertEqual(mode & 0o077, 0, f"{path.name} is readable by others: {oct(mode)}")

    # ------------------------------------------------------------------ B11
    def test_b11_robot_token_lives_in_secrets_not_config(self):
        config = DASH / "config"
        secrets = json.loads((config / "secrets.json").read_text())
        self.assertEqual(secrets.get("robot_token"), ROBOT_TOKEN)
        bridge_json = config / "bridge.json"
        if bridge_json.exists():
            self.assertNotIn(ROBOT_TOKEN, bridge_json.read_text())

    # ------------------------------------------------------------------ B12
    def test_b12_serial_only_endpoint_without_serial(self):
        status, body = self.request("POST", "/api/serial/command", {"command": "WIFI x|12345678"})
        self.assertEqual(status, 409)
        self.assertIn(b"serial", body)

    # ------------------------------------------------------------------ B14
    def test_b14_browser_provider_without_a_browser_fails_cleanly(self):
        # The no-API-key path names a DevTools port. When no Chrome is there the
        # bridge must say so, not hang and not pretend it answered.
        models = {"active": "web", "providers": [
            {"id": "web", "kind": "browser", "profile": "generic", "debug_port": 9}]}
        status, _ = self.request("POST", "/api/models", {"models": models})
        self.assertEqual(status, 200)
        started = time.time()
        status, body = self.request("POST", "/api/chat", {"message": "hello"})
        self.assertEqual(status, 400)
        self.assertIn(b"browser provider unavailable", body)
        self.assertLess(time.time() - started, 20)

    def test_b14b_browser_provider_probe_reports_the_port(self):
        models = {"active": "web", "providers": [
            {"id": "web", "kind": "browser", "profile": "generic", "debug_port": 9}]}
        self.request("POST", "/api/models", {"models": models})
        status, body = self.request("POST", "/api/models/probe", {"id": "web"})
        self.assertEqual(status, 200)
        payload = json.loads(body)
        self.assertFalse(payload["probe"]["ok"])
        self.assertEqual(payload["probe"]["transport"], "browser")
        self.assertIn("9", str(payload["probe"]["debug_port"]))

    # ------------------------------------------------------------------ B13
    def test_b13_unknown_api_and_traversal(self):
        status, _ = self.request("GET", "/api/does-not-exist")
        self.assertEqual(status, 404)
        status, body = self.request("GET", "/../../etc/passwd")
        self.assertEqual(status, 403)
        self.assertIn(b"bad path", body)


if __name__ == "__main__":
    unittest.main()
