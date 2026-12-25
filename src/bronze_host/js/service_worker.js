// ServiceWorker, ServiceWorkerRegistration and navigator.serviceWorker over
// the broker (host_service_worker_broker.h), and the way a controlled page's
// fetch() takes through its worker. Entered in a document, in a dedicated
// worker a service worker controls (its fetches only), and in a service
// worker, whose own global js/service_worker_scope.js goes on to build from
// `native.shared`. See docs/service-worker-api.js.
//
// The broker sends its whole state after each change; `apply` sets it on the
// objects the program holds and fires what differs.
(function () {
    'use strict';

    const g = globalThis;
    const native = g.__bro_service_worker;
    if (!native) return;

    const construction = {};
    const inScope = native.kind === 'service';
    const inDocument = native.kind === 'document';

    const workers = new Map();        // version id -> ServiceWorker
    const registrations = new Map();  // registration id -> ServiceWorkerRegistration
    const pending = new Map();        // request -> { resolve, reject }
    let nextRequest = 1;
    let state = { serial: 0, registrations: [] };
    let container = null;

    function domError(name, message) {
        return name === 'TypeError' ? new TypeError(message) : new g.DOMException(message, name);
    }

    // `on<type>` attributes: each a listener that calls what is assigned.
    const slots = new WeakMap();
    function handlerAttributes(proto, types, assigned) {
        for (const type of types) {
            Object.defineProperty(proto, 'on' + type, {
                enumerable: true,
                configurable: true,
                get() {
                    const set = slots.get(this);
                    return (set && set[type]) || null;
                },
                set(fn) {
                    let set = slots.get(this);
                    if (!set) slots.set(this, set = {});
                    if (!(type in set)) {
                        this.addEventListener(type, (event) => {
                            const f = slots.get(this)[type];
                            if (typeof f === 'function') f.call(this, event);
                        });
                    }
                    set[type] = typeof fn === 'function' ? fn : null;
                    if (assigned) assigned(this, type);
                },
            });
        }
    }

    // Asks the broker for something it settles later.
    function ask(call) {
        return new Promise((resolve, reject) => {
            const request = nextRequest++;
            pending.set(request, { resolve, reject });
            try {
                call(request);
            } catch (e) {
                pending.delete(request);
                reject(e);
            }
        });
    }

    // ---- the objects ---------------------------------------------------------

    const workerData = new WeakMap();
    class ServiceWorker extends EventTarget {
        constructor(key, info) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            super();
            workerData.set(this, { id: info.id, state: info.state, scriptURL: info.scriptURL });
        }
        get scriptURL() { return workerData.get(this).scriptURL; }
        get state() { return workerData.get(this).state; }
        postMessage(message, options) {
            const transfer = Array.isArray(options) ? options : (options && options.transfer) || [];
            native.post(workerData.get(this).id, message, transfer);
        }
        get [Symbol.toStringTag]() { return 'ServiceWorker'; }
    }
    handlerAttributes(ServiceWorker.prototype, ['statechange', 'error']);

    const registrationData = new WeakMap();
    class ServiceWorkerRegistration extends EventTarget {
        constructor(key, info) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            super();
            registrationData.set(this, {
                id: info.id, scope: info.scope, updateViaCache: info.updateViaCache,
                installing: null, waiting: null, active: null,
            });
        }
        get scope() { return registrationData.get(this).scope; }
        get updateViaCache() { return registrationData.get(this).updateViaCache; }
        get installing() { return registrationData.get(this).installing; }
        get waiting() { return registrationData.get(this).waiting; }
        get active() { return registrationData.get(this).active; }
        async update() {
            const id = registrationData.get(this).id;
            return registrationOf(await ask((request) => native.update(request, id))) || this;
        }
        async unregister() {
            const id = registrationData.get(this).id;
            return ask((request) => native.unregister(request, id));
        }
        get [Symbol.toStringTag]() { return 'ServiceWorkerRegistration'; }
    }
    handlerAttributes(ServiceWorkerRegistration.prototype, ['updatefound']);

    function workerOf(info) {
        if (!info) return null;
        let worker = workers.get(info.id);
        if (!worker) workers.set(info.id, worker = new ServiceWorker(construction, info));
        return worker;
    }

    function setWorkers(registration, info) {
        const data = registrationData.get(registration);
        data.updateViaCache = info ? info.updateViaCache : data.updateViaCache;
        for (const slot of ['installing', 'waiting', 'active']) data[slot] = info ? workerOf(info[slot]) : null;
    }

    function registrationOf(id) {
        let registration = registrations.get(id);
        const info = state.registrations.find((r) => r.id === id);
        if (!registration && info) {
            registrations.set(id, registration = new ServiceWorkerRegistration(construction, info));
            setWorkers(registration, info);
        }
        return registration || null;
    }

    // ---- the broker's state --------------------------------------------------

    function apply(next, quiet) {
        // One sent before the module was here to read a newer one.
        if (next.serial < state.serial) return;
        const before = state.controller ? state.controller.id : 0;
        state = next;
        const states = new Map();
        for (const r of next.registrations) {
            for (const w of [r.installing, r.waiting, r.active]) if (w) states.set(w.id, w.state);
        }
        if (next.controller && !states.has(next.controller.id)) states.set(next.controller.id, next.controller.state);
        for (const [id, registration] of registrations) {
            const info = next.registrations.find((r) => r.id === id);
            setWorkers(registration, info);
            // (A service worker's own is not listed until its script has run.)
            if (!info && id !== native.registration) registrations.delete(id);
        }
        const changed = [];
        for (const [id, worker] of workers) {
            if (id === native.version && !states.has(id)) continue;
            const now = states.get(id) || 'redundant';
            const data = workerData.get(worker);
            if (data.state !== now) {
                data.state = now;
                changed.push(worker);
            }
            if (now === 'redundant') workers.delete(id);
        }
        if (!quiet) for (const worker of changed) worker.dispatchEvent(new g.Event('statechange'));
        const after = next.controller ? next.controller.id : 0;
        if (inDocument) {
            if (!quiet && container && after !== before) container.dispatchEvent(new g.Event('controllerchange'));
            settleReady();
        }
        if (after) interceptFetch();
    }

    // ---- navigator.serviceWorker ---------------------------------------------

    function here() { return inDocument ? g.document.baseURI : native.base; }

    function longestScope(url) {
        let best = null;
        for (const r of state.registrations) {
            if (!r.unregistered && url.startsWith(r.scope) && (!best || r.scope.length > best.scope.length)) best = r;
        }
        return best;
    }

    let ready = null;  // { promise, resolve }
    function settleReady() {
        if (!ready || !ready.resolve) return;
        const info = longestScope(g.location.href);
        if (!info || !info.active) return;
        const resolve = ready.resolve;
        ready.resolve = null;
        resolve(registrationOf(info.id));
    }

    function appUrl(url, base, what) {
        const u = new g.URL(String(url), base);
        u.hash = '';
        if (!u.href.startsWith('bro://app/')) {
            throw domError('SecurityError', what + ": '" + u.href + "' is not a file of the app");
        }
        return u.href;
    }

    async function register(url, options) {
        const refused = native.attach();
        if (refused) throw domError('SecurityError', 'register: ' + refused);
        const script = appUrl(url, here(), 'register');
        const folder = new g.URL('./', script).href;
        const scope = options.scope === undefined ? folder : appUrl(options.scope, here(), 'register');
        if (!scope.startsWith(folder)) {
            throw domError('SecurityError', "register: the scope '" + scope + "' is not under the script's folder '" +
                folder + "'");
        }
        const type = options.type === undefined ? 'classic' : String(options.type);
        if (type !== 'classic' && type !== 'module') throw new TypeError("register: '" + type + "' is not a type");
        const cache = options.updateViaCache === undefined ? 'imports' : String(options.updateViaCache);
        if (!['imports', 'all', 'none'].includes(cache)) {
            throw new TypeError("register: '" + cache + "' is not an updateViaCache");
        }
        const id = await ask((request) => native.register(request, scope, script, type === 'module', cache));
        return registrationOf(id);
    }

    // Messages wait until the page listens: onmessage, startMessages(), or
    // the document parsed.
    let started = false;
    let queued = [];
    function startMessages() {
        started = true;
        const list = queued;
        queued = [];
        for (const event of list) container.dispatchEvent(event);
    }

    class ServiceWorkerContainer extends EventTarget {
        constructor(key) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            super();
        }
        get controller() { return workerOf(state.controller); }
        get ready() {
            if (!ready) {
                ready = {};
                ready.promise = new Promise((resolve) => { ready.resolve = resolve; });
                settleReady();
            }
            return ready.promise;
        }
        async register(url, options) {
            if (arguments.length < 1) throw new TypeError('register: a script is needed');
            return register(url, options || {});
        }
        async getRegistration(url) {
            const info = longestScope(appUrl(url === undefined ? '' : url, here(), 'getRegistration'));
            return info ? registrationOf(info.id) : undefined;
        }
        async getRegistrations() {
            return state.registrations.filter((r) => !r.unregistered).map((r) => registrationOf(r.id));
        }
        startMessages() { startMessages(); }
        get [Symbol.toStringTag]() { return 'ServiceWorkerContainer'; }
    }
    handlerAttributes(ServiceWorkerContainer.prototype, ['controllerchange', 'message', 'messageerror'],
        (target, type) => { if (type === 'message' && target === container) startMessages(); });

    function received(json, data, ports) {
        const from = JSON.parse(json);
        apply(from.state);
        const event = new g.MessageEvent('message', { data, origin: 'bro://app', ports });
        const source = workers.get(from.version) || null;
        Object.defineProperty(event, 'source', { value: source, enumerable: true, configurable: true });
        if (started || g.document.readyState !== 'loading') {
            startMessages();
            container.dispatchEvent(event);
            return;
        }
        queued.push(event);
        if (queued.length === 1) g.document.addEventListener('DOMContentLoaded', startMessages, { once: true });
    }

    // What clients.openWindow, focus and navigate ask of a window.
    function asked({ what, url }) {
        if (what === 'focus') g.focus();
        else if (what === 'navigate') g.location.href = url;
        else if (what === 'open') g.open(url);
    }

    // ---- fetch ---------------------------------------------------------------

    const replies = new Map();  // request -> (kind, head, body)
    let intercepting = false;

    function interceptFetch() {
        if (intercepting || inScope) return;
        intercepting = true;
        const fetch = g.Request._fetch;
        fetch.__intercept = (input, init, direct) =>
            state.controller && state.controller.fetch ? throughWorker(input, init, direct) : direct(input, init);
    }

    async function throughWorker(input, init, direct) {
        const given = input instanceof g.Request ? input._given : String(input);  // as the page wrote it
        const url = new g.URL(given, here());
        if (!/^(https?|bro):$/.test(url.protocol)) return direct(input, init);
        let request = new g.Request(input, init);
        let body;
        if (request._body !== null && request._body !== undefined) {
            // Read once, for the worker and for the load that follows when it
            // lets the request pass.
            const headers = new g.Headers(request.headers);
            const params = typeof g.URLSearchParams === 'function' && request._body instanceof g.URLSearchParams;
            const signal = request.signal;
            const blob = await request.blob();
            const type = params ? 'application/x-www-form-urlencoded;charset=UTF-8' : blob.type;
            if (!headers.has('content-type') && type) headers.set('content-type', type);
            body = await blob.arrayBuffer();
            const method = request.method === 'GET' ? 'POST' : request.method;
            request = new g.Request(request.url, { method, headers, body, signal });
        }
        const signal = request.signal;
        if (signal && signal.aborted) throw signal.reason;
        const info = JSON.stringify({
            url: url.href,
            // (/lib/x may be a mounted folder's, which the URL does not say.)
            path: given.startsWith('/') ? given : undefined,
            method: request.method,
            headers: [...request.headers],
            destination: '',
            mode: init && init.mode ? String(init.mode) : 'cors',
            referrer: inDocument ? g.location.href : here(),
        });
        const [kind, head, bytes] = await new Promise((resolve, reject) => {
            const id = nextRequest++;
            replies.set(id, (...reply) => resolve(reply));
            if (signal) {
                signal.addEventListener('abort', () => {
                    if (replies.delete(id)) reject(signal.reason);
                }, { once: true });
            }
            if (!native.fetch(id, info, body)) {
                replies.delete(id);
                resolve(['network']);
            }
        });
        if (kind === 'network') return direct(request);
        if (kind === 'error') throw new TypeError("fetch: the service worker failed '" + url.href + "': " + head);
        const h = JSON.parse(head);
        return new g.Response(h.noBody ? null : bytes, {
            status: h.status,
            statusText: h.statusText,
            headers: new g.Headers(h.headers),
            url: h.url || url.href,
        });
    }

    // ---- the broker's calls --------------------------------------------------

    const handlers = {
        attached() {
            apply(JSON.parse(native.state()), true);
        },
        state(json) {
            apply(JSON.parse(json));
        },
        updatefound(json) {
            const registration = registrations.get(JSON.parse(json));
            if (registration) registration.dispatchEvent(new g.Event('updatefound'));
        },
        settle(json) {
            const { request, ok, value, state: now } = JSON.parse(json);
            apply(now);
            const waiting = pending.get(request);
            if (!waiting) return;
            pending.delete(request);
            if (ok) waiting.resolve(value);
            else waiting.reject(domError(value.name, value.message));
        },
        reply(request, kind, head, body) {
            const answer = replies.get(request);
            if (replies.delete(request)) answer(kind, head, body);
        },
        ask(json) { asked(JSON.parse(json)); },
        message: received,
        // The page is going; the next one starts from nothing.
        reset() {
            workers.clear();
            registrations.clear();
            pending.clear();
            replies.clear();
            state = { serial: 0, registrations: [] };
            ready = null;
            started = false;
            queued = [];
            if (inDocument) container = new ServiceWorkerContainer(construction);
        },
    };
    native.on((what, ...args) => { if (handlers[what]) handlers[what](...args); });

    if (inScope) {
        native.shared = { construction, handlers, ask, apply, registrationOf, workerOf, handlerAttributes, domError };
        g.ServiceWorker = ServiceWorker;
        g.ServiceWorkerRegistration = ServiceWorkerRegistration;
        return;
    }

    if (inDocument) {
        container = new ServiceWorkerContainer(construction);
        Object.defineProperty(g.navigator, 'serviceWorker', {
            get() { return container; }, enumerable: true, configurable: true,
        });
        g.ServiceWorker = ServiceWorker;
        g.ServiceWorkerRegistration = ServiceWorkerRegistration;
        g.ServiceWorkerContainer = ServiceWorkerContainer;
    }
    handlers.attached();
})();
