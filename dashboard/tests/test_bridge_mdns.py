#!/usr/bin/env python3
"""mDNS discovery tests for the bridge (S44).

The firmware advertises `_ego._tcp.local` with an `id` TXT record; the bridge
queries that name. These tests cover the DNS codec on hand-built packets and the
query/answer loop against a fake responder on loopback, so no multicast and no
robot are needed.

    python3 -m unittest dashboard/tests/test_bridge_mdns.py -v
"""
from __future__ import annotations

import socket
import sys
import threading
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "dashboard" / "server"))

import ego_bridge  # noqa: E402


def encode_name(name):
    out = b""
    for label in name.rstrip(".").split("."):
        out += bytes([len(label)]) + label.encode()
    return out + b"\x00"


def response(records):
    """A DNS response carrying `records` as answers.

    Each record is (name, type, rdata_bytes). Names inside rdata are given as
    ('name', 'x.local') so they are encoded rather than copied.
    """
    body = b""
    for name, rtype, rdata in records:
        body += encode_name(name)
        body += rtype.to_bytes(2, "big") + (1).to_bytes(2, "big") + (120).to_bytes(4, "big")
        if isinstance(rdata, tuple):
            rdata = encode_name(rdata[1])
        body += len(rdata).to_bytes(2, "big") + rdata
    header = (0).to_bytes(2, "big") + (0x8400).to_bytes(2, "big")
    header += (0).to_bytes(2, "big") + len(records).to_bytes(2, "big")
    header += (0).to_bytes(2, "big") + (0).to_bytes(2, "big")
    return header + body


class QueryTest(unittest.TestCase):
    def test_query_asks_for_the_ego_service(self):
        packet = ego_bridge.build_mdns_query()
        # Header: standard query, one question, no answers.
        self.assertEqual(int.from_bytes(packet[4:6], "big"), 1)
        self.assertEqual(int.from_bytes(packet[6:8], "big"), 0)
        self.assertIn(b"_ego", packet)
        self.assertIn(b"_tcp", packet)
        self.assertIn(b"local", packet)
        # Type PTR (12), class IN with the unicast-response bit.
        self.assertEqual(packet[-4:-2], (12).to_bytes(2, "big"))
        self.assertEqual(packet[-2:], (0x8001).to_bytes(2, "big"))


class ParseTest(unittest.TestCase):
    def test_srv_and_a_records_give_name_ip_port(self):
        packet = response([
            ("_ego._tcp.local", 12, ("name", "ego-one._ego._tcp.local")),
            ("ego-one._ego._tcp.local", 33, b"\x00\x00\x00\x00" + (4210).to_bytes(2, "big")
             + encode_name("ego-one.local")),
            ("ego-one.local", 1, bytes([192, 168, 1, 50])),
        ])
        hosts = ego_bridge.parse_mdns_response(packet)
        self.assertEqual(len(hosts), 1)
        self.assertEqual(hosts[0]["name"], "ego-one.local")
        self.assertEqual(hosts[0]["ip"], "192.168.1.50")
        self.assertEqual(hosts[0]["port"], 4210)

    def test_compressed_names_are_followed(self):
        # A real responder compresses the SRV target back into the question
        # name; the parser must follow the pointer instead of giving up.
        target = encode_name("ego-one.local")
        packet = response([
            ("ego-one.local", 1, bytes([10, 0, 0, 7])),
            ("ego-one.local", 33, b"\x00\x00\x00\x00" + (4210).to_bytes(2, "big") + target),
        ])
        hosts = ego_bridge.parse_mdns_response(packet)
        self.assertTrue(any(h["ip"] == "10.0.0.7" for h in hosts))

    def test_address_without_srv_still_counts(self):
        packet = response([("ego-one.local", 1, bytes([192, 168, 1, 51]))])
        hosts = ego_bridge.parse_mdns_response(packet)
        self.assertEqual(hosts[0]["ip"], "192.168.1.51")
        self.assertIsNone(hosts[0]["port"])

    def test_garbage_does_not_raise(self):
        for blob in (b"", b"\x00", b"\xff" * 11, bytes(range(40)), b"\x00" * 200):
            self.assertEqual(ego_bridge.parse_mdns_response(blob), [])

    def test_truncated_record_does_not_raise(self):
        good = response([("ego-one.local", 1, bytes([192, 168, 1, 52]))])
        self.assertEqual(len(ego_bridge.parse_mdns_response(good[:len(good) - 2])), 0)


class LoopTest(unittest.TestCase):
    """The query/answer loop, with a fake responder instead of a robot."""

    def test_a_responder_is_discovered(self):
        responder = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        responder.bind(("127.0.0.1", 0))
        port = responder.getsockname()[1]
        stop = threading.Event()

        def serve():
            responder.settimeout(0.2)
            while not stop.is_set():
                try:
                    data, addr = responder.recvfrom(4096)
                except socket.timeout:
                    continue
                except OSError:
                    return
                # A responder only answers a real query.
                if b"_ego" not in data:
                    continue
                packet = response([
                    ("_ego._tcp.local", 12, ("name", "ego-one._ego._tcp.local")),
                    ("ego-one._ego._tcp.local", 33,
                     b"\x00\x00\x00\x00" + (4210).to_bytes(2, "big")
                     + encode_name("ego-one.local")),
                    ("ego-one.local", 1, bytes([127, 0, 0, 9])),
                ])
                responder.sendto(packet, addr)

        thread = threading.Thread(target=serve, daemon=True)
        thread.start()
        try:
            hosts = ego_bridge.mdns_discover(
                timeout=2.0,
                socket_factory=lambda: socket.socket(socket.AF_INET, socket.SOCK_DGRAM),
                group="127.0.0.1", port=port)
        finally:
            stop.set()
            thread.join(timeout=2)
            responder.close()
        self.assertEqual(len(hosts), 1, f"nothing discovered: {hosts}")
        self.assertEqual(hosts[0]["ip"], "127.0.0.9")
        self.assertEqual(hosts[0]["port"], 4210)

    def test_silence_returns_an_empty_list(self):
        start = time.time()
        hosts = ego_bridge.mdns_discover(
            timeout=0.3,
            socket_factory=lambda: socket.socket(socket.AF_INET, socket.SOCK_DGRAM),
            group="127.0.0.1", port=1)
        self.assertEqual(hosts, [])
        self.assertLess(time.time() - start, 3.0)


if __name__ == "__main__":
    unittest.main()
