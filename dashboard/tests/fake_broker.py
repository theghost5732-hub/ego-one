#!/usr/bin/env python3
"""Minimal MQTT 3.1.1 broker for tests: CONNECT/CONNACK, SUBSCRIBE/SUBACK,
PUBLISH in both directions, PINGREQ/PINGRESP. QoS 0 only, one client at a time.

It exists so the bridge's MQTT channel can be tested without a real broker and
without TLS. Never point the dashboard at it: it accepts anything.
"""
from __future__ import annotations

import socket
import struct
import threading


def _encode_length(value):
    out = bytearray()
    while True:
        byte = value % 128
        value //= 128
        if value:
            byte |= 0x80
        out.append(byte)
        if not value:
            return bytes(out)


def _string(text):
    raw = text.encode()
    return struct.pack(">H", len(raw)) + raw


class FakeBroker:
    def __init__(self, port=0, certfile=None, keyfile=None):
        self.context = None
        if certfile:
            import ssl
            self.context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            self.context.load_cert_chain(certfile, keyfile)
        self.server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.server.bind(("127.0.0.1", port))
        self.server.listen(4)
        self.port = self.server.getsockname()[1]
        self.client = None
        self.subscriptions = []
        self.published = []          # (topic, payload) received from the client
        self.connected = threading.Event()
        self._running = True
        threading.Thread(target=self._accept, daemon=True).start()

    def _accept(self):
        while self._running:
            try:
                conn, _ = self.server.accept()
            except OSError:
                return
            if self.context is not None:
                try:
                    conn = self.context.wrap_socket(conn, server_side=True)
                except Exception:
                    continue
            self.client = conn
            threading.Thread(target=self._serve, args=(conn,), daemon=True).start()

    def _read_packet(self, conn):
        header = conn.recv(1)
        if not header:
            return None, None
        multiplier, remaining = 1, 0
        while True:
            byte = conn.recv(1)
            if not byte:
                return None, None
            remaining += (byte[0] & 0x7F) * multiplier
            if not byte[0] & 0x80:
                break
            multiplier *= 128
        body = b""
        while len(body) < remaining:
            chunk = conn.recv(remaining - len(body))
            if not chunk:
                return None, None
            body += chunk
        return header[0], body

    def _serve(self, conn):
        while True:
            kind, body = self._read_packet(conn)
            if kind is None:
                return
            packet_type = kind >> 4
            if packet_type == 1:                       # CONNECT
                conn.sendall(bytes([0x20, 0x02, 0x00, 0x00]))
                self.connected.set()
            elif packet_type == 8:                     # SUBSCRIBE
                packet_id = body[:2]
                offset = 2
                while offset < len(body):
                    length = struct.unpack(">H", body[offset:offset + 2])[0]
                    topic = body[offset + 2:offset + 2 + length].decode()
                    self.subscriptions.append(topic)
                    offset += 2 + length + 1
                conn.sendall(bytes([0x90, 0x03]) + packet_id + bytes([0x00]))
            elif packet_type == 3:                     # PUBLISH
                if len(body) < 4:
                    continue
                length = struct.unpack(">H", body[:2])[0]
                topic = body[2:2 + length].decode()
                payload = body[2 + length:].decode()
                self.published.append((topic, payload))
            elif packet_type == 12:                    # PINGREQ
                conn.sendall(bytes([0xD0, 0x00]))

    def push(self, topic, payload):
        """Send a PUBLISH to the connected client."""
        if not self.client:
            raise RuntimeError("no client connected")
        body = _string(topic) + payload.encode()
        self.client.sendall(bytes([0x30]) + _encode_length(len(body)) + body)

    def stop(self):
        self._running = False
        try:
            if self.client:
                self.client.close()
        except OSError:
            pass
        try:
            self.server.close()
        except OSError:
            pass
