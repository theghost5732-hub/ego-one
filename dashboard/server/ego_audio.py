"""ego_audio.py — the host side of the encrypted microphone channel.

The device seals every 10 ms frame with ChaCha20-Poly1305 under a key derived
from the pairing token, a host salt it receives in "AUDIO OPEN <salt>", a device
salt it reads back in the AUDIOKEY reply, and the device's boot id. This module
does the same derivation on the host and opens those frames, so the bridge (and
anyone reading a capture) can decrypt audio only if it holds the token.

Wire format, one UDP datagram per frame:

    "EGA2" | seq u16 LE | count u16 LE | counter u64 LE | ciphertext | tag 16

The 16-byte header is the AEAD's associated data, so a frame cannot be
renumbered or relabelled without the tag failing.

This is the twin of firmware/EGO_One_Alpha_v0_9_0/ego_audio.cpp.
tests/test_audio_interop.py seals on one side and opens on the other.

MIT, copyright Mohamed Rabia. Part of M19 Robotics.
"""

from __future__ import annotations

import os
import struct

from ego_aead import NONCE_LENGTH, TAG_LENGTH, hkdf, open_, seal

SALT_LENGTH = 16
CONFIRM_LENGTH = 32
HEADER_LENGTH = 16
MAX_SAMPLES = 320
MIC_SAMPLES = 160
MIC_MAGIC = b"EGA2"
SPEAKER_MAGIC = b"EGS2"
WINDOW = 64


class ReplayWindow:
    """The same 64-frame sliding window the device runs."""

    def __init__(self) -> None:
        self.started = False
        self.highest = 0
        self.seen = 0

    def accept(self, counter: int) -> bool:
        if not self.started:
            self.started = True
            self.highest = counter
            self.seen = 1
            return True
        if counter > self.highest:
            shift = counter - self.highest
            self.seen = 1 if shift >= WINDOW else ((self.seen << shift) | 1)
            self.seen &= (1 << 128) - 1
            self.highest = counter
            return True
        behind = self.highest - counter
        if behind >= WINDOW:
            return False
        bit = 1 << behind
        if self.seen & bit:
            return False
        self.seen |= bit
        return True


