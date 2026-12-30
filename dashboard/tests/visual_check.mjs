/* Visual + interaction check for the dashboard, driven over the Chrome DevTools
 * Protocol with no extra packages (Node 22 has a global WebSocket).
 *
 *   node dashboard/tests/visual_check.mjs http://127.0.0.1:8099/ /tmp/shots
 *
 * It loads the dashboard in real Chrome, clicks real controls, captures desktop
 * and mobile screenshots, and prints any console error or failed request so a
 * broken build cannot pass as "looks fine".
 */
import { spawn } from 'node:child_process';
import { writeFileSync, mkdirSync } from 'node:fs';
import { setTimeout as sleep } from 'node:timers/promises';

const url = process.argv[2] || 'http://127.0.0.1:8099/';
const outDir = process.argv[3] || '/tmp/shots';
const chromeBin = process.env.CHROME || '/usr/bin/google-chrome';
mkdirSync(outDir, { recursive: true });

const chrome = spawn(chromeBin, [
  '--headless=new',
  '--no-sandbox',
  '--disable-dev-shm-usage',
  '--disable-gpu',
  '--hide-scrollbars',
  '--remote-debugging-port=9333',
  '--user-data-dir=/tmp/chrome-ego-' + Date.now(),
  '--window-size=1440,1000',
  'about:blank',
], { stdio: ['ignore', 'pipe', 'pipe'] });

let wsUrl = null;
for (let i = 0; i < 60 && !wsUrl; i++) {
  await sleep(250);
  try {
    const res = await fetch('http://127.0.0.1:9333/json/version');
    const data = await res.json();
    wsUrl = data.webSocketDebuggerUrl;
  } catch (e) { /* not up yet */ }
}
if (!wsUrl) { console.error('chrome did not expose CDP'); process.exit(1); }

const ws = new WebSocket(wsUrl);
await new Promise((resolve, reject) => { ws.onopen = resolve; ws.onerror = reject; });

let nextId = 1;
const pending = new Map();
const problems = [];
ws.onmessage = (ev) => {
  const msg = JSON.parse(ev.data);
  if (msg.id && pending.has(msg.id)) {
    const { resolve, reject } = pending.get(msg.id);
    pending.delete(msg.id);
    msg.error ? reject(new Error(JSON.stringify(msg.error))) : resolve(msg.result);
    return;
  }
  if (msg.method === 'Runtime.exceptionThrown') {
    problems.push('JS exception: ' + (msg.params.exceptionDetails.exception?.description || msg.params.exceptionDetails.text));
  }
  if (msg.method === 'Runtime.consoleAPICalled' && msg.params.type === 'error') {
    problems.push('console.error: ' + msg.params.args.map(a => a.value ?? a.description).join(' '));
  }
  if (msg.method === 'Log.entryAdded' && msg.params.entry.level === 'error') {
    problems.push('log: ' + msg.params.entry.text + ' ' + (msg.params.entry.url || ''));
  }
};
function send(method, params = {}, sessionId) {
  const id = nextId++;
  return new Promise((resolve, reject) => {
    pending.set(id, { resolve, reject });
    ws.send(JSON.stringify({ id, method, params, sessionId }));
  });
}

// Attach to a page target
const { targetInfos } = await send('Target.getTargets');
let page = targetInfos.find(t => t.type === 'page');
if (!page) {
  const created = await send('Target.createTarget', { url: 'about:blank' });
  page = { targetId: created.targetId };
}
const { sessionId } = await send('Target.attachToTarget', { targetId: page.targetId, flatten: true });
const S = (m, p) => send(m, p, sessionId);

await S('Page.enable');
await S('Runtime.enable');
await S('Log.enable');
await S('Network.enable');
await S('Emulation.setDeviceMetricsOverride', { width: 1440, height: 1000, deviceScaleFactor: 1, mobile: false });

