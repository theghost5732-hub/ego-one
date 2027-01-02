"""test_stream_interop.py — the Python bridge and the C++ device agree on the
authenticated media stream.

The firmware refuses a display frame or a speaker packet unless it carries a
tag computed with a key derived from the pairing token and the boot id. The
dashboard bridge has to produce exactly that frame. This test seals frames in
Python with the bridge's own functions, hands them to the compiled C++ verifier
(the same ego_stream.cpp the device runs), and checks the verdict.

Run:  python3 tests/test_stream_interop.py --repo .
It compiles tests/stream_check.cpp with g++, so g++ must be on PATH.
"""

import argparse
import hashlib
import hmac
import os
import shutil
import subprocess
import sys
import tempfile

TOKEN = "0123456789abcdef0123456789abcdef"
OTHER_TOKEN = "fedcba9876543210fedcba9876543210"
BOOT = 0x1A2B3C4D

checks = 0
failures = 0


def check(condition, label):
    global checks, failures
    checks += 1
    if not condition:
        failures += 1
        print(f"FAIL  {label}")


def build_checker(repo, workdir):
    """Compile the C++ verifier the device's own module implements."""
    fw = os.path.join(repo, "firmware", "EGO_One_Alpha_v0_9_0")
    out = os.path.join(workdir, "stream_check")
    cmd = [
        "g++", "-std=c++11", "-O1", "-Wall", "-Wextra",
        "-o", out,
        os.path.join(repo, "tests", "stream_check.cpp"),
        os.path.join(fw, "ego_stream.cpp"),
        os.path.join(fw, "ego_core.cpp"),
    ]
    result = subprocess.run(cmd, capture_output=True, text=True)
    if result.returncode != 0:
        print(result.stdout)
        print(result.stderr)
        raise SystemExit("could not build tests/stream_check.cpp")
    return out


def verify(checker, token, boot, channel, frames):
    """Return the list of OK/REJECT lines the C++ verifier printed."""
    args = [checker, token, f"{boot:08x}", channel] + [f.hex() for f in frames]
    result = subprocess.run(args, capture_output=True, text=True)
    if result.returncode != 0:
        raise SystemExit(f"stream_check failed: {result.stderr}")
    return [line for line in result.stdout.split("\n") if line]


def stream_key(token, boot):
    return hmac.new(token.encode(), boot.to_bytes(4, "big"), hashlib.sha256).digest()


def stream_tag(key, counter, payload):
    return hmac.new(key, counter.to_bytes(4, "big") + bytes(payload),
                    hashlib.sha256).digest()[:16]


def seal_media(key, frame_type, counter, xbm):
    # The frame type is inside the tag (review round two, finding 1), and since
    # v1.7.0 the tag is 16 bytes (EGO-SEC-007).
    return (bytes([frame_type]) + counter.to_bytes(4, "big") + bytes(xbm) +
            stream_tag(key, counter, bytes([frame_type]) + bytes(xbm)))


def seal_speaker(key, sequence, counter, samples):
    sequence_count = ((sequence & 0xFFFF).to_bytes(2, "little") +
                      len(samples).to_bytes(2, "little"))
    header = b"EGT1" + sequence_count + counter.to_bytes(4, "big")
    return header + bytes(samples) + stream_tag(key, counter, sequence_count + bytes(samples))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", default=".")
    args = parser.parse_args()

    if shutil.which("g++") is None:
        print("SKIP: no g++ on PATH, cannot build the C++ verifier")
        return 0

    workdir = tempfile.mkdtemp(prefix="ego-stream-")
    checker = build_checker(args.repo, workdir)
    key = stream_key(TOKEN, BOOT)
    xbm = bytes((i * 7) & 0xFF for i in range(1024))

    # 1. A frame the bridge seals is accepted by the device code.
    frame = seal_media(key, 0, 1, xbm)
    check(verify(checker, TOKEN, BOOT, "media", [frame]) == ["OK"],
          "the device accepts a media frame sealed by the bridge")

    # 2. The same frame again is a replay.
    check(verify(checker, TOKEN, BOOT, "media", [frame, frame]) == ["OK", "REJECT"],
          "a replayed media frame is refused")

    # 3. A different token (a stranger on the LAN) is refused, even though the
    #    frame is well formed and the counter is fresh.
    stranger = seal_media(stream_key(OTHER_TOKEN, BOOT), 0, 2, xbm)
    check(verify(checker, TOKEN, BOOT, "media", [stranger]) == ["REJECT"],
          "a media frame sealed with another token is refused")

    # 4. A frame captured before a reboot does not verify after it: the boot id
    #    is part of the key.
    check(verify(checker, TOKEN, BOOT + 1, "media", [frame]) == ["REJECT"],
          "a media frame from the previous boot is refused")

    # 5. A 1.4.0 host (1 type byte + 1024 bitmap, no tag) is refused.
    legacy = bytes([0]) + xbm
    check(verify(checker, TOKEN, BOOT, "media", [legacy]) == ["REJECT"],
          "an untagged 1.4.0 media frame is refused")

    # 6. Speaker frames, same rules.
    samples = bytes((i * 3) & 0xFF for i in range(320))
    speaker = seal_speaker(key, 1, 100, samples)
    check(verify(checker, TOKEN, BOOT, "speaker", [speaker]) == ["OK"],
          "the device accepts a speaker packet sealed by the bridge")
    check(verify(checker, TOKEN, BOOT, "speaker", [speaker, speaker]) == ["OK", "REJECT"],
          "a replayed speaker packet is refused")
    check(verify(checker, TOKEN, BOOT, "speaker",
                 [seal_speaker(stream_key(OTHER_TOKEN, BOOT), 1, 101, samples)]) == ["REJECT"],
          "a speaker packet sealed with another token is refused")
    legacy_speaker = b"EGT1" + (1).to_bytes(2, "little") + (320).to_bytes(2, "little") + samples
    check(verify(checker, TOKEN, BOOT, "speaker", [legacy_speaker]) == ["REJECT"],
          "an untagged 1.4.0 speaker packet is refused")

    # 7. Out-of-order but fresh counters still play (UDP reorders); a stale one
    #    does not.
    a = seal_speaker(key, 5, 200, samples)
    b = seal_speaker(key, 6, 201, samples)
    stale = seal_speaker(key, 1, 10, samples)
    check(verify(checker, TOKEN, BOOT, "speaker", [b, a, stale]) == ["OK", "OK", "REJECT"],
          "reordered speaker packets play, a stale one is dropped")

    # 8. One flipped bit in the bitmap breaks the frame.
    broken = bytearray(seal_media(key, 1, 3, xbm))
    broken[100] ^= 0x01
    check(verify(checker, TOKEN, BOOT, "media", [bytes(broken)]) == ["REJECT"],
          "a media frame with one flipped bit is refused")

    print(f"\nTOTAL: {checks} checks, {failures} failures")
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
