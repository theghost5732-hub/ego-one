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

    def sign(self, version='1.6.0', device='ego-test', sketch=None, extra=()):
        # --allow-foreign-key: these tests check the manifest format with a key
        # made at test time, not the key binding (that is its own test).
        args = [sys.executable, str(SIGN), '--image', str(self.image),
                '--version', version, '--device', device, '--key', str(self.key),
                '--allow-foreign-key']
        if sketch is not None:
            args += ['--sketch', str(sketch)]
        args += list(extra)
        result = subprocess.run(args, capture_output=True, text=True)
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

    def write_sketch(self, public_pem, path=None):
        """A minimal sketch with the same key string shape as the real one."""
        lines = ''.join(f'    "{line}\\n"\n' for line in public_pem.strip().splitlines())
        sketch = path or (self.dir / 'sketch.ino')
        sketch.write_text(
            'static const char EGO_OTA_PUBLIC_KEY[] =\n' + lines + ';\n',
            encoding='utf-8')
        return sketch

    def test_signing_key_must_match_the_sketch(self):
        # The failure this guards against is silent: the robot downloads the
        # image, the signature check fails, and it keeps its old firmware.
        sketch = self.write_sketch(self.pub.read_text(encoding='utf-8'))
        # A matching key signs normally.
        result = subprocess.run(
            [sys.executable, str(SIGN), '--image', str(self.image),
             '--version', '1.6.0', '--key', str(self.key), '--sketch', str(sketch)],
            capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        # A different key is refused, and no manifest is written.
        other = self.dir / 'other.pem'
        subprocess.run(['openssl', 'genrsa', '-out', str(other), '2048'],
                       check=True, capture_output=True)
        manifest = Path(str(self.image) + '.manifest')
        if manifest.exists():
            manifest.unlink()
        result = subprocess.run(
            [sys.executable, str(SIGN), '--image', str(self.image),
             '--version', '1.6.0', '--key', str(other), '--sketch', str(sketch)],
            capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('does NOT match', result.stderr)
        self.assertFalse(manifest.exists(), 'a manifest was written with a foreign key')

    def test_missing_key_in_sketch_is_refused(self):
        sketch = self.dir / 'empty.ino'
        sketch.write_text('// no key here\n', encoding='utf-8')
        result = subprocess.run(
            [sys.executable, str(SIGN), '--image', str(self.image),
             '--version', '1.6.0', '--key', str(self.key), '--sketch', str(sketch)],
            capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('EGO_OTA_PUBLIC_KEY', result.stderr)

    def test_the_repository_sketch_has_a_parseable_key(self):
        # If the key block in the sketch stops parsing, every release would be
        # refused; catch that here instead of at signing time.
        import importlib.util
        spec = importlib.util.spec_from_file_location('sign_ota', SIGN)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        pem = module.sketch_public_key()
        self.assertIsNotNone(pem, 'EGO_OTA_PUBLIC_KEY in the sketch did not parse')
        self.assertIn('BEGIN PUBLIC KEY', pem)
        self.assertIn('END PUBLIC KEY', pem)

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
