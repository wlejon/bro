// What every worker's global says of itself: `location`, `origin`, `name`, and
// the classes of `location` and `navigator`. See docs/worker-api.js.
(function () {
    'use strict';

    const g = globalThis;
    const native = g.__bro_worker_scope;
    if (!native) return;

    const construction = {};
    const APP = 'bro://app';
    const illegal = () => { throw new TypeError('Illegal constructor'); };

    // The URL standard gives a scheme it does not know no origin; an app's
    // files, and what a blob: URL names, are of the app's.
    function originOf(url) {
        if (url.protocol === 'data:') return 'null';
        if (url.protocol === 'blob:') return APP;
        return `${url.protocol}//${url.host}`;
    }

    class WorkerLocation {
        #url;
        constructor(key, url) {
            if (key !== construction) illegal();
            this.#url = url;
        }
        get href() { return this.#url.href; }
        get origin() { return originOf(this.#url); }
        get protocol() { return this.#url.protocol; }
        get host() { return this.#url.host; }
        get hostname() { return this.#url.hostname; }
        get port() { return this.#url.port; }
        get pathname() { return this.#url.pathname; }
        get search() { return this.#url.search; }
        get hash() { return this.#url.hash; }
        toString() { return this.#url.href; }
        get [Symbol.toStringTag]() { return 'WorkerLocation'; }
    }

    g.WorkerLocation = WorkerLocation;
    g.location = new WorkerLocation(construction, new g.URL(native.url));
    g.origin = APP;
    if (native.name !== undefined) g.name = native.name;

    if (native.navigator) {
        // What the page's says as well, and no worker's of its own.
        class WorkerNavigator {
            constructor() { illegal(); }
            get appCodeName() { return 'Mozilla'; }
            get appName() { return 'Netscape'; }
            get appVersion() { return '5.0 (Bro/1.0)'; }
            get product() { return 'Gecko'; }
            get [Symbol.toStringTag]() { return 'WorkerNavigator'; }
        }
        Object.setPrototypeOf(g.navigator, WorkerNavigator.prototype);
        g.WorkerNavigator = WorkerNavigator;
    }
})();
