// SharedWorker over host_shared_worker.cpp: a MessageChannel whose far port
// goes to the worker's `connect` event. See docs/service-worker-api.js.
(function () {
    'use strict';

    const g = globalThis;
    const native = g.__bro_shared_worker;
    if (!native) return;

    const live = new Map();  // object -> SharedWorker
    let next = 1;

    class SharedWorker extends EventTarget {
        #port;
        #onerror = null;
        constructor(url, options) {
            if (arguments.length < 1) throw new TypeError('SharedWorker: a script is needed');
            super();
            const o = typeof options === 'string' ? { name: options } : options || {};
            const type = o.type === undefined ? 'classic' : String(o.type);
            if (type !== 'classic' && type !== 'module') {
                throw new TypeError("SharedWorker: '" + type + "' is not a type");
            }
            const name = o.name === undefined ? '' : String(o.name);
            const channel = new g.MessageChannel();
            this.#port = channel.port1;
            const object = next++;
            live.set(object, this);
            try {
                native.connect(object, String(url), name, type === 'module', channel.port2);
            } catch (e) {
                live.delete(object);
                throw e;
            }
        }
        get port() { return this.#port; }
        get onerror() { return this.#onerror; }
        set onerror(fn) {
            if (this.#onerror) this.removeEventListener('error', this.#onerror);
            this.#onerror = typeof fn === 'function' ? fn : null;
            if (this.#onerror) this.addEventListener('error', this.#onerror);
        }
        get [Symbol.toStringTag]() { return 'SharedWorker'; }
    }

    // Its script could not be read or did not run ('reset': the page is going).
    native.on((object, message) => {
        if (object === 'reset') {
            live.clear();
            return;
        }
        const worker = live.get(object);
        if (!worker) return;
        live.delete(object);
        worker.dispatchEvent(new g.ErrorEvent('error', { message, cancelable: true }));
    });

    g.SharedWorker = SharedWorker;
})();