class Session:
    """One audio session, host side."""

    def __init__(self) -> None:
        self.ready = False
        self.boot_id = 0
        self.mic_key = b""
        self.speaker_key = b""
        self.confirm_key = b""
        self.mic_nonce_prefix = b""
        self.speaker_nonce_prefix = b""
        self.mic_counter = 0
        self.speaker_counter = 0
        self.mic_window = ReplayWindow()
        self.speaker_window = ReplayWindow()
        self.rejected = 0

    # -- handshake
    @staticmethod
    def new_host_salt() -> bytes:
        return os.urandom(SALT_LENGTH)

    def begin(self, token: str, boot_id: int, host_salt: bytes, device_salt: bytes) -> None:
        if len(token) != 32 or any(c not in "0123456789abcdefABCDEF" for c in token):
            raise ValueError("pairing token must be 32 hex characters")
        if len(host_salt) != SALT_LENGTH or len(device_salt) != SALT_LENGTH:
            raise ValueError("salts must be 16 bytes")
        salt = host_salt + device_salt
        info = b"EGO-AUDIO-2" + struct.pack(">I", boot_id & 0xFFFFFFFF) + b"\x00"
        material = hkdf(salt, token.encode("ascii"), info, 96)
        self.mic_key = material[0:32]
        self.speaker_key = material[32:64]
        self.confirm_key = material[64:96]
        self.mic_nonce_prefix = self.confirm_key[0:4]
        self.speaker_nonce_prefix = self.confirm_key[4:8]
        self.boot_id = boot_id & 0xFFFFFFFF
        self.ready = True
        self.mic_counter = 0
        self.speaker_counter = 0
        self.mic_window = ReplayWindow()
        self.speaker_window = ReplayWindow()

    def expected_confirm(self) -> bytes:
        import hmac
        import hashlib

        message = struct.pack(">I", self.boot_id)
        return hmac.new(self.confirm_key, message, hashlib.sha256).digest()

    def verify_confirm(self, tag: bytes) -> bool:
        import hmac

        if not self.ready:
            return False
        return hmac.compare_digest(self.expected_confirm(), tag)

    # -- frames
    @staticmethod
    def _nonce(prefix: bytes, counter: int) -> bytes:
        return prefix + struct.pack("<Q", counter)

    def _seal(self, microphone: bool, sequence: int, samples: bytes) -> bytes:
        count = len(samples) // 2
        if count == 0 or count > MAX_SAMPLES:
            raise ValueError("bad sample count")
        counter = self.mic_counter if microphone else self.speaker_counter
        header = (
            (MIC_MAGIC if microphone else SPEAKER_MAGIC)
            + struct.pack("<HH", sequence & 0xFFFF, count)
            + struct.pack("<Q", counter)
        )
        key = self.mic_key if microphone else self.speaker_key
        prefix = self.mic_nonce_prefix if microphone else self.speaker_nonce_prefix
        ciphertext, tag = seal(key, self._nonce(prefix, counter), header, samples)
        if microphone:
            self.mic_counter += 1
        else:
            self.speaker_counter += 1
        return header + ciphertext + tag

    def seal_mic(self, sequence: int, samples: bytes) -> bytes:
        return self._seal(True, sequence, samples)

    def seal_speaker(self, sequence: int, samples: bytes) -> bytes:
        return self._seal(False, sequence, samples)

    def _open(self, microphone: bool, packet: bytes) -> tuple[int, bytes]:
        if not self.ready:
            raise ValueError("no session")
        magic = MIC_MAGIC if microphone else SPEAKER_MAGIC
        if len(packet) < HEADER_LENGTH + 2 + TAG_LENGTH:
            self.rejected += 1
            raise ValueError("short frame")
        if packet[:4] != magic:
            self.rejected += 1
            raise ValueError("wrong magic")
        sequence, count = struct.unpack("<HH", packet[4:8])
        if count == 0 or count > MAX_SAMPLES:
            self.rejected += 1
            raise ValueError("bad sample count")
        payload = count * 2
        if len(packet) != HEADER_LENGTH + payload + TAG_LENGTH:
            self.rejected += 1
            raise ValueError("bad frame length")
        counter = struct.unpack("<Q", packet[8:16])[0]
        key = self.mic_key if microphone else self.speaker_key
        prefix = self.mic_nonce_prefix if microphone else self.speaker_nonce_prefix
        body = packet[HEADER_LENGTH : HEADER_LENGTH + payload]
        tag = packet[HEADER_LENGTH + payload :]
        try:
            samples = open_(key, self._nonce(prefix, counter), packet[:HEADER_LENGTH], body, tag)
        except ValueError:
            self.rejected += 1
            raise
        window = self.mic_window if microphone else self.speaker_window
        if not window.accept(counter):
            self.rejected += 1
            raise ValueError("replayed counter")
        return sequence, samples

    def open_mic(self, packet: bytes) -> tuple[int, bytes]:
        return self._open(True, packet)

    def open_speaker(self, packet: bytes) -> tuple[int, bytes]:
        return self._open(False, packet)


def parse_audiokey(line: str) -> tuple[bytes, bytes]:
    """Parse the device's "AUDIOKEY <deviceSalt hex> <confirm hex>" reply."""
    parts = line.strip().split()
    if len(parts) != 3 or parts[0] != "AUDIOKEY":
        raise ValueError("not an AUDIOKEY reply")
    device_salt = bytes.fromhex(parts[1])
    confirm = bytes.fromhex(parts[2])
    if len(device_salt) != SALT_LENGTH:
        raise ValueError("bad device salt")
    if len(confirm) != CONFIRM_LENGTH:
        raise ValueError("bad confirm")
    return device_salt, confirm
