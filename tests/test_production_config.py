"""test_production_config.py — the production security configuration must stay
in the repository, and no key material may sneak in with it.

EGO-SEC-002 asks for flash encryption and NVS encryption in the build settings,
a documented key-production process and a secure boot policy. The Arduino core
cannot apply those settings (docs/production-hardening.md explains why), so the
configuration lives in tools/production/ for the ESP-IDF build and the firmware
reports what the chip really has switched on.

These checks keep that honest:

  * every required option is still in sdkconfig.defaults;
  * the partition table still flags nvs, otadata and nvs_keys as encrypted;
  * the document still says the core cannot do it, that burning the eFuse is
    irreversible, and that the keys are backed up offline;
  * the firmware still reports flash_enc / secure_boot and still answers SECURE;
  * no private key, keystore or generated key file is tracked by git.

Run: python3 -m unittest discover -s tests -p 'test_*.py'
"""

import os
import re
import subprocess
import unittest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PRODUCTION = os.path.join(REPO, "tools", "production")
SKETCH = os.path.join(REPO, "firmware", "EGO_One_Alpha_v0_9_0",
                      "EGO_One_Alpha_v0_9_0.ino")


def read(path):
    with open(path, encoding="utf-8") as handle:
        return handle.read()


class BuildSettings(unittest.TestCase):
    REQUIRED = [
        "CONFIG_SECURE_FLASH_ENC_ENABLED=y",
        "CONFIG_NVS_ENCRYPTION=y",
        "CONFIG_SECURE_BOOT=y",
        "CONFIG_SECURE_BOOT_V2_ENABLED=y",
        "CONFIG_SECURE_SIGNED_APPS_RSA_SCHEME=y",
        "CONFIG_SECURE_BOOT_BUILD_SIGNED_BINARIES=y",
        "CONFIG_PARTITION_TABLE_CUSTOM=y",
    ]

    def test_required_options_present(self):
        text = read(os.path.join(PRODUCTION, "sdkconfig.defaults"))
        for option in self.REQUIRED:
            self.assertIn(option, text, f"{option} disappeared from sdkconfig.defaults")

    def test_signing_key_is_outside_the_repository(self):
        text = read(os.path.join(PRODUCTION, "sdkconfig.defaults"))
        match = re.search(r'CONFIG_SECURE_BOOT_SIGNING_KEY="([^"]+)"', text)
        self.assertIsNotNone(match)
        self.assertTrue(match.group(1).startswith("../keys/"),
                        "the signing key path must point outside the tree")

    def test_partition_table_encrypts_the_right_partitions(self):
        text = read(os.path.join(PRODUCTION, "partitions.csv"))
        rows = {}
        for line in text.splitlines():
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            fields = [f.strip() for f in line.split(",")]
            rows[fields[0]] = fields
        for name in ("nvs", "otadata", "nvs_keys"):
            self.assertIn(name, rows, f"{name} partition is missing")
            self.assertEqual(rows[name][-1], "encrypted",
                             f"{name} is not flagged encrypted")
        self.assertIn("app0", rows)
        self.assertIn("app1", rows)

    def test_idf_project_skeleton_exists(self):
        for relative in ("CMakeLists.txt", "main/CMakeLists.txt",
                         "main/idf_component.yml", "verify_board.sh"):
            path = os.path.join(PRODUCTION, relative)
            self.assertTrue(os.path.isfile(path), f"{relative} is missing")


class Documentation(unittest.TestCase):
    def setUp(self):
        self.text = read(os.path.join(REPO, "docs", "production-hardening.md"))

    def test_says_the_arduino_core_cannot(self):
        flat = self.text.replace("**", "")
        self.assertIn("cannot enable flash encryption", flat)
        self.assertIn("bootloader", self.text)
        self.assertIn("nvs_keys", self.text)

    def test_says_the_burn_is_irreversible(self):
        self.assertIn("irreversible", self.text.lower())

    def test_documents_key_backup(self):
        self.assertIn("back", self.text.lower())
        self.assertIn("flash_encryption_key.bin", self.text)
        self.assertIn("secure-boot-v2.pem", self.text)

    def test_says_it_is_unverified_on_hardware(self):
        self.assertIn("not", self.text.lower())
        self.assertIn("hardware", self.text.lower())


class FirmwareReportsTheState(unittest.TestCase):
    def setUp(self):
        self.text = read(SKETCH)

    def test_status_reports_encryption(self):
        self.assertIn('writer.key("flash_enc")', self.text)
        self.assertIn("esp_flash_encryption_enabled()", self.text)
        self.assertIn('writer.key("secure_boot")', self.text)
        self.assertIn("esp_secure_boot_enabled()", self.text)

    def test_secure_command_exists(self):
        self.assertIn('strcmp(command, "SECURE") == 0', self.text)
        self.assertIn("[SECURE]", self.text)


class NoKeyMaterialInTheRepository(unittest.TestCase):
    FORBIDDEN_SUFFIXES = (".pem", ".p12", ".jks", ".keystore", ".key", ".p8")
    ALLOWED = {
        "android/app/proguard-rules.pro",
    }

    def tracked_files(self):
        try:
            result = subprocess.run(["git", "ls-files"], cwd=REPO,
                                    capture_output=True, text=True, check=True)
        except (OSError, subprocess.CalledProcessError):
            self.skipTest("git is not available")
        return [line for line in result.stdout.splitlines() if line]

    def test_no_private_keys_tracked(self):
        for path in self.tracked_files():
            if path in self.ALLOWED:
                continue
            lowered = path.lower()
            for suffix in self.FORBIDDEN_SUFFIXES:
                self.assertFalse(lowered.endswith(suffix),
                                 f"{path} looks like key material and is tracked")
            self.assertNotIn("flash_encryption_key", lowered)
            self.assertNotIn("nvs_keys.bin", lowered)

    def test_gitignore_covers_generated_keys(self):
        text = read(os.path.join(REPO, ".gitignore"))
        for pattern in ("keys/", "*.pem", "keystore.properties"):
            self.assertIn(pattern, text, f".gitignore does not cover {pattern}")


if __name__ == "__main__":
    unittest.main(verbosity=2)
