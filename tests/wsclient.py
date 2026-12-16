#!/usr/bin/env python3
"""Minimal WebSocket client for the Brains tests.

Just enough of RFC 6455 to talk to Axon: the HTTP upgrade
(with the persona-protocol subprotocol), masked binary sends,
and receives with fragmentation and ping/pong handling.
Standard library only, so the suite runs anywhere Python 3
does - no pip installs.
"""
import base64
import os
import socket
import struct


class WSClient:
    def __init__(self, url):
        # ws://host[:port][/path]
        rest = url[5:] if url.startswith("ws://") else url
        hostport, _, path = rest.partition("/")
        self.path = "/" + path
        if ":" in hostport:
            host, port = hostport.split(":", 1)
            self.port = int(port)
        else:
            host, self.port = hostport, 80
        self.host = host
        self.sock = None
        self.buffer = b""
        self.fragments = []

    def connect(self):
        self.sock = socket.create_connection((self.host, self.port), timeout=10)
        key = base64.b64encode(os.urandom(16)).decode()
        request = (
            f"GET {self.path} HTTP/1.1\r\n"
            f"Host: {self.host}:{self.port}\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            f"Sec-WebSocket-Key: {key}\r\n"
            "Sec-WebSocket-Version: 13\r\n"
            "Sec-WebSocket-Protocol: persona-protocol\r\n"
            "\r\n"
        )
        self.sock.sendall(request.encode())
        response = b""
        while b"\r\n\r\n" not in response:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise ConnectionError("server closed during handshake")
            response += chunk
        head, _, rest = response.partition(b"\r\n\r\n")
        if b"101" not in head.split(b"\r\n", 1)[0]:
            raise ConnectionError(f"handshake refused: {head!r}")
        self.buffer = rest
        self.sock.settimeout(0.2)
        return self

    def _send_frame(self, opcode, payload):
        mask = os.urandom(4)
        length = len(payload)
        if length < 126:
            header = struct.pack("!BB", 0x80 | opcode, 0x80 | length)
        elif length < 65536:
            header = struct.pack("!BBH", 0x80 | opcode, 0x80 | 126, length)
        else:
            header = struct.pack("!BBQ", 0x80 | opcode, 0x80 | 127, length)
        masked = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
        self.sock.sendall(header + mask + masked)

    def send(self, payload):
        self._send_frame(0x2, payload)  # binary

    def _read(self, count):
        while len(self.buffer) < count:
            try:
                chunk = self.sock.recv(65536)
            except socket.timeout:
                return None
            if not chunk:
                raise ConnectionError("server closed")
            self.buffer += chunk
        out, self.buffer = self.buffer[:count], self.buffer[count:]
        return out

    def poll(self):
        """Return the next complete message (bytes), or None on
        timeout. Control frames are handled internally."""
        while True:
            head = self._read(2)
            if head is None:
                return None
            fin, opcode = head[0] & 0x80, head[0] & 0x0F
            masked, length = head[1] & 0x80, head[1] & 0x7F
            if length == 126:
                ext = self._read(2)
                if ext is None:
                    return None
                (length,) = struct.unpack("!H", ext)
            elif length == 127:
                ext = self._read(8)
                if ext is None:
                    return None
                (length,) = struct.unpack("!Q", ext)
            mask = self._read(4) if masked else None
            if mask is None and masked:
                return None
            payload = self._read(length) if length else b""
            if payload is None:
                return None
            if mask:
                payload = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
            if opcode == 0x9:      # ping -> pong
                self._send_frame(0xA, payload)
                continue
            if opcode == 0x8:      # close
                raise ConnectionError("server sent close")
            if opcode in (0x0, 0x1, 0x2):
                self.fragments.append(payload)
                if fin:
                    message = b"".join(self.fragments)
                    self.fragments = []
                    return message

    def close(self):
        try:
            self._send_frame(0x8, b"")
        except Exception:
            pass
        try:
            self.sock.close()
        except Exception:
            pass
