"""Tests for the MicroPython face engine and protocol, run on CPython.

    python3 -m unittest discover -s tests -v
"""
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

import ego_face
import ego_proto


class FaceTests(unittest.TestCase):
    def setUp(self):
        self.fb = ego_face.new_framebuffer()

    def lit(self):
        return sum(bin(b).count("1") for b in self.fb.buffer)

    def test_fifty_distinct_presets(self):
        names = [p[0] for p in ego_face.EXPRESSIONS]
        self.assertEqual(len(names), 50)
        self.assertEqual(len(set(names)), 50)
        for preset in ego_face.EXPRESSIONS:
            self.assertTrue(5 <= preset[1] <= 30)
            self.assertTrue(17 <= preset[2] <= 29)

    def test_every_preset_draws_something(self):
        for preset in ego_face.EXPRESSIONS:
            self.assertTrue(ego_face.render_preset(self.fb, preset[0]))
            self.assertGreater(self.lit(), 40, preset[0])
            self.assertLess(self.lit(), 3000, preset[0])

    def test_rendering_is_deterministic_and_distinct(self):
        ego_face.render_preset(self.fb, "silly")
        first = bytes(self.fb.buffer)
        ego_face.render_preset(self.fb, "silly")
        self.assertEqual(first, bytes(self.fb.buffer))
        ego_face.render_preset(self.fb, "calm")
        self.assertNotEqual(first, bytes(self.fb.buffer))

    def test_heart_eyes_are_solid_at_the_centre(self):
        ego_face.render_preset(self.fb, "love")
        self.assertTrue(self.fb.pixel(20 + 26 // 2, 27))
        ego_face.render_preset(self.fb, "calm")
        self.assertFalse(self.fb.pixel(20 + 25 // 2, 27))

    def test_blink_closes_both_eyes(self):
        face = ego_face.Face(seed=7)
        face.set_state("IDLE")
        face.current = dict(face.target)
        face.next_blink_ms = 100
        face.tick(100)
        self.assertTrue(face.blink_active)
        face.tick(100 + ego_face.BLINK_DURATION_MS // 2)
        left, right = face.eye_heights()
        self.assertLessEqual(left, 5)
        self.assertLessEqual(right, 5)
        face.tick(100 + ego_face.BLINK_DURATION_MS + 1)
        self.assertFalse(face.blink_active)

    def test_wink_expires_back_to_the_state_expression(self):
        face = ego_face.Face(seed=3)
        face.set_state("IDLE")
        face.tick(10)
        face.set_expression_by_name("wink_left")
        face.current = dict(face.target)
        left, _right = face.eye_heights()
        self.assertEqual(left, 5)
        face.tick(10 + ego_face.WINK_DURATION_MS + 1)
        self.assertEqual(ego_face.EXPRESSIONS[face.expression][0], "calm")

    def test_intensity_blends_toward_neutral(self):
        face = ego_face.Face(seed=1)
        face.set_expression_by_name("furious")
        full = face.target["openness"]
        face.set_intensity(0)
        self.assertAlmostEqual(face.target["openness"], 22.0, places=3)
        face.set_intensity(50)
        self.assertAlmostEqual(face.target["openness"], (22.0 + full) / 2, places=3)

    def test_states_pull_their_expression(self):
        for state, expression in ego_face.STATE_EXPRESSION.items():
            face = ego_face.Face(seed=2)
            face.set_state(state)
            self.assertEqual(ego_face.EXPRESSIONS[face.expression][0], expression)
            self.assertEqual(face.intensity, ego_face.STATE_INTENSITY[state])

    def test_animation_is_reproducible_for_a_seed(self):
        def run(seed):
            face = ego_face.Face(seed=seed)
            face.set_state("IDLE")
            fb = ego_face.new_framebuffer()
            for i in range(1, 300):
                face.render_at(fb, i * 33)
            return bytes(fb.buffer)

        self.assertEqual(run(42), run(42))
        self.assertNotEqual(run(42), run(99))


class ProtocolTests(unittest.TestCase):
    def test_command_grammar(self):
        self.assertEqual(ego_proto.parse_host_command("FACE happy"), {"cmd": "FACE", "name": "happy"})
        self.assertEqual(ego_proto.parse_host_command("GAZE 12 -9")["x"], 8)
        self.assertEqual(ego_proto.parse_host_command("GAZE 12 -9")["y"], -6)
        self.assertEqual(ego_proto.parse_host_command("EMOTION love 55")["intensity"], 55)
        self.assertEqual(ego_proto.parse_host_command("EMOTION love")["intensity"], 100)
        self.assertEqual(ego_proto.parse_host_command("INTENSITY 400")["value"], 100)
        self.assertRaises(ego_proto.ProtoError, ego_proto.parse_host_command, "STATE NAP")
        self.assertRaises(ego_proto.ProtoError, ego_proto.parse_host_command, "GAZE 3")
        self.assertRaises(ego_proto.ProtoError, ego_proto.parse_host_command, "")
        self.assertRaises(ego_proto.ProtoError, ego_proto.parse_host_command, "x" * 200)

    def test_audiohost_and_wifi(self):
        cmd = ego_proto.parse_host_command("AUDIOHOST 192.168.1.7 4210 s3cret")
        self.assertEqual(cmd["ip"], "192.168.1.7")
        self.assertEqual(cmd["token"], "s3cret")
        self.assertRaises(ego_proto.ProtoError, ego_proto.parse_host_command, "AUDIOHOST 192.168.1.7")
        self.assertEqual(ego_proto.parse_serial_command("WIFI home|hunter22")["ssid"], "home")
        self.assertRaises(ego_proto.ProtoError, ego_proto.parse_serial_command, "WIFI home|short")

    def test_pairing_and_token(self):
        binding = ego_proto.HostBinding()
        self.assertTrue(binding.authorize("10.0.0.9", "FACE happy")[0])
        self.assertIsNone(binding.claim("192.168.1.7", 4210, "s3cret"))
        self.assertFalse(binding.authorize("10.0.0.9", "TTS ABORT")[0])
        self.assertTrue(binding.authorize("10.0.0.9", "PING")[0])
        self.assertFalse(binding.authorize("192.168.1.7", "FACE love")[0])
        allowed, cmd = binding.authorize("192.168.1.7", "AUTH s3cret FACE love")
        self.assertTrue(allowed)
        self.assertEqual(cmd["name"], "love")
        self.assertFalse(binding.authorize("192.168.1.7", "AUTH wrong FACE love")[0])
        self.assertEqual(binding.claim("192.168.1.8", 4210, "other"), "ERR token mismatch")
        binding.release()
        self.assertFalse(binding.paired)

    def test_packets(self):
        data = ego_proto.mic_encode(7, [10, -300, 40])
        sequence, samples = ego_proto.mic_decode(data)
        self.assertEqual(sequence, 7)
        self.assertEqual(samples, [10, -300, 40])
        self.assertRaises(ego_proto.ProtoError, ego_proto.mic_decode, b"EGA1\x00\x00")
        spk = ego_proto.speaker_encode(3, bytes([0, 255, 128]))
        sequence, samples = ego_proto.speaker_decode(spk)
        self.assertEqual(sequence, 3)
        self.assertEqual(bytes(samples), bytes([0, 255, 128]))
        self.assertRaises(ego_proto.ProtoError, ego_proto.speaker_decode, data)
        self.assertEqual(ego_proto.pong("1.2.3.4", mic=True),
                         "PONG EGO_ONE 0.9.0 1.2.3.4 MIC=1 SPK=0 SEC=0")


if __name__ == "__main__":
    unittest.main()
