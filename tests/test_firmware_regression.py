"""Source-level regression tests for the EGO One firmware.

These run without hardware and without the ESP32 toolchain:

    python3 -m unittest discover -s tests -p 'test_*.py'

They lock in the security properties and the v0.9.0 face behaviour that must
not regress, and they fail on the unsafe C string functions that caused the
2026-11 findings.
"""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SKETCH_DIR = ROOT / 'firmware' / 'EGO_One_Alpha_v0_9_0'
SRC = SKETCH_DIR / 'EGO_One_Alpha_v0_9_0.ino'
CODE = SRC.read_text(encoding='utf-8')
CORE = (SKETCH_DIR / 'ego_core.cpp').read_text(encoding='utf-8')
CORE_H = (SKETCH_DIR / 'ego_core.h').read_text(encoding='utf-8')


class Version(unittest.TestCase):
    def test_one_version_string(self):
        # The version lives in exactly one place. This test used to pin the
        # literal, which meant every release edited the test; it now checks the
        # shape and that nothing else hard-codes a version.
        import re

        matches = re.findall(r'FIRMWARE_VERSION\[\] = "(\d+\.\d+\.\d+)"', CODE)
        self.assertEqual(len(matches), 1, f"expected one version constant, got {matches}")
        self.assertIn('EGO ONE FIRMWARE v%s', CODE)
        # The OLED banner and the serial banner both print the constant: a
        # release must not ship with a display that disagrees with STATUS/PONG.
        self.assertNotIn('drawStr(3, 12, "EGO ONE / v', CODE)
        self.assertIn('"EGO ONE / v%s", FIRMWARE_VERSION', CODE)

    def test_core_module_included(self):
        self.assertIn('#include "ego_core.h"', CODE)


class Security(unittest.TestCase):
    def test_no_tls_insecure_shortcut(self):
        # Comments are allowed to mention setInsecure() (the OTA code explains
        # why it builds its own client); a call is not.
        code_only = '\n'.join(line for line in CODE.splitlines()
                              if not line.strip().startswith('//'))
        for pattern in ('.setInsecure()', 'setInsecureClient', 'verifyNone'):
            self.assertNotIn(pattern, code_only)

    def test_no_unbounded_c_string_calls(self):
        # strcpy/strcat/sprintf/gets have no place in firmware that parses
        # attacker-controlled UDP and serial input.
        for pattern in ('strcpy(', 'strcat(', 'sprintf(', 'gets('):
            self.assertNotIn(pattern, CODE, f'{pattern} found in firmware')
        self.assertNotIn('strcpy(', CORE)
        self.assertNotIn('strcat(', CORE)

    def test_no_hardcoded_credentials(self):
        self.assertNotRegex(CODE, r'password\s*=\s*"')
        self.assertNotRegex(CODE, r'ssid\s*=\s*"[^"]')
        self.assertIn('credentials are compiled into the firmware', CODE)

    def test_pairing_token_never_compiled_in(self):
        self.assertIn('pairToken[33] = {0}', CODE)
        self.assertIn('esp_random()', CODE)
        self.assertIn('preferences.putString("token", pairToken)', CODE)

    def test_token_is_hmac_constant_time(self):
        self.assertIn('constantTimeEqual', CORE)
        self.assertIn('hmacSha256', CORE)

    def test_parser_is_bounded(self):
        self.assertIn('kMaxCommandLen', CORE_H)
        self.assertIn('kMaxArgs', CORE_H)
        self.assertIn('refuse, never truncate', CORE)

    def test_udp_commands_require_pairing(self):
        self.assertIn('void processUdpCommand(', CODE)
        # v1.5.0: one authorization module for every channel, a nonce per
        # command, and pairing that needs a code shown on the device.
        self.assertIn('lanAuth.authorizeLine(', CODE)
        self.assertIn('if (!lanAuth.paired())', CODE)
        self.assertIn('pairing.confirm(', CODE)
        self.assertNotIn('audioHostToken', CODE)

    def test_security_monitor_is_receive_only(self):
        self.assertIn('receive-only management-frame detector', CODE)
        self.assertNotIn('esp_wifi_80211_tx', CODE)

    def test_no_deauth_transmitter(self):
        self.assertNotIn('WIFI_REASON_', CODE)


class SignedOta(unittest.TestCase):
    def test_ota_requires_https(self):
        self.assertIn('ERR OTA requires https', CODE)

    def test_failed_check_aborts_before_commit(self):
        body = CODE.split('static void egoOtaRun(const char* url) {', 1)[1].split('static void egoOtaStatus() {', 1)[0]
        self.assertIn('Update.abort();', body)
        # The signature check must run before Update.end().
        self.assertLess(body.index('otaJob.finish(egoOtaVerify'), body.index('Update.end(true)'))

    def test_public_key_only_in_repo(self):
        self.assertIn('EGO_OTA_PUBLIC_KEY', CODE)
        self.assertNotIn('BEGIN RSA PRIVATE KEY', CODE)
        self.assertNotIn('BEGIN PRIVATE KEY', CODE)

    def test_rollback_window_enforced(self):
        self.assertIn('OTA_ROLLBACK_WINDOW_MS', CODE)
        self.assertIn('esp_ota_set_boot_partition', CODE)
        self.assertIn('egoOtaRollbackTick(now);', CODE)

    def test_ota_commands_present(self):
        for token in ('OTA UPDATE', 'OTA STATUS', 'OTA CONFIRM'):
            self.assertIn(token, CODE)


