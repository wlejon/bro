// A shared worker's `connect`, fired at its global with a port for each
// `new SharedWorker` that names it. See docs/service-worker-api.js.
(function () {
    'use strict';

    const g = globalThis;
    const native = g.__bro_shared_worker_scope;
    if (!native) return;

    const dispatch = g.dispatchEvent;
    const MessageEvent = g.MessageEvent;

    native.on((port) => {
        const event = new MessageEvent('connect', { data: '', ports: [port] });
        Object.defineProperty(event, 'source', { value: port, enumerable: true, configurable: true });
        dispatch.call(g, event);
    });
})();
