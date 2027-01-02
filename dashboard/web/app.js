/* EGO One dashboard logic.
 *
 * Every number and every state shown here comes from one of two places:
 *   1. the robot (PONG over UDP, or serial INFO lines relayed by the bridge),
 *   2. the firmware source itself (web/gen/firmware.js) for the local face render.
 * There is no demo data in this file. When a value is unknown it renders as "—"
 * with a note saying why, and when the robot is unreachable the UI says "مش متصل".
 */
// --- bridge access token -----------------------------------------------------
// The bridge refuses every /api request without its token. It lives in
// dashboard/config/api-token on the machine running the bridge; paste it once
// here and it is kept in sessionStorage for this tab only. The wrapper adds it
// to every same-origin /api call so the rest of this file does not care.
(function () {
  var KEY = 'ego-bridge-token';
  var nativeFetch = window.fetch ? window.fetch.bind(window) : null;
  window.egoToken = function () { return sessionStorage.getItem(KEY) || ''; };
  window.egoSetToken = function (value) { sessionStorage.setItem(KEY, value || ''); };
  function gate() {
    var box = document.getElementById('tokenGate');
    if (!box) return;
    box.hidden = false;
    var input = document.getElementById('tokenGateInput');
    if (input) { input.focus(); }
  }
  window.egoGate = gate;
  if (nativeFetch) {
    window.fetch = function (input, init) {
      var url = typeof input === 'string' ? input : (input && input.url) || '';
      init = init || {};
      if (url.indexOf('/api/') === 0) {
        var headers = new Headers(init.headers || {});
        var token = window.egoToken();
        if (token) { headers.set('Authorization', 'Bearer ' + token); }
        init.headers = headers;
        init.credentials = 'same-origin';
      }
      var promise = nativeFetch(input, init);
      if (url.indexOf('/api/') === 0) {
        return promise.then(function (response) {
          if (response.status === 401) { gate(); }
          return response;
        });
      }
      return promise;
    };
  }
  // The event stream carries a short-lived, single-use ticket, never the API
  // token: EventSource cannot set a header, and a token in a URL ends up in
  // history and in logs (v1.7.0, EGO-SEC-009).
  window.egoEventsUrl = function () {
    return '/api/events';
  };
  window.egoStreamTicket = function () {
    return fetch('/api/session', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json', 'Authorization': 'Bearer ' + (window.egoToken() || '') },
      body: '{}'
    }).then(function (response) {
      if (!response.ok) { throw new Error('session ' + response.status); }
      return response.json();
    }).then(function (data) {
      return '/api/events?session=' + encodeURIComponent(data.ticket);
    });
  };
})();

