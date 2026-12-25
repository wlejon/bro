// navigator.permissions over host_permission_status.cpp.
(function () {
    'use strict';

    const g = globalThis;
    const native = g.__bro_permission_status;
    if (!native) return;

    const construction = {};
    const watched = new Set();  // statuses with a listener
    let look = null;            // has one compare what it said with what is so

    class PermissionStatus extends g.EventTarget {
        #name;
        #state;
        #onchange = null;
        constructor(key, name) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            super();
            this.#name = name;
            this.#state = native.state(name);
        }
        static {
            look = (status) => {
                const now = native.state(status.#name);
                if (now === status.#state) return;
                status.#state = now;
                status.dispatchEvent(new g.Event('change'));
            };
        }
        addEventListener(type, fn, options) {
            super.addEventListener(type, fn, options);
            watched.add(this);
            native.watch();
        }
        get name() { return this.#name; }
        // (One nobody listens to is not told of changes: it asks.)
        get state() { return watched.has(this) ? this.#state : (this.#state = native.state(this.#name)); }
        get onchange() { return this.#onchange; }
        set onchange(fn) {
            if (this.#onchange) this.removeEventListener('change', this.#onchange);
            this.#onchange = typeof fn === 'function' ? fn : null;
            if (this.#onchange) this.addEventListener('change', this.#onchange);
        }
        get [Symbol.toStringTag]() { return 'PermissionStatus'; }
    }

    class Permissions {
        constructor(key) {
            if (key !== construction) throw new TypeError('Illegal constructor');
        }
        async query(descriptor) {
            if (descriptor === null || (typeof descriptor !== 'object' && typeof descriptor !== 'function')) {
                throw new TypeError('permissions.query: a descriptor is needed: { name }');
            }
            if (descriptor.name === undefined) throw new TypeError('permissions.query: name is required');
            const name = String(descriptor.name);
            if (native.state(name) === undefined) throw new TypeError(`permissions.query: '${name}' is not a permission bro has`);
            return new PermissionStatus(construction, name);
        }
        get [Symbol.toStringTag]() { return 'Permissions'; }
    }

    native.on((what) => {
        if (what === 'reset') watched.clear();
        else for (const status of [...watched]) look(status);
    });

    Object.assign(g, { Permissions, PermissionStatus });
    Object.defineProperty(g.navigator, 'permissions', {
        value: new Permissions(construction), writable: true, enumerable: true, configurable: true,
    });
})();
