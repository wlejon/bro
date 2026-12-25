// A service worker's global: its lifecycle events, FetchEvent, clients and
// messages, over the natives of host_service_worker_scope.cpp. Runs after
// js/service_worker.js in the same realm. See docs/service-worker-api.js.
(function () {
    'use strict';

    const g = globalThis;
    const native = g.__bro_service_worker;
    if (!native || !native.shared) return;

    const { construction, handlers, ask, apply, registrationOf, workerOf, domError } = native.shared;
    const base = native.base;

    // ---- listeners -----------------------------------------------------------

    // The worker loop dispatches these itself.
    const LOOP_EVENTS = new Set(['error', 'unhandledrejection', 'rejectionhandled']);
    const loopAdd = g.addEventListener;
    const loopRemove = g.removeEventListener;
    const listeners = new Map();  // type -> [{ listener, once }]

    function addEventListener(type, listener, options) {
        type = String(type);
        if (LOOP_EVENTS.has(type)) {
            loopAdd(type, listener, options);
            return;
        }
        if (typeof listener !== 'function' && !(listener && typeof listener === 'object')) return;
        if (type === 'fetch') native.listensForFetch();
        const list = listeners.get(type) || [];
        if (list.some((l) => l.listener === listener)) return;
        list.push({ listener, once: Boolean(options && options.once) });
        listeners.set(type, list);
    }

    function removeEventListener(type, listener, options) {
        type = String(type);
        if (LOOP_EVENTS.has(type)) loopRemove(type, listener, options);
        const list = listeners.get(type);
        if (list) listeners.set(type, list.filter((l) => l.listener !== listener));
    }

    function report(e) {
        native.report(e && e.stack ? String(e.stack) : String(e));
    }

    function dispatchEvent(event) {
        const type = event.type;
        const calls = [];
        const attribute = g['on' + type];
        if (typeof attribute === 'function') calls.push(attribute);
        for (const l of listeners.get(type) || []) {
            if (l.once) removeEventListener(type, l.listener);
            calls.push(l.listener);
        }
        for (const f of calls) {
            // respondWith() is the last word on a fetch.
            const fetching = fetches.get(event);
            if (fetching && fetching.response) break;
            try {
                if (typeof f === 'function') f.call(g, event);
                else if (typeof f.handleEvent === 'function') f.handleEvent(event);
            } catch (e) {
                report(e);
            }
        }
        return !event.defaultPrevented;
    }

    // ---- events --------------------------------------------------------------

    // What keeps an event going: its dispatch and the promises it was given.
    const extensions = new WeakMap();  // event -> { dispatching, count, failed, done }

    function hold(event, promise) {
        const life = extensions.get(event);
        life.count++;
        const settled = (failed) => {
            if (failed) life.failed = true;
            // After the jobs the promise's own reactions queued, which may
            // extend the event again.
            Promise.resolve().then(() => {
                if (--life.count === 0 && life.done) life.done(!life.failed);
            });
        };
        Promise.resolve(promise).then(() => settled(false), (e) => {
            if (event.type !== 'fetch') report(e);
            settled(true);
        });
    }

    class ExtendableEvent extends g.Event {
        constructor(type, init) {
            super(type, init);
            extensions.set(this, { dispatching: false, count: 0, failed: false, done: null });
        }
        waitUntil(promise) {
            const life = extensions.get(this);
            if (!life.dispatching && life.count === 0) {
                throw domError('InvalidStateError', 'waitUntil: the event is over');
            }
            hold(this, promise);
        }
        get [Symbol.toStringTag]() { return 'ExtendableEvent'; }
    }

    // Sends it, and tells `done(ok)` once nothing extends it.
    function run(event, done) {
        const life = extensions.get(event);
        life.done = done;
        life.dispatching = true;
        hold(event, undefined);
        dispatchEvent(event);
        life.dispatching = false;
    }

    const fetches = new WeakMap();  // FetchEvent -> { request, clientId, response, handled, ... }
    class FetchEvent extends ExtendableEvent {
        constructor(type, init) {
            super(type, init);
            if (!init || !(init.request instanceof g.Request)) throw new TypeError('FetchEvent: a request is needed');
            const data = { request: init.request, clientId: init.clientId || '', response: null };
            data.handled = new Promise((resolve, reject) => {
                data.settled = resolve;
                data.unsettled = reject;
            });
            data.handled.catch(() => {});
            fetches.set(this, data);
        }
        get request() { return fetches.get(this).request; }
        get clientId() { return fetches.get(this).clientId; }
        get resultingClientId() { return ''; }
        get replacesClientId() { return ''; }
        get handled() { return fetches.get(this).handled; }
        get preloadResponse() { return Promise.resolve(undefined); }
        respondWith(response) {
            const data = fetches.get(this);
            if (!extensions.get(this).dispatching || data.response) {
                throw domError('InvalidStateError', 'respondWith: ' +
                    (data.response ? 'the event was answered already' : 'the event is over'));
            }
            data.response = Promise.resolve(response);
            hold(this, data.response);
        }
        get [Symbol.toStringTag]() { return 'FetchEvent'; }
    }

    class ExtendableMessageEvent extends ExtendableEvent {
        #data;
        #origin;
        #source;
        #ports;
        constructor(type, init) {
            super(type, init);
            const o = init || {};
            this.#data = o.data === undefined ? null : o.data;
            this.#origin = o.origin === undefined ? '' : String(o.origin);
            this.#source = o.source || null;
            this.#ports = Object.freeze([...(o.ports || [])]);
        }
        get data() { return this.#data; }
        get origin() { return this.#origin; }
        get lastEventId() { return ''; }
        get source() { return this.#source; }
        get ports() { return this.#ports; }
        get [Symbol.toStringTag]() { return 'ExtendableMessageEvent'; }
    }

    // The paths of requests that named one (/lib/x may be a mounted folder's).
    const paths = new Map();  // URL -> the path

    function requestOf(info, body) {
        const request = new g.Request(info.url, {
            method: info.method,
            headers: info.headers,
            body: body === null || body === undefined ? undefined : body,
        });
        for (const name of ['destination', 'mode', 'referrer']) {
            Object.defineProperty(request, name, { value: info[name] || '', enumerable: true, configurable: true });
        }
        if (info.path) paths.set(info.url, info.path);
        return request;
    }

    async function answer(id, response) {
        if (!(response instanceof g.Response)) throw new TypeError('respondWith: the value is not a Response');
        if (response.status === 0) throw new TypeError('respondWith: a network error');
        const head = JSON.stringify({
            status: response.status,
            statusText: response.statusText || '',
            headers: [...response.headers],
            url: response.url || '',
            noBody: response.body === null,
        });
        native.reply(id, 'response', head, await response.arrayBuffer());
    }

    handlers.fetch = (id, json, body, client) => {
        const info = JSON.parse(json);
        const event = new FetchEvent('fetch', { cancelable: true, request: requestOf(info, body), clientId: client });
        const data = fetches.get(event);
        run(event, (ok) => native.done(id, ok));
        if (data.response) {
            const sent = data.response.then((r) => answer(id, r));
            hold(event, sent.then(data.settled, (e) => {
                native.reply(id, 'error', e && e.message ? String(e.message) : String(e));
                data.unsettled(e);
            }));
        } else if (event.defaultPrevented) {
            native.reply(id, 'error', 'the event was cancelled');
            data.unsettled(new TypeError('the event was cancelled'));
        } else {
            native.reply(id, 'network', '');
            data.settled();
        }
    };

    for (const type of ['install', 'activate']) {
        handlers[type] = (id) => run(new ExtendableEvent(type), (ok) => native.done(id, ok));
    }

    handlers.message = (id, json, data, ports) => {
        const from = JSON.parse(json);
        const event = new ExtendableMessageEvent('message', {
            data, ports, origin: 'bro://app', source: from ? clientOf(from) : null,
        });
        run(event, (ok) => native.done(id, ok));
    };

    // The script has run to its end.
    handlers.ran = () => {
        if (typeof g.onfetch === 'function') native.listensForFetch();
    };

    // ---- clients -------------------------------------------------------------

    const clientData = new WeakMap();
    class Client {
        constructor(key, info) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            clientData.set(this, info);
        }
        get id() { return clientData.get(this).id; }
        get url() { return clientData.get(this).url; }
        get type() { return clientData.get(this).type; }
        get frameType() { return clientData.get(this).frameType; }
        postMessage(message, options) {
            const transfer = Array.isArray(options) ? options : (options && options.transfer) || [];
            native.postMessage(this.id, message, transfer);
        }
        get [Symbol.toStringTag]() { return 'Client'; }
    }

    class WindowClient extends Client {
        get visibilityState() { return clientData.get(this).visible ? 'visible' : 'hidden'; }
        get focused() { return clientData.get(this).focused; }
        async focus() {
            if (!native.askWindow(this.id, 'focus', '')) throw domError('InvalidStateError', 'focus: the window is gone');
            clientData.get(this).focused = true;
            return this;
        }
        async navigate(url) {
            const target = new g.URL(String(url), base).href;
            if (!target.startsWith('bro://app/')) return null;
            if (!native.askWindow(this.id, 'navigate', target)) {
                throw new TypeError('navigate: the window is gone');
            }
            return null;
        }
        get [Symbol.toStringTag]() { return 'WindowClient'; }
    }

    function clientOf(info) {
        return info.type === 'window' ? new WindowClient(construction, info) : new Client(construction, info);
    }

    class Clients {
        constructor(key) {
            if (key !== construction) throw new TypeError('Illegal constructor');
        }
        async get(id) {
            const info = JSON.parse(native.clients(true, 'all')).find((c) => c.id === String(id));
            return info ? clientOf(info) : undefined;
        }
        async matchAll(options) {
            const o = options || {};
            const type = o.type === undefined ? 'window' : String(o.type);
            const list = JSON.parse(native.clients(Boolean(o.includeUncontrolled), type));
            return list.sort((a, b) => Number(b.focused) - Number(a.focused)).map(clientOf);
        }
        async openWindow(url) {
            const target = new g.URL(String(url), base).href;
            if (!native.askWindow('', 'open', target)) {
                throw domError('InvalidAccessError', 'openWindow: the app has no window to open it from');
            }
            return null;
        }
        async claim() {
            await ask((request) => native.claim(request));
        }
        get [Symbol.toStringTag]() { return 'Clients'; }
    }

    // ---- the global ----------------------------------------------------------

    // A relative URL is the script's; and a request that came by a mounted
    // path is read by it again.
    g.Request._fetch.__intercept = (input, init, direct) => {
        const given = input instanceof g.Request ? input.url : String(input);
        if (given.startsWith('/') || /^[a-z]:[\\/]/i.test(given)) return direct(input, init);
        const url = new g.URL(given, base).href;
        const from = paths.get(url) || url;
        if (from === given) return direct(input, init);
        return direct(input instanceof g.Request ? new g.Request(input, { url: from }) : from, init);
    };

    const mine = JSON.parse(native.state());
    const own = {
        id: mine.registration, scope: mine.scope, updateViaCache: 'imports',
        installing: null, waiting: null, active: null,
    };
    if (!mine.all.registrations.some((r) => r.id === own.id)) mine.all.registrations.push(own);
    apply(mine.all, true);

    g.registration = registrationOf(mine.registration);
    g.serviceWorker = workerOf({ id: mine.version, state: mine.state, scriptURL: base });
    g.clients = new Clients(construction);
    g.location = new g.URL(base);
    g.skipWaiting = async function skipWaiting() { native.skipWaiting(); };
    g.addEventListener = addEventListener;
    g.removeEventListener = removeEventListener;
    g.dispatchEvent = dispatchEvent;
    g.ExtendableEvent = ExtendableEvent;
    g.FetchEvent = FetchEvent;
    g.ExtendableMessageEvent = ExtendableMessageEvent;
    g.Client = Client;
    g.WindowClient = WindowClient;
    g.Clients = Clients;
})();
