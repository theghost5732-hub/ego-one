"""test_aead.py — the host-side ChaCha20-Poly1305 and HKDF must be the real
thing, not something that merely round-trips with itself.

Checked against the RFC 8439 vectors (block function, Poly1305 key generation,
the appendix A.5 AEAD example) and the RFC 5869 HKDF test cases, plus tamper
checks. The C++ twin is tested against the same vectors in tests/test_aead.cpp.
"""

import os
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "server"))

import ego_aead  # noqa: E402


class BlockTest(unittest.TestCase):
    def test_rfc8439_block(self):
        key = bytes(range(32))
        nonce = bytes.fromhex("000000090000004a00000000")
        block = ego_aead.chacha20_block(key, 1, nonce)
        self.assertEqual(
            block.hex(),
            "10f1e7e4d13b5915500fdd1fa32071c4c7d1f4c733c068030422aa9ac3d46c4e"
            "d2826446079faa0914c2d705d98b02a2b5129cd1de164eb9cbd083e8a2503c4e",
        )

    def test_poly1305_key_generation(self):
        self.assertEqual(
            ego_aead.chacha20_block(b"\x00" * 32, 0, b"\x00" * 12)[:32].hex(),
            "76b8e0ada0f13d90405d6ae55386bd28bdd219b8a08ded1aa836efcc8b770dc7",
        )
        key = b"\x00" * 31 + b"\x01"
        nonce = b"\x00" * 11 + b"\x02"
        self.assertEqual(
            ego_aead.chacha20_block(key, 0, nonce)[:32].hex(),
            "ecfa254f845f647473d3cb140da9e87606cb33066c447b87bc2666dde3fbb739",
        )


class AeadTest(unittest.TestCase):
    # RFC 8439 appendix A.5.
    KEY = bytes.fromhex("1c9240a5eb55d38af333888604f6b5f0473917c1402b80099dca5cbc207075c0")
    NONCE = bytes.fromhex("000000000102030405060708")
    AAD = bytes.fromhex("f33388860000000000004e91")
    CIPHERTEXT = bytes.fromhex(
        "64a0861575861af460f062c79be643bd5e805cfd345cf389f108670ac76c8cb2"
        "4c6cfc18755d43eea09ee94e382d26b0bdb7b73c321b0100d4f03b7f355894cf"
        "332f830e710b97ce98c8a84abd0b948114ad176e008d33bd60f982b1ff37c855"
        "9797a06ef4f0ef61c186324e2b3506383606907b6a7c02b0f9f6157b53c867e4"
        "b9166c767b804d46a59b5216cde7a4e99040c5a40433225ee282a1b0a06c523e"
        "af4534d7f83fa1155b0047718cbc546a0d072b04b3564eea1b422273f548271a"
        "0bb2316053fa76991955ebd63159434ecebb4e466dae5a1073a6727627097a10"
        "49e617d91d361094fa68f0ff77987130305beaba2eda04df997b714d6c6f2c29"
        "a6ad5cb4022b02709b"
    )
    TAG = bytes.fromhex("eead9d67890cbb22392336fea1851f38")
    # The RFC prints this with U+201C and U+201D around "work in progress.".
    PLAINTEXT = (
        b"Internet-Drafts are draft documents valid for a maximum of six months "
        b"and may be updated, replaced, or obsoleted by other documents at any "
        b"time. It is inappropriate to use Internet-Drafts as reference material "
        b"or to cite them other than as /\xe2\x80\x9cwork in progress./\xe2\x80\x9d"
    )

    def test_open_rfc_vector(self):
        self.assertEqual(
            ego_aead.open_(self.KEY, self.NONCE, self.AAD, self.CIPHERTEXT, self.TAG),
            self.PLAINTEXT,
        )

    def test_seal_rfc_vector(self):
        ciphertext, tag = ego_aead.seal(self.KEY, self.NONCE, self.AAD, self.PLAINTEXT)
        self.assertEqual(ciphertext, self.CIPHERTEXT)
        self.assertEqual(tag, self.TAG)

    def test_tamper_is_refused(self):
        for index in (0, len(self.CIPHERTEXT) // 2, len(self.CIPHERTEXT) - 1):
            broken = bytearray(self.CIPHERTEXT)
            broken[index] ^= 0x01
            with self.assertRaises(ValueError):
                ego_aead.open_(self.KEY, self.NONCE, self.AAD, bytes(broken), self.TAG)
        bad_tag = bytearray(self.TAG)
        bad_tag[0] ^= 0x01
        with self.assertRaises(ValueError):
            ego_aead.open_(self.KEY, self.NONCE, self.AAD, self.CIPHERTEXT, bytes(bad_tag))
        with self.assertRaises(ValueError):
            ego_aead.open_(self.KEY, self.NONCE, self.AAD + b"x", self.CIPHERTEXT, self.TAG)

    def test_nonce_matters(self):
        other = bytearray(self.NONCE)
        other[0] ^= 0x01
        ciphertext, tag = ego_aead.seal(self.KEY, bytes(other), self.AAD, self.PLAINTEXT)
        self.assertNotEqual(ciphertext, self.CIPHERTEXT)
        self.assertNotEqual(tag, self.TAG)


class HkdfTest(unittest.TestCase):
    def test_rfc5869_case1(self):
        okm = ego_aead.hkdf(
            bytes.fromhex("000102030405060708090a0b0c"),
            b"\x0b" * 22,
            bytes.fromhex("f0f1f2f3f4f5f6f7f8f9"),
            42,
        )
        self.assertEqual(
            okm.hex(),
            "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf"
            "34007208d5b887185865",
        )

    def test_rfc5869_case3(self):
        okm = ego_aead.hkdf(b"", b"\x0b" * 22, b"", 42)
        self.assertEqual(
            okm.hex(),
            "8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d"
            "9d201395faa4b61a96c8",
        )

    def test_info_separates_outputs(self):
        a = ego_aead.hkdf(b"s" * 32, b"k" * 32, b"mic", 32)
        b = ego_aead.hkdf(b"s" * 32, b"k" * 32, b"spk", 32)
        self.assertNotEqual(a, b)


if __name__ == "__main__":
    unittest.main()
