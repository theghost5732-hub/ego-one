"""Tests for the bridge's OBD layer (dashboard/server/obd.py).

The tables are read out of the real firmware source, so these tests fail if the
two ever drift apart: a PID renamed in the firmware without the bridge noticing
shows up here as a missing table entry.
"""

import json
import tempfile
import unittest
from pathlib import Path

from dashboard.server import obd


class TableTests(unittest.TestCase):
    def test_tables_come_from_the_firmware(self):
        tables = obd.load_tables()
        self.assertGreaterEqual(len(tables.pids), 15)
        self.assertIn("rpm", tables.pids)
        self.assertIn("coolant_temp", tables.pids)
        rpm = tables.pids["rpm"]
        self.assertEqual(rpm["pid"], 0x0C)
        self.assertEqual(rpm["unit"], "rpm")
        self.assertEqual(rpm["low"], 600.0)
        self.assertEqual(rpm["high"], 4000.0)
        self.assertGreaterEqual(len(tables.dtcs), 20)
        self.assertIn("P0300", tables.dtcs)
        self.assertIn("misfire", tables.dtcs["P0300"])

    def test_every_pid_has_a_unit_and_a_range(self):
        tables = obd.load_tables()
        for name, spec in tables.pids.items():
            self.assertTrue(spec["unit"], name)
            self.assertLess(spec["low"], spec["high"], name)
            self.assertIn(spec["bytes"], (1, 2), name)

    def test_unknown_code_has_an_honest_answer(self):
        tables = obd.load_tables()
        self.assertEqual(
            obd.describe("P9999", tables), "no description in the bridge table"
        )


def status_payload(**overrides):
    payload = {
        "state": "ready",
        "started": True,
        "streaming": True,
        "answers": 42,
        "timeouts": 0,
        "mil": False,
        "dtcs": 0,
        "pids": [
            {"p": "rpm", "v": 17260, "u": "rpm", "age_s": 0},
            {"p": "coolant_temp", "v": 830, "u": "C", "age_s": 1},
            {"p": "battery", "v": 142, "u": "V", "age_s": 0},
        ],
    }
    payload.update(overrides)
    return payload


