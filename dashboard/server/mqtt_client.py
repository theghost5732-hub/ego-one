#!/usr/bin/env python3
"""A small MQTT 3.1.1 client for the EGO One bridge (standard library only).

Why hand-rolled: the bridge must stay dependency-free, and the firmware already
speaks exactly this subset (QoS 0, CONNECT/PUBLISH/SUBSCRIBE/PING). This client
mirrors it: it connects (TLS by default, plain only when explicitly allowed for a
local test broker), subscribes to the robot's topics, receives commands and status,
and publishes commands.

Topics (firmware v1.4.0, firmware/.../ego_mqtt.cpp + the sketch):
    ego/<deviceId>/status   robot -> world, one JSON line (same shape as STATUS)
    ego/<deviceId>/cmd      world -> robot, payload must be "AUTH <token> <command>"

The device id is not known up front, so the bridge subscribes with a wildcard
(`ego/+/status`, `ego/+/cmd`) and learns the id from the first message.
"""

from __future__ import annotations

import os
import socket
import ssl
import struct
import threading
import time

CONNECT = 1
CONNACK = 2
PUBLISH = 3
PUBACK = 4
SUBSCRIBE = 8
SUBACK = 9
PINGREQ = 12
PINGRESP = 13
DISCONNECT = 14


def _encode_length(value: int) -> bytes:
    out = bytearray()
    while True:
        byte = value % 128
        value //= 128
        if value:
            byte |= 0x80
        out.append(byte)
        if not value:
            return bytes(out)


def _string(text: str) -> bytes:
    raw = text.encode("utf-8")
    return struct.pack(">H", len(raw)) + raw


class MqttError(Exception):
    pass


class MqttClient:
    """Blocking-connect, threaded-receive MQTT 3.1.1 client (QoS 0 only)."""

    def __init__(self, host, port=8883, client_id="ego-bridge", user=None, password=None,
                 use_tls=True, ca_file=None, insecure=False, keepalive=45, on_message=None,
                 log=None):
        self.host = host
        self.port = port
        self.client_id = client_id
        self.user = user
        self.password = password
        self.use_tls = use_tls
        self.ca_file = ca_file
        self.insecure = insecure
        self.keepalive = keepalive
        self.on_message = on_message
        self.log = log or (lambda *a, **k: None)
        self.sock = None
        self.connected = False
        self.last_error = None
        self.stats = {"rx": 0, "tx": 0}
        self.last_message = None            # {topic, payload, ts}
        self._lock = threading.Lock()
        self._thread = None
        self._running = False
        self._packet_id = 0
        self._pending_suback = {}

    # ------------------------------------------------------------- transport
    def _open_socket(self, timeout=8.0):
        raw = socket.create_connection((self.host, self.port), timeout=timeout)
        if not self.use_tls:
            return raw
        context = ssl.create_default_context(cafile=self.ca_file or None)
        if self.insecure:
            context.check_hostname = False
            context.verify_mode = ssl.CERT_NONE
        return context.wrap_socket(raw, server_hostname=self.host)

    def _next_packet_id(self):
        self._packet_id = (self._packet_id % 65535) + 1
        return self._packet_id

    def _send(self, packet: bytes):
        with self._lock:
            if not self.sock:
                raise MqttError("not connected")
            self.sock.sendall(packet)
            self.stats["tx"] += 1

    def _read_packet(self):
        header = self.sock.recv(1)
        if not header:
            raise MqttError("connection closed")
        multiplier = 1
        remaining = 0
        for _ in range(4):
            byte = self.sock.recv(1)
            if not byte:
                raise MqttError("connection closed")
            remaining += (byte[0] & 0x7F) * multiplier
            if not byte[0] & 0x80:
                break
            multiplier *= 128
        body = b""
        while len(body) < remaining:
            chunk = self.sock.recv(remaining - len(body))
            if not chunk:
                raise MqttError("connection closed")
            body += chunk
        return header[0], body

    # ------------------------------------------------------------- protocol
    def connect(self):
        self.sock = self._open_socket()
        flags = 0x02                                    # clean session
        payload = _string(self.client_id)
        if self.user:
            flags |= 0x80
            payload += _string(self.user)
            if self.password:
                flags |= 0x40
                payload += _string(self.password)
        variable = _string("MQTT") + bytes([4, flags]) + struct.pack(">H", self.keepalive)
        body = variable + payload
        packet = bytes([CONNECT << 4]) + _encode_length(len(body)) + body
        self._send(packet)
        kind, ack = self._read_packet()
        if kind >> 4 != CONNACK or len(ack) < 2:
            raise MqttError("no CONNACK")
        if ack[1] != 0:
            raise MqttError(f"broker refused the connection (code {ack[1]})")
        self.connected = True
        self.last_error = None
        self._running = True
        self._thread = threading.Thread(target=self._loop, daemon=True)
        self._thread.start()
        return True

    def subscribe(self, topic):
        packet_id = self._next_packet_id()
        body = struct.pack(">H", packet_id) + _string(topic) + bytes([0])
        self._send(bytes([(SUBSCRIBE << 4) | 0x02]) + _encode_length(len(body)) + body)
        return packet_id

    def publish(self, topic, payload, retain=False):
        body = _string(topic) + payload.encode("utf-8")
        header = (PUBLISH << 4) | (0x01 if retain else 0)
        self._send(bytes([header]) + _encode_length(len(body)) + body)
        return True

    def disconnect(self):
        self._running = False
        try:
            if self.sock:
                self._send(bytes([DISCONNECT << 4, 0]))
        except Exception:
            pass
        try:
            if self.sock:
                self.sock.close()
        except Exception:
            pass
        self.connected = False
        self.sock = None

    # ----------------------------------------------------------------- loop
    def _loop(self):
        last_ping = time.time()
        while self._running:
            try:
                kind, body = self._read_packet()
            except Exception as exc:
                if self._running:
                    self.last_error = f"{type(exc).__name__}: {exc}"
                    self.log("mqtt", f"connection lost: {self.last_error}", "error")
                self.connected = False
                break
            packet_type = kind >> 4
            if packet_type == PUBLISH:
                qos = (kind >> 1) & 0x03
                if qos:
                    continue                        # the firmware only uses QoS 0
                if len(body) < 2:
                    continue
                topic_len = struct.unpack(">H", body[:2])[0]
                topic = body[2:2 + topic_len].decode("utf-8", "replace")
                payload = body[2 + topic_len:].decode("utf-8", "replace")
                self.stats["rx"] += 1
                self.last_message = {"topic": topic, "payload": payload,
                                     "ts": time.strftime("%Y-%m-%dT%H:%M:%S")}
                if self.on_message:
                    try:
                        self.on_message(topic, payload)
                    except Exception as exc:
                        self.log("mqtt", f"handler failed: {exc}", "error")
            elif packet_type == PINGRESP:
                pass
            elif packet_type == SUBACK:
                pass
            now = time.time()
            if now - last_ping > max(10, self.keepalive // 2):
                try:
                    self._send(bytes([PINGREQ << 4, 0]))
                except Exception:
                    pass
                last_ping = now

    # -------------------------------------------------------------- helpers
    def state(self):
        return {
            "enabled": True,
            "connected": self.connected,
            "host": self.host,
            "port": self.port,
            "tls": self.use_tls,
            "insecure": self.insecure,
            "last_error": self.last_error,
            "stats": dict(self.stats),
            "last_message": self.last_message,
        }
