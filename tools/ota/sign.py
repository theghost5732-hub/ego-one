#!/usr/bin/env python3
"""Build and sign an EGO One OTA manifest.

    python3 tools/ota/sign.py --image firmware.bin --version 1.2.0 \
        --key ~/.ego/ota-private.pem --out firmware.bin.manifest

Writes the manifest next to the image (`<image>.manifest` by default), which is
exactly the URL the firmware fetches: `OTA UPDATE <url>` reads `<url>.manifest`.

The private key never goes into the repository. Generate one with:

    openssl genrsa -out ~/.ego/ota-private.pem 2048
    openssl rsa -in ~/.ego/ota-private.pem -pubout -out ~/.ego/ota-public.pem

then paste `~/.ego/ota-public.pem` into EGO_OTA_PUBLIC_KEY in the sketch.
"""
import argparse
import hashlib
import pathlib
import re
import subprocess
import sys
import tempfile


SKETCH = pathlib.Path(__file__).resolve().parents[2] / 'firmware' / \
    'EGO_One_Alpha_v0_9_0' / 'EGO_One_Alpha_v0_9_0.ino'


def sketch_public_key(sketch: pathlib.Path = SKETCH) -> str | None:
    """The PEM compiled into the firmware, or None when it cannot be read.

    EGO_OTA_PUBLIC_KEY is a C string concatenation of "-----BEGIN PUBLIC KEY-----\n"
    lines; this pulls the quoted parts back out so the key can be compared with
    the one the release is signed with.
    """
    try:
        text = sketch.read_text(encoding='utf-8')
    except OSError:
        return None
    match = re.search(r'EGO_OTA_PUBLIC_KEY\[\]\s*=\s*(.*?);', text, re.S)
    if not match:
        return None
    body = match.group(1)
    parts = re.findall(r'"((?:[^"\\]|\\.)*)"', body)
    if not parts:
        return None
    pem = ''.join(parts).replace('\\n', '\n')
    return pem if 'BEGIN PUBLIC KEY' in pem else None


def key_matches_sketch(key: pathlib.Path, sketch: pathlib.Path = SKETCH) -> tuple[bool, str]:
    """True when `key`'s public half is the one compiled into the sketch."""
    expected = sketch_public_key(sketch)
    if expected is None:
        return False, f'no EGO_OTA_PUBLIC_KEY found in {sketch}'
    with tempfile.NamedTemporaryFile(suffix='.pem') as pub:
        result = subprocess.run(['openssl', 'rsa', '-in', str(key), '-pubout', '-out', pub.name],
                                capture_output=True, text=True)
        if result.returncode != 0:
            return False, f'cannot read the private key: {result.stderr.strip()}'
        derived = pathlib.Path(pub.name).read_text(encoding='utf-8')
    # Compare the DER payload: whitespace and line wrapping are not meaningful.
    def payload(pem):
        return ''.join(line.strip() for line in pem.splitlines()
                       if line.strip() and not line.startswith('-----'))
    if payload(derived) == payload(expected):
        return True, 'the signing key matches EGO_OTA_PUBLIC_KEY'
    return False, 'the signing key does NOT match EGO_OTA_PUBLIC_KEY: the robot would refuse this image'


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image', required=True, type=pathlib.Path)
    parser.add_argument('--version', required=True)
    parser.add_argument('--key', required=True, type=pathlib.Path)
    parser.add_argument('--out', type=pathlib.Path)
    parser.add_argument('--device', default='*',
                        help="device id this image is for ('*' for any device)")
    parser.add_argument('--sketch', type=pathlib.Path, default=SKETCH,
                        help='sketch whose EGO_OTA_PUBLIC_KEY must match the signing key')
    parser.add_argument('--allow-foreign-key', action='store_true',
                        help='sign even when the key does not match the sketch (the robot '
                             'will refuse the image; only useful for tests)')
    args = parser.parse_args()

    image = args.image.read_bytes()
    if not image:
        print('image is empty', file=sys.stderr)
        return 2
    if not args.key.exists():
        print(f'private key not found: {args.key}', file=sys.stderr)
        return 2

    # A manifest signed with a key the robot does not hold is a silent failure:
    # the image downloads, the signature check fails, and the device keeps its
    # old firmware. Refuse to produce one.
    matches, why = key_matches_sketch(args.key, args.sketch)
    if not matches and not args.allow_foreign_key:
        print(why, file=sys.stderr)
        return 3
    if not matches:
        print(f'warning: {why}', file=sys.stderr)

    digest = hashlib.sha256(image).hexdigest()
    # Version 2 signs the bound digest: sha256(sha256(image) || version || device),
    # so the version and the device id cannot be rewritten in transit.
    bound = hashlib.sha256(
        hashlib.sha256(image).digest()
        + args.version.encode('utf-8')
        + args.device.encode('utf-8')
    ).digest()
    with tempfile.NamedTemporaryFile(suffix='.bound') as bound_file, \
            tempfile.NamedTemporaryFile(suffix='.sig') as signature:
        bound_file.write(bound)
        bound_file.flush()
        subprocess.run(
            ['openssl', 'dgst', '-sha256', '-sign', str(args.key), '-out', signature.name,
             bound_file.name],
            check=True,
        )
        signature_bytes = pathlib.Path(signature.name).read_bytes()
    if len(signature_bytes) != 256:
        print(f'unexpected signature length {len(signature_bytes)} (need RSA-2048)', file=sys.stderr)
        return 2

    out = args.out or args.image.with_suffix(args.image.suffix + '.manifest')
    out.write_text(
        'EGO-OTA 2\n'
        f'version={args.version}\n'
        f'size={len(image)}\n'
        f'device={args.device}\n'
        f'sha256={digest}\n'
        f'sig={signature_bytes.hex()}\n',
        encoding='utf-8',
    )
    print(f'wrote {out} ({len(image)} bytes, sha256 {digest[:16]}...)')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
