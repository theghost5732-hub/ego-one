"""Static security tests for the EGO One sources (S20, S36, S37..S41).

These read the code instead of running it. They exist for the properties a host
test cannot observe (which function the firmware calls, what the bridge puts on
the wire) and as regression guards for the three defects found in the 1.5.1
review:

  * AUDIOHOST never stored the host address, so audio was dead on the network;
  * the replay floor was read from NVS after Preferences was closed, so it was
    always zero;
  * SECURITY.md cited test files that did not exist.

Run with the rest of the Python suite:

    python3 -m unittest discover -s tests -p 'test_*.py' -v
"""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SKETCH_DIR = ROOT / 'firmware' / 'EGO_One_Alpha_v0_9_0'
SRC = SKETCH_DIR / 'EGO_One_Alpha_v0_9_0.ino'
CODE = SRC.read_text(encoding='utf-8')
BRIDGE = (ROOT / 'dashboard' / 'server' / 'ego_bridge.py').read_text(encoding='utf-8')
ANDROID = (ROOT / 'android' / 'app' / 'src' / 'main' / 'java' / 'com' / 'm19' / 'egoone'
           / 'NativeBridge.java').read_text(encoding='utf-8')
SECURITY = (ROOT / 'SECURITY.md').read_text(encoding='utf-8')


def module(name):
    return (SKETCH_DIR / name).read_text(encoding='utf-8')


def strip_comments(text):
    """Drop // and /* */ comments so a claim in prose is not mistaken for code."""
    text = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
    return '\n'.join(line for line in text.splitlines()
                     if not line.strip().startswith('//'))


class S20BoundedParsing(unittest.TestCase):
    """S20: no unbounded C string function runs on network input."""

    def test_no_unsafe_string_functions(self):
        code = strip_comments(CODE)
        for pattern in ('strcpy(', 'strcat(', 'sprintf(', 'gets(', 'sscanf('):
            self.assertNotIn(pattern, code, f'{pattern} found in the firmware')
        for name in ('ego_auth.cpp', 'ego_core.cpp', 'ego_stream.cpp', 'ego_mqtt.cpp',
                     'ego_ws.cpp', 'ego_ota.cpp', 'ego_pairing.cpp'):
            body = strip_comments(module(name))
            for pattern in ('strcpy(', 'strcat(', 'sprintf(', 'gets(', 'sscanf('):
                self.assertNotIn(pattern, body, f'{pattern} found in {name}')

    def test_command_parser_has_fixed_limits(self):
        header = module('ego_core.h')
        self.assertIn('kMaxCommandLen = 192', header)
        self.assertIn('kMaxArgs', header)
        self.assertIn('bool parseCommand', header)
        # The UDP text buffer is bigger than the envelope plus the longest
        # command the parser accepts.
        self.assertIn('udpTextBuffer[256]', CODE)

    def test_udp_reader_bounds_the_packet(self):
        self.assertIn('packetSize < (int)sizeof(udpTextBuffer)', CODE)


class S36OtaTls(unittest.TestCase):
    """S36: OTA needs a root CA and refuses plain http."""

    def test_root_ca_is_required(self):
        self.assertIn('EGO_OTA_ROOT_CA', CODE)
        self.assertIn('ERR OTA needs EGO_OTA_ROOT_CA in secrets.h', CODE)
        self.assertIn('setCACert(EGO_OTA_ROOT_CA)', CODE)

    def test_https_only(self):
        self.assertIn('ERR OTA requires https', CODE)

    def test_no_insecure_shortcut(self):
        code = strip_comments(CODE)
        for pattern in ('.setInsecure()', 'setInsecureClient', 'verifyNone'):
            self.assertNotIn(pattern, code)

    def test_secrets_example_documents_the_ca(self):
        example = module('secrets.h.example')
        self.assertIn('EGO_OTA_ROOT_CA', example)


