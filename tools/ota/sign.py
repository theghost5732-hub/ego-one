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
import subprocess
import sys
import tempfile


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image', required=True, type=pathlib.Path)
    parser.add_argument('--version', required=True)
    parser.add_argument('--key', required=True, type=pathlib.Path)
    parser.add_argument('--out', type=pathlib.Path)
    args = parser.parse_args()

    image = args.image.read_bytes()
    if not image:
        print('image is empty', file=sys.stderr)
        return 2
    if not args.key.exists():
        print(f'private key not found: {args.key}', file=sys.stderr)
        return 2

    digest = hashlib.sha256(image).hexdigest()
    with tempfile.NamedTemporaryFile(suffix='.sig') as signature:
        subprocess.run(
            ['openssl', 'dgst', '-sha256', '-sign', str(args.key), '-out', signature.name,
             str(args.image)],
            check=True,
        )
        signature_bytes = pathlib.Path(signature.name).read_bytes()
    if len(signature_bytes) != 256:
        print(f'unexpected signature length {len(signature_bytes)} (need RSA-2048)', file=sys.stderr)
        return 2

    out = args.out or args.image.with_suffix(args.image.suffix + '.manifest')
    out.write_text(
        'EGO-OTA 1\n'
        f'version={args.version}\n'
        f'size={len(image)}\n'
        f'sha256={digest}\n'
        f'sig={signature_bytes.hex()}\n',
        encoding='utf-8',
    )
    print(f'wrote {out} ({len(image)} bytes, sha256 {digest[:16]}...)')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
