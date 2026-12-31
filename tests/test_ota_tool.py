"""End-to-end test for tools/ota/sign.py (S43).

The firmware trusts a manifest only if the signature covers
sha256( sha256(image) || version || device ). This test builds that manifest the
way a release would, then checks it the way the robot does: recompute the bound
digest, verify the signature with openssl, and compare the fields against the
strict parser's rules. A change to sign.py that stops matching the device fails
here, before anyone ships an image.

    python3 -m unittest tests.test_ota_tool -v
"""
import hashlib
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SIGN = ROOT / 'tools' / 'ota' / 'sign.py'


def openssl_available() -> bool:
    return subprocess.run(['openssl', 'version'], capture_output=True).returncode == 0


@unittest.skipUnless(openssl_available(), 'openssl is not installed')
class SignManifestTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)
        self.key = self.dir / 'ota-private.pem'
        self.pub = self.dir / 'ota-public.pem'
        subprocess.run(['openssl', 'genrsa', '-out', str(self.key), '2048'],
                       check=True, capture_output=True)
        subprocess.run(['openssl', 'rsa', '-in', str(self.key), '-pubout',
                        '-out', str(self.pub)], check=True, capture_output=True)
        # A fake but non-trivial image: sign.py does not care what it is.
        self.image = self.dir / 'firmware.bin'
        self.image.write_bytes(bytes((i * 37) & 0xFF for i in range(4096)))

    def tearDown(self):
        self.tmp.cleanup()

    def sign(self, version='1.6.0', device='ego-test'):
        result = subprocess.run(
            [sys.executable, str(SIGN), '--image', str(self.image),
             '--version', version, '--device', device, '--key', str(self.key)],
            capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        manifest = Path(str(self.image) + '.manifest')
        self.assertTrue(manifest.exists(), 'sign.py did not write <image>.manifest')
        return manifest.read_text(encoding='utf-8')

    @staticmethod
    def fields(text):
        out = {}
        for line in text.splitlines():
            if '=' in line:
                key, value = line.split('=', 1)
                out[key] = value
        return out

    def verify(self, text, version, device):
        """The device's rule, checked with openssl instead of mbedtls."""
        fields = self.fields(text)
        image_digest = hashlib.sha256(self.image.read_bytes()).digest()
        bound = hashlib.sha256(image_digest + version.encode() + device.encode()).digest()
        (self.dir / 'bound.bin').write_bytes(bound)
        (self.dir / 'sig.bin').write_bytes(bytes.fromhex(fields['sig']))
        result = subprocess.run(
            ['openssl', 'dgst', '-sha256', '-verify', str(self.pub),
             '-signature', str(self.dir / 'sig.bin'), str(self.dir / 'bound.bin')],
            capture_output=True, text=True)
        return result.returncode == 0

    def test_manifest_matches_the_device_format(self):
        text = self.sign()
        lines = text.splitlines()
        # Field order is what the strict parser expects.
        self.assertEqual(lines[0], 'EGO-OTA 2')
        self.assertTrue(lines[1].startswith('version='))
        self.assertTrue(lines[2].startswith('size='))
        self.assertTrue(lines[3].startswith('device='))
        self.assertTrue(lines[4].startswith('sha256='))
        self.assertTrue(lines[5].startswith('sig='))
        fields = self.fields(text)
        self.assertEqual(fields['version'], '1.6.0')
        self.assertEqual(fields['device'], 'ego-test')
        self.assertEqual(int(fields['size']), 4096)
        self.assertEqual(fields['sha256'], hashlib.sha256(self.image.read_bytes()).hexdigest())
        # 512 hex characters: RSA-2048.
        self.assertEqual(len(fields['sig']), 512)

    def test_signature_covers_image_version_and_device(self):
        text = self.sign(version='1.6.0', device='ego-test')
        self.assertTrue(self.verify(text, '1.6.0', 'ego-test'),
                        'a freshly signed manifest does not verify')
        # The version is inside the signature: relabelling it breaks the check,
        # which is what stops a downgrade being served as current.
        self.assertFalse(self.verify(text, '9.9.9', 'ego-test'))
        # So is the device id: a manifest meant for another robot is refused.
        self.assertFalse(self.verify(text, '1.6.0', 'ego-other'))

    def test_tampered_image_is_refused(self):
        text = self.sign()
        self.image.write_bytes(self.image.read_bytes() + b'\x00')
        self.assertFalse(self.verify(text, '1.6.0', 'ego-test'))

    def test_wildcard_device(self):
        text = self.sign(version='1.6.0', device='*')
        self.assertEqual(self.fields(text)['device'], '*')
        self.assertTrue(self.verify(text, '1.6.0', '*'))

    def test_empty_image_is_refused(self):
        self.image.write_bytes(b'')
        result = subprocess.run(
            [sys.executable, str(SIGN), '--image', str(self.image),
             '--version', '1.6.0', '--key', str(self.key)],
            capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('empty', (result.stderr + result.stdout).lower())


if __name__ == '__main__':
    unittest.main()
