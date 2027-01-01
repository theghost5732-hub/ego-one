"""link_tls.py — the host end of the TLS control link to an EGO One.

The robot connects out to this server (so it works behind NAT and a home
router), presents a client certificate, and the server presents its own. Both
certificates are signed by a CA this project generates per installation
(`dashboard/tools/gen_link_certs.py`), so:

  * the device knows it is talking to the owner's bridge and not to something
    that answered on port 4243, because it pins the CA and checks the host name;
  * the bridge knows which robot is talking, because the client certificate
    carries the device id in its common name;
  * everything on the wire is encrypted, which the plain UDP command channel is
    not.

Commands still carry the AUTH2 envelope inside the TLS stream: TLS protects the
transport, AUTH2 is what proves the sender holds the pairing token. A stolen
client certificate alone cannot command a robot.

Only the standard library is used: `ssl`, `socket`, `threading`. The server is
deliberately small and bounded, because it is reachable by anything on the LAN:

  * at most `max_connections` devices at once (default 4);
  * a line longer than 192 bytes is dropped, not truncated (the same ceiling the
    firmware parser has);
  * a device that sends more than `max_lines_per_second` is disconnected;
  * a connection that says nothing for `idle_timeout` seconds is closed;
  * TLS 1.2 or newer, with a client certificate required.

MIT, copyright Mohamed Rabia. Part of M19 Robotics.
"""

from __future__ import annotations

import socket
import ssl
import threading
import time

MAX_LINE = 192
DEFAULT_PORT = 4243


class LinkError(Exception):
    pass


class LinkConnection:
    """One connected robot."""

    def __init__(self, sock, peer_name, address, server):
        self.sock = sock
        self.peer_name = peer_name
        self.address = address
        self.server = server
        self.closed = False
        self.lines_in = 0
        self.lines_out = 0
        self.bytes_in = 0
        self.bytes_out = 0
        self.connected_at = time.time()
        self.last_seen = time.time()
        self._lock = threading.Lock()

    def send(self, line: str) -> bool:
        if self.closed or "\n" in line:
            return False
        payload = (line + "\n").encode("utf-8")
        if len(payload) > MAX_LINE + 1:
            return False
        try:
            with self._lock:
                self.sock.sendall(payload)
            self.lines_out += 1
            self.bytes_out += len(payload)
            return True
        except OSError:
            self.close()
            return False

    def close(self) -> None:
        self.closed = True
        try:
            self.sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        try:
            self.sock.close()
        except OSError:
            pass