async function goto(target) {
  await S('Page.navigate', { url: target });
  await sleep(2200);
}
async function shot(name) {
  const { data } = await S('Page.captureScreenshot', { format: 'png', captureBeyondViewport: false });
  writeFileSync(`${outDir}/${name}.png`, Buffer.from(data, 'base64'));
  console.log('shot', name);
}
async function evaluate(expr) {
  const r = await S('Runtime.evaluate', { expression: expr, awaitPromise: true, returnByValue: true });
  if (r.exceptionDetails) throw new Error(JSON.stringify(r.exceptionDetails));
  return r.result.value;
}

await goto(url);
await shot('01-desktop-face');

// Real clicks: pick a face, a state, push a media frame.
const clickedFace = await evaluate(`(() => { const b = document.querySelector('.expr[data-name="love"]'); if (!b) return 'missing'; b.click(); return b.dataset.name; })()`);
await sleep(700);
await shot('02-desktop-love');

await evaluate(`document.querySelector('#stateRow .chip[data-state="THINKING"]').click()`);
await sleep(500);
const mediaClicked = await evaluate(`(() => { const b = document.querySelector('#btnMediaFrame'); if (!b) return 'missing'; b.click(); return 'ok'; })()`);
await sleep(800);

// Logs tab, after real traffic.
await evaluate(`document.querySelector('.tab[data-view="logs"]').click()`);
await sleep(700);
await shot('03-desktop-logs');

// Link tab: telemetry panels, OTA and battery honesty.
await evaluate(`document.querySelector('.tab[data-view="link"]').click()`);
await sleep(700);
await shot('04-desktop-link');

// Models tab (empty state when no provider is configured).
await evaluate(`document.querySelector('.tab[data-view="models"]').click()`);
await sleep(600);
await shot('05-desktop-models');

// Robot tab: power, timers, persona, MQTT, token, OTA.
await evaluate(`document.querySelector('.tab[data-view="robot"]').click()`);
await sleep(700);
await shot('05b-desktop-robot');

// Mobile viewport.
await S('Emulation.setDeviceMetricsOverride', { width: 390, height: 844, deviceScaleFactor: 3, mobile: true });
await S('Emulation.setUserAgentOverride', { userAgent: 'Mozilla/5.0 (Linux; Android 14; Pixel 8) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/126 Mobile Safari/537.36' });
await goto(url);
await sleep(1200);
await shot('06-mobile-face');
await evaluate(`document.querySelector('.tab[data-view="link"]').click()`);
await sleep(600);
await shot('07-mobile-link');

// Report what the page says about the connection, so the run is self-checking.
const summary = await evaluate(`JSON.stringify({
  conn: document.querySelector('#connPill .conn-text').textContent,
  fw: document.querySelector('#fwChip').textContent,
  ip: document.querySelector('#tIp').textContent,
  tier: document.querySelector('#tTier').textContent,
  faces: document.querySelectorAll('.expr').length,
  faceSource: document.querySelector('#faceSource').textContent,
  ota: document.querySelector('#otaBadge').textContent,
  battery: document.querySelector('#batteryHint').textContent.slice(0, 40),
  serialBadge: document.querySelector('#serialBadge').textContent,
  wifiBadge: document.querySelector('#wifiBadge').textContent,
  wifiDisabled: document.querySelector('#wifiForm button').disabled,
  caps: Array.from(document.querySelectorAll('#capsKv .v')).map(n => n.textContent),
  infoRows: Array.from(document.querySelectorAll('#infoKv .v')).map(n => n.textContent),
  exprVisible: (() => { const r = document.querySelector('#exprGrid').getBoundingClientRect(); return Math.round(r.top) + '/' + Math.round(r.height); })()
})`);

console.log('PAGE', summary);
console.log('CLICKED_FACE', clickedFace, 'MEDIA', mediaClicked);
console.log('PROBLEMS', problems.length ? JSON.stringify(problems, null, 1) : 'none');

ws.close();
chrome.kill('SIGKILL');
process.exit(problems.length ? 2 : 0);
