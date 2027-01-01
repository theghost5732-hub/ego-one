#!/usr/bin/env python3
"""browser_provider.py — the no-API-key path from docs/router.md §3.

The default way EGO One should reach a model is the websites the owner is
already signed into, instead of paying per API call. This module is that path:
it drives a Chrome the owner started with --remote-debugging-port, using the
DevTools Protocol, and returns the answer as text chunks.

What it does, in the order docs/router.md lists it:

1. **Profile per site.** `SiteProfile` holds the URL and the selectors; the
   Chrome profile directory belongs to the owner and is never in this repo.
2. **Prompt injection.** Open the page, wait for the composer, put the prompt in
   it, submit.
3. **Completion detection.** The site is done when its stop button is gone and
   the answer text has not changed for `stable_ms`.
4. **Extraction.** Read the answer element's innerText.
5. **Streaming.** `stream()` yields chunks as the answer grows.
6. **Health.** Every failure raises `BrowserUnavailable` with a reason, so the
   caller can mark the provider down and let the router fail over.

The DevTools socket needs `websocket-client` (`pip install websocket-client`).
Without it the provider reports itself unavailable instead of breaking the
bridge.

MIT, copyright Mohamed Rabia. Part of M19 Robotics.
"""
from __future__ import annotations

import json
import time
import urllib.error
import urllib.request
from dataclasses import dataclass, field
from typing import Callable, Iterator, Optional

DEFAULT_PORT = 9222
CHUNK_CHARS = 60


class BrowserUnavailable(Exception):
    """The browser, the page or a selector is not usable right now."""


@dataclass
class SiteProfile:
    """Everything site-specific about one web chat, in one place.

    A site change is a one-line edit here, which is what docs/router.md asks
    for. `stop` may be empty for a site with no stop button: completion then
    rests on the answer going quiet.
    """
    name: str
    url: str
    composer: str
    answer: str
    send: str = ""            # empty: press Enter in the composer
    stop: str = ""            # empty: no stop button to watch
    timeout_s: float = 90.0
    stable_ms: int = 1200
    poll_ms: int = 200


# The shapes this repository ships. They are deliberately generic: a real site
# needs its own selectors, and the owner adds them here after logging in once.
PROFILES = {
    "generic": SiteProfile(
        name="generic",
        url="about:blank",
        composer="textarea, [contenteditable='true'], input[type=text]",
        answer="main, article, [data-answer]",
    ),
}


def _require_websocket():
    try:
        import websocket  # noqa: F401  (websocket-client)
    except ImportError as exc:  # pragma: no cover - depends on the machine
        raise BrowserUnavailable(
            "the browser provider needs websocket-client (pip install websocket-client)"
        ) from exc


class CdpSession:
    """One DevTools protocol connection: call a method, get its result."""

    def __init__(self, ws_url: str, timeout: float = 15.0):
        _require_websocket()
        import websocket

        try:
            self.ws = websocket.create_connection(ws_url, timeout=timeout)
        except Exception as exc:
            raise BrowserUnavailable(f"cannot open the DevTools socket: {exc}") from exc
        self._id = 0

    def call(self, method: str, **params):
        self._id += 1
        request_id = self._id
        try:
            self.ws.send(json.dumps({"id": request_id, "method": method, "params": params}))
        except Exception as exc:
            raise BrowserUnavailable(f"{method}: send failed: {exc}") from exc
        while True:
            try:
                message = json.loads(self.ws.recv())
            except Exception as exc:
                raise BrowserUnavailable(f"{method}: receive failed: {exc}") from exc
            if message.get("id") != request_id:
                continue                      # an event, not our answer
            if "error" in message:
                raise BrowserUnavailable(f"{method}: {message['error'].get('message')}")
            return message.get("result", {})

    def evaluate(self, expression: str):
        result = self.call("Runtime.evaluate", expression=expression, returnByValue=True,
                           awaitPromise=True)
        return result.get("result", {}).get("value")

    def close(self):
        try:
            self.ws.close()
        except Exception:
            pass


def page_ws_url(port: int = DEFAULT_PORT, timeout: float = 5.0) -> str:
    """The DevTools socket of a page target on `port`."""
    try:
        with urllib.request.urlopen(f"http://127.0.0.1:{port}/json", timeout=timeout) as reply:
            targets = json.loads(reply.read().decode("utf-8"))
    except (urllib.error.URLError, OSError, ValueError) as exc:
        raise BrowserUnavailable(
            f"no browser on 127.0.0.1:{port} (start Chrome with "
            f"--remote-debugging-port={port}): {exc}"
        ) from exc
    for target in targets:
        if target.get("type") == "page" and target.get("webSocketDebuggerUrl"):
            return target["webSocketDebuggerUrl"]
    raise BrowserUnavailable("the browser has no page target to drive")