class LinkServer:
    """A bounded, mutually authenticated TLS server for robot control links."""

    def __init__(self, host, port, ca_file, cert_file, key_file,
                 on_line=None, on_connect=None, on_disconnect=None,
                 max_connections=4, max_lines_per_second=60,
                 idle_timeout=300.0, require_client_cert=True):
        self.host = host
        self.port = port
        self.ca_file = ca_file
        self.cert_file = cert_file
        self.key_file = key_file
        self.on_line = on_line
        self.on_connect = on_connect
        self.on_disconnect = on_disconnect
        self.max_connections = max_connections
        self.max_lines_per_second = max_lines_per_second
        self.idle_timeout = idle_timeout
        self.require_client_cert = require_client_cert

        self._context = None
        self._socket = None
        self._accept_thread = None
        self._running = False
        self._connections = {}
        self._lock = threading.Lock()
        self.rejected_connections = 0

    # -- lifecycle
    def _build_context(self):
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.minimum_version = ssl.TLSVersion.TLSv1_2
        context.load_cert_chain(certfile=self.cert_file, keyfile=self.key_file)
        context.load_verify_locations(cafile=self.ca_file)
        if self.require_client_cert:
            context.verify_mode = ssl.CERT_REQUIRED
        else:  # pragma: no cover - only used by a test that proves the default
            context.verify_mode = ssl.CERT_NONE
        # The device id is in the client certificate's common name, which is what
        # makes "which robot is this" answerable at all.
        context.check_hostname = False
        return context

    def start(self):
        if self._running:
            return
        self._context = self._build_context()
        self._socket = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self._socket.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self._socket.bind((self.host, self.port))
        self._socket.listen(self.max_connections)
        self.port = self._socket.getsockname()[1]
        self._running = True
        self._accept_thread = threading.Thread(target=self._accept_loop, daemon=True)
        self._accept_thread.start()

    def stop(self):
        self._running = False
        if self._socket is not None:
            try:
                self._socket.close()
            except OSError:
                pass
            self._socket = None
        with self._lock:
            connections = list(self._connections.values())
        for connection in connections:
            connection.close()
        with self._lock:
            self._connections.clear()

    # -- connections
    def _accept_loop(self):
        while self._running:
            try:
                raw, address = self._socket.accept()
            except OSError:
                return
            if len(self.connections()) >= self.max_connections:
                # Refuse rather than queue: a flood must not grow the process.
                self.rejected_connections += 1
                try:
                    raw.close()
                except OSError:
                    pass
                continue
            try:
                tls = self._context.wrap_socket(raw, server_side=True)
            except (ssl.SSLError, OSError):
                self.rejected_connections += 1
                try:
                    raw.close()
                except OSError:
                    pass
                continue
            peer = self._peer_name(tls)
            connection = LinkConnection(tls, peer, address, self)
            with self._lock:
                self._connections[peer + "@" + str(id(connection))] = connection
            if self.on_connect is not None:
                try:
                    self.on_connect(connection)
                except Exception:  # pragma: no cover - a callback must not kill the loop
                    pass
            threading.Thread(target=self._reader_loop, args=(connection,),
                             daemon=True).start()

    def _peer_name(self, tls):
        try:
            cert = tls.getpeercert() or {}
        except ValueError:  # pragma: no cover
            return "unknown"
        for entry in cert.get("subject", ()):
            for key, value in entry:
                if key == "commonName":
                    return str(value)
        return "unknown"

    def _reader_loop(self, connection):
        buffer = bytearray()
        overflow = False
        window_start = time.time()
        window_lines = 0
        try:
            while self._running and not connection.closed:
                connection.sock.settimeout(1.0)
                try:
                    chunk = connection.sock.recv(1024)
                except socket.timeout:
                    if time.time() - connection.last_seen > self.idle_timeout:
                        break
                    continue
                except (ssl.SSLError, OSError):
                    break
                if not chunk:
                    break
                connection.bytes_in += len(chunk)
                connection.last_seen = time.time()
                for byte in chunk:
                    if byte == 0x0A:
                        if overflow:
                            overflow = False
                            buffer.clear()
                            continue
                        line = bytes(buffer).decode("utf-8", "replace").rstrip("\r")
                        buffer.clear()
                        if not line:
                            continue
                        now = time.time()
                        if now - window_start >= 1.0:
                            window_start = now
                            window_lines = 0
                        window_lines += 1
                        if window_lines > self.max_lines_per_second:
                            connection.close()
                            break
                        connection.lines_in += 1
                        if self.on_line is not None:
                            try:
                                self.on_line(connection, line)
                            except Exception:  # pragma: no cover
                                pass
                        continue
                    if overflow:
                        continue
                    if len(buffer) >= MAX_LINE:
                        overflow = True
                        buffer.clear()
                        continue
                    buffer.append(byte)
        finally:
            connection.close()
            with self._lock:
                for key, value in list(self._connections.items()):
                    if value is connection:
                        del self._connections[key]
            if self.on_disconnect is not None:
                try:
                    self.on_disconnect(connection)
                except Exception:  # pragma: no cover
                    pass

    # -- use
    def connections(self):
        with self._lock:
            return list(self._connections.values())

    def send_all(self, line):
        sent = 0
        for connection in self.connections():
            if connection.send(line):
                sent += 1
        return sent

    def send(self, peer_name, line):
        for connection in self.connections():
            if connection.peer_name == peer_name:
                return connection.send(line)
        return False

    def snapshot(self):
        return {
            "listening": self._running,
            "host": self.host,
            "port": self.port,
            "clients": [
                {
                    "peer": c.peer_name,
                    "address": c.address[0],
                    "since_s": int(time.time() - c.connected_at),
                    "lines_in": c.lines_in,
                    "lines_out": c.lines_out,
                }
                for c in self.connections()
            ],
            "rejected": self.rejected_connections,
        }
