// navigator.locks over the lock table in host_web_locks.cpp: the callback is
// run here when the table grants the lock, and the lock let go when what the
// callback returned settles. See docs/service-worker-api.js.
(function () {
    'use strict';

    const g = globalThis;
    const native = g.__bro_web_locks;
    if (!native) return;

    const construction = {};
    const requests = new Map();  // id -> {name, mode, callback, resolve, reject, held, aborted}

    function domError(name, message) {
        return new g.DOMException(message, name);
    }

    class Lock {
        #name;
        #mode;
        constructor(key, name, mode) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            this.#name = name;
            this.#mode = mode;
        }
        get name() { return this.#name; }
        get mode() { return this.#mode; }
        get [Symbol.toStringTag]() { return 'Lock'; }
    }

    // Runs the callback with the lock (null when it was not available), then
    // lets the lock go.
    async function run(id, r, lock) {
        try {
            const value = await r.callback(lock);
            r.resolve(value);
        } catch (e) {
            r.reject(e);
        }
        if (lock && requests.delete(id)) native.release(id);
    }

    native.on((what, id) => {
        if (what === 'reset') {
            requests.clear();
            return;
        }
        const r = requests.get(id);
        if (!r) {
            // Granted to a request that was given up meanwhile.
            if (what === 'granted') native.release(id);
            return;
        }
        if (what === 'granted') {
            r.stopListening();
            run(id, r, new Lock(construction, r.name, r.mode));
        } else if (what === 'unavailable') {
            requests.delete(id);
            r.stopListening();
            run(id, r, null);
        } else if (what === 'stolen') {
            requests.delete(id);
            r.reject(domError('AbortError', "the lock '" + r.name + "' was stolen"));
        }
    });

    function request(name, options, callback) {
        if (typeof callback !== 'function') throw new TypeError('request: the callback is not a function');
        name = String(name);
        if (name.startsWith('-')) throw domError('NotSupportedError', "request: a lock's name cannot start with '-'");
        const mode = options.mode === undefined ? 'exclusive' : String(options.mode);
        if (mode !== 'exclusive' && mode !== 'shared') throw new TypeError("request: '" + mode + "' is not a mode");
        const ifAvailable = Boolean(options.ifAvailable);
        const steal = Boolean(options.steal);
        const signal = options.signal;
        if (steal && (mode !== 'exclusive' || ifAvailable)) {
            throw domError('NotSupportedError', 'request: steal goes with an exclusive lock and without ifAvailable');
        }
        if (signal && (steal || ifAvailable)) {
            throw domError('NotSupportedError', 'request: signal does not go with steal or ifAvailable');
        }
        if (signal && signal.aborted) throw signal.reason;
        return new Promise((resolve, reject) => {
            const id = native.request(name, mode === 'exclusive', ifAvailable, steal);
            const given = () => {
                requests.delete(id);
                native.release(id);
                reject(signal.reason);
            };
            if (signal) signal.addEventListener('abort', given, { once: true });
            requests.set(id, {
                name, mode, callback, resolve, reject,
                stopListening() { if (signal) signal.removeEventListener('abort', given); },
            });
        });
    }

    class LockManager {
        constructor(key) {
            if (key !== construction) throw new TypeError('Illegal constructor');
        }
        async request(name, options, callback) {
            if (arguments.length < 2) throw new TypeError('request: a name and a callback are needed');
            if (arguments.length < 3) return request(name, {}, options);
            return request(name, options || {}, callback);
        }
        async query() { return JSON.parse(native.query()); }
        get [Symbol.toStringTag]() { return 'LockManager'; }
    }

    const manager = new LockManager(construction);
    Object.defineProperty(g.navigator, 'locks', { value: manager, enumerable: true, configurable: true });
    g.Lock = Lock;
    g.LockManager = LockManager;
})();
