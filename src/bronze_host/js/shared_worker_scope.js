// A shared worker's global: its name, its location, and `connect`, fired with
// a port for each `new SharedWorker` that names it. See
// docs/service-worker-api.js.
(function () {
    'use strict';

    const g = globalThis;
    const native = g.__bro_shared_worker_scope;
    if (!native) return;

    // The worker loop keeps every other listener.
    const loopAdd = g.addEventListener;
    const loopRemove = g.removeEventListener;
    let listeners = [];  // of `connect`: { listener, once }

    g.addEventListener = function addEventListener(type, listener, options) {
        if (String(type) !== 'connect') {
            loopAdd(type, listener, options);
            return;
        }
        if (!listener || listeners.some((l) => l.listener === listener)) return;
        listeners.push({ listener, once: Boolean(options && options.once) });
    };

    g.removeEventListener = function removeEventListener(type, listener, options) {
        if (String(type) !== 'connect') loopRemove(type, listener, options);
        else listeners = listeners.filter((l) => l.listener !== listener);
    };

    native.on((port) => {
        const event = new g.MessageEvent('connect', { data: '', ports: [port] });
        Object.defineProperty(event, 'source', { value: port, enumerable: true, configurable: true });
        const calls = listeners.map((l) => l.listener);
        listeners = listeners.filter((l) => !l.once);
        if (typeof g.onconnect === 'function') calls.unshift(g.onconnect);
        for (const f of calls) {
            try {
                if (typeof f === 'function') f.call(g, event);
                else f.handleEvent(event);
            } catch (e) {
                console.error(e);
            }
        }
    });

    g.name = native.name;
    g.location = new g.URL(native.url);
})();
