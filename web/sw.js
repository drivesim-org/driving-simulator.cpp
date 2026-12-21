// SPDX-License-Identifier: AGPL-3.0-only
/*
 * COI/COEP service worker for the browser build (v3.0.1).
 *
 * SharedArrayBuffer (required by Emscripten pthreads / Web Workers) is only available in a
 * cross-origin isolated document.  GitHub Pages cannot send COOP/COEP headers, so this worker
 * injects them ONLY on same-origin document navigations and Emscripten pthread worker scripts.
 *
 * All binary data fetches (fahrsim.wasm, 1:1 landmark GLBs, FSB terrain tiles, w/*.json.gz road
 * chunks, textures, and API requests) intentionally bypass the Service Worker so they stream
 * directly through the browser's native HTTP stack without SW thread queuing or body re-wrapping.
 *
 * Registered from web/index.html (navigator.serviceWorker.register('sw.js')).
 */
const SW_VERSION = '3.0.1';

self.addEventListener('install', (event) => {
  self.skipWaiting();
});

self.addEventListener('activate', (event) => {
  event.waitUntil(self.clients.claim());
});

self.addEventListener('fetch', (event) => {
  const req = event.request;
  if (req.method !== 'GET') return;
  if (req.cache === 'only-if-cached' && req.mode !== 'same-origin') return;

  let url;
  try {
    url = new URL(req.url);
  } catch (_) {
    return;
  }

  // Only intercept same-origin documents and worker scripts that require COOP/COEP headers.
  // Same-origin subresources and CORS cross-origin fetches already satisfy COEP: require-corp natively.
  if (url.origin !== self.location.origin) return;
  const isNav = req.mode === 'navigate';
  const isWorker =
    req.destination === 'worker' ||
    req.destination === 'sharedworker' ||
    /\/fahrsim(?:\.worker)?\.js$/.test(url.pathname);
  if (!isNav && !isWorker) return;

  event.respondWith(
    fetch(req).then((res) => {
      if (res.status === 0 || res.status === 204 || res.status === 205 || res.status === 304) return res;
      const headers = new Headers(res.headers);
      headers.set('Cross-Origin-Opener-Policy', 'same-origin');
      headers.set('Cross-Origin-Embedder-Policy', 'require-corp');
      headers.set('Cross-Origin-Resource-Policy', 'cross-origin');
      headers.set('X-DriveSim-SW', SW_VERSION);
      return new Response(res.body, { status: res.status, statusText: res.statusText, headers });
    }),
  );
});
