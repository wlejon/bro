// The service worker of tests/dom/test_service_worker.js.
self.addEventListener('install', (e) => {
    e.waitUntil((async () => {
        const cache = await caches.open('sw-test');
        await cache.put('sw-made/kept.txt', new Response('kept', { headers: { 'x-from': 'cache' } }));
        await self.skipWaiting();
    })());
});

self.addEventListener('activate', (e) => e.waitUntil(clients.claim()));

self.addEventListener('fetch', (e) => {
    const { pathname } = new URL(e.request.url);
    if (!pathname.startsWith('/sw-made/')) return;
    const name = pathname.slice('/sw-made/'.length);
    if (name === 'kept.txt') e.respondWith(caches.match(e.request));
    else if (name === 'echo') {
        e.respondWith((async () => new Response(e.request.method + ' ' + await e.request.text(), { status: 201 }))());
    } else if (name === 'broken') e.respondWith(Promise.reject(new Error('no such thing')));
    else if (name === 'box.svg') {
        e.respondWith(new Response('<svg xmlns="http://www.w3.org/2000/svg" width="7" height="5"/>',
            { headers: { 'content-type': 'image/svg+xml', 'x-destination': e.request.destination } }));
    }
});

self.addEventListener('message', (e) => {
    e.waitUntil((async () => {
        const all = await clients.matchAll();
        e.source.postMessage({ said: e.data, clients: all.length, type: all[0].type, url: all[0].url });
        if (e.ports.length) e.ports[0].postMessage('by port');
    })());
});