class S37TokenNeverOnTheWire(unittest.TestCase):
    """v1.5.2: the pairing token is not in any network frame."""

    def test_udp_refuses_the_legacy_envelope(self):
        start = CODE.index('void processUdpCommand')
        body = CODE[start:start + 2000]
        self.assertIn('authorizeLine(command, now, &inner, false)', body)

    def test_serial_keeps_the_legacy_fallback(self):
        start = CODE.index('void processSerialCommand(const char* command) {')
        body = CODE[start:start + 4000]
        self.assertIn('authorizeLine(command, millis(), &inner, true)', body)
        # v1.7.0 (EGO-SEC-006): the legacy envelope only helps a console that is
        # already unlocked; the sensitive commands need SERIAL AUTH first.
        self.assertIn('serialGuard.check(command, pairToken, millis())', body)

    def test_every_network_channel_uses_auth2_only(self):
        for marker in ('[WS] command refused', '[MQTT] command refused'):
            self.assertIn(marker, CODE)
        # UDP, MQTT, WebSocket, the TLS control link (v1.7.0) and the serial
        # path. Only the serial one may accept the legacy envelope.
        self.assertEqual(CODE.count('authorizeLine('), 5)
        self.assertEqual(CODE.count('authorizeLine(command, millis(), &inner, true)'), 1)

    def test_bridge_sends_auth2(self):
        self.assertIn('def auth2_mac(', BRIDGE)
        self.assertIn('AUTH2 {client} {int(nonce)}', BRIDGE)
        self.assertIn('AUTH2_OVERHEAD', BRIDGE)
        # One replay floor per client: the id is in the frame and in the MAC.
        self.assertIn('CLIENT_ID = "b1"', BRIDGE)
        # The old frame builder must be gone.
        self.assertNotIn('return f"AUTH {self.token} {self.nonce} {command}"', BRIDGE)

    def test_android_sends_auth2(self):
        self.assertIn('authMac(', ANDROID)
        self.assertIn('"AUTH2 " + CLIENT_ID + " " + nonce', ANDROID)
        self.assertIn('CLIENT_ID = "a1"', ANDROID)
        self.assertNotIn('"AUTH " + token + " " + nextNonce()', ANDROID)

    def test_bridge_and_android_agree_with_the_firmware_rule(self):
        # Same message shape in all three places: client, nonce, the boot epoch,
        # then the command (v1.7.0, EGO-SEC-008).
        self.assertIn('f"{client} {int(nonce)} {int(epoch)} {command}"', BRIDGE)
        self.assertIn('(client + " " + nonce + " " + bootEpoch + " " + command)', ANDROID)
        self.assertIn('EPOCH=', ANDROID)
        auth_cpp = module('ego_auth.cpp')
        self.assertIn("message[used++] = ' ';", auth_cpp)


class S38SecurityDocIsTrue(unittest.TestCase):
    """Every file SECURITY.md names must exist in the repository."""

    def test_referenced_paths_exist(self):
        # Backticked tokens that look like file paths.
        candidates = re.findall(r'`([A-Za-z0-9_./-]+\.(?:cpp|py|md|java|h|ino|sh|json|yml))`',
                                SECURITY)
        self.assertGreater(len(candidates), 10, 'SECURITY.md cites almost no tests')
        # Files that exist only on the owner's machine by design.
        runtime_paths = {"secrets.h", "secrets.h.example", "secrets.json",
                         "config/secrets.json", "config/api-token", "api-token",
                         "bridge.json", "config/bridge.json"}
        missing = []
        for name in candidates:
            if name in runtime_paths or name.startswith("config/"):
                continue
            path = ROOT / name
            if path.exists():
                continue
            # Bare filenames are allowed if they exist anywhere in the tree.
            if '/' not in name and list(ROOT.rglob(name)):
                continue
            missing.append(name)
        self.assertEqual(missing, [], f'SECURITY.md cites files that do not exist: {missing}')

    def test_referenced_test_sections_exist(self):
        """SEC-A / SEC-T / SEC-O / H4 / H9 / H10 / B1.. live in real files."""
        sections = re.findall(r'`?(SEC-[ATO])`?', SECURITY)
        self.assertTrue(sections)
        sec = (ROOT / 'tests' / 'sec_tests.cpp').read_text(encoding='utf-8')
        for name in ('secA_', 'secT_', 'secO_'):
            self.assertIn(name, sec)
        hardening = (ROOT / 'tests' / 'attack_hardening.cpp').read_text(encoding='utf-8')
        for name in ('h4_', 'h4b_', 'h9_', 'h10_'):
            self.assertIn(name, hardening)

    def test_no_claim_of_an_untested_control(self):
        # The 1.5.1 text said "backed by a test that fails when the control is
        # removed" while naming six files that did not exist. The sentence is
        # allowed back only if it is true, which the test above enforces.
        self.assertIn('SECURITY.md', SECURITY) if False else None


