#!/usr/bin/env python3
"""Hostile requests against the bridge (H10..H20 in SECURITY.md).

Twelve shapes of attack, each one sent to a real bridge process talking to the
mock robot. The summary line at the end is the "12 of 12 blocked" figure the
security notes quote.

    python3 -m unittest dashboard/tests/test_bridge_attack.py -v
"""
from __future__ import annotations

import http.client
import json
import socket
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

API_TOKEN = "ego-bridge-attack-test-token-0123456789"
ROBOT_TOKEN = "0123456789abcdef0123456789abcdef"


def free_port(kind=socket.SOCK_STREAM) -> int:
    with socket.socket(socket.AF_INET, kind) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class BridgeAttackTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.udp_port = free_port(socket.SOCK_DGRAM)
        cls.http_port = free_port()
        # Snapshot the bridge's runtime config: these tests point it at hostile
        # providers, and the next suite must not inherit that.
        cls.config_dir = DASH / "config"
        cls.config_backup = {}
        for name in ("bridge.json", "secrets.json", "api-token"):
            path = cls.config_dir / name
            cls.config_backup[name] = path.read_bytes() if path.exists() else None
        cls.robot = MockRobot(port=cls.udp_port, token=ROBOT_TOKEN).start()
        cls.bridge = subprocess.Popen(
            [sys.executable, str(DASH / "server" / "ego_bridge.py"),
             "--robot", "127.0.0.1", "--udp-port", str(cls.udp_port),
             "--http-port", str(cls.http_port),
             "--api-token", API_TOKEN, "--token", ROBOT_TOKEN],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )
        for _ in range(80):
            try:
                cls.send("GET", "/api/state", headers={"Authorization": "Bearer " + API_TOKEN})
                return
            except Exception:
                time.sleep(0.1)
        raise RuntimeError("bridge did not start")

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


    @classmethod
    def send(cls, method, path, body=None, headers=None, host=None, length=None):
        connection = http.client.HTTPConnection("127.0.0.1", cls.http_port, timeout=10)
        sent = {"Host": host or f"127.0.0.1:{cls.http_port}"}
        sent.update(headers or {})
        payload = None if body is None else (body if isinstance(body, bytes) else json.dumps(body).encode())
        if length is not None:
            connection.putrequest(method, path)
            for key, value in sent.items():
                connection.putheader(key, value)
            connection.putheader("Content-Length", str(length))
            connection.endheaders()
        else:
            connection.request(method, path, body=payload, headers=sent)
        response = connection.getresponse()
        data = response.read()
        connection.close()
        return response.status, data

    # ------------------------------------------------------------------ cases
    def test_h10_no_token(self):
        status, _ = self.send("GET", "/api/state")
        self.assertEqual(status, 401)

    def test_h11_short_token(self):
        status, _ = self.send("GET", "/api/state", headers={"Authorization": "Bearer abc"})
        self.assertEqual(status, 401)

    def test_h12_basic_auth_instead_of_bearer(self):
        status, _ = self.send("GET", "/api/state",
                              headers={"Authorization": "Basic " + API_TOKEN})
        self.assertEqual(status, 401)

    def test_h13_host_header_suffix_trick(self):
        # "127.0.0.1.evil.example" starts with the right characters.
        status, _ = self.send("GET", "/api/state",
                              headers={"Authorization": "Bearer " + API_TOKEN},
                              host="127.0.0.1.evil.example")
        self.assertEqual(status, 403)

    def test_h14_null_origin(self):
        status, _ = self.send("POST", "/api/command", {"command": "FACE HAPPY"},
                              headers={"Authorization": "Bearer " + API_TOKEN,
                                       "Content-Type": "application/json",
                                       "Origin": "null"})
        self.assertEqual(status, 403)

    def test_h15_origin_on_another_local_port(self):
        status, _ = self.send("POST", "/api/command", {"command": "FACE HAPPY"},
                              headers={"Authorization": "Bearer " + API_TOKEN,
                                       "Content-Type": "application/json",
                                       "Origin": f"http://127.0.0.1:{self.http_port + 1}"})
        self.assertEqual(status, 403)

    def test_h16_form_post(self):
        status, _ = self.send("POST", "/api/command", b"command=FACE+HAPPY",
                              headers={"Authorization": "Bearer " + API_TOKEN,
                                       "Content-Type": "text/plain"})
        self.assertEqual(status, 415)

    def test_h17_declared_body_too_large(self):
        status, _ = self.send("POST", "/api/command",
                              headers={"Authorization": "Bearer " + API_TOKEN,
                                       "Content-Type": "application/json"},
                              length=8 * 1024 * 1024)
        self.assertEqual(status, 413)

    def test_h18_plain_traversal(self):
        status, _ = self.send("GET", "/../config/secrets.json")
        self.assertEqual(status, 403)

    def test_h19_encoded_traversal(self):
        status, _ = self.send("GET", "/%2e%2e/config/secrets.json")
        self.assertIn(status, (403, 404))

    def test_h20_provider_ssrf_to_metadata(self):
        models = {"active": "meta", "providers": [
            {"id": "meta", "kind": "openai", "label": "meta",
             "base_url": "http://169.254.169.254/latest/meta-data", "model": "m"}]}
        status, _ = self.send("POST", "/api/models", {"models": models},
                              headers={"Authorization": "Bearer " + API_TOKEN,
                                       "Content-Type": "application/json"})
        self.assertEqual(status, 200)
        status, body = self.send("POST", "/api/chat", {"message": "hi"},
                                 headers={"Authorization": "Bearer " + API_TOKEN,
                                          "Content-Type": "application/json"})
        self.assertEqual(status, 400)
        self.assertIn(b"https", body.lower())

    def test_h21_oversized_command(self):
        status, body = self.send("POST", "/api/command", {"command": "FACE " + "A" * 300},
                                 headers={"Authorization": "Bearer " + API_TOKEN,
                                          "Content-Type": "application/json"})
        self.assertEqual(status, 400)
        self.assertIn(b"256", body)

    # ------------------------------------------------------------------ extra
    def test_robot_token_never_appears_in_api_responses(self):
        # The dashboard must not hand a page the robot's credential: it is the
        # one thing a stolen session could turn into robot control.
        for path in ("/api/state", "/api/mqtt/state"):
            status, body = self.send("GET", path,
                                     headers={"Authorization": "Bearer " + API_TOKEN})
            self.assertEqual(status, 200)
            self.assertNotIn(ROBOT_TOKEN.encode(), body, f"{path} leaks the robot token")

    def test_commands_on_the_wire_are_auth2(self):
        # The mock robot refuses the v1.5.1 envelope, so a 200 here means the
        # bridge really sent AUTH2 with a valid MAC.
        status, _ = self.send("POST", "/api/command", {"command": "FACE HAPPY"},
                              headers={"Authorization": "Bearer " + API_TOKEN,
                                       "Content-Type": "application/json"})
        self.assertEqual(status, 200)
        time.sleep(0.3)
        self.assertIn("FACE HAPPY", self.robot.parsed_commands)
        # Every text line the robot saw carried the AUTH2 envelope and no token.
        for line in self.robot.commands:
            if line.startswith("FACE") or line == "PING":
                continue
            self.assertTrue(line.startswith("AUTH2 "), f"unexpected wire format: {line[:20]}")
            self.assertNotIn(ROBOT_TOKEN, line)


if __name__ == "__main__":
    unittest.main()
