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
    parser.add_argument('--device', default='*',
                        help="device id this image is for ('*' for any device)")
    args = parser.parse_args()

    image = args.image.read_bytes()
    if not image:
        print('image is empty', file=sys.stderr)
        return 2
    if not args.key.exists():
        print(f'private key not found: {args.key}', file=sys.stderr)
        return 2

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