class IngestTests(unittest.TestCase):
    def setUp(self):
        self.tables = obd.load_tables()
        self.state = obd.ObdState(self.tables)

    def test_status_decodes_and_scales(self):
        self.assertTrue(self.state.ingest_status(status_payload(), now=1000.0))
        snapshot = self.state.snapshot(now=1001.0)
        values = {r["name"]: r["value"] for r in snapshot["readings"]}
        self.assertAlmostEqual(values["rpm"], 1726.0, places=2)
        self.assertAlmostEqual(values["coolant_temp"], 83.0, places=2)
        self.assertAlmostEqual(values["battery"], 14.2, places=2)
        self.assertEqual(snapshot["state"], "ready")
        self.assertTrue(snapshot["streaming"])
        self.assertEqual(snapshot["answers"], 42)

    def test_battery_below_range_is_an_alert(self):
        self.state.ingest_status(status_payload(), now=1000.0)
        snapshot = self.state.snapshot(now=1000.5)
        # 14.2 V is inside 11.8-14.8, so nothing to say about it yet.
        self.assertEqual(snapshot["alerts"], [])
        self.state.ingest_status(
            status_payload(pids=[{"p": "battery", "v": 105, "u": "V", "age_s": 0}]),
            now=1002.0,
        )
        snapshot = self.state.snapshot(now=1002.5)
        self.assertEqual([a["name"] for a in snapshot["alerts"]], ["battery"])
        self.assertIn("outside", snapshot["alerts"][0]["text"])

    def test_overheating_is_an_alert(self):
        self.state.ingest_status(
            status_payload(pids=[{"p": "coolant_temp", "v": 1300, "u": "C", "age_s": 0}]),
            now=10.0,
        )
        snapshot = self.state.snapshot(now=10.0)
        self.assertEqual([a["name"] for a in snapshot["alerts"]], ["coolant_temp"])

    def test_old_values_are_marked_stale_and_not_alerted(self):
        self.state.ingest_status(
            status_payload(pids=[{"p": "coolant_temp", "v": 1300, "u": "C", "age_s": 0}]),
            now=0.0,
        )
        snapshot = self.state.snapshot(now=obd.STALE_AFTER_S + 5.0)
        self.assertTrue(snapshot["readings"][0]["stale"])
        self.assertEqual(snapshot["alerts"], [])

    def test_unknown_pid_is_ignored(self):
        self.state.ingest_status(
            status_payload(pids=[{"p": "turbo_boost", "v": 100, "u": "kPa", "age_s": 0}]),
            now=1.0,
        )
        self.assertEqual(self.state.values, {})

    def test_not_a_status_payload(self):
        self.assertFalse(self.state.ingest_status({"hello": "world"}, now=1.0))
        self.assertFalse(self.state.ingest_status("nope", now=1.0))
        self.assertFalse(self.state.ingest_status(None, now=1.0))

    def test_mil_and_dtc_count(self):
        self.state.ingest_status(status_payload(mil=True, dtcs=2), now=5.0)
        snapshot = self.state.snapshot(now=5.0)
        self.assertTrue(snapshot["mil"])
        self.assertEqual(snapshot["dtc_count"], 2)

    def test_dtcs_are_described_and_deduplicated(self):
        added = self.state.ingest_dtcs(["P0300", "p0133", "P0300"], now=7.0)
        self.assertEqual([entry["code"] for entry in added], ["P0300", "P0133"])
        self.assertIn("misfire", added[0]["text"])
        snapshot = self.state.snapshot(now=7.0)
        self.assertEqual(len(snapshot["dtcs"]), 2)

    def test_clear_empties_the_codes(self):
        self.state.ingest_dtcs(["P0300"], now=1.0)
        self.state.clear_dtcs()
        snapshot = self.state.snapshot(now=2.0)
        self.assertEqual(snapshot["dtcs"], [])
        self.assertEqual(snapshot["dtc_count"], 0)
        self.assertFalse(snapshot["mil"])

    def test_history_is_bounded(self):
        state = obd.ObdState(self.tables, keep=3)
        for i in range(10):
            state.ingest_status(status_payload(), now=float(i))
        self.assertEqual(len(state.history), 3)
        self.assertEqual(state.history[-1][0], 9.0)


class LogTests(unittest.TestCase):
    def test_jsonl_round_trip(self):
        tables = obd.load_tables()
        state = obd.ObdState(tables)
        state.ingest_status(status_payload(), now=100.0)
        state.ingest_dtcs(["P0420"], now=100.0)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "obd.jsonl"
            log = obd.ObdLog(path)
            log.record(state.snapshot(now=101.0), now=101.0)
            log.record(state.snapshot(now=102.0), now=102.0)
            lines = path.read_text(encoding="utf-8").strip().splitlines()
            self.assertEqual(len(lines), 2)
            first = json.loads(lines[0])
            self.assertEqual(first["state"], "ready")
            self.assertEqual(first["dtcs"], ["P0420"])
            self.assertAlmostEqual(first["values"]["rpm"], 1726.0, places=2)
            self.assertEqual(len(log.tail(1)), 1)
            self.assertEqual(log.tail(0), [])

    def test_log_is_bounded_in_memory(self):
        log = obd.ObdLog(None, keep_lines=2)
        for i in range(5):
            log.record({"state": "ready", "readings": [], "alerts": [], "dtcs": []}, now=float(i))
        self.assertEqual(len(log.lines), 2)


if __name__ == "__main__":
    unittest.main()


