"""test_link_tls.py — the TLS control link really is mutually authenticated,
bounded, and framed the way the firmware expects.

This starts the real server from dashboard/server/link_tls.py on a loopback port
with certificates from dashboard/tools/gen_link_certs.py, then connects to it as
the robot would. It is the test that makes "commands and control over TLS"
(EGO-SEC-004) a fact rather than a claim:

  * a client with the device certificate connects, sends a command line and gets
    an answer back;
  * a client with no certificate is refused during the handshake;
  * a client signed by a different CA is refused;
  * a line longer than the 192-byte ceiling is dropped, not truncated;
  * a device that floods lines is disconnected;
  * the connection cap refuses the fifth device instead of growing.
"""

import os
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(REPO, "dashboard", "server"))

import link_tls  # noqa: E402


def make_certs(directory, device_id="ego-one-01"):
    script = os.path.join(REPO, "dashboard", "tools", "gen_link_certs.py")
    result = subprocess.run(
        [sys.executable, script, "--out", directory, "--device-id", device_id, "--force"],
        capture_output=True, text=True,
    )
    if result.returncode != 0:
        raise RuntimeError(result.stdout + result.stderr)
    return directory


def client_context(directory, cert="device.pem", key="device-key.pem", ca="ca.pem"):
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    context.load_verify_locations(cafile=os.path.join(directory, ca))
    if cert:
        context.load_cert_chain(os.path.join(directory, cert), os.path.join(directory, key))
    context.check_hostname = False
    return context


class LinkServerTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.directory = tempfile.mkdtemp(prefix="ego-link-")
        make_certs(cls.directory)
        cls.received = []
        cls.events = []
        cls.server = link_tls.LinkServer(
            "127.0.0.1", 0,
            os.path.join(cls.directory, "ca.pem"),
            os.path.join(cls.directory, "host.pem"),
            os.path.join(cls.directory, "host-key.pem"),
            on_line=lambda connection, line: cls._on_line(connection, line),
            on_connect=lambda connection: cls.events.append(("connect", connection.peer_name)),
            on_disconnect=lambda connection: cls.events.append(("disconnect", connection.peer_name)),
            max_connections=2,
        )
        cls.server.start()

    @classmethod
    def _on_line(cls, connection, line):
        cls.received.append(line)
        if line.startswith("PING"):
            connection.send("PONG " + line[5:])

    @classmethod
    def tearDownClass(cls):
        cls.server.stop()

    def connect(self, context):
        raw = socket.create_connection(("127.0.0.1", self.server.port), timeout=5)
        return context.wrap_socket(raw)

    def test_device_certificate_connects_and_gets_a_reply(self):
        tls = self.connect(client_context(self.directory))
        try:
            tls.sendall(b"PING 1\n")
            data = tls.recv(64)
            self.assertTrue(data.startswith(b"PONG 1"), data)
        finally:
            tls.close()
        self.assertIn("ego-one-01", [name for kind, name in self.events if kind == "connect"])
        self.assertIn("PING 1", self.received)

    def test_client_without_a_certificate_is_refused(self):
        context = client_context(self.directory, cert=None)
        with self.assertRaises((ssl.SSLError, OSError)):
            tls = self.connect(context)
            tls.sendall(b"PING 2\n")
            tls.recv(64)

    def test_client_from_another_ca_is_refused(self):
        other = tempfile.mkdtemp(prefix="ego-link-other-")
        make_certs(other, device_id="intruder")
        context = client_context(other)
        with self.assertRaises((ssl.SSLError, OSError)):
            tls = self.connect(context)
            tls.sendall(b"PING 3\n")
            tls.recv(64)

    def test_plain_tcp_is_not_accepted(self):
        # A plain TCP client is not a TLS client: the handshake fails and the
        # server closes. TLS alert bytes on the way out are expected; a command
        # answer (PONG, OK, JSON) is not.
        raw = socket.create_connection(("127.0.0.1", self.server.port), timeout=5)
        raw.sendall(b"AUTH2 b1 1 " + b"0" * 64 + b" PING\n")
        raw.settimeout(3)
        payload = b""
        try:
            payload = raw.recv(64)
        except (ConnectionError, OSError, ssl.SSLError):
            payload = b""
        finally:
            raw.close()
        for marker in (b"PONG", b"OK ", b"\"ok\""):
            self.assertNotIn(marker, payload)

    def test_overlong_line_is_dropped(self):
        tls = self.connect(client_context(self.directory))
        try:
            tls.sendall(b"A" * 400 + b"\n")
            tls.sendall(b"PING 4\n")
            tls.settimeout(5)
            data = tls.recv(64)
            self.assertTrue(data.startswith(b"PONG 4"), data)
        finally:
            tls.close()
        self.assertFalse(any(line.startswith("AAAA") for line in self.received))

    def test_flooding_client_is_disconnected(self):
        tls = self.connect(client_context(self.directory))
        try:
            tls.settimeout(3)
            payload = b"PING flood\n" * 200
            try:
                tls.sendall(payload)
            except OSError:
                pass
            deadline = time.time() + 3
            closed = False
            while time.time() < deadline:
                try:
                    if not tls.recv(4096):
                        closed = True
                        break
                except (ssl.SSLError, OSError):
                    closed = True
                    break
            self.assertTrue(closed, "the server kept a flooding client")
        finally:
            tls.close()

    def test_connection_cap(self):
        contexts = [client_context(self.directory) for _ in range(3)]
        first = self.connect(contexts[0])
        second = self.connect(contexts[1])
        try:
            deadline = time.time() + 2
            while time.time() < deadline and len(self.server.connections()) < 2:
                time.sleep(0.05)
            third = socket.create_connection(("127.0.0.1", self.server.port), timeout=5)
            try:
                with self.assertRaises((ssl.SSLError, OSError, ConnectionResetError)):
                    wrapped = contexts[2].wrap_socket(third)
                    wrapped.recv(8)
            finally:
                try:
                    third.close()
                except OSError:
                    pass
            self.assertGreaterEqual(self.server.rejected_connections, 1)
        finally:
            first.close()
            second.close()


if __name__ == "__main__":
    unittest.main(verbosity=2)
