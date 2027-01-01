#!/usr/bin/env python3
"""End-to-end test for the browser provider, against a real headless Chrome.

The provider is the no-API-key path in docs/router.md §3. A fake site (a local
HTML file with a composer, a send button, a stop button and an answer that
streams in) stands in for a web chat, and the provider drives it through the
DevTools protocol exactly as it would drive the real one.

    python3 -m unittest dashboard/tests/test_browser_provider.py -v

Skipped when Chrome or websocket-client is missing.
"""
from __future__ import annotations

import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "dashboard" / "server"))

import browser_provider as bp  # noqa: E402

CHROME = shutil.which("google-chrome") or shutil.which("chromium") or shutil.which("chromium-browser")


def websocket_client_available():
    try:
        import websocket  # noqa: F401
        return True
    except ImportError:
        return False


PAGE = """<!doctype html>
<html><body>
<textarea id="composer"></textarea>
<button id="send" onclick="start()">Send</button>
<button id="stop" style="display:none" onclick="finish()">Stop</button>
<div id="answer"></div>
<script>
const ANSWER = "EGO One is a palm-sized companion robot. It draws a face, " +
               "listens, and answers through the host bridge.";
let timer = null;
function start() {
  const text = document.getElementById('composer').value;
  document.getElementById('stop').style.display = 'inline-block';
  document.getElementById('answer').textContent = 'echo: ' + text + ' | ';
  let i = 0;
  timer = setInterval(() => {
    document.getElementById('answer').textContent += ANSWER.slice(i, i + 12);
    i += 12;
    if (i >= ANSWER.length) finish();
  }, 40);
}
function finish() {
  if (timer) { clearInterval(timer); timer = null; }
  document.getElementById('stop').style.display = 'none';
}
</script>
</body></html>
"""


def free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


@unittest.skipUnless(CHROME, "no Chrome/Chromium on this machine")
@unittest.skipUnless(websocket_client_available(), "websocket-client is not installed")
class BrowserProviderTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.page = Path(cls.tmp.name) / "chat.html"
        cls.page.write_text(PAGE, encoding="utf-8")
        cls.port = free_port()
        cls.profile_dir = Path(cls.tmp.name) / "profile"
        cls.chrome = subprocess.Popen(
            [CHROME, "--headless=new", "--disable-gpu", "--no-sandbox",
             f"--remote-debugging-port={cls.port}",
             f"--user-data-dir={cls.profile_dir}",
             "about:blank"],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        )
        deadline = time.time() + 30
        while time.time() < deadline:
            try:
                bp.page_ws_url(cls.port, timeout=1.0)
                return
            except bp.BrowserUnavailable:
                time.sleep(0.3)
        raise RuntimeError("headless Chrome did not expose a DevTools page")

    @classmethod
    def tearDownClass(cls):
        cls.chrome.terminate()
        try:
            cls.chrome.wait(timeout=10)
        except subprocess.TimeoutExpired:
            cls.chrome.kill()
        cls.tmp.cleanup()

    def profile(self, **overrides):
        settings = dict(
            name="fake-chat",
            url=self.page.as_uri(),
            composer="#composer",
            send="#send",
            stop="#stop",
            answer="#answer",
            timeout_s=30.0,
            stable_ms=400,
            poll_ms=50,
        )
        settings.update(overrides)
        return bp.SiteProfile(**settings)

    def test_a_prompt_is_typed_sent_and_the_answer_streamed(self):
        provider = bp.BrowserProvider(self.profile(), port=self.port)
        chunks = list(provider.stream("what is ego one?"))
        text = "".join(chunks)
        # The page echoes the prompt and then streams its answer, so a complete
        # answer proves typing, submitting, waiting and extraction all worked.
        self.assertIn("echo: what is ego one?", text)
        self.assertIn("palm-sized companion robot", text)
        self.assertTrue(text.rstrip().endswith("host bridge."), text[-60:])
        # It really streamed: more than one chunk, and the pieces add up.
        self.assertGreater(len(chunks), 1)

    def test_ask_returns_the_whole_answer(self):
        provider = bp.BrowserProvider(self.profile(), port=self.port)
        text = provider.ask("second question")
        self.assertIn("echo: second question", text)
        self.assertIn("answers through the host bridge", text)

    def test_a_missing_composer_fails_fast_with_a_reason(self):
        provider = bp.BrowserProvider(self.profile(composer="#nope"), port=self.port)
        started = time.time()
        with self.assertRaises(bp.BrowserUnavailable) as caught:
            provider.ask("anything")
        self.assertIn("#nope", str(caught.exception))
        self.assertLess(time.time() - started, 25)

    def test_no_browser_on_the_port_is_reported(self):
        with self.assertRaises(bp.BrowserUnavailable) as caught:
            bp.page_ws_url(free_port(), timeout=1.0)
        self.assertIn("no browser", str(caught.exception))
        self.assertFalse(bp.available(free_port()))


class ProfileShapeTest(unittest.TestCase):
    """The parts that do not need a browser."""

    def test_the_shipped_profile_is_usable(self):
        profile = bp.PROFILES["generic"]
        self.assertTrue(profile.composer)
        self.assertTrue(profile.answer)
        self.assertGreater(profile.timeout_s, 0)

    def test_profiles_are_declared_in_one_place(self):
        # docs/router.md §3 asks for a per-site selector table; a new site is a
        # one-line addition here.
        for name, profile in bp.PROFILES.items():
            self.assertEqual(name, profile.name)


if __name__ == "__main__":
    unittest.main()
