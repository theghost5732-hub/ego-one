from pathlib import Path
import unittest

SRC = Path(__file__).resolve().parent / 'EGO_One_Alpha_v0_9_0.ino'
CODE = SRC.read_text(encoding='utf-8')

class FirmwareRegression(unittest.TestCase):
    def test_version(self):
        self.assertIn('FIRMWARE_VERSION[] = "0.9.0"', CODE)
        self.assertIn('ALPHA FIRMWARE v0.9.0', CODE)
    def test_classic_esp32_i2s_ports_separate(self):
        self.assertIn('MIC_I2S_PORT = I2S_NUM_1', CODE)
        self.assertIn('SPEAKER_I2S_PORT = I2S_NUM_0', CODE)
    def test_touch_long_press_uses_real_mic_flag(self):
        body = CODE.split('void onLongTouch() {',1)[1].split('\n}\n\nvoid updateTouch',1)[0]
        self.assertIn('audioCaptureEnabled', body)
        self.assertIn('beginMicrophone()', body)
        self.assertIn('stopMicrophone()', body)
    def test_touch_requires_wifi(self):
        body = CODE.split('void onLongTouch() {',1)[1].split('\n}\n\nvoid updateTouch',1)[0]
        self.assertIn('WiFi.status() != WL_CONNECTED', body)
    def test_touch_requires_host(self):
        body = CODE.split('void onLongTouch() {',1)[1].split('\n}\n\nvoid updateTouch',1)[0]
        self.assertIn('audioHostIp == IPAddress()', body)
    def test_touch_rejects_while_speaker_active(self):
        body = CODE.split('void onLongTouch() {',1)[1].split('\n}\n\nvoid updateTouch',1)[0]
        self.assertIn('speakerStreamActive', body)
    def test_stop_mic_returns_state_to_idle(self):
        body = CODE.split('void stopMicrophone() {',1)[1].split('\n}\n',1)[0]
        self.assertIn('currentState == EgoState::LISTENING', body)
        self.assertIn('setState(EgoState::IDLE)', body)
    def test_security_requested_is_persistent_runtime_flag(self):
        self.assertIn('static bool securityMonitorRequested = false;', CODE)
    def test_security_on_sets_requested(self):
        self.assertIn('securityMonitorRequested = true;', CODE)
    def test_security_off_clears_requested(self):
        self.assertIn('securityMonitorRequested = false;', CODE)
    def test_security_monitor_resumes_after_audio(self):
        body = CODE.split('void updateSecurityMonitor(uint32_t now) {',1)[1].split('\n}',1)[0]
        self.assertIn('!audioCaptureEnabled', body)
        self.assertIn('!speakerStreamActive', body)
        self.assertIn('startSecurityMonitor()', body)
    def test_security_filters_target_bssid(self):
        self.assertIn('memcmp(frame + 16, securityTargetBssid, sizeof(securityTargetBssid)) != 0', CODE)
    def test_security_uses_connected_ap_bssid(self):
        self.assertIn('const uint8_t* connectedBssid = WiFi.BSSID();', CODE)
        self.assertIn('memcpy(securityTargetBssid, connectedBssid, sizeof(securityTargetBssid));', CODE)
    def test_security_is_receive_only(self):
        self.assertIn('receive-only management-frame detector', CODE)
        self.assertNotIn('esp_wifi_80211_tx', CODE)
    def test_no_deauth_or_jamming_transmitter(self):
        self.assertNotIn('WIFI_REASON_', CODE)
        self.assertNotIn('esp_wifi_80211_tx', CODE)
    def test_50_expression_presets_retained(self):
        self.assertIn('EXPRESSION_COUNT', CODE)
        self.assertIn('"curious"', CODE)
        import re as _re
        rows = _re.findall(r'^\s*\{"[a-z_]+",\s*\d+,\d+,', CODE, _re.M)
        self.assertEqual(len(rows), 50)
    def test_v090_furious_not_grinning(self):
        row = next(l for l in CODE.splitlines() if '"furious"' in l)
        self.assertIn('MouthStyle::OPEN', row)
        self.assertNotIn('MouthStyle::GRIN', row)
    def test_v090_wink_fully_closes(self):
        self.assertIn('bool winkL = strcmp', CODE)
        self.assertIn('(blink && leftH <= 5) || winkL', CODE)
        self.assertIn('(blink && rightH <= 5) || winkR', CODE)
    def test_v090_heart_eyes_for_love(self):
        self.assertIn('void drawHeart(int16_t cx, int16_t cy, int16_t r) {', CODE)
        self.assertIn('u8g2.drawTriangle(cx - 2 * r', CODE)
    def test_v090_pill_eye_radius(self):
        self.assertIn('int16_t radius = (h < w ? h : w) / 2;', CODE)
    def test_v090_smooth_arc_mouths(self):
        self.assertIn('U8G2_DRAW_LOWER_LEFT | U8G2_DRAW_LOWER_RIGHT', CODE)
        self.assertIn('U8G2_DRAW_UPPER_LEFT | U8G2_DRAW_UPPER_RIGHT', CODE)
    def test_v090_softer_motion(self):
        self.assertIn('expf(-(float)dt / 180.0f)', CODE)
        self.assertIn('BLINK_DURATION_MS   = 220', CODE)
    def test_nonblocking_main_loop_retained(self):
        body = CODE.split('void loop() {',1)[1].split('\n}',1)[0]
        for call in ('handleSerialCommands()', 'updateNetwork(now)', 'updateMicrophone()', 'updateSpeaker(now)', 'updateTouch(now)', 'updateFaceAnimation(now)'):
            self.assertIn(call, body)


class FirmwareV083Fixes(unittest.TestCase):
    def test_no_unsupported_i2s_api(self):
        self.assertNotIn('i2s_wait_tx_done(', CODE)
    def test_mic_mclk_disabled_explicitly(self):
        self.assertIn('pins.mck_io_num = I2S_PIN_NO_CHANGE;', CODE)
    def test_speaker_watchdog_present(self):
        body = CODE.split('void updateSpeaker(uint32_t now) {',1)[1].split('\n}\n',1)[0]
        self.assertIn('SPEAKER_IDLE_TIMEOUT_MS', body)
        self.assertIn('SPEAKER_MAX_SESSION_MS', body)
    def test_speaker_drain_is_time_based(self):
        self.assertIn('speakerDrainCompleteAt', CODE)
        self.assertIn('SPEAKER_DRAIN_CAP_MS', CODE)
    def test_speaker_rejects_duplicates(self):
        body = CODE.split('void handleSpeakerPackets(uint32_t now) {',1)[1].split('\n}\n',1)[0]
        self.assertIn('gap >= 0x8000', body)
    def test_speaker_pcm_bound_to_paired_host(self):
        body = CODE.split('void handleSpeakerPackets(uint32_t now) {',1)[1].split('\n}\n',1)[0]
        self.assertIn('speakerUdp.remoteIP() != audioHostIp', body)
    def test_udp_commands_require_pairing(self):
        self.assertIn('void processUdpCommand(', CODE)
        self.assertIn('AUTH ', CODE)
        self.assertIn('audioHostToken', CODE)
    def test_audiohost_release_exists(self):
        self.assertIn('AUDIOHOST RELEASE', CODE)
    def test_wifi_loss_stops_microphone(self):
        body = CODE.split('void updateNetwork(uint32_t now) {',1)[1].split('if (!wifiStarted',1)[0]
        self.assertIn('stopMicrophone()', body)
    def test_reconnect_announces_to_host(self):
        self.assertIn('EGO ONLINE ', CODE)

if __name__ == '__main__': unittest.main(verbosity=2)