class BrowserProvider:
    """Drive one site and return its answers.

        provider = BrowserProvider(PROFILES["generic"], port=9222)
        for chunk in provider.stream("say hi"):
            ...
    """

    def __init__(self, profile: SiteProfile, port: int = DEFAULT_PORT,
                 session_factory: Optional[Callable[[str], CdpSession]] = None,
                 clock: Callable[[], float] = time.monotonic):
        self.profile = profile
        self.port = port
        self._session_factory = session_factory or (lambda url: CdpSession(url))
        self._clock = clock

    # ------------------------------------------------------------------ helpers
    def _open(self) -> CdpSession:
        session = self._session_factory(page_ws_url(self.port))
        session.call("Page.enable")
        session.call("Runtime.enable")
        return session

    def _wait_for(self, session: CdpSession, selector: str, present: bool, timeout_s: float,
                  what: str) -> None:
        deadline = self._clock() + timeout_s
        expression = (f"(() => {{ const el = document.querySelector({json.dumps(selector)});"
                      f" return el ? (el.offsetParent !== null || el.getClientRects().length > 0) : false; }})()")
        while True:
            if bool(session.evaluate(expression)) is present:
                return
            if self._clock() >= deadline:
                state = "never appeared" if present else "never went away"
                raise BrowserUnavailable(f"{what} ({selector}) {state} within {timeout_s:.0f} s")
            time.sleep(self.profile.poll_ms / 1000.0)

    def _answer_text(self, session: CdpSession) -> str:
        value = session.evaluate(
            f"(() => {{ const el = document.querySelector({json.dumps(self.profile.answer)});"
            f" return el ? el.innerText : null; }})()")
        return value or ""

    # -------------------------------------------------------------------- flow
    def stream(self, prompt: str) -> Iterator[str]:
        session = self._open()
        try:
            session.call("Page.navigate", url=self.profile.url)
            self._wait_for(session, self.profile.composer, True, 15.0, "the prompt box")
            self._type(session, prompt)
            self._submit(session)
            yield from self._collect(session)
        finally:
            session.close()

    def ask(self, prompt: str) -> str:
        return "".join(self.stream(prompt))

    def _type(self, session: CdpSession, prompt: str) -> None:
        # Setting .value and firing the input event is what a React or Vue page
        # listens for; a plain sendKeys leaves those pages with an empty box.
        script = (
            "(() => {"
            f" const el = document.querySelector({json.dumps(self.profile.composer)});"
            " if (!el) return 'missing';"
            " el.focus();"
            f" const text = {json.dumps(prompt)};"
            " if (el.isContentEditable) { el.textContent = text; } else { el.value = text; }"
            " el.dispatchEvent(new Event('input', { bubbles: true }));"
            " el.dispatchEvent(new Event('change', { bubbles: true }));"
            " return 'ok';"
            "})()"
        )
        if session.evaluate(script) != "ok":
            raise BrowserUnavailable("the prompt box disappeared before typing")

    def _submit(self, session: CdpSession) -> None:
        if self.profile.send:
            clicked = session.evaluate(
                f"(() => {{ const b = document.querySelector({json.dumps(self.profile.send)});"
                " if (!b) return false; b.click(); return true; })()")
            if not clicked:
                raise BrowserUnavailable(f"send button {self.profile.send} not found")
            return
        session.evaluate(
            "(() => { const el = document.activeElement;"
            " for (const type of ['keydown','keypress','keyup']) {"
            "   el.dispatchEvent(new KeyboardEvent(type, {key:'Enter', code:'Enter',"
            "     keyCode:13, which:13, bubbles:true, cancelable:true}));"
            " } return true; })()")

    def _collect(self, session: CdpSession) -> Iterator[str]:
        """Yield the answer as it grows; stop when the page goes quiet."""
        profile = self.profile
        deadline = self._clock() + profile.timeout_s
        last = ""
        last_change = self._clock()
        emitted = 0
        stable_s = profile.stable_ms / 1000.0
        while True:
            now = self._clock()
            text = self._answer_text(session)
            if text != last:
                last = text
                last_change = now
                if len(text) > emitted:
                    yield text[emitted:]
                    emitted = len(text)
            generating = False
            if profile.stop:
                generating = bool(session.evaluate(
                    f"(() => {{ const el = document.querySelector({json.dumps(profile.stop)});"
                    " return el ? (el.offsetParent !== null || el.getClientRects().length > 0) : false;"
                    " })()"))
            if not generating and (now - last_change) >= stable_s and emitted > 0:
                return
            if now >= deadline:
                if emitted == 0:
                    raise BrowserUnavailable(
                        f"no answer within {profile.timeout_s:.0f} s")
                return                        # partial answer beats nothing
            time.sleep(profile.poll_ms / 1000.0)


def available(port: int = DEFAULT_PORT) -> bool:
    """True when a browser with the DevTools port is there and usable."""
    try:
        page_ws_url(port)
    except BrowserUnavailable:
        return False
    return True