class BridgeHookTests(unittest.TestCase):
    """The bridge has to keep an OBD reply out of the telemetry path."""

    def setUp(self):
        from dashboard.server import ego_bridge

        class _Log:
            def __init__(self):
                self.entries = []

            def add(self, kind, text, level="info"):
                self.entries.append((kind, text, level))

        # Built without __init__: these tests are about the reply hook, not the
        # sockets and config files a real bridge opens.
        self.bridge = ego_bridge.Bridge.__new__(ego_bridge.Bridge)
        self.bridge.obd = obd.ObdState(obd.load_tables())
        self.bridge.obd_log = obd.ObdLog(None)
        self.bridge.log = _Log()

    def test_obd_reply_is_ingested(self):
        payload = json.dumps(status_payload())
        self.assertTrue(self.bridge._parse_obd_reply(payload))
        snapshot = self.bridge.obd.snapshot()
        names = {r["name"] for r in snapshot["readings"]}
        self.assertIn("rpm", names)
        self.assertEqual(len(self.bridge.obd_log.lines), 1)

    def test_router_status_is_not_obd(self):
        router = json.dumps({"status": "idle", "providers": 2, "model": "x"})
        self.assertFalse(self.bridge._parse_obd_reply(router))

    def test_garbage_is_not_obd(self):
        self.assertFalse(self.bridge._parse_obd_reply("not json"))
        self.assertFalse(self.bridge._parse_obd_reply("[]"))


class PageCoverageTests(unittest.TestCase):
    """The screen must name every PID and every code the bridge can describe.

    The Arabic names live in the page, the tables live in the firmware. This is
    the check that keeps a new PID or a new fault code from silently showing up
    as an English identifier on an Arabic screen.
    """

    PAGE = Path(__file__).resolve().parents[1] / "web" / "obd.html"

    def setUp(self):
        import re

        self.html = self.PAGE.read_text(encoding="utf-8")
        self.tables = obd.load_tables()
        ar_block = re.search(r"var PID_NAMES = \{\s*ar: \{(.*?)\n    \},", self.html, re.S)
        self.assertIsNotNone(ar_block, "PID_NAMES.ar not found in obd.html")
        self.pid_keys = set(re.findall(r"([a-z_0-9]+):\s*'", ar_block.group(1)))
        dtc_block = re.search(r"var DTC_NAMES = \{(.*?)\n  \};", self.html, re.S)
        self.assertIsNotNone(dtc_block, "DTC_NAMES not found in obd.html")
        self.dtc_keys = set(re.findall(r"([PCBU][0-9A-F]{4}):\s*'", dtc_block.group(1)))

    def test_every_pid_has_an_arabic_name(self):
        missing = sorted(set(self.tables.pids) - self.pid_keys)
        self.assertEqual(missing, [], f"no Arabic name in obd.html for {missing}")

    def test_every_code_has_an_arabic_line(self):
        missing = sorted(set(self.tables.dtcs) - self.dtc_keys)
        self.assertEqual(missing, [], f"no Arabic description in obd.html for {missing}")

    def test_page_is_arabic_by_default_and_right_to_left(self):
        self.assertIn('<html lang="ar" dir="rtl">', self.html)
        self.assertIn("localStorage.getItem(LANG_KEY) || 'ar'", self.html)

    def test_page_writes_values_with_textcontent_only(self):
        # A fault code comes off a bus we do not control: no innerHTML anywhere.
        self.assertNotIn("innerHTML = c.", self.html)
        self.assertIn("textContent", self.html)

    def test_font_is_bundled_and_not_fetched(self):
        # The tablet on the dash may have no internet, so the Arabic face ships
        # with the page. This also keeps a Google Fonts <link> from creeping in.
        self.assertIn("@font-face", self.html)
        self.assertIn("fonts/cairo-arabic.woff2", self.html)
        self.assertIn("fonts/cairo-latin.woff2", self.html)
        self.assertNotIn("fonts.googleapis.com", self.html)
        self.assertNotIn("fonts.gstatic.com", self.html)
        fonts = Path(__file__).resolve().parents[1] / "web" / "fonts"
        for name in ("cairo-arabic.woff2", "cairo-latin.woff2"):
            path = fonts / name
            self.assertTrue(path.is_file(), f"{name} is missing")
            self.assertEqual(path.read_bytes()[:4], b"wOF2", f"{name} is not woff2")
            self.assertLess(path.stat().st_size, 80_000, f"{name} is too big")
        self.assertTrue((fonts / "OFL.txt").is_file(), "the OFL licence must ship")
