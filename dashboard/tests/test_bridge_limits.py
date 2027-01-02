"""test_bridge_limits.py — the bridge says no instead of growing (EGO-SEC-005).

Two ceilings, both reachable by anything that can talk to the bridge:

  * concurrent HTTP requests (BoundedHTTPServer): a request over the limit gets
    a 503, it is not queued;
  * open event streams (/api/events): the fifth gets a 429, so a page cannot
    hold a thread per stream.

The test drives the real server object rather than a mock, because the point is
that the socketserver plumbing honours the cap.
"""

import json
import os
import socket
import sys
import threading
import time
import unittest
import urllib.error
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(REPO, "dashboard", "server"))

import ego_bridge  # noqa: E402


def free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class BoundedServerTest(unittest.TestCase):
    def setUp(self):
        self.server = ego_bridge.BoundedHTTPServer(
            ("127.0.0.1", free_port()), ego_bridge.Handler, max_concurrent=2)
        self.port = self.server.server_address[1]
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()

    def tearDown(self):
        self.server.shutdown()
        self.server.server_close()

    def raw_get(self, timeout=2.0):
        sock = socket.create_connection(("127.0.0.1", self.port), timeout=timeout)
        sock.sendall(b"GET /api/state HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n")
        return sock

    def test_requests_over_the_cap_are_refused_not_queued(self):
        # Hold both slots with connections that never finish their request.
        held = [self.raw_get() for _ in range(2)]
        try:
            deadline = time.time() + 2
            while time.time() < deadline and self.server.refused == 0:
                sock = self.raw_get()
                data = b""
                try:
                    data = sock.recv(64)
                except OSError:
                    pass
                finally:
                    sock.close()
                if data.startswith(b"HTTP/1.1 503"):
                    break
                time.sleep(0.05)
            self.assertGreaterEqual(self.server.refused, 1)
        finally:
            for sock in held:
                sock.close()


class SubscriberCapTest(unittest.TestCase):
    def test_fifth_stream_is_refused(self):
        log = ego_bridge.Log()
        queues = [log.subscribe() for _ in range(ego_bridge.Log.MAX_SUBSCRIBERS)]
        self.assertTrue(all(q is not None for q in queues))
        self.assertIsNone(log.subscribe(), "the cap did not hold")
        log.unsubscribe(queues[0])
        self.assertIsNotNone(log.subscribe(), "a freed slot was not reused")


if __name__ == "__main__":
    unittest.main(verbosity=2)