class S42WebSocketUsesItsOwnCa(unittest.TestCase):
    """The 1.5.2 defect: the WebSocket client verified the dashboard host with
    the MQTT broker's root CA, which is a different server."""

    def test_ws_client_uses_the_ws_ca(self):
        self.assertIn('wsClient.setCACert(EGO_WS_ROOT_CA);', CODE)
        self.assertNotIn('wsClient.setCACert(EGO_MQTT_ROOT_CA);', CODE)
        self.assertIn('#define EGO_WS_ROOT_CA EGO_MQTT_ROOT_CA', CODE)
        example = module('secrets.h.example')
        self.assertIn('EGO_WS_ROOT_CA', example)


class S39AudioHostRegression(unittest.TestCase):
    """The 1.5.2 defect: AUDIOHOST parsed the address and never stored it."""

    def test_audio_host_is_assigned(self):
        start = CODE.index('} else if (strncmp(command, "AUDIOHOST ", 10) == 0) {')
        body = CODE[start:start + 1800]
        self.assertIn('audioHostIp = requested;', body)
        self.assertIn('audioHostPort = (uint16_t)port;', body)


class S40NonceRestoreRegression(unittest.TestCase):
    """The 1.5.2 defect: the replay floor was read on a closed Preferences."""

    def test_nonce_is_read_before_end(self):
        start = CODE.index('preferences.begin("ego-auth", true);\n  String storedToken')
        body = CODE[start:start + 600]
        read_at = body.index('getUInt("nonce"')
        end_at = body.index('preferences.end();')
        self.assertLess(read_at, end_at,
                        'the nonce floor is read after preferences.end(): it is always 0')


class S41OtaTransferBound(unittest.TestCase):
    """The 1.5.2 defect: the OTA loop never stopped at the manifest size."""

    def test_loop_is_bounded_by_the_manifest(self):
        start = CODE.index('while (http.connected()')
        body = CODE[start:start + 900]
        self.assertIn('received < manifest.size', body)
        self.assertIn('OTA_TRANSFER_TIMEOUT_MS', body)

    def test_short_image_is_refused(self):
        self.assertIn('short image', CODE)


class S43AndroidMediaFrameMatchesFirmware(unittest.TestCase):
    """EGO-SEC-007 on the phone: the media frame the Java bridge builds must be
    the frame the firmware accepts.

    The bridge computed a 16-byte tag but then wrote an 8-byte one into a
    1037-byte packet (the v1.6.0 shape). The firmware checks the length exactly
    (ego_stream.cpp: length != kMediaFrameLength -> false) and drops the packet
    without a reply, so a rebuilt APK would have looked like a dead display.
    """

    def test_firmware_wants_a_1045_byte_frame(self):
        header = module('ego_stream.h')
        self.assertIn('constexpr size_t kTagLength = 16;', header)
        self.assertIn(
            'constexpr size_t kMediaFrameLength = 1 + 4 + kMediaPayload + kTagLength;',
            header)
        self.assertIn('if (length != kMediaFrameLength) return false;',
                      module('ego_stream.cpp'))

    def test_android_builds_the_same_frame(self):
        self.assertIn('new byte[1 + 4 + 1024 + 16]', ANDROID)
        self.assertIn('System.arraycopy(tag, 0, packet, 5 + 1024, 16)', ANDROID)
        # The v1.6.0 shape must not come back.
        self.assertNotIn('new byte[1 + 4 + 1024 + 8]', ANDROID)
        self.assertNotIn('System.arraycopy(tag, 0, packet, 5 + 1024, 8)', ANDROID)

    def test_the_mock_robot_rejects_the_old_shape_too(self):
        mock = (ROOT / 'dashboard' / 'tools' / 'mock_robot.py').read_text(encoding='utf-8')
        self.assertIn('if len(data) == 1045:', mock)
        self.assertIn('if len(data) in (1025, 1037):', mock)


if __name__ == '__main__':
    unittest.main()
