"""test_audio_interop.py — the Python host and the C++ device agree on the
encrypted microphone channel.

The firmware refuses a microphone frame unless it opens under the session key,
and the host has to seal its speaker frames the same way. This test compiles
tests/audio_check.cpp (the device's own ego_audio.cpp, ego_aead.cpp and
ego_auth.cpp), then crosses the boundary in both directions:

  * the host seals a microphone frame in Python, the device opens it and gets
    the same samples back;
  * the device seals a frame, Python opens it;
  * both compute the same confirm MAC, so the handshake completes;
  * a tampered frame, a replayed frame and a frame from another session are
    refused by the device.

It runs under `python3 -m unittest discover -s tests`, so CI executes it, and it
needs g++ on PATH (the CI runner has it).

Run on its own:  python3 tests/test_audio_interop.py
"""

import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
FIRMWARE = os.path.join(REPO, "firmware", "EGO_One_Alpha_v0_9_0")
sys.path.insert(0, os.path.join(REPO, "dashboard", "server"))

import ego_audio  # noqa: E402

TOKEN = "0123456789abcdef0123456789abcdef"
OTHER_TOKEN = "fedcba9876543210fedcba9876543210"
BOOT = 0x1A2B3C4D
HOST_SALT = bytes(range(16))
DEVICE_SALT = bytes(range(16, 32))


def build_checker(workdir):
    out = os.path.join(workdir, "audio_check")
    sources = [
        os.path.join(HERE, "audio_check.cpp"),
        os.path.join(FIRMWARE, "ego_audio.cpp"),
        os.path.join(FIRMWARE, "ego_aead.cpp"),
        os.path.join(FIRMWARE, "ego_auth.cpp"),
        os.path.join(FIRMWARE, "ego_core.cpp"),
    ]
    command = ["g++", "-std=c++11", "-O1", "-Wall", "-Wextra", "-o", out] + sources
    result = subprocess.run(command, capture_output=True, text=True)
    if result.returncode != 0:
        raise RuntimeError(
            "could not build tests/audio_check.cpp:\n" + result.stdout + result.stderr
        )
    return out


class AudioInteropTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.workdir = tempfile.mkdtemp(prefix="ego-audio-")
        cls.checker = build_checker(cls.workdir)

    def run_checker(self, *args):
        command = [
            self.checker,
            TOKEN,
            f"{BOOT:08x}",
            HOST_SALT.hex(),
            DEVICE_SALT.hex(),
        ] + [str(a) for a in args]
        result = subprocess.run(command, capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout.strip()

    def host(self, token=TOKEN):
        session = ego_audio.Session()
        session.begin(token, BOOT, HOST_SALT, DEVICE_SALT)
        return session

    # -- handshake
    def test_confirm_matches(self):
        expected = self.run_checker("confirm")
        self.assertEqual(expected, self.host().expected_confirm().hex())
        self.assertTrue(self.host().verify_confirm(bytes.fromhex(expected)))

    def test_confirm_rejects_other_token(self):
        impostor = self.host(OTHER_TOKEN)
        self.assertFalse(impostor.verify_confirm(bytes.fromhex(self.run_checker("confirm"))))

    # -- host seals, device opens
    def test_device_opens_host_frame(self):
        session = self.host()
        samples = bytes(range(0, 64))
        frame = session.seal_mic(3, samples)
        output = self.run_checker("open-mic", frame.hex())
        self.assertTrue(output.startswith("OK 3 "), output)
        self.assertEqual(output.split(" ", 2)[2], samples.hex())

    def test_device_refuses_tampered_frame(self):
        session = self.host()
        frame = bytearray(session.seal_mic(1, b"\x01\x02\x03\x04"))
        frame[20] ^= 0x01
        self.assertEqual(self.run_checker("open-mic", bytes(frame).hex()), "REJECT")

    def test_device_refuses_replay(self):
        session = self.host()
        frame = session.seal_mic(1, b"\x10\x20\x30\x40").hex()
        output = self.run_checker("open-mic", frame, frame)
        lines = output.splitlines()
        self.assertTrue(lines[0].startswith("OK"))
        self.assertEqual(lines[1], "REJECT")

    def test_device_refuses_other_token(self):
        frame = self.host(OTHER_TOKEN).seal_mic(1, b"\x05\x06\x07\x08")
        self.assertEqual(self.run_checker("open-mic", frame.hex()), "REJECT")

    # -- device seals, host opens
    def test_host_opens_device_frame(self):
        samples = bytes(range(0, 40))
        sealed = self.run_checker("seal-mic", 9, samples.hex())
        session = self.host()
        sequence, opened = session.open_mic(bytes.fromhex(sealed))
        self.assertEqual(sequence, 9)
        self.assertEqual(opened, samples)

    def test_host_refuses_second_copy(self):
        samples = b"\xaa\xbb\xcc\xdd"
        sealed = bytes.fromhex(self.run_checker("seal-mic", 2, samples.hex()))
        session = self.host()
        session.open_mic(sealed)
        with self.assertRaises(ValueError):
            session.open_mic(sealed)

    def test_raw_v1_frame_is_refused(self):
        session = self.host()
        raw = b"EGA1" + b"\x00" * 4 + b"\x00" * 320
        with self.assertRaises(ValueError):
            session.open_mic(raw)


if __name__ == "__main__":
    unittest.main(verbosity=2)