class MqttTls(unittest.TestCase):
    def test_mqtt_is_tls_only(self):
        self.assertIn('mqttClient.setCACert(EGO_MQTT_ROOT_CA);', CODE)
        self.assertNotIn('mqttClient.setInsecure', CODE)
        self.assertNotIn('WiFiClient mqttClient', CODE)

    def test_mqtt_commands_require_auth(self):
        body = CODE.split('static void egoMqttHandleIncoming() {', 1)[1].split('static void egoMqttTick(', 1)[0]
        self.assertIn('lanAuth.authorizeLine(publish.payload', body)

    def test_mqtt_has_backoff(self):
        self.assertIn('ego::mqtt::Backoff mqttBackoff', CODE)
        self.assertIn('mqttBackoff.next()', CODE)
        self.assertIn('mqttBackoff.reset()', CODE)

    def test_no_broker_secrets_in_repo(self):
        self.assertNotIn('broker.example.com', CODE)
        self.assertTrue((SKETCH_DIR / 'secrets.h.example').exists())
        self.assertIn('secrets.h', (ROOT / '.gitignore').read_text(encoding='utf-8'))


class WebSocketTls(unittest.TestCase):
    def test_ws_is_tls_only(self):
        # v1.5.2: the dashboard host is not the MQTT broker, so the WebSocket
        # client verifies it with its own CA (which defaults to the MQTT one).
        self.assertIn('wsClient.setCACert(EGO_WS_ROOT_CA);', CODE)
        self.assertIn('#define EGO_WS_ROOT_CA EGO_MQTT_ROOT_CA', CODE)
        self.assertNotIn('wsClient.setInsecure', CODE)

    def test_ws_verifies_accept(self):
        self.assertIn('ego::ws::verifyAccept(key, acceptValue)', CODE)
        self.assertIn('bad Sec-WebSocket-Accept', CODE)

    def test_ws_commands_require_auth(self):
        body = CODE.split('static void egoWsHandleIncoming() {', 1)[1].split('static void egoWsTick(', 1)[0]
        self.assertIn('lanAuth.authorizeLine(frame.payload', body)


class DiscoveryAndProvisioning(unittest.TestCase):
    def test_mdns_name(self):
        self.assertIn('MDNS.begin("ego-one")', CODE)

    def test_heartbeat_fields(self):
        for field in ('host_last_seen_s', 'commands_ok', 'commands_rejected', 'rssi', 'mqtt', 'ws'):
            self.assertIn(f'"{field}"', CODE)

    def test_provisioning_requires_token(self):
        body = CODE.split('static void egoProvisionTick(uint32_t now) {', 1)[1].split('// ------------------------------ Network', 1)[0]
        self.assertIn('strcmp(token, pairToken) == 0', body)

    def test_provisioning_window_is_time_boxed(self):
        self.assertIn('300000UL', CODE)
        self.assertIn('window expired', CODE)

    def test_provisioning_never_logs_password(self):
        body = CODE.split('static void egoProvisionTick(uint32_t now) {', 1)[1].split('// ------------------------------ Network', 1)[0]
        self.assertNotIn('Serial.print(password)', body)
        self.assertNotIn('Serial.println(password)', body)


class Features(unittest.TestCase):
    def test_50_expression_presets_retained(self):
        # The preset table lives in the face engine module (v1.0.0 refactor).
        self.assertIn('EXPRESSION_COUNT', CODE)
        faces = (SKETCH_DIR / 'src' / 'ego_faces.cpp').read_text(encoding='utf-8')
        rows = re.findall(r'\{"[a-z_]+",\s*\d+,\s*\d+,', faces)
        self.assertGreaterEqual(len(rows), 50)

    def test_router_commands_present(self):
        self.assertIn('strcmp(name, "ROUTER")', CODE)
        for action in ('LIST', 'ADD', 'SELECT', 'ASK', 'DELTA', 'DONE', 'FAILOVER'):
            self.assertIn(f'strcmp(action, "{action}")', CODE)

    def test_router_is_provider_agnostic(self):
        self.assertIn('class RouterState', CORE_H)
        self.assertIn('addProvider', CORE_H)
        self.assertIn('failover', CORE_H)

    def test_timers_notifications_personas(self):
        self.assertIn('class TimerStore', CORE_H)
        self.assertIn('NOTIFY', CODE)
        self.assertIn('PERSONA calm|playful|focused', CODE)

    def test_on_device_tests_are_callable(self):
        self.assertIn('static void egoRunOnDeviceTests()', CODE)
        self.assertIn('egoRunOnDeviceTests();', CODE)

    def test_self_test_present(self):
        self.assertIn('static void egoSelfTest()', CODE)

    def test_battery_unknown_is_not_guessed(self):
        self.assertIn('return 255;', CODE)
        self.assertIn('battery=unknown', CODE)


class FaceBehaviourKept(unittest.TestCase):
    def setUp(self):
        self.faces = (SKETCH_DIR / 'src' / 'ego_faces.cpp').read_text(encoding='utf-8')

    def test_face_engine_module_present(self):
        self.assertIn('namespace ego', self.faces)
        self.assertIn('faces', self.faces)
        self.assertIn('#include "ego_faces.h"', CODE)

    def test_wink_supported(self):
        self.assertTrue('wink' in self.faces.lower())

    def test_heart_eyes_supported(self):
        self.assertTrue('heart' in self.faces.lower())

    def test_blinking_present(self):
        self.assertTrue('blink' in self.faces.lower())

    def test_nonblocking_loop_kept(self):
        body = CODE.split('void loop() {', 1)[1].split('\n}', 1)[0]
        for call in ('handleSerialCommands()', 'egoFeatureTick(now)', 'updateNetwork(now)',
                     'updateMicrophone()', 'updateSpeaker(now)', 'updateTouch(now)',
                     'updateFaceAnimation(now)'):
            self.assertIn(call, body)


if __name__ == '__main__':
    unittest.main(verbosity=2)
