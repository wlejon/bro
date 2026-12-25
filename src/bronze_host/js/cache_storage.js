// caches, CacheStorage and Cache over the entries host_cache_storage.cpp keeps
// on disk. The natives are synchronous and throw the DOMException themselves,
// so an async function over one rejects with it. See docs/service-worker-api.js.
(function () {
    'use strict';

    const g = globalThis;
    const native = g.__bro_cache_storage;
    if (!native) return;

    const construction = {};

    // A document's base, or a worker's script.
    function base() {
        if (g.document) return g.document.baseURI;
        return g.location ? g.location.href : 'bro://app/';
    }

    function absolute(url) {
        const u = new g.URL(String(url), base());
        u.hash = '';
        return u.href;
    }

    // What a match looks for: { url, method, headers }.
    function asked(request) {
        if (request instanceof g.Request) {
            return { url: absolute(request.url), method: request.method, headers: request.headers };
        }
        return { url: absolute(request), method: 'GET', headers: new g.Headers() };
    }

    function varies(headers) {
        const text = headers.get('vary');
        return text ? text.split(',').map((s) => s.trim().toLowerCase()).filter(Boolean) : [];
    }

    // The entries that answer `query`, oldest first: [[id, header], ...].
    function find(cache, query, options) {
        if (query && query.method !== 'GET' && !options.ignoreMethod) return [];
        const found = JSON.parse(native.find(cache, query ? query.url : null, Boolean(options.ignoreSearch)));
        if (!query || options.ignoreVary) return found;
        return found.filter(([, header]) => {
            const kept = new g.Headers(header.request);
            return varies(new g.Headers(header.headers)).every((name) =>
                name !== '*' && kept.get(name) === query.headers.get(name));
        });
    }

    function responseOf(cache, [id, header]) {
        const body = native.body(cache, id);
        if (body === null) return undefined;
        const empty = body.byteLength === 0 && header.noBody;
        return new g.Response(empty ? null : body, {
            status: header.status,
            statusText: header.statusText,
            headers: new g.Headers(header.headers),
            url: header.responseUrl,
        });
    }

    function requestOf([, header]) {
        return new g.Request(header.url, { method: 'GET', headers: new g.Headers(header.request) });
    }

    async function store(cache, query, response) {
        if (!(response instanceof g.Response)) throw new TypeError('put: the value is not a Response');
        if (!/^https?:|^bro:/.test(query.url)) throw new TypeError("put: '" + query.url + "' cannot be cached");
        if (query.method !== 'GET') throw new TypeError('put: only a GET request can be cached');
        if (response.status === 206) throw new TypeError('put: a partial response (206) cannot be cached');
        if (varies(response.headers).includes('*')) throw new TypeError("put: a response with 'Vary: *' cannot be cached");
        if (response.bodyUsed || (response.body && response.body.locked)) {
            throw new TypeError("put: the response's body is already used");
        }
        const header = JSON.stringify({
            url: query.url,
            request: [...query.headers],
            status: response.status,
            statusText: response.statusText,
            headers: [...response.headers],
            responseUrl: response.url,
            noBody: response.body === null,
        });
        const body = await response.arrayBuffer();
        const replaced = find(cache, query, {}).map(([id]) => id);
        native.put(cache, header, query.url, body, replaced);
    }

    class Cache {
        #id;
        constructor(key, id) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            this.#id = id;
        }
        async match(request, options) {
            const found = find(this.#id, asked(request), options || {});
            return found.length ? responseOf(this.#id, found[0]) : undefined;
        }
        async matchAll(request, options) {
            const query = request === undefined ? null : asked(request);
            return find(this.#id, query, options || {}).map((e) => responseOf(this.#id, e)).filter(Boolean);
        }
        async keys(request, options) {
            const query = request === undefined ? null : asked(request);
            return find(this.#id, query, options || {}).map(requestOf);
        }
        async put(request, response) {
            await store(this.#id, asked(request), response);
        }
        async add(request) {
            await this.addAll([request]);
        }
        async addAll(requests) {
            const list = [...requests];
            const fetched = await Promise.all(list.map(async (request) => {
                const query = asked(request);
                if (query.method !== 'GET') throw new TypeError('addAll: only a GET request can be cached');
                const response = await g.fetch(request instanceof g.Request ? request : query.url);
                if (!response.ok || response.status === 206) {
                    throw new TypeError("addAll: '" + query.url + "' answered " + response.status);
                }
                return [query, response];
            }));
            for (const [query, response] of fetched) await store(this.#id, query, response);
        }
        async delete(request, options) {
            const found = find(this.#id, asked(request), options || {});
            if (found.length) native.drop(this.#id, found.map(([id]) => id));
            return found.length > 0;
        }
        get [Symbol.toStringTag]() { return 'Cache'; }
    }

    class CacheStorage {
        constructor(key) {
            if (key !== construction) throw new TypeError('Illegal constructor');
        }
        async open(name) { return new Cache(construction, native.open(String(name), true)); }
        async has(name) { return native.open(String(name), false) !== 0; }
        async delete(name) { return native.remove(String(name)); }
        async keys() { return native.names(); }
        async match(request, options) {
            const query = asked(request);
            const only = options && options.cacheName;
            for (const name of only === undefined ? native.names() : [String(only)]) {
                const cache = native.open(name, false);
                const found = cache ? find(cache, query, options || {}) : [];
                if (found.length) return responseOf(cache, found[0]);
            }
            return undefined;
        }
        get [Symbol.toStringTag]() { return 'CacheStorage'; }
    }

    g.Cache = Cache;
    g.CacheStorage = CacheStorage;
    g.caches = new CacheStorage(construction);
})();
