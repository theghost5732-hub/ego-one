#!/usr/bin/env node
/*
 * End-to-end test for the browser bridge, with a real browser.
 *
 *   1. starts `ego-router mock-site` (a fake chat site: composer, send button,
 *      streaming assistant message)
 *   2. starts `ego-router serve` with a browser-only provider chain, so an answer
 *      can only come from the tab
 *   3. launches headless Chrome on the mock site and evaluates assets/bridge.js in
 *      it, exactly as a user pastes it into a site's console
 *   4. POSTs an OpenAI-compatible chat completion and asserts the tab's answer
 *      comes back through the router
 *
 * Run:  cargo build --release && node ego-router/tests/browser_bridge_e2e.mjs
 */
import { spawn } from "node:child_process";
import { mkdtempSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { setTimeout as sleep } from "node:timers/promises";

const ROOT = new URL("..", import.meta.url).pathname.replace(/\/ego-router\/$/, "/");
const BIN = process.env.EGO_ROUTER_BIN || join(ROOT, "target/release/ego-router");
const ROUTER_PORT = 18080;
const SITE_PORT = 18099;
const CDP_PORT = 19222;
const ROUTER = `http://127.0.0.1:${ROUTER_PORT}`;
const SITE = `http://127.0.0.1:${SITE_PORT}/`;

const children = [];
function cleanup() {
  for (const child of children) {
    try { child.kill("SIGKILL"); } catch {}
  }
}
process.on("exit", cleanup);

function start(name, cmd, args, waitFor) {
  const child = spawn(cmd, args, { stdio: ["ignore", "pipe", "pipe"] });
  children.push(child);
  let out = "";
  const ready = new Promise((resolve, reject) => {
    const timer = setTimeout(() => reject(new Error(`${name} did not start:\n${out}`)), 20000);
    const onData = (buf) => {
      out += buf.toString();
      if (waitFor && out.includes(waitFor)) { clearTimeout(timer); resolve(out); }
    };
    child.stdout.on("data", onData);
    child.stderr.on("data", onData);
    child.on("exit", (code) => { clearTimeout(timer); reject(new Error(`${name} exited (${code}):\n${out}`)); });
  });
  return { child, ready, output: () => out };
}

async function fetchJson(url, options) {
  const res = await fetch(url, options);
  return { status: res.status, body: await res.json().catch(() => null) };
}

async function waitForCdp() {
  for (let i = 0; i < 100; i++) {
    try {
      const res = await fetch(`http://127.0.0.1:${CDP_PORT}/json/list`);
      if (res.ok) {
        const targets = await res.json();
        const page = targets.find((t) => t.type === "page");
        if (page) return page;
      }
    } catch {}
    await sleep(200);
  }
  throw new Error("Chrome DevTools endpoint never came up");
}

function cdp(wsUrl) {
  const socket = new WebSocket(wsUrl);
  let nextId = 1;
  const pending = new Map();
  socket.addEventListener("message", (event) => {
    const msg = JSON.parse(event.data);
    if (msg.id && pending.has(msg.id)) {
      pending.get(msg.id)(msg);
      pending.delete(msg.id);
    }
  });
  const ready = new Promise((resolve, reject) => {
    socket.addEventListener("open", resolve);
    socket.addEventListener("error", reject);
  });
  const send = (method, params = {}) =>
    new Promise((resolve) => {
      const id = nextId++;
      pending.set(id, resolve);
      socket.send(JSON.stringify({ id, method, params }));
    });
  return { ready, send, close: () => socket.close() };
}

async function main() {
  const profile = mkdtempSync(join(tmpdir(), "ego-chrome-"));
  const configPath = join(profile, "router.json");
  writeFileSync(
    configPath,
    JSON.stringify({
      listen: `127.0.0.1:${ROUTER_PORT}`,
      providers: [{ kind: "browser", id: "web", site: "mock", timeout_secs: 60 }],
      routes: [{ pattern: "*", chain: ["web"] }],
    })
  );

  console.log("1/5 starting the mock chat site and the router");
  const site = start("mock-site", BIN, ["mock-site", "--listen", `127.0.0.1:${SITE_PORT}`], "mock chat site on");
  await site.ready;
  const router = start("router", BIN, ["serve", "--config", configPath], "ego-router on");
  await router.ready;

  console.log("2/5 launching headless Chrome on the mock site");
  const chrome = start(
    "chrome",
    process.env.CHROME || "google-chrome",
    [
      "--headless=new",
      "--disable-gpu",
      "--no-sandbox",
      "--no-first-run",
      "--no-default-browser-check",
      `--user-data-dir=${profile}`,
      `--remote-debugging-port=${CDP_PORT}`,
      SITE,
    ],
    null
  );
  // Chrome logs to stderr; the CDP endpoint is the readiness signal, not stdout.
  chrome.ready.catch(() => {});

  const page = await waitForCdp();
  const client = cdp(page.webSocketDebuggerUrl);
  await client.ready;
  await client.send("Runtime.enable");
  await client.send("Page.enable");

  console.log("3/5 waiting for the page to finish loading");
  for (let i = 0; i < 100; i++) {
    const probe = await client.send("Runtime.evaluate", {
      expression: "document.readyState + ':' + !!document.querySelector('#prompt-textarea')",
      returnByValue: true,
    });
    if (probe.result?.result?.value === "complete:true") break;
    await sleep(150);
  }
  console.log("   page ready");
  const bridgeSource = await (await fetch(`${ROUTER}/bridge.js`)).text();
  if (!bridgeSource.includes("startEgoBridge")) throw new Error("bridge.js was not served");
  const injected = await client.send("Runtime.evaluate", {
    expression:
      bridgeSource +
      `\nwindow.egoBridge = startEgoBridge({ router: ${JSON.stringify(ROUTER)}, site: "mock", answerTimeoutMs: 25000 });` +
      `\n"bridge started on " + window.egoBridge.site;`,
    awaitPromise: false,
    returnByValue: true,
  });
  const injectResult = injected.result?.result?.value ?? JSON.stringify(injected.result);
  console.log("   ->", injectResult);
  if (!String(injectResult).startsWith("bridge started on mock")) {
    throw new Error(`bridge injection failed: ${JSON.stringify(injected)}`);
  }

  console.log("4/5 sending a chat completion through the router");
  const prompt = "hello from the node test";
  const started = Date.now();
  const answer = await fetchJson(`${ROUTER}/v1/chat/completions`, {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify({ model: "web", messages: [{ role: "user", content: prompt }] }),
  });
  const elapsed = Date.now() - started;
  const text = answer.body?.choices?.[0]?.message?.content ?? "";
  console.log(`   -> HTTP ${answer.status} in ${elapsed} ms: ${JSON.stringify(text)}`);

  console.log("5/5 checking the answer came from the tab, not a fallback");
  const pageLog = await client.send("Runtime.evaluate", {
    expression: "JSON.stringify(window.__egoBridgeLog || [])",
    returnByValue: true,
  });
  console.log("   in-page log:", pageLog.result?.result?.value ?? "(none)");
  const health = await fetchJson(`${ROUTER}/health`);
  console.log("   bridge stats:", JSON.stringify(health.body?.bridge));
  const ok =
    answer.status === 200 &&
    text.includes(`echo: ${prompt}`) &&
    answer.body?.ego?.provider === "web" &&
    health.body?.bridge?.answered >= 1;
  client.close();
  if (!ok) {
    console.error("\nFAILED: the browser bridge did not deliver the tab's answer");
    console.error(JSON.stringify(answer.body, null, 2));
    process.exit(1);
  }
  console.log("\nPASS: request -> router -> tab (headless Chrome) -> answer -> HTTP response");
  cleanup();
  process.exit(0);
}

main().catch((err) => {
  console.error("FAILED:", err.message);
  cleanup();
  process.exit(1);
});
