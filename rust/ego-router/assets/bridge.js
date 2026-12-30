/*
 * ego-bridge — the tab half of ego-router's browser bridge.
 *
 * Paste this into the console of a chat site you are already signed into, or load
 * it from the router (http://127.0.0.1:8080/bridge.js). It then long-polls the
 * router, types each prompt into the site's own composer, waits for the answer to
 * finish streaming, and posts the text back.
 *
 * No API key, no extension, no automation flags: the page does the work.
 *
 *   const egoBridge = startEgoBridge({ router: "http://127.0.0.1:8080" });
 *   egoBridge.stop();
 */
(function () {
  "use strict";

  const ADAPTERS = {
    // chatgpt.com
    chatgpt: {
      input: "#prompt-textarea",
      send: '[data-testid="send-button"], button[aria-label="Send prompt"]',
      answer: '[data-message-author-role="assistant"]',
      stop: '[data-testid="stop-button"]',
    },
    // claude.ai
    claude: {
      input: 'div.ProseMirror, [contenteditable="true"]',
      send: 'button[aria-label="Send message"], button[aria-label="Send Message"]',
      answer: '[data-testid="chat-message"] .font-claude-message, .font-claude-message',
      stop: 'button[aria-label="Stop response"]',
    },
    // gemini.google.com
    gemini: {
      input: 'rich-textarea .ql-editor, div[contenteditable="true"]',
      send: "button.send-button, button[aria-label*='Send']",
      answer: "model-response, .model-response-text",
      stop: "button[aria-label*='Stop']",
    },
    // The repository's own test page (assets/mock-chat.html).
    mock: {
      input: "#prompt-textarea",
      send: "#send-button",
      answer: ".message.assistant",
      stop: null,
    },
  };

  function pickSite(explicit) {
    if (explicit) return explicit;
    const host = location.hostname;
    if (host.includes("chatgpt") || host.includes("openai")) return "chatgpt";
    if (host.includes("claude")) return "claude";
    if (host.includes("gemini") || host.includes("google")) return "gemini";
    if (host === "127.0.0.1" || host === "localhost") return "mock";
    return "generic";
  }

  function sleep(ms) {
    return new Promise((r) => setTimeout(r, ms));
  }

  function typeInto(el, text) {
    el.focus();
    if (el.tagName === "TEXTAREA" || el.tagName === "INPUT") {
      const setter = Object.getOwnPropertyDescriptor(
        el.tagName === "TEXTAREA" ? HTMLTextAreaElement.prototype : HTMLInputElement.prototype,
        "value"
      ).set;
      setter.call(el, text);
      el.dispatchEvent(new Event("input", { bubbles: true }));
      return;
    }
    // contenteditable: prefer the clipboard-free insertText path so React and
    // ProseMirror see a real editing event. It silently does nothing in some
    // headless and unfocused contexts, so verify the text actually landed and
    // fall back to a direct write plus an input event.
    el.innerHTML = "";
    let inserted = false;
    try {
      inserted = document.execCommand && document.execCommand("insertText", false, text);
    } catch (e) {
      inserted = false;
    }
    const landed = (el.innerText || el.textContent || "").trim().length > 0;
    if (!inserted || !landed) {
      el.textContent = text;
      el.dispatchEvent(new InputEvent("input", { bubbles: true, data: text, inputType: "insertText" }));
    }
  }

  function lastAnswer(adapter) {
    const nodes = document.querySelectorAll(adapter.answer);
    if (!nodes.length) return "";
    return (nodes[nodes.length - 1].innerText || "").trim();
  }

  function stillStreaming(adapter) {
    return adapter.stop ? !!document.querySelector(adapter.stop) : false;
  }

  async function waitForAnswer(adapter, prompt, timeoutMs) {
    const started = Date.now();
    let previous = "";
    let stableFor = 0;
    while (Date.now() - started < timeoutMs) {
      await sleep(250);
      const current = lastAnswer(adapter);
      if (current && current !== prompt) {
        if (current === previous && !stillStreaming(adapter)) {
          stableFor += 250;
          if (stableFor >= 1200) return current;
        } else {
          stableFor = 0;
        }
        previous = current;
      }
    }
    return previous || "";
  }

  async function sendPrompt(adapter, prompt) {
    const input = document.querySelector(adapter.input);
    if (!input) throw new Error("composer not found: " + adapter.input);
    typeInto(input, prompt);
    await sleep(150);
    const button = adapter.send ? document.querySelector(adapter.send) : null;
    if (button && !button.disabled) {
      button.click();
    } else {
      input.dispatchEvent(
        new KeyboardEvent("keydown", { key: "Enter", code: "Enter", keyCode: 13, bubbles: true })
      );
    }
  }

  function startEgoBridge(options) {
    const cfg = Object.assign(
      {
        router: (window.__EGO_BRIDGE__ && window.__EGO_BRIDGE__.router) || "http://127.0.0.1:8080",
        site: null,
        answerTimeoutMs: 120000,
        pollWaitSeconds: 20,
      },
      options || {}
    );
    const site = pickSite(cfg.site);
    const adapter = ADAPTERS[site] || ADAPTERS.mock;
    let running = true;
    // A small in-page log so a failing run can be diagnosed from DevTools (or from
    // the end-to-end test) instead of guessing why nothing came back.
    const history = (window.__egoBridgeLog = window.__egoBridgeLog || []);
    const log = (...args) => {
      history.push(args.map(String).join(" "));
      console.log("[ego-bridge]", ...args);
    };

    async function loop() {
      while (running) {
        let job = null;
        try {
          const res = await fetch(
            cfg.router + "/bridge/next?site=" + encodeURIComponent(site) +
              "&wait=" + cfg.pollWaitSeconds,
            { cache: "no-store" }
          );
          if (res.status === 204) continue;
          job = await res.json();
        } catch (err) {
          log("router unreachable, retrying:", err.message);
          await sleep(2000);
          continue;
        }
        if (!job || !job.id) continue;
        log("job", job.id, "->", job.prompt.slice(0, 60));
        try {
          await sendPrompt(adapter, job.prompt);
          const answer = await waitForAnswer(adapter, job.prompt, cfg.answerTimeoutMs);
          if (!answer) throw new Error("no answer appeared");
          await fetch(cfg.router + "/bridge/reply", {
            method: "POST",
            headers: { "Content-Type": "application/json" },
            body: JSON.stringify({ id: job.id, text: answer }),
          });
          log("answered", job.id, "(" + answer.length + " chars)");
        } catch (err) {
          await fetch(cfg.router + "/bridge/reply", {
            method: "POST",
            headers: { "Content-Type": "application/json" },
            body: JSON.stringify({ id: job.id, error: String(err && err.message ? err.message : err) }),
          });
          log("failed", job.id, err.message);
        }
      }
    }

    loop();
    log("bridging site " + site + " to " + cfg.router);
    return {
      site,
      history,
      stop() {
        running = false;
        log("stopped");
      },
    };
  }

  window.startEgoBridge = startEgoBridge;
  window.__EGO_BRIDGE__ = window.__EGO_BRIDGE__ || {};
  if (window.__EGO_BRIDGE__.autoStart) {
    window.egoBridge = startEgoBridge();
  }
  return startEgoBridge;
})();
