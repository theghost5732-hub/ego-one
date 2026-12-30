/* Verifies the dashboard's APK code path in a real browser.
 *
 * Inside the APK the page detects window.EgoNative instead of the Python bridge.
 * Here a stub EgoNative (same method names, same JSON shapes as NativeBridge.java)
 * is injected before load, so the native branch runs for real: PING loop, command
 * send, media frame, discovery. The stub records every command the page sends, so
 * a click that does not reach the transport fails the check.
 *
 *   node dashboard/tests/native_mode_check.mjs /tmp/shots
 */
import { spawn } from 'node:child_process';
import { writeFileSync, mkdirSync } from 'node:fs';
import { setTimeout as sleep } from 'node:timers/promises';

const outDir = process.argv[2] || '/tmp/shots';
mkdirSync(outDir, { recursive: true });

const chrome = spawn(process.env.CHROME || '/usr/bin/google-chrome', [
  '--headless=new', '--no-sandbox', '--disable-dev-shm-usage', '--disable-gpu', '--hide-scrollbars',
  '--remote-debugging-port=9334', '--user-data-dir=/tmp/chrome-native-' + Date.now(),
  '--window-size=420,900', 'about:blank',
], { stdio: ['ignore', 'pipe', 'pipe'] });

let wsUrl = null;
for (let i = 0; i < 60 && !wsUrl; i++) {
  await sleep(250);
  try { wsUrl = (await (await fetch('http://127.0.0.1:9334/json/version')).json()).webSocketDebuggerUrl; } catch (e) {}
}
if (!wsUrl) { console.error('no CDP'); process.exit(1); }
const ws = new WebSocket(wsUrl);
await new Promise((res, rej) => { ws.onopen = res; ws.onerror = rej; });
let nextId = 1; const pending = new Map(); const problems = [];
ws.onmessage = (ev) => {
  const m = JSON.parse(ev.data);
  if (m.id && pending.has(m.id)) { const p = pending.get(m.id); pending.delete(m.id); m.error ? p.reject(new Error(JSON.stringify(m.error))) : p.resolve(m.result); return; }
  if (m.method === 'Runtime.exceptionThrown') problems.push('exception: ' + (m.params.exceptionDetails.exception?.description || m.params.exceptionDetails.text));
  if (m.method === 'Runtime.consoleAPICalled' && m.params.type === 'error') problems.push('console.error: ' + m.params.args.map(a => a.value ?? a.description).join(' '));
};
const send = (method, params = {}, sessionId) => new Promise((resolve, reject) => {
  const id = nextId++; pending.set(id, { resolve, reject }); ws.send(JSON.stringify({ id, method, params, sessionId }));
});

const { targetInfos } = await send('Target.getTargets');
const page = targetInfos.find(t => t.type === 'page');
const { sessionId } = await send('Target.attachToTarget', { targetId: page.targetId, flatten: true });
const S = (m, p) => send(m, p, sessionId);
await S('Page.enable'); await S('Runtime.enable');
await S('Emulation.setDeviceMetricsOverride', { width: 400, height: 860, deviceScaleFactor: 2, mobile: true });

const stub = `
window.__sent = []; window.__id = 0; window.__res = {};
localStorage.setItem('ego.host', '192.168.4.1');
localStorage.setItem('ego.port', '4210');
window.EgoNative = {
  pingAsync: function (host, port, token) {
    var id = ++window.__id;
    setTimeout(function () { window.__res['r' + id] = JSON.stringify({ ok: true, raw: 'PONG EGO_ONE 0.9.0 ' + host + ' MIC=0 SPK=0 SEC=1', rtt_ms: 7 }); }, 20);
    return id;
  },
  sendAsync: function (host, port, token, cmd) {
    window.__sent.push(cmd);
    var id = ++window.__id;
    setTimeout(function () { window.__res['r' + id] = JSON.stringify({ ok: true, sent: cmd }); }, 5);
    return id;
  },
  mediaAsync: function (host, port, type, b64) {
    window.__sent.push('MEDIA ' + type + ' ' + (b64 ? b64.length : 0));
    var id = ++window.__id;
    setTimeout(function () { window.__res['r' + id] = JSON.stringify({ ok: true, bytes: 1025 }); }, 5);
    return id;
  },
  discoverAsync: function (port, seconds) {
    var id = ++window.__id;
    setTimeout(function () { window.__res['r' + id] = JSON.stringify({ ok: true, devices: [{ ip: '192.168.4.1', version: '0.9.0', raw: 'PONG EGO_ONE 0.9.0 192.168.4.1' }] }); }, 40);
    return id;
  },
  takeResults: function () { var o = window.__res; window.__res = {}; return JSON.stringify(o); },
  info: function () { return JSON.stringify({ app_version: '1.0.0', android: '14', sdk: 34, model: 'stub' }); },
  vibrate: function (ms) {}
};`;

await S('Page.addScriptToEvaluateOnNewDocument', { source: stub });
await S('Page.navigate', { url: process.argv[3] || 'http://127.0.0.1:8099/' });
await sleep(2600);
const { data } = await S('Page.captureScreenshot', { format: 'png' });
writeFileSync(`${outDir}/08-android-mode.png`, Buffer.from(data, 'base64'));

const ev = async (expr) => (await S('Runtime.evaluate', { expression: expr, awaitPromise: true, returnByValue: true })).result.value;

await ev(`document.querySelector('.expr[data-name="happy"]').click()`);
await sleep(600);
await ev(`document.querySelector('#stateRow .chip[data-state="LISTENING"]').click()`);
await sleep(400);
await ev(`document.querySelector('#btnMediaFrame').click()`);
await sleep(500);
const shot2 = await S('Page.captureScreenshot', { format: 'png' });
writeFileSync(`${outDir}/09-android-mode-face.png`, Buffer.from(shot2.data, 'base64'));

const state = await ev(`JSON.stringify({
  conn: document.querySelector('#connPill .conn-text').textContent,
  ip: document.querySelector('#tIp').textContent,
  rtt: document.querySelector('#tRtt').textContent,
  tier: document.querySelector('#tTier').textContent,
  sent: window.__sent
})`);
console.log('NATIVE', state);
console.log('PROBLEMS', problems.length ? JSON.stringify(problems) : 'none');
const parsed = JSON.parse(state);
const ok = parsed.conn === 'متصل'
  && parsed.sent.some(c => c === 'FACE happy')
  && parsed.sent.some(c => c === 'STATE LISTENING')
  && parsed.sent.some(c => c.startsWith('MEDIA 0'));
console.log(ok ? 'NATIVE_MODE_OK' : 'NATIVE_MODE_FAILED');
ws.close(); chrome.kill('SIGKILL');
process.exit(ok && !problems.length ? 0 : 2);
