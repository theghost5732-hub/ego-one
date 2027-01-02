"""test_release_signing.py — the release build must be signed with a key that is
not in this repository, and must refuse to build without one (EGO-SEC-003).

Checks the Gradle configuration, the git-ignore rules, the documented policy and
the absence of key material. It cannot build an APK (no Android SDK in CI), so
it checks the configuration that decides how the APK is signed.
"""

import os
import re
import subprocess
import unittest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ANDROID = os.path.join(REPO, "android")
GRADLE = os.path.join(ANDROID, "app", "build.gradle")
DOC = os.path.join(REPO, "docs", "release-signing.md")


def read(path):
    with open(path, encoding="utf-8") as handle:
        return handle.read()


class GradleSigning(unittest.TestCase):
    def setUp(self):
        self.text = read(GRADLE)

    def test_release_signing_config_exists(self):
        self.assertIn("signingConfigs {", self.text)
        self.assertIn("release {", self.text)
        self.assertIn("signingConfig signingConfigs.release", self.text)

    def test_reads_properties_and_environment(self):
        self.assertIn('rootProject.file("keystore.properties")', self.text)
        self.assertIn("EGO_KEYSTORE", self.text)
        self.assertIn("EGO_KEYSTORE_PASSWORD", self.text)
        self.assertIn("EGO_KEY_ALIAS", self.text)
        self.assertIn("EGO_KEY_PASSWORD", self.text)

    def test_no_debug_fallback_for_release(self):
        # The release build type must not be handed the debug key.
        release_block = self.text.split("release {", 1)[1]
        self.assertNotIn("debug.keystore", release_block)
        self.assertIn("GradleException", self.text)

    def test_properties_example_has_no_secret(self):
        example = read(os.path.join(ANDROID, "keystore.properties.example"))
        self.assertIn("storeFile=", example)
        for line in example.splitlines():
            if line.startswith("storePassword=") or line.startswith("keyPassword="):
                self.assertEqual(line.split("=", 1)[1].strip(), "",
                                 "the example must not carry a password")


class NoKeyInTheRepository(unittest.TestCase):
    def test_keystore_properties_is_ignored(self):
        text = read(os.path.join(REPO, ".gitignore"))
        for pattern in ("keystore.properties", "*.p12", "*.jks", "*.keystore"):
            self.assertIn(pattern, text, f".gitignore does not cover {pattern}")

    def test_no_keystore_is_tracked(self):
        try:
            result = subprocess.run(["git", "ls-files"], cwd=REPO,
                                    capture_output=True, text=True, check=True)
        except (OSError, subprocess.CalledProcessError):
            self.skipTest("git is not available")
        for path in result.stdout.splitlines():
            lowered = path.lower()
            for suffix in (".p12", ".jks", ".keystore"):
                self.assertFalse(lowered.endswith(suffix),
                                 f"{path} is a keystore and is tracked")
            self.assertFalse(lowered.endswith("/keystore.properties"),
                             f"{path} holds the keystore password")


class DocumentedPolicy(unittest.TestCase):
    def setUp(self):
        self.text = read(DOC)

    def test_records_the_fingerprint(self):
        match = re.search(r"SHA-256 fingerprint \| `([0-9A-F:]+)`", self.text)
        self.assertIsNotNone(match, "the certificate fingerprint is not recorded")
        self.assertEqual(len(match.group(1).split(":")), 32)

    def test_says_what_losing_the_key_costs(self):
        self.assertIn("new package identity", self.text)
        self.assertIn("cannot be upgraded in place", self.text)

    def test_names_the_vault_entry(self):
        self.assertIn("EGO One Android release keystore", self.text)

    def test_says_the_build_is_unverified(self):
        self.assertIn("not verified", self.text.lower())


class GenerationScript(unittest.TestCase):
    def test_script_exists_and_does_not_print_the_password(self):
        path = os.path.join(ANDROID, "tools", "make_release_keystore.sh")
        self.assertTrue(os.path.isfile(path))
        text = read(path)
        self.assertIn("keytool -genkeypair", text)
        # The password must never be echoed: it goes into a file, and the file is
        # what gets stored in the vault.
        self.assertNotIn("echo $PASSWORD", text)
        self.assertNotIn('echo "$(cat "$PASS_FILE")"', text)


if __name__ == "__main__":
    unittest.main(verbosity=2)
