/* EGO One dashboard — app shell cache.
   The shell loads with no network; live data always comes from the bridge or the
   robot, so nothing is ever served from cache as if it were device state. */
var CACHE = 'ego-shell-v1';
var SHELL = [
  './',
  './index.html',
  './style.css',
  './app.js',
  './face.js',
  './gen/firmware.js',
  './manifest.webmanifest',
  './icons/icon-192.png',
  './icons/icon-512.png'
];

self.addEventListener('install', function (event) {
  event.waitUntil(caches.open(CACHE).then(function (c) { return c.addAll(SHELL); }).then(function () { return self.skipWaiting(); }));
});

self.addEventListener('activate', function (event) {
  event.waitUntil(caches.keys().then(function (keys) {
    return Promise.all(keys.filter(function (k) { return k !== CACHE; }).map(function (k) { return caches.delete(k); }));
  }).then(function () { return self.clients.claim(); }));
});

self.addEventListener('fetch', function (event) {
  var url = new URL(event.request.url);
  // Never cache API traffic: a cached /api/state would be a fake reading.
  if (url.pathname.indexOf('/api/') !== -1) return;
  if (event.request.method !== 'GET') return;
  event.respondWith(
    caches.match(event.request).then(function (hit) {
      return hit || fetch(event.request).then(function (resp) {
        var copy = resp.clone();
        caches.open(CACHE).then(function (c) { c.put(event.request, copy); });
        return resp;
      }).catch(function () { return caches.match('./index.html'); });
    })
  );
});
