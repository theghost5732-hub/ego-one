"""ego_aead.py — ChaCha20-Poly1305 (RFC 8439) and HKDF-SHA256 (RFC 5869), in
pure Python, so the host side of the encrypted audio channel needs no wheel.

This is the host twin of firmware/EGO_One_Alpha_v0_9_0/ego_aead.cpp. The two
must agree byte for byte; tests/test_audio_interop.py seals on one side and
opens on the other, and dashboard/tests/test_aead.py checks both against the
RFC vectors. Pure Python is slower than a C library, which is fine: the bridge
handles a few kilobytes per second of audio, not megabytes.

MIT, copyright Mohamed Rabia. Part of M19 Robotics.
"""

from __future__ import annotations

import hashlib
import hmac
import struct

KEY_LENGTH = 32
NONCE_LENGTH = 12
TAG_LENGTH = 16

_MASK32 = 0xFFFFFFFF


def _rotl32(value: int, bits: int) -> int:
    return ((value << bits) | (value >> (32 - bits))) & _MASK32


def _quarter_round(a: int, b: int, c: int, d: int) -> tuple[int, int, int, int]:
    a = (a + b) & _MASK32
    d ^= a
    d = _rotl32(d, 16)
    c = (c + d) & _MASK32
    b ^= c
    b = _rotl32(b, 12)
    a = (a + b) & _MASK32
    d ^= a
    d = _rotl32(d, 8)
    c = (c + d) & _MASK32
    b ^= c
    b = _rotl32(b, 7)
    return a, b, c, d


def chacha20_block(key: bytes, counter: int, nonce: bytes) -> bytes:
    """One 64-byte ChaCha20 block (RFC 8439 section 2.3)."""
    if len(key) != KEY_LENGTH:
        raise ValueError("key must be 32 bytes")
    if len(nonce) != NONCE_LENGTH:
        raise ValueError("nonce must be 12 bytes")
    constants = (0x61707865, 0x3320646E, 0x79622D32, 0x6B206574)
    state = list(constants) + list(struct.unpack("<8I", key)) + [counter & _MASK32]
    state += list(struct.unpack("<3I", nonce))
    x = state[:]
    for _ in range(10):
        x[0], x[4], x[8], x[12] = _quarter_round(x[0], x[4], x[8], x[12])
        x[1], x[5], x[9], x[13] = _quarter_round(x[1], x[5], x[9], x[13])
        x[2], x[6], x[10], x[14] = _quarter_round(x[2], x[6], x[10], x[14])
        x[3], x[7], x[11], x[15] = _quarter_round(x[3], x[7], x[11], x[15])
        x[0], x[5], x[10], x[15] = _quarter_round(x[0], x[5], x[10], x[15])
        x[1], x[6], x[11], x[12] = _quarter_round(x[1], x[6], x[11], x[12])
        x[2], x[7], x[8], x[13] = _quarter_round(x[2], x[7], x[8], x[13])
        x[3], x[4], x[9], x[14] = _quarter_round(x[3], x[4], x[9], x[14])
    out = [(x[i] + state[i]) & _MASK32 for i in range(16)]
    return struct.pack("<16I", *out)


def chacha20_xor(key: bytes, counter: int, nonce: bytes, data: bytes) -> bytes:
    """XOR `data` with the ChaCha20 keystream starting at `counter`."""
    out = bytearray(len(data))
    offset = 0
    block_index = counter
    while offset < len(data):
        block = chacha20_block(key, block_index, nonce)
        take = min(64, len(data) - offset)
        for i in range(take):
            out[offset + i] = data[offset + i] ^ block[i]
        offset += take
        block_index += 1
    return bytes(out)


def poly1305(key: bytes, message: bytes) -> bytes:
    """Poly1305 one-time authenticator (RFC 8439 section 2.5)."""
    if len(key) != 32:
        raise ValueError("poly1305 key must be 32 bytes")
    r = int.from_bytes(key[:16], "little")
    r &= 0x0FFFFFFC0FFFFFFC0FFFFFFC0FFFFFFF
    s = int.from_bytes(key[16:], "little")
    p = (1 << 130) - 5
    accumulator = 0
    for i in range(0, len(message), 16):
        chunk = message[i : i + 16]
        number = int.from_bytes(chunk + b"\x01", "little")
        accumulator = ((accumulator + number) * r) % p
    tag = (accumulator + s) % (1 << 128)
    return tag.to_bytes(16, "little")


def _pad16(length: int) -> bytes:
    return b"\x00" * ((16 - (length % 16)) % 16)


def _mac_input(aad: bytes, ciphertext: bytes) -> bytes:
    return (
        aad
        + _pad16(len(aad))
        + ciphertext
        + _pad16(len(ciphertext))
        + struct.pack("<Q", len(aad))
        + struct.pack("<Q", len(ciphertext))
    )


def seal(key: bytes, nonce: bytes, aad: bytes, plaintext: bytes) -> tuple[bytes, bytes]:
    """AEAD seal. Returns (ciphertext, tag)."""
    one_time = chacha20_block(key, 0, nonce)[:32]
    ciphertext = chacha20_xor(key, 1, nonce, plaintext)
    tag = poly1305(one_time, _mac_input(aad, ciphertext))
    return ciphertext, tag


def open_(key: bytes, nonce: bytes, aad: bytes, ciphertext: bytes, tag: bytes) -> bytes:
    """AEAD open. Raises ValueError when the tag does not verify."""
    one_time = chacha20_block(key, 0, nonce)[:32]
    expected = poly1305(one_time, _mac_input(aad, ciphertext))
    if not hmac.compare_digest(expected, tag):
        raise ValueError("tag mismatch")
    return chacha20_xor(key, 1, nonce, ciphertext)


def hkdf(salt: bytes, ikm: bytes, info: bytes, length: int) -> bytes:
    """HKDF-SHA256 (RFC 5869) extract-then-expand."""
    if length <= 0 or length > 255 * 32:
        raise ValueError("bad hkdf length")
    if not salt:
        salt = b"\x00" * 32
    prk = hmac.new(salt, ikm, hashlib.sha256).digest()
    output = b""
    previous = b""
    counter = 1
    while len(output) < length:
        previous = hmac.new(prk, previous + info + bytes([counter]), hashlib.sha256).digest()
        output += previous
        counter += 1
    return output[:length]
