// Keeps the clock page opening without internet. Notes (/api) are never cached.
const CACHE = 'clock-v1';
self.addEventListener('install', (e) => e.waitUntil(caches.open(CACHE).then((c) => c.addAll(['/pocket', '/pocket.webmanifest', '/pocket-192.png']))));
self.addEventListener('fetch', (e) => {
  if (e.request.method !== 'GET' || new URL(e.request.url).pathname.startsWith('/api/')) return;
  e.respondWith(fetch(e.request).catch(() => caches.match(e.request)));
});