(function () {
  'use strict';

  var FW = window.EGO_FW;
  var $ = function (sel, root) { return (root || document).querySelector(sel); };
  var $$ = function (sel, root) { return Array.prototype.slice.call((root || document).querySelectorAll(sel)); };

  // ------------------------------------------------------------------ helpers
  function el(tag, cls, text) {
    var n = document.createElement(tag);
    if (cls) n.className = cls;
    if (text !== undefined && text !== null) n.textContent = text;
    return n;
  }
  function fmtTime(iso) {
    if (!iso) return '—';
    return iso.slice(11, 23);
  }
  function val(v, fallback) {
    if (v === undefined || v === null || v === '') return fallback === undefined ? '—' : fallback;
    return String(v);
  }
  function toast(text, kind, detail) {
    var box = $('#toasts');
    var t = el('div', 'toast' + (kind ? ' ' + kind : ''));
    t.appendChild(el('div', '', text));
    if (detail) t.appendChild(el('div', 'mono', detail));
    box.appendChild(t);
    setTimeout(function () {
      t.style.opacity = '0';
      t.style.transform = 'translateY(6px)';
      t.style.transition = 'opacity .25s, transform .25s';
      setTimeout(function () { t.remove(); }, 260);
    }, kind === 'bad' ? 5200 : 2600);
  }
  function debounce(fn, ms) {
    var timer = null;
    return function () {
      var args = arguments;
      clearTimeout(timer);
      timer = setTimeout(function () { fn.apply(null, args); }, ms);
    };
  }
  function bytesToBase64(bytes) {
    var s = '';
    for (var i = 0; i < bytes.length; i++) s += String.fromCharCode(bytes[i]);
    return btoa(s);
  }

  // ------------------------------------------------------------- native mode?
  // Inside the Android APK a native bridge speaks UDP directly, so the dashboard
  // works with no PC on the network. In a browser it talks to the Python bridge.
  var NATIVE = !!(window.EgoNative && window.EgoNative.pingAsync);

  // The native side runs socket work on its own threads and hands results back
  // through takeResults(); this turns that into promises without blocking the UI.
  var NativeRpc = {
    pending: {},
    timer: null,
    call: function (method, args) {
      var self = this;
      return new Promise(function (resolve, reject) {
        var id;
        try {
          id = window.EgoNative[method].apply(window.EgoNative, args);
        } catch (e) { reject(e); return; }
        if (!id || id < 0) { reject(new Error('native call rejected')); return; }
        self.pending['r' + id] = resolve;
        if (!self.timer) self.timer = setInterval(function () { self.drain(); }, 100);
      });
    },
    drain: function () {
      var raw;
      try { raw = window.EgoNative.takeResults(); } catch (e) { return; }
      var obj;
      try { obj = JSON.parse(raw || '{}'); } catch (e) { return; }
      var keys = Object.keys(obj);
      if (!keys.length) return;
      for (var i = 0; i < keys.length; i++) {
        var cb = this.pending[keys[i]];
        if (cb) { delete this.pending[keys[i]]; cb(obj[keys[i]]); }
      }
    }
  };

  // ---------------------------------------------------------------- transport
  var Ctl = {
    mode: NATIVE ? 'native' : 'bridge',
    online: false,
    pong: null,
    info: {},
    infoAge: null,
    bridge: {},
    robot: {},
    models: { providers: [], active: null },
    transport: 'udp',
    mqtt: { enabled: false },
    logs: [],
    seq: 0,
    listeners: [],

    on: function (fn) { this.listeners.push(fn); },
    emit: function (kind, payload) {
      this.listeners.forEach(function (fn) { try { fn(kind, payload); } catch (e) { console.error(e); } });
    },

    endpoint: function () {
      if (NATIVE) {
        return {
          host: localStorage.getItem('ego.host') || '',
          port: parseInt(localStorage.getItem('ego.port') || FW.udpPort, 10),
          token: localStorage.getItem('ego.token') || ''
        };
      }
      return { host: this.robot.ip || '', port: this.robot.udp_port || FW.udpPort, token: null };
    },

    async fetchState() {
      var r = await fetch('/api/state', { cache: 'no-store' });
      if (!r.ok) throw new Error('state ' + r.status);
      var s = await r.json();
      this.applyState(s);
      return s;
    },

    applyState(s) {
      this.bridge = s.bridge || {};
      this.robot = s.robot || {};
      this.online = !!(this.robot && this.robot.online);
      this.pong = (this.robot && this.robot.pong) || null;
      var tel = s.telemetry || {};
      this.info = tel.info || {};
      this.infoAge = tel.info_age_s;
      this.tier = tel.tier || 'none';
      if (s.models) this.models = s.models;
      this.mqtt = s.mqtt || { enabled: false };
      this.mqttDevice = s.mqtt_device || null;
      this.mqttCmdTopic = s.mqtt_cmd_topic || null;
      this.emit('state');
    },

    async send(cmd) {
      if (NATIVE) {
        var e = this.endpoint();
        if (!e.host) throw new Error('مفيش عنوان للروبوت، ضيفه في تبويب الاتصال');
        var res = JSON.parse(await NativeRpc.call('sendAsync', [e.host, e.port, e.token, cmd]));
        this.pushLog({ source: 'udp', dir: 'tx', text: '→ ' + cmd, ts: new Date().toISOString() });
        if (!res.ok) throw new Error(res.error || 'send failed');
        return cmd;
      }
      var r = await fetch('/api/command', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ command: cmd, transport: Ctl.transport })
      });
      var data = await r.json();
      if (!r.ok || !data.ok) throw new Error(data.error || ('HTTP ' + r.status));
      return data.sent;
    },

    async ping() {
      if (NATIVE) {
        var e = this.endpoint();
        if (!e.host) throw new Error('مفيش عنوان للروبوت');
        var res = JSON.parse(await NativeRpc.call('pingAsync', [e.host, e.port, e.token]));
        this.pushLog({ source: 'udp', dir: res.ok ? 'rx' : 'error', text: res.ok ? '← ' + res.raw : 'PING: ' + res.error, ts: new Date().toISOString() });
        if (res.ok) {
          this.online = true;
          this.pong = parsePong(res.raw);
          this.robot.rtt_ms = res.rtt_ms;
          this.emit('state');
        } else {
          this.online = false;
          this.emit('state');
        }
        return res;
      }
      var r = await fetch('/api/ping', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: '{}' });
      var data = await r.json();
      if (data.ok) { await this.fetchState(); }
      return data;
    },

    async media(frameType, xbm) {
      if (NATIVE) {
        var e = this.endpoint();
        // The device authenticates display frames with a key derived from the
        // robot token and its boot id, so the app has to pass both.
        var boot = (Ctl.pong && Ctl.pong.boot) || '';
        var res = JSON.parse(await NativeRpc.call('mediaAsync',
          [e.host, e.port, frameType, bytesToBase64(xbm), Ctl.token || '', boot]));
        this.pushLog({ source: 'udp', dir: 'tx', text: '→ MEDIA frame type=' + frameType, ts: new Date().toISOString() });
        if (!res.ok) throw new Error(res.error || 'media failed');
        return;
      }
      var r = await fetch('/api/media', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ type: frameType, xbm: bytesToBase64(xbm) })
      });
      var data = await r.json();
      if (!r.ok || !data.ok) throw new Error(data.error || ('HTTP ' + r.status));
    },

    pushLog(entry) {
      this.seq += 1;
      entry.seq = this.seq;
      this.logs.push(entry);
      if (this.logs.length > 500) this.logs.shift();
      this.emit('log', entry);
    },

    async loadLogs() {
      if (NATIVE) return;
      var r = await fetch('/api/logs', { cache: 'no-store' });
      if (!r.ok) return;
      var data = await r.json();
      this.logs = data.logs || [];
      this.seq = data.seq || 0;
      this.emit('logs-reset');
    },

    // Poll PING in native mode; SSE in bridge mode.
    start() {
      var self = this;
      if (NATIVE) {
        var tick = function () {
          var e = self.endpoint();
          if (!e.host) { self.online = false; self.emit('state'); return; }
          self.ping().catch(function () { self.online = false; self.emit('state'); });
        };
        tick();
        setInterval(tick, 2000);
        return;
      }
      this.fetchState().catch(function (err) {
        toast('الجسر مش متاح', 'bad', String(err));
      });
      this.loadLogs();
      window.egoStreamTicket().then(function (url) {
        try {
          var es = new EventSource(url);
          es.onmessage = function (ev) {
            var payload = JSON.parse(ev.data);
            if (payload.kind === 'state') { self.applyState(payload.state); }
            else if (payload.kind === 'log') { self.pushLog(payload.entry); self.seq = Math.max(self.seq, payload.entry.seq || 0); }
          };
          es.onerror = function () { /* EventSource retries on its own */ };
        } catch (e) { /* fall back to polling */ }
      }).catch(function () { /* no ticket: the state poll below still runs */ });
      setInterval(function () { self.fetchState().catch(function () { }); }, 5000);
    }
  };

  function parsePong(raw) {
    var parts = String(raw || '').split(/\s+/);
    var out = { raw: raw, version: null, ip: null, mic: null, spk: null, sec: null, boot: null };
    if (parts[0] === 'PONG') {
      out.device = parts[1] || null;
      out.version = parts[2] || null;
      out.ip = parts[3] || null;
      parts.slice(4).forEach(function (tok) {
        var kv = tok.split('=');
        if (kv.length !== 2) return;
        var key = kv[0].toLowerCase();
        if (['mic', 'spk', 'sec'].indexOf(key) !== -1) out[key] = kv[1] === '1';
        // v1.5.1: the boot id keys the authenticated media stream.
        else if (key === 'boot') out.boot = kv[1];
      });
    }
    return out;
  }

  // --------------------------------------------------------------- face view
  var faceView = null;
  var previewSource = 'local';       // local | sent | device
  var previewName = 'calm';
  var intensity = 82;

  function setSource(kind) {
    previewSource = kind;
    var badge = $('#faceSource');
    badge.dataset.src = kind;
    badge.textContent = kind === 'device' ? 'من الروبوت' : (kind === 'sent' ? 'أُرسل · غير مؤكد' : 'معاينة محلية');
    $('#faceHint').textContent = kind === 'device'
      ? 'التعبير جاي من تقرير INFO على السيريال — ده اللي الروبوت بيقوله عن نفسه.'
      : (kind === 'sent'
        ? 'أمر FACE اتبعت على UDP. الفيرموير v' + FW.firmwareVersion + ' مابيردّش تأكيد على أوامر الوش، فالتأكيد الوحيد المتاح هو STATUS/PING.'
        : 'المعاينة من نفس جداول الوش في الفيرموير — مش قراءة من الروبوت.');
  }

  function setPreviewFace(name, source, opts) {
    if (!faceView) return;
    if (intensity !== undefined) faceView.engine.setIntensity(intensity);
    if (!faceView.engine.setExpressionByName(name)) return;
    previewName = name;
    $('#faceName').textContent = name;
    setSource(source || 'sent');
    if (!opts || !opts.silent) markActiveExpression(name);
  }

  function markActiveExpression(name) {
    $$('.expr').forEach(function (b) {
      b.classList.toggle('is-on', b.dataset.name === name);
    });
  }

  function buildExpressionGrid() {
    var grid = $('#exprGrid');
    var frag = document.createDocumentFragment();
    FW.presets.forEach(function (p) {
      var b = el('button', 'expr');
      b.type = 'button';
      b.dataset.name = p.name;
      b.title = p.name + ' — openness ' + p.openness + ', eyes ' + p.eyeWidth + ', mouth ' + p.mouth;
      var c = document.createElement('canvas');
      EGOFace.thumbnail(c, p.name, 100);
      b.appendChild(c);
      b.appendChild(el('span', '', p.name));
      b.addEventListener('click', function () {
        setPreviewFace(p.name, 'sent');
        send('FACE ' + p.name);
      });
      frag.appendChild(b);
    });
    grid.appendChild(frag);
    $('#exprCount').textContent = FW.presets.length;
    markActiveExpression(previewName);
  }

  // The firmware's EgoState names map onto the engine's Mood enum.
  var STATE_TO_MOOD = {
    BOOTING: 'Boot', IDLE: 'Idle', LISTENING: 'Listening', THINKING: 'Thinking',
    SPEAKING: 'Speaking', FOCUS: 'Focus', MUSIC: 'Music', OFFLINE: 'Offline', ERROR_STATE: 'Error'
  };

  function buildStateChips() {
    var row = $('#stateRow');
    FW.states.forEach(function (s) {
      if (s === 'BOOTING') return;                     // not a command the firmware accepts
      var b = el('button', 'chip', s);
      b.type = 'button';
      b.dataset.state = s;
      b.addEventListener('click', function () {
        var face = FW.moodExpressions[STATE_TO_MOOD[s]];
        if (face) setPreviewFace(face, 'sent');
        send('STATE ' + s);
      });
      row.appendChild(b);
    });
    var row2 = $('#screenRow');
    FW.screens.forEach(function (s) {
      var b = el('button', 'chip', s);
      b.type = 'button';
      b.addEventListener('click', function () { send('SCREEN ' + s); });
      row2.appendChild(b);
    });
  }

  function buildGazePad() {
    var pad = $('#gazePad');
    for (var y = -6; y <= 6; y += 2) {
      for (var x = -8; x <= 8; x += 2) {
        var c = el('button', 'gaze-cell');
        c.type = 'button';
        c.dataset.x = x; c.dataset.y = y;
        c.title = 'GAZE ' + x + ' ' + y;
        (function (gx, gy) {
          c.addEventListener('click', function () {
            faceView.engine.setGaze(gx, gy);
            send('GAZE ' + gx + ' ' + gy);
          });
        })(x, y);
        pad.appendChild(c);
      }
    }
  }

  // Commands the firmware only accepts on the serial console.
  var SERIAL_ONLY = ['TOKEN', 'SELFTEST', 'TEST', 'WIFI', 'INFO', 'HELP'];

  function sendRobot(cmd) {
    var word = (cmd.split(' ')[0] || '').toUpperCase();
    if (SERIAL_ONLY.indexOf(word) !== -1) {
      if (Ctl.mode === 'native' || Ctl.tier !== 'serial') {
        toast('الأمر ده سيريال فقط', 'bad', cmd + ' — وصّل السيريال من تبويب الاتصال');
        return Promise.resolve();
      }
      return fetch('/api/serial/command', {
        method: 'POST', headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ command: cmd })
      }).then(function (r) { return r.json(); }).then(function (d) {
        if (!d.ok) { toast('مابعتش', 'bad', d.error); return; }
        toast('اتبعت على السيريال', 'ok', cmd);
      }).catch(function (e) { toast('مابعتش', 'bad', String(e)); });
    }
    return send(cmd);
  }

  // ------------------------------------------------------------------- send
  function send(cmd) {
    return Ctl.send(cmd).then(function () {
      $('#cmdCount').textContent = (parseInt($('#cmdCount').textContent, 10) || 0) + 1 + ' أمر';
    }).catch(function (err) {
      toast('الأمر مابعتش', 'bad', cmd + ' · ' + err.message);
    });
  }

  // -------------------------------------------------------------- telemetry
  function renderTelemetry() {
    var online = Ctl.online;
    var pong = Ctl.pong || {};
    var info = Ctl.info || {};

    var pill = $('#connPill');
    pill.dataset.state = online ? 'on' : (Ctl.robot && Ctl.robot.ip ? 'wait' : 'off');
    $('.conn-text', pill).textContent = online ? 'متصل' : ((Ctl.robot && Ctl.robot.ip) ? 'مش بيرد' : 'مش متصل');

    var ver = info.fw || pong.version || info.firmware;
    $('#fwChip').textContent = ver ? 'v' + ver : 'v—';

    $('#tIp').textContent = val(pong.ip || (Ctl.robot && Ctl.robot.ip) || info.ip);
    $('#tRtt').textContent = Ctl.robot && Ctl.robot.rtt_ms !== null && Ctl.robot.rtt_ms !== undefined
      ? Ctl.robot.rtt_ms + ' ms' : '—';
    $('#tState').textContent = val(info.state);
    $('#tFace').textContent = val(info.face || info.expression);
    setBool('#tMic', pong.mic !== null && pong.mic !== undefined ? pong.mic
      : (typeof info.mic === 'boolean' ? info.mic : info.mic === 'STREAMING'));
    setBool('#tSpk', pong.spk !== null && pong.spk !== undefined ? pong.spk
      : (typeof info.spk === 'boolean' ? info.spk : info.speaker === 'PLAYING'));
    setBool('#tSec', pong.sec !== null && pong.sec !== undefined ? pong.sec : (info.security_monitor === 'ON'));
    $('#tTier').textContent = Ctl.tier === 'serial' ? 'سيريال كامل' : (Ctl.tier === 'udp' ? 'UDP فقط' : '—');

    var deviceFace = info.face || info.expression;
    if (deviceFace && deviceFace !== previewName) {
      setPreviewFace(deviceFace, 'device', { silent: true });
    }
    $('#footBridge').textContent = Ctl.mode === 'native'
      ? 'app مباشر · UDP ' + FW.udpPort
      : 'bridge · ' + (Ctl.bridge && Ctl.bridge.stats ? Ctl.bridge.stats.sent + ' أمر / ' + Ctl.bridge.stats.pongs + ' pong' : '—');

    renderLinkPanels();
  }

  function setBool(sel, v) {
    var n = $(sel);
    if (v === null || v === undefined) { n.textContent = '—'; n.className = 't-v'; return; }
    n.textContent = v ? 'ON' : 'OFF';
    n.className = 't-v ' + (v ? 'is-ok' : 'is-bad');
  }

  function renderLinkPanels() {
    var info = Ctl.info || {};
    var robot = Ctl.robot || {};

    $('#mdnsHint').textContent = FW.mdnsHost ? 'مثال: ' + FW.mdnsHost : '';
    var ipField = $('#robotIp');
    if (NATIVE) {
      if (document.activeElement !== ipField) ipField.value = localStorage.getItem('ego.host') || '';
      $('#robotToken').value = localStorage.getItem('ego.token') || '';
    } else if (document.activeElement !== ipField) {
      ipField.value = robot.ip || '';
    }

    var serialOk = Ctl.tier === 'serial';
    var serialBadge = $('#serialBadge');
    serialBadge.textContent = NATIVE ? 'غير متاح في التطبيق' : (serialOk ? 'متوصل' : (Ctl.bridge.serial_status && Ctl.bridge.serial_status !== 'off' ? Ctl.bridge.serial_status : 'مقفول'));
    serialBadge.dataset.src = serialOk ? 'device' : 'local';

    var wifiBtn = $('#wifiForm button');
    wifiBtn.disabled = !serialOk;
    $('#wifiHint').textContent = serialOk
      ? 'السيريال متوصل: الأمر WIFI هيتحفظ في NVS على الروبوت.'
      : 'الأمر WIFI سيريال فقط. من غير سيريال استخدم نافذة الإعداد (PROVISION) تحت — بتفتح شبكة مؤقتة على الروبوت بدل ما الباسورد يعدّي على الشبكة.';
    $('#wifiBadge').textContent = serialOk ? 'جاهز' : (FW.capabilities.provisioning ? 'PROVISION' : 'سيريال فقط');
    $('#wifiBadge').dataset.src = serialOk ? 'device' : 'local';

    // OTA: the firmware has no OTA path; say so plainly and show any real INFO keys.
    var otaBadge = $('#otaBadge');
    var otaKeys = Object.keys(info).filter(function (k) { return /^ota/i.test(k); });
    if (!FW.capabilities.ota && otaKeys.length) {
      otaBadge.textContent = 'بيبعت بيانات';
      otaBadge.dataset.src = 'device';
      $('#otaHint').textContent = 'الروبوت بيبلّغ عن مفاتيح OTA في التيليمتري، شوف القيم تحت.';
    } else if (!FW.capabilities.ota) {
      otaBadge.textContent = 'غير مدعوم';
      otaBadge.dataset.src = 'local';
      $('#otaHint').textContent = 'الفيرموير v' + FW.firmwareVersion + ' مافيهوش ArduinoOTA ولا Update — التحديث بيتم عن طريق USB. اللوحة دي بتتحول تلقائياً لو الفيرموير بلّغ عن دعم OTA في INFO.';
    } else {
      otaBadge.textContent = 'مدعوم';
      otaBadge.dataset.src = 'device';
    }
    var otaRows = [['الإصدار على الجهاز', val(info.fw || (Ctl.pong && Ctl.pong.version), '—')],
                   ['حالة OTA', val(info.ota)],
                   ['محتاج تأكيد', (info.ota_pending === true || info.ota_pending === 'True') ? 'أيوة، OTA CONFIRM'
                     : ((info.ota_pending === false || info.ota_pending === 'False') ? 'لأ' : '—')]];
    otaKeys.forEach(function (k) { if (k !== 'ota') otaRows.push([k, String(info[k])]); });
    renderKv('#otaKv', otaRows);
    $('#otaBadge').textContent = FW.capabilities.ota ? 'موقّع ومحتاج تأكيد' : 'غير مدعوم';
    $('#otaBadge').dataset.src = FW.capabilities.ota ? 'device' : 'local';

    $('#personaNow').textContent = info.persona ? 'الحالية: ' + info.persona : '—';
    $$('#personaRow .chip').forEach(function (b) {
      b.classList.toggle('is-on', b.dataset.persona === info.persona);
    });
    $('#timerCount').textContent = info.timers !== undefined ? info.timers + ' نشط' : '—';
    renderMqtt();

    // Battery: shown only when a real value arrives (serial INFO or a STATUS reply).
    var battKeys = Object.keys(info).filter(function (k) { return /^batt/i.test(k); });
    if (battKeys.length) {
      renderKv('#batteryKv', battKeys.map(function (k) {
        var v = info[k];
        if (String(v).toLowerCase() === 'unknown') return [k, 'غير معروف (مفيش سينس بين متوصل)', true];
        if (/mv$/.test(k)) v = (parseInt(v, 10) / 1000).toFixed(2) + ' V';
        else if (/percent|^battery$/i.test(k) && /^\d+$/.test(String(v))) v = v + ' %';
        return [k, String(v)];
      }));
      $('#batteryHint').textContent = 'قيمة جاية من الروبوت نفسه (' + (Ctl.tier === 'serial' ? 'INFO على السيريال' : 'رد STATUS على UDP') + ').';
    } else if (!FW.capabilities.batteryTelemetry) {
      renderKv('#batteryKv', [
        ['قياس', 'مش موجود', true],
        ['ADC', '—', true]
      ]);
      $('#batteryHint').textContent = 'الفيرموير v' + FW.firmwareVersion + ' مابيقيسش البطارية ومابيبلّغش عنها، فالداشبورد مابيعرضش رقم وهمي. لو ضفت ADC للبطارية في الفيرموير وطلّعت القيمة في INFO، هتظهر هنا تلقائياً.';
    } else {
      renderKv('#batteryKv', [['الجهد', val(info.battery_mv, '—')]]);
      $('#batteryHint').textContent = '';
    }

    renderKv('#capsKv', [
      ['OTA', FW.capabilities.ota ? 'موجود' : 'مش موجود', !FW.capabilities.ota],
      ['قياس البطارية', FW.capabilities.batteryTelemetry ? 'موجود' : 'مش موجود', !FW.capabilities.batteryTelemetry],
      ['STATUS JSON على UDP', FW.capabilities.statusJson ? 'موجود' : 'مش موجود', !FW.capabilities.statusJson],
      ['راوتر موديلات', FW.capabilities.router ? 'موجود' : 'مش موجود', !FW.capabilities.router],
      ['OTA موقّع', FW.capabilities.otaSigned ? 'موجود (RSA-2048)' : (FW.capabilities.ota ? 'موجود' : 'مش موجود'), !FW.capabilities.ota],
      ['MQTT/TLS', FW.capabilities.mqtt ? 'موجود' : 'مش موجود', !FW.capabilities.mqtt],
      ['WebSocket/TLS', FW.capabilities.websocket ? 'موجود' : 'مش موجود', !FW.capabilities.websocket],
      ['mDNS', FW.mdnsHost || 'مش موجود', !FW.mdnsHost],
      ['إعداد Wi-Fi (AP)', FW.capabilities.provisioning ? 'موجود' : 'مش موجود', !FW.capabilities.provisioning],
      ['مصدر الجداول', FW.source.sha256.slice(0, 12) + '…']
    ]);

    var rows = [];
    var known = {
      fw: 'الفيرموير', engine: 'محرك الوش', face_engine: 'محرك الوش',
      mdns: 'mDNS', rssi: 'قوة الإشارة (dBm)', host_last_seen_s: 'آخر ظهور للمضيف (ث)',
      commands_ok: 'أوامر مقبولة', commands_rejected: 'أوامر مرفوضة',
      mqtt: 'MQTT', ws: 'WebSocket', ota: 'OTA', ota_pending: 'تأكيد OTA مطلوب',
      face: 'الوجه', uptime_s: 'وقت التشغيل (ث)', heap: 'heap حر (بايت)',
      persona: 'الشخصية', timers: 'مؤقتات', router: 'الراوتر',
      battery: 'البطارية',
      firmware: 'الفيرموير', state: 'الحالة', screen: 'الشاشة', expression: 'التعبير',
      intensity: 'الشدة', expression_count: 'عدد التعبيرات', wifi: 'واي فاي', ip: 'IP',
      udp_port: 'منفذ UDP', speaker_port: 'منفذ السماعة', mic: 'المايك', speaker: 'السماعة',
      audio_packets: 'باكيتات المايك', speaker_packets: 'باكيتات السماعة',
      unpaired_commands_dropped: 'أوامر مرفوضة (غير مقترنة)', host_paired: 'المضيف مقترن',
      free_heap: 'heap حر', uptime_ms: 'وقت التشغيل', security_monitor: 'مراقب الأمان',
      deauth_total: 'deauth', disassoc_total: 'disassoc', security_alerts: 'إنذارات الأمان',
      media_frame: 'فريم الميديا', chip_target: 'الشريحة'
    };
    Object.keys(known).forEach(function (k) {
      if (info[k] === undefined) return;
      var v = info[k];
      if (v === 'True' || v === 'true') v = 'ON';
      else if (v === 'False' || v === 'false') v = 'OFF';
      if (k === 'uptime_ms') v = (parseInt(v, 10) / 1000).toFixed(0) + ' ث';
      if (k === 'free_heap') v = Math.round(parseInt(v, 10) / 1024) + ' KB';
      rows.push([known[k], String(v)]);
    });
    if (!rows.length) rows.push(['مفيش INFO', 'وصّل السيريال', true]);
    renderKv('#infoKv', rows);
  }

  function renderKv(sel, rows) {
    var box = $(sel);
    box.innerHTML = '';
    rows.forEach(function (r) {
      box.appendChild(el('div', 'k', r[0]));
      box.appendChild(el('div', 'v' + (r[2] ? ' na' : ''), r[1]));
    });
  }

  // ----------------------------------------------------------------- models
  function renderModels() {
    var box = $('#providerList');
    box.innerHTML = '';
    var providers = (Ctl.models && Ctl.models.providers) || [];
    var active = Ctl.models && Ctl.models.active;
    $('#activeModelLabel').textContent = active ? 'النشط: ' + active : 'مفيش مزوّد نشط';
    renderRobotRouter();
    $('#chatProvider').textContent = active ? active : '—';
    if (!providers.length) {
      box.appendChild(el('div', 'empty', 'مفيش مزوّدين مضبوطين. ضيف واحد من الفورم تحت — مثلاً Ollama على http://127.0.0.1:11434/v1.'));
      return;
    }
    providers.forEach(function (p) {
      var card = el('div', 'provider' + (p.id === active ? ' is-active' : ''));
      var left = el('div');
      left.appendChild(el('div', 'provider-name', p.label || p.id));
      left.appendChild(el('div', 'provider-meta', (p.base_url || '—') + ' · ' + (p.model || 'بدون موديل') + (p.api_key_env ? ' · مفتاح: ' + p.api_key_env : '')));
      var status = el('div', 'provider-status', '—');
      left.appendChild(status);
      var actions = el('div', 'provider-actions');
      var probe = el('button', 'btn ghost small', 'فحص');
      probe.type = 'button';
      probe.addEventListener('click', function () {
        status.textContent = 'بيفحص…';
        status.className = 'provider-status';
        fetch('/api/models/probe', {
          method: 'POST', headers: { 'Content-Type': 'application/json' },
          body: JSON.stringify({ id: p.id })
        }).then(function (r) { return r.json(); }).then(function (d) {
          if (!d.ok) { status.textContent = d.error; status.className = 'provider-status bad'; return; }
          var pr = d.probe;
          if (pr.ok) {
            status.textContent = 'متصل · ' + (pr.count || 0) + ' موديل · ' + pr.ms + ' ms';
            status.className = 'provider-status ok';
          } else {
            status.textContent = pr.error;
            status.className = 'provider-status bad';
          }
        }).catch(function (e) {
          status.textContent = String(e); status.className = 'provider-status bad';
        });
      });
      actions.appendChild(probe);
      if (p.id !== active) {
        var use = el('button', 'btn gold small', 'استخدمه');
        use.type = 'button';
        use.addEventListener('click', function () {
          fetch('/api/models/active', {
            method: 'POST', headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify({ id: p.id })
          }).then(function (r) { return r.json(); }).then(function (d) {
            if (d.ok) { Ctl.models.active = d.active; renderModels(); toast('المزوّد النشط: ' + d.active, 'ok'); }
            else toast('مش اتحول', 'bad', d.error);
          });
        });
        actions.appendChild(use);
      }
      card.appendChild(left);
      card.appendChild(actions);
      box.appendChild(card);
    });
  }

  function renderMqtt() {
    var mqtt = Ctl.mqtt || { enabled: false };
    var badge = $('#mqttBadge');
    var host = mqtt.host || '';
    var isTestBroker = /test\.mosquitto\.org|localhost|127\.0\.0\.1|broker\.hivemq\.com/i.test(host);
    if (!mqtt.enabled) {
      badge.textContent = 'مش متوصل';
      badge.dataset.src = 'local';
      renderKv('#mqttKv', [['الجسر', 'مفيش broker مضبوط', true]]);
      $('#mqttHint').textContent = 'شغّل الجسر بـ --mqtt-host <broker> --mqtt-user … --mqtt-pass … والروبوت بيتصل بنفس الـbroker.';
      $('#mqttLast').textContent = '';
      return;
    }
    badge.textContent = mqtt.connected ? 'متصل' : 'مقفول';
    badge.dataset.src = mqtt.connected ? 'device' : 'local';
    renderKv('#mqttKv', [
      ['Broker', (mqtt.tls ? 'mqtts://' : 'mqtt://') + host + ':' + mqtt.port],
      ['TLS', mqtt.tls ? (mqtt.insecure ? 'مفتوح (اختبار)' : 'متحقَّق') : 'مقفول (اختبار)'],
      ['جهاز الروبوت', val(Ctl.mqttDevice)],
      ['توبيك الأوامر', val(Ctl.mqttCmdTopic)],
      ['مستلَم / مُرسَل', (mqtt.stats ? mqtt.stats.rx + ' / ' + mqtt.stats.tx : '—')],
      ['آخر خطأ', val(mqtt.last_error), !!mqtt.last_error]
    ]);
    var hint = mqtt.connected
      ? 'القناة شغالة: الرسائل الواصلة على ego/<id>/status بقت تيليمتري، وأي أمر هنا بيتبعت على ego/<id>/cmd بـAUTH.'
      : 'الجسر ماقدرش يتصل بالـbroker. شوف آخر خطأ فوق.';
    if (isTestBroker) hint += ' (الـbroker ده تجريبي — للاختبار بس، مش للاستخدام اليومي.)';
    $('#mqttHint').textContent = hint;
    var last = mqtt.last_message;
    $('#mqttLast').textContent = last
      ? 'آخر رسالة ' + last.ts + ' على ' + last.topic + ': ' + (last.payload.length > 120 ? last.payload.slice(0, 120) + '…' : last.payload)
      : 'مفيش رسائل واصلة لسه.';
    if (mqtt.connected) {
      $$('#logFilters .chip').forEach(function (c) { if (c.dataset.src === 'mqtt') c.disabled = false; });
    }
  }

  function renderRobotRouter() {
    var info = Ctl.info || {};
    if (!FW.capabilities.router) {
      $('#rrStatus').textContent = 'مش موجود في الفيرموير';
      $('#rrStatus').dataset.src = 'local';
      renderKv('#rrKv', [['راوتر', 'الفيرموير ده مافيهوش راوتر', true]]);
      return;
    }
    var state = info.router || null;
    $('#rrStatus').textContent = state || '—';
    $('#rrStatus').dataset.src = state ? 'device' : 'local';
    renderKv('#rrKv', [
      ['الحالة', val(state)],
      ['الشخصية', val(info.persona)],
      ['مؤقتات', val(info.timers)],
      ['مصدر القيمة', state ? 'STATUS من الروبوت' : 'مفيش رد STATUS', !state]
    ]);
  }

  // ------------------------------------------------------------------- chat
  function addMessage(kind, text, cmds) {
    var log = $('#chatLog');
    var m = el('div', 'msg ' + kind);
    m.appendChild(el('span', 'who', kind === 'user' ? 'إنت' : (kind === 'bot' ? 'EGO' : 'خطأ')));
    m.appendChild(document.createTextNode(text));
    if (cmds && cmds.length) {
      var box = el('div', 'cmds');
      cmds.forEach(function (c) { box.appendChild(el('span', 'cmd-chip', c)); });
      m.appendChild(box);
    }
    log.appendChild(m);
    log.scrollTop = log.scrollHeight;
  }

  function wireChat() {
    var form = $('#chatForm');
    var input = $('#chatInput');
    input.addEventListener('input', function () {
      input.style.height = 'auto';
      input.style.height = Math.min(120, input.scrollHeight) + 'px';
    });
    form.addEventListener('submit', function (ev) {
      ev.preventDefault();
      var text = input.value.trim();
      if (!text) return;
      if (NATIVE) { addMessage('err', 'الشات والموديلات محتاجة الجسر على الكمبيوتر (bridge). التطبيق لوحده بيبعت أوامر UDP بس.'); return; }
      addMessage('user', text);
      input.value = '';
      input.style.height = 'auto';
      var btn = $('#chatSend');
      btn.disabled = true;
      fetch('/api/chat', {
        method: 'POST', headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ message: text, via: $('#chatViaRobot').checked ? 'robot' : 'local' })
      }).then(function (r) { return r.json().then(function (d) { return { ok: r.ok, d: d }; }); })
        .then(function (res) {
          if (!res.ok || !res.d.ok) { addMessage('err', res.d.error || 'فشل'); return; }
          addMessage('bot', res.d.reply, res.d.sent);
          if (res.d.robot_route) {
            var rr = res.d.robot_route;
            addMessage('bot', 'اتبعت على راوتر الروبوت: ' + rr.sent_bytes + ' بايت'
              + (rr.truncated ? ' (اتقص عند ' + rr.limit + ' بايت — حد بافر الفيرموير)' : ''), []);
          }
          if (res.d.robot_route_error) addMessage('err', 'راوتر الروبوت: ' + res.d.robot_route_error, []);
        })
        .catch(function (e) { addMessage('err', String(e)); })
        .finally(function () { btn.disabled = false; });
    });
  }

  // ------------------------------------------------------------------- logs
  var logFilter = 'all';
  function renderLogs() {
    var list = $('#logList');
    list.innerHTML = '';
    Ctl.logs.filter(function (l) { return logFilter === 'all' || l.source === logFilter; })
      .slice(-400)
      .forEach(function (l) { list.appendChild(logLine(l)); });
    if ($('#logAuto').checked) list.scrollTop = list.scrollHeight;
  }
  function logLine(l) {
    var li = el('li', 'log-line ' + (l.dir || ''));
    li.appendChild(el('span', 'ts', fmtTime(l.ts)));
    li.appendChild(el('span', 'src', l.source));
    li.appendChild(el('span', 'txt', l.text));
    return li;
  }

  // ------------------------------------------------------------------- wire
  function wireTabs() {
    $$('.tab').forEach(function (tab) {
      tab.addEventListener('click', function () {
        $$('.tab').forEach(function (t) { t.classList.remove('is-active'); });
        tab.classList.add('is-active');
        $$('.view').forEach(function (v) { v.classList.remove('is-active'); });
        $('#view-' + tab.dataset.view).classList.add('is-active');
      });
    });
  }

  function wireFace() {
    var slider = $('#intensity');
    slider.value = intensity;
    var applyFill = function () {
      slider.style.setProperty('--fill', slider.value + '%');
      $('#intensityVal').textContent = slider.value;
    };
    applyFill();
    var sendIntensity = debounce(function (v) { send('INTENSITY ' + v); }, 180);
    slider.addEventListener('input', function () {
      intensity = parseInt(slider.value, 10);
      applyFill();
      faceView.engine.setIntensity(intensity);
      sendIntensity(intensity);
    });

    // Gestures are real firmware commands now (BLINK / BLINK2 / WINK L|R).
    $$('#gestureRow .chip').forEach(function (chip) {
      chip.addEventListener('click', function () {
        var cmd = chip.dataset.cmd;
        if (cmd === 'BLINK' || cmd === 'BLINK2') faceView.engine.blinkNow(cmd === 'BLINK2');
        if (cmd === 'WINK L') faceView.engine.wink(true);
        if (cmd === 'WINK R') faceView.engine.wink(false);
        send(cmd);
      });
    });

    // Direct calibration: EYES / SQUINT / MOUTH, mirrored in the preview.
    var eyes = $('#eyesOpen'), squint = $('#squintLevel');
    var sendEyes = debounce(function () {
      faceView.engine.eyes(parseInt(eyes.value, 10));
      send('EYES ' + eyes.value);
    }, 200);
    var sendSquint = debounce(function () {
      faceView.engine.squint(parseInt(squint.value, 10));
      send('SQUINT ' + squint.value);
    }, 200);
    eyes.addEventListener('input', function () {
      $('#eyesOpenVal').textContent = eyes.value;
      eyes.style.setProperty('--fill', eyes.value + '%');
      sendEyes();
    });
    squint.addEventListener('input', function () {
      $('#squintVal').textContent = squint.value;
      squint.style.setProperty('--fill', squint.value + '%');
      sendSquint();
    });
    eyes.style.setProperty('--fill', eyes.value + '%');
    squint.style.setProperty('--fill', squint.value + '%');

    var mouthSelect = $('#mouthStyle');
    FW.mouths.forEach(function (name, index) {
      var opt = document.createElement('option');
      opt.value = index;
      opt.textContent = name;
      mouthSelect.appendChild(opt);
    });
    $('#btnMouthSend').addEventListener('click', function () {
      var index = parseInt(mouthSelect.value, 10);
      faceView.engine.mouth(index, 0);
      send('MOUTH ' + FW.mouths[index]);
    });

    $('#btnMediaFrame').addEventListener('click', function () {
      var xbm = faceView.engine.render(faceView.clock);
      Ctl.media(0, xbm).then(function () {
        toast('الفريم اتبعت', 'ok', '1025 بايت على منفذ ' + FW.udpPort + ' · الشاشة بقت MEDIA');
      }).catch(function (err) {
        toast('الفريم مابعتش', 'bad', err.message);
      });
    });
  }

  function wireLink() {
    $('#robotForm').addEventListener('submit', function (ev) {
      ev.preventDefault();
      var ip = $('#robotIp').value.trim();
      var token = $('#robotToken').value.trim();
      if (NATIVE) {
        localStorage.setItem('ego.host', ip);
        localStorage.setItem('ego.token', token);
        toast('اتحفظ', 'ok', ip);
        Ctl.ping().catch(function () { });
        return;
      }
      fetch('/api/robot', {
        method: 'POST', headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ ip: ip, token: token })
      }).then(function (r) { return r.json(); }).then(function (d) {
        if (!d.ok) { toast('مش اتحفظ', 'bad', d.error); return; }
        toast('عنوان الروبوت: ' + d.robot, 'ok');
        Ctl.fetchState();
      });
    });

    $('#btnPing').addEventListener('click', function () {
      Ctl.ping().then(function (res) {
        if (NATIVE) {
          toast(res.ok ? 'رد: ' + res.rtt_ms + ' ms' : 'مفيش رد', res.ok ? 'ok' : 'bad', res.ok ? res.raw : res.error);
        } else {
          toast(res.ok ? 'رد: ' + res.rtt_ms + ' ms' : 'مفيش رد', res.ok ? 'ok' : 'bad');
        }
      }).catch(function (e) { toast('PING فشل', 'bad', String(e)); });
    });

    $('#btnDiscover').addEventListener('click', function () {
      var box = $('#discovered');
      if (NATIVE) {
        box.innerHTML = '<div class="empty">بيدوّر على الشبكة…</div>';
        NativeRpc.call('discoverAsync', [parseInt(localStorage.getItem('ego.port') || FW.udpPort, 10), 3]).then(function (raw) {
          var res = JSON.parse(raw);
          box.innerHTML = '';
          if (!res.ok || !res.devices || !res.devices.length) {
            box.appendChild(el('div', 'empty', res.ok ? 'مفيش أجهزة ردّت على البث. اتأكد إن الموبايل والروبوت على نفس الشبكة.' : res.error));
            return;
          }
          res.devices.forEach(function (dev) {
            var b = el('button', 'btn ghost small', dev.ip + ' · v' + (dev.version || '?'));
            b.type = 'button';
            b.addEventListener('click', function () {
              $('#robotIp').value = dev.ip;
              $('#robotForm').dispatchEvent(new Event('submit'));
            });
            box.appendChild(b);
          });
        }).catch(function (e) {
          box.innerHTML = '';
          box.appendChild(el('div', 'empty', String(e)));
        });
        return;
      }
      box.innerHTML = '<div class="empty">بيدوّر على الشبكة…</div>';
      fetch('/api/discover', {
        method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ seconds: 2.5 })
      }).then(function (r) { return r.json(); }).then(function (d) {
        box.innerHTML = '';
        if (!d.devices || !d.devices.length) {
          box.appendChild(el('div', 'empty', 'مفيش أجهزة ردّت على البث. تأكد إن الروبوت على نفس الشبكة وإن UDP 4210 مش محجوب.'));
          return;
        }
        d.devices.forEach(function (dev) {
          var b = el('button', 'btn ghost small', dev.ip + ' · v' + (dev.version || '?'));
          b.type = 'button';
          b.addEventListener('click', function () {
            $('#robotIp').value = dev.ip;
            $('#robotForm').dispatchEvent(new Event('submit'));
          });
          box.appendChild(b);
        });
      }).catch(function (e) { box.innerHTML = ''; box.appendChild(el('div', 'empty', String(e))); });
    });

    $('#serialForm').addEventListener('submit', function (ev) {
      ev.preventDefault();
      if (NATIVE) { toast('السيريال محتاج الجسر', 'bad', 'التطبيق بيتكلم UDP مباشرة'); return; }
      var port = this.querySelector('input[name=port]').value.trim();
      fetch('/api/serial', {
        method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ port: port })
      }).then(function (r) { return r.json(); }).then(function (d) {
        toast(d.ok ? 'السيريال اتوصل' : 'مش قادر يفتح السيريال', d.ok ? 'ok' : 'bad', d.status || d.error);
        Ctl.fetchState();
      });
    });

    $('#wifiForm').addEventListener('submit', function (ev) {
      ev.preventDefault();
      var ssid = this.querySelector('input[name=ssid]').value.trim();
      var pass = this.querySelector('input[name=password]').value;
      if (!ssid || pass.length < 8) { toast('بيانات ناقصة', 'bad', 'الباسورد 8 حروف على الأقل'); return; }
      if (NATIVE) { toast('محتاج سيريال', 'bad', 'الواي فاي serial-only في v' + FW.firmwareVersion); return; }
      // WIFI is serial-only in the firmware: the bridge writes it to the serial link.
      fetch('/api/serial/command', {
        method: 'POST', headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ command: 'WIFI ' + ssid + '|' + pass })
      }).then(function (r) { return r.json(); }).then(function (d) {
        if (!d.ok) { toast('مابعتش', 'bad', d.error); return; }
        toast('اتبعت على السيريال', 'ok', 'لو الباسورد غلط هتشوف ERR في السجلات');
      });
    });

    // --- robot tab: power, timers, persona, mood, notify, mqtt, token ---
    $$('[data-robot]').forEach(function (b) {
      b.addEventListener('click', function () {
        var cmd = b.dataset.robot;
        sendRobot(cmd);
        if (cmd === 'SLEEP' || cmd === 'WAKE') {
          $('#sleepBadge').textContent = 'آخر أمر: ' + cmd;
          $('#sleepBadge').dataset.src = 'sent';
        }
      });
    });
    $('#timerForm').addEventListener('submit', function (ev) {
      ev.preventDefault();
      var f = new FormData(this);
      var seconds = String(f.get('seconds') || '').trim();
      if (!/^\d+$/.test(seconds)) { toast('محتاج رقم ثواني', 'bad'); return; }
      var label = String(f.get('label') || '').trim();
      sendRobot('TIMER ADD ' + seconds + (label ? ' ' + label : ''));
      this.reset();
    });
    var personaRow = $('#personaRow');
    (FW.personas || []).forEach(function (name) {
      var b = el('button', 'chip', name);
      b.type = 'button';
      b.dataset.persona = name;
      b.addEventListener('click', function () { sendRobot('PERSONA ' + name); });
      personaRow.appendChild(b);
    });
    $('#btnMood').addEventListener('click', function () {
      var v = $('#moodValue').value.trim();
      if (!/^\d+$/.test(v)) { toast('محتاج رقم', 'bad'); return; }
      sendRobot('MOOD SET ' + v);
    });
    $('#notifyForm').addEventListener('submit', function (ev) {
      ev.preventDefault();
      var text = this.querySelector('input[name=text]').value.trim();
      if (!text) return;
      sendRobot('NOTIFY ' + text);
      this.reset();
    });
    $('#mqttForm').addEventListener('submit', function (ev) {
      ev.preventDefault();
      var cmd = this.querySelector('input[name=command]').value.trim();
      if (!cmd) return;
      if (Ctl.mode === 'native') { toast('MQTT محتاج الجسر', 'bad'); return; }
      fetch('/api/mqtt/send', {
        method: 'POST', headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ command: cmd })
      }).then(function (r) { return r.json(); }).then(function (d) {
        if (!d.ok) { toast('مابعتش', 'bad', d.error); return; }
        toast('publish', 'ok', d.topic);
      }).catch(function (e) { toast('مابعتش', 'bad', String(e)); });
      this.reset();
    });
    $('#mqttTransport').addEventListener('change', function () {
      Ctl.transport = this.checked ? 'mqtt' : 'udp';
      toast('قناة الأوامر: ' + Ctl.transport.toUpperCase(), 'ok',
        this.checked ? 'لازم MQTT يكون متصل' : 'رجعت على UDP');
    });

    $('#btnTokenRotate').addEventListener('click', function () {
      sendRobot('TOKEN ROTATE');
    });
    $('#otaForm').addEventListener('submit', function (ev) {
      ev.preventDefault();
      var url = this.querySelector('input[name=url]').value.trim();
      if (!/^https:\/\//.test(url)) { toast('محتاج رابط https', 'bad', 'الفيرموير بيقبل https بس'); return; }
      sendRobot('OTA UPDATE ' + url);
    });

    $('#logClear').addEventListener('click', function () {
      Ctl.logs = [];
      renderLogs();
    });
    $('#logAuto').addEventListener('change', function () { if (this.checked) renderLogs(); });
    $$('#logFilters .chip').forEach(function (chip) {
      chip.addEventListener('click', function () {
        $$('#logFilters .chip').forEach(function (c) { c.classList.remove('is-on'); });
        chip.classList.add('is-on');
        logFilter = chip.dataset.src;
        renderLogs();
      });
    });

    // --- robot-side router (firmware v1.1.0) ---
    function sendRouter(command) {
      if (NATIVE) { toast('راوتر الروبوت محتاج الجسر', 'bad', 'الأوامر دي بتتبعت من الجسر'); return; }
      fetch('/api/router', {
        method: 'POST', headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ command: command })
      }).then(function (r) { return r.json(); }).then(function (d) {
        if (!d.ok) { toast('مابعتش', 'bad', d.error); return; }
        toast('اتبعت', 'ok', d.sent);
      }).catch(function (e) { toast('مابعتش', 'bad', String(e)); });
    }
    $$('[data-router]').forEach(function (b) {
      b.addEventListener('click', function () { sendRouter(b.dataset.router); });
    });
    $('#routerForm').addEventListener('submit', function (ev) {
      ev.preventDefault();
      var f = new FormData(this);
      sendRouter('ROUTER ADD ' + (f.get('id') || '') + ' ' + (f.get('model') || 'default')
        + ' ' + (f.get('needs_key') || '0') + ' ' + (f.get('available') || '1'));
      this.reset();
    });
    $('#routerSelectForm').addEventListener('submit', function (ev) {
      ev.preventDefault();
      var id = this.querySelector('input[name=id]').value.trim();
      if (!id) return;
      sendRouter('ROUTER SELECT ' + id);
      this.reset();
    });

    $('#providerForm').addEventListener('submit', function (ev) {
      ev.preventDefault();
      if (NATIVE) { toast('الموديلات محتاجة الجسر', 'bad'); return; }
      var f = new FormData(this);
      var provider = {};
      f.forEach(function (v, k) { if (String(v).trim()) provider[k] = String(v).trim(); });
      var models = { providers: ((Ctl.models && Ctl.models.providers) || []).concat([provider]), active: (Ctl.models && Ctl.models.active) || provider.id };
      fetch('/api/models', {
        method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ models: models })
      }).then(function (r) { return r.json(); }).then(function (d) {
        if (!d.ok) { toast('مش اتحفظ', 'bad', d.error); return; }
        Ctl.models = d.models;
        renderModels();
        toast('المزوّد اتضاف', 'ok', provider.id);
        ev.target.reset();
      });
    });

    $('#exprSearch').addEventListener('input', function () {
      var q = this.value.trim().toLowerCase();
      $$('.expr').forEach(function (b) {
        b.style.display = !q || b.dataset.name.indexOf(q) !== -1 ? '' : 'none';
      });
    });
  }

  // -------------------------------------------------------------------- boot
  function boot() {
    faceView = new EGOFace.View($('#oled'));
    faceView.engine.setIntensity(intensity);
    faceView.engine.setExpressionByName('calm');
    faceView.start();
    setSource('local');

    buildExpressionGrid();
    buildStateChips();
    buildGazePad();
    wireTabs();
    wireFace();
    wireLink();
    wireChat();
    renderLogs();

    if (NATIVE) {
      localStorage.setItem('ego.port', parseInt(localStorage.getItem('ego.port') || FW.udpPort, 10));
    }

    Ctl.on(function (kind) {
      if (kind === 'state') renderTelemetry();
      else if (kind === 'log') {
        var last = Ctl.logs[Ctl.logs.length - 1];
        if (last && (logFilter === 'all' || logFilter === last.source)) renderLogs();
      } else if (kind === 'logs-reset') renderLogs();
    });
    Ctl.start();
    renderTelemetry();
    renderModels();

    if (!NATIVE) {
      fetch('/api/state').then(function (r) { return r.json(); }).then(function (s) {
        Ctl.models = s.models || Ctl.models;
        renderModels();
      }).catch(function () { });
    }

    // Register the service worker so the dashboard shell loads with no network.
    if ('serviceWorker' in navigator && location.protocol.startsWith('http')) {
      navigator.serviceWorker.register('sw.js').catch(function () { });
    }
  }

  if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', boot);
  else boot();
})();
