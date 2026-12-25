// cookieStore over the jar in host_cookies.cpp, which document.cookie reads
// and writes too.
(function () {
    'use strict';

    const g = globalThis;
    const native = g.__bro_cookies;
    if (!native) return;

    const construction = {};
    const MAX_PAIR = 4096;
    const MAX_ATTRIBUTE = 1024;
    const bytes = (text) => new g.TextEncoder().encode(text).length;
    const strip = (text) => String(text).replace(/^[\t ]+|[\t ]+$/g, '');
    const guarded = /^__(host|secure|http|host-http)-/i;

    function list() {
        const flat = native.all();
        const out = [];
        for (let i = 0; i < flat.length; i += 2) out.push({ name: flat[i], value: flat[i + 1] });
        return out;
    }

    // What get() and getAll() were asked for: a name, or null for any.
    function wanted(args, needsOne) {
        const given = args[0];
        if (args.length > 0 && given !== null && typeof given !== 'object' && given !== undefined) return strip(given);
        const options = given || {};
        const name = options.name === undefined ? null : strip(options.name);
        if (options.url !== undefined) {
            const here = g.location.href.split('#')[0];
            if (new g.URL(String(options.url), here).href.split('#')[0] !== here) {
                throw new TypeError("cookieStore: a page reads its own URL's cookies only");
            }
        } else if (needsOne && name === null) {
            throw new TypeError('cookieStore.get: a name or a url is needed');
        }
        return name;
    }

    function find(args, needsOne) {
        const name = wanted(args, needsOne);
        const all = list();
        return name === null ? all : all.filter((c) => c.name === name);
    }

    const nullable = (options, key) => (options[key] === undefined || options[key] === null ? null : options[key]);

    function put(init) {
        for (const key of ['name', 'value']) {
            if (init[key] === undefined) throw new TypeError(`cookieStore.set: ${key} is required`);
        }
        const name = strip(init.name);
        const value = strip(init.value);
        if (/[\x00-\x08\x0a-\x1f\x7f;]/.test(name + value)) throw new TypeError('cookieStore.set: a character no cookie may have');
        if (name.includes('=')) throw new TypeError("cookieStore.set: a name has no '='");
        if (name === '' && (value === '' || value.includes('=') || guarded.test(value))) {
            throw new TypeError('cookieStore.set: this value needs a name');
        }
        if (/^__(host-)?http-/i.test(name)) throw new TypeError(`cookieStore.set: ${name} is not a script's to set`);
        if (bytes(name) + bytes(value) > MAX_PAIR) throw new TypeError('cookieStore.set: the cookie is too long');

        const host = /^__host-/i.test(name);
        const domain = nullable(init, 'domain');
        if (domain !== null && (host || String(domain).toLowerCase() !== g.location.hostname)) {
            throw new TypeError(`cookieStore.set: not a domain of this page: ${domain}`);
        }
        const maxAge = nullable(init, 'maxAge');
        let expires = nullable(init, 'expires');
        if (maxAge !== null && expires !== null) throw new TypeError('cookieStore.set: expires and maxAge exclude each other');
        if (maxAge !== null) expires = Date.now() + Math.trunc(Number(maxAge) || 0) * 1000;
        if (expires !== null) {
            expires = Number(expires);
            if (!Number.isFinite(expires)) throw new TypeError('cookieStore.set: expires is not a time');
        }
        const path = init.path === undefined ? '/' : String(init.path);
        if ((path !== '' && path[0] !== '/') || (host && path !== '/') || /[\x00-\x1f\x7f;]/.test(path) || bytes(path) > MAX_ATTRIBUTE) {
            throw new TypeError(`cookieStore.set: not a path for this cookie: ${path}`);
        }
        const sameSite = init.sameSite === undefined ? 'strict' : String(init.sameSite);
        if (!['strict', 'lax', 'none'].includes(sameSite)) throw new TypeError(`cookieStore.set: not a sameSite: ${sameSite}`);
        native.set(name, value, path, expires, sameSite);
    }

    const freeze = (items) => Object.freeze(Array.from(items || [], (c) => {
        const item = {};
        if (c.name !== undefined) item.name = String(c.name);
        if (c.value !== undefined) item.value = String(c.value);
        return item;
    }));

    class CookieChangeEvent extends g.Event {
        #changed;
        #deleted;
        constructor(type, init) {
            super(type, init);
            this.#changed = freeze(init && init.changed);
            this.#deleted = freeze(init && init.deleted);
        }
        get changed() { return this.#changed; }
        get deleted() { return this.#deleted; }
        get [Symbol.toStringTag]() { return 'CookieChangeEvent'; }
    }

    // The page's own listeners, which go with it in a reload.
    const heard = [];

    class CookieStore extends g.EventTarget {
        #onchange = null;
        constructor(key) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            super();
        }
        addEventListener(type, fn, options) {
            super.addEventListener(type, fn, options);
            if (!heard.some((h) => h.type === type && h.fn === fn && h.options === options)) heard.push({ type, fn, options });
            native.listen();
        }
        async get(name) {
            const found = find(arguments, true);
            return found.length ? found[0] : null;
        }
        async getAll(name) { return find(arguments, false); }
        async set(name, value) {
            if (arguments.length < 1) throw new TypeError('cookieStore.set: a cookie is needed');
            if (arguments.length > 1) put({ name, value });
            else if (name === null || typeof name !== 'object') throw new TypeError('cookieStore.set: a value is needed');
            else put(name);
        }
        async delete(name) {
            if (arguments.length < 1) throw new TypeError('cookieStore.delete: a name is needed');
            const options = name !== null && typeof name === 'object' ? name : { name };
            if (options.name === undefined) throw new TypeError('cookieStore.delete: name is required');
            // (A cookie without a name is known by having none: any value stands for it.)
            put({ name: options.name, value: strip(options.name) === '' ? 'x' : '', domain: options.domain, path: options.path, expires: 0 });
        }
        get onchange() { return this.#onchange; }
        set onchange(fn) {
            if (this.#onchange) this.removeEventListener('change', this.#onchange);
            this.#onchange = typeof fn === 'function' ? fn : null;
            if (this.#onchange) this.addEventListener('change', this.#onchange);
        }
        get [Symbol.toStringTag]() { return 'CookieStore'; }
    }

    const store = new CookieStore(construction);
    native.on((name, value) => {
        if (value === undefined) {  // 'reset': the page is going
            store.onchange = null;
            for (const h of heard.splice(0)) store.removeEventListener(h.type, h.fn, h.options);
            return;
        }
        const init = value === null ? { deleted: [{ name }] } : { changed: [{ name, value }] };
        store.dispatchEvent(new CookieChangeEvent('change', init));
    });

    Object.assign(g, { CookieStore, CookieChangeEvent });
    Object.defineProperty(g, 'cookieStore', { value: store, writable: true, enumerable: true, configurable: true });
})();
