// The Navigation API: `navigation`, its entries and its events, over the session
// history of host_location.cpp. See docs/navigation-api.js.
//
// host_navigation.cpp calls the function left with native.on: with 'ask' before
// a navigation of any kind, whose `answer` it fills in (0 stop, 1 go on, 2 go
// on without loading), and with 'committed' once the document is at its new
// entry, which is when the handlers of an intercepted one run.
(function () {
    'use strict';

    const g = globalThis;
    const native = g.__bro_navigation;
    if (!native) return;

    const construction = {};
    const illegal = (key) => { if (key !== construction) throw new TypeError('Illegal constructor'); };
    const error = (name, message) => new g.DOMException(message, name);

    // ---- entries ----------------------------------------------------------------

    const states = new Map();   // entry id -> its state, a clone of what was given
    const objects = new Map();  // entry id -> NavigationHistoryEntry
    const uuids = new Map();    // a number of the host's -> what the page is shown
    function uuid(number) {
        let text = uuids.get(number);
        if (!text) uuids.set(number, text = g.crypto.randomUUID());
        return text;
    }

    // `on<type>` beside addEventListener.
    function handlerAttribute(proto, type) {
        const handlers = new WeakMap();
        Object.defineProperty(proto, 'on' + type, {
            get() { return handlers.get(this) || null; },
            set(fn) {
                const was = handlers.get(this);
                if (was) this.removeEventListener(type, was);
                handlers.delete(this);
                if (typeof fn !== 'function') return;
                handlers.set(this, fn);
                this.addEventListener(type, fn);
            },
            enumerable: true, configurable: true,
        });
    }

    class NavigationHistoryEntry extends g.EventTarget {
        #at;
        constructor(key, at) {
            illegal(key);
            super();
            this.#at = at;
        }
        get url() { return this.#at.url; }
        get key() { return uuid(this.#at.key); }
        get id() { return uuid(this.#at.id); }
        get index() { return native.history().entries.findIndex((e) => e.id === this.#at.id); }
        get sameDocument() {
            const at = native.history().entries.find((e) => e.id === this.#at.id);
            return Boolean(at && at.sameDocument);
        }
        getState() {
            const state = states.get(this.#at.id);
            return state === undefined ? undefined : g.structuredClone(state);
        }
        get [Symbol.toStringTag]() { return 'NavigationHistoryEntry'; }
    }
    handlerAttribute(NavigationHistoryEntry.prototype, 'dispose');

    function entryObject(at) {
        let object = objects.get(at.id);
        if (!object) objects.set(at.id, object = new NavigationHistoryEntry(construction, at));
        return object;
    }
    function currentAt() {
        const h = native.history();
        return h.entries[h.index];
    }

    // The entries the history no longer has are told so.
    function disposeGone() {
        const left = new Set(native.history().entries.map((e) => e.id));
        for (const [id, object] of [...objects]) {
            if (left.has(id)) continue;
            objects.delete(id);
            states.delete(id);
            object.dispatchEvent(new g.Event('dispose'));
        }
    }

    // ---- events -----------------------------------------------------------------

    class NavigationDestination {
        #is;
        constructor(key, is) {
            illegal(key);
            this.#is = is;
        }
        get url() { return this.#is.url; }
        get key() { return this.#is.entry ? this.#is.entry.key : ''; }
        get id() { return this.#is.entry ? this.#is.entry.id : ''; }
        get index() { return this.#is.entry ? this.#is.entry.index : -1; }
        get sameDocument() { return this.#is.sameDocument; }
        getState() {
            if (this.#is.entry) return this.#is.entry.getState();
            return this.#is.state === undefined ? undefined : g.structuredClone(this.#is.state);
        }
        get [Symbol.toStringTag]() { return 'NavigationDestination'; }
    }

    const RESETS = ['after-transition', 'manual'];
    const plans = new WeakMap();  // NavigateEvent -> {open, handlers, focusReset, scroll, scrolled}

    class NavigateEvent extends g.Event {
        constructor(type, init) {
            super(type, init);
            if (!init || init.destination === undefined || init.signal === undefined) {
                throw new TypeError('NavigateEvent: destination and signal are needed');
            }
            const fields = {
                navigationType: init.navigationType === undefined ? 'push' : String(init.navigationType),
                destination: init.destination,
                canIntercept: Boolean(init.canIntercept),
                userInitiated: Boolean(init.userInitiated),
                hashChange: Boolean(init.hashChange),
                signal: init.signal,
                formData: init.formData === undefined ? null : init.formData,
                downloadRequest: init.downloadRequest === undefined ? null : init.downloadRequest,
                info: init.info,
                hasUAVisualTransition: Boolean(init.hasUAVisualTransition),
                sourceElement: init.sourceElement === undefined ? null : init.sourceElement,
            };
            for (const name in fields) Object.defineProperty(this, name, { value: fields[name], enumerable: true });
        }
        intercept(options) {
            const plan = plans.get(this);
            if (!plan) throw error('SecurityError', 'intercept: the event is not the browser\'s');
            if (!this.canIntercept) throw error('SecurityError', 'intercept: this navigation cannot be intercepted');
            if (!plan.open || this.defaultPrevented) throw error('InvalidStateError', 'intercept: the event is over');
            const { handler, focusReset, scroll } = options || {};
            if (handler !== undefined && typeof handler !== 'function') {
                throw new TypeError('intercept: the handler is not a function');
            }
            for (const how of [focusReset, scroll]) {
                if (how !== undefined && !RESETS.includes(how)) throw new TypeError("intercept: '" + how + "' is neither after-transition nor manual");
            }
            plan.intercepted = true;
            if (handler) plan.handlers.push(handler);
            if (focusReset !== undefined) plan.focusReset = focusReset;
            if (scroll !== undefined) plan.scroll = scroll;
        }
        scroll() {
            const plan = plans.get(this);
            if (!plan || !plan.running || plan.scrolled) throw error('InvalidStateError', 'scroll: not now');
            scrollFor(this, plan);
        }
        get [Symbol.toStringTag]() { return 'NavigateEvent'; }
    }

    class NavigationCurrentEntryChangeEvent extends g.Event {
        constructor(type, init) {
            super(type, init);
            if (!init || init.from === undefined) throw new TypeError('NavigationCurrentEntryChangeEvent: from is needed');
            const navigationType = init.navigationType === undefined ? null : init.navigationType;
            Object.defineProperty(this, 'navigationType', { value: navigationType, enumerable: true });
            Object.defineProperty(this, 'from', { value: init.from, enumerable: true });
        }
        get [Symbol.toStringTag]() { return 'NavigationCurrentEntryChangeEvent'; }
    }

    class NavigationTransition {
        #is;
        constructor(key, is) {
            illegal(key);
            this.#is = is;
        }
        get navigationType() { return this.#is.navigationType; }
        get from() { return this.#is.from; }
        get finished() { return this.#is.finished; }
        get [Symbol.toStringTag]() { return 'NavigationTransition'; }
    }

    // ---- a navigation -------------------------------------------------------------

    function deferred() {
        const d = {};
        d.promise = new Promise((resolve, reject) => {
            d.resolve = resolve;
            d.reject = reject;
        });
        d.promise.catch(() => {});   // the page may look at only one of the two
        return d;
    }

    // What navigate(), reload() or a traversal here asked for, until its event.
    let requested = null;
    // The navigation under way: {event, plan, abort, request, from, transition}.
    let ongoing = null;

    function fail(nav, reason) {
        if (ongoing === nav) ongoing = null;
        if (nav.plan) nav.plan.running = nav.plan.open = false;
        if (!nav.abort.signal.aborted) nav.abort.abort(reason);
        const message = reason && reason.message !== undefined ? String(reason.message) : String(reason);
        navigation.dispatchEvent(new g.ErrorEvent('navigateerror', { error: reason, message }));
        if (nav.request) {
            nav.request.committed.reject(reason);
            nav.request.finished.reject(reason);
        }
        if (nav.transition) nav.transition.reject(reason);
    }

    function ask(a) {
        const request = requested;
        requested = null;
        if (ongoing) fail(ongoing, error('AbortError', 'another navigation began'));
        const from = navigation.currentEntry;
        const entry = a.index >= 0 ? entryObject(native.history().entries[a.index]) : null;
        const abort = new g.AbortController();
        const event = new NavigateEvent('navigate', {
            navigationType: a.type, cancelable: true,
            canIntercept: /^bro:\/\/app\//.test(a.url) && (a.type !== 'traverse' || a.sameDocument),
            userInitiated: a.userInitiated, hashChange: a.hashChange, signal: abort.signal,
            info: request ? request.info : undefined, sourceElement: a.source,
            destination: new NavigationDestination(construction, {
                url: a.url, entry, sameDocument: a.sameDocument,
                state: request && request.state !== undefined ? request.state
                    : a.type === 'reload' ? from.getState() : undefined,
            }),
        });
        const plan = {
            open: true, running: false, intercepted: false, handlers: [], focusReset: 'after-transition',
            scroll: 'after-transition', scrolled: false,
        };
        plans.set(event, plan);
        const nav = { event, plan, abort, request, from, transition: null };
        ongoing = nav;
        navigation.dispatchEvent(event);
        plan.open = false;
        if (ongoing !== nav) {   // a listener began another
            a.answer = 0;
            return;
        }
        if (event.defaultPrevented) {
            fail(nav, error('AbortError', 'the navigation was cancelled'));
            a.answer = 0;
            return;
        }
        a.answer = plan.intercepted ? 2 : 1;
    }

    function committed(type) {
        const nav = ongoing;
        const at = currentAt();
        const from = nav ? nav.from : null;
        const request = nav && nav.request;
        if (request && request.state !== undefined && type !== 'traverse') states.set(at.id, request.state);
        const entry = entryObject(at);
        if (from) navigation.dispatchEvent(new NavigationCurrentEntryChangeEvent('currententrychange', { navigationType: type, from }));
        disposeGone();
        if (!nav || ongoing !== nav) return;
        if (request) request.committed.resolve(entry);
        const { event, plan } = nav;
        if (plan.intercepted) {
            nav.transition = deferred();
            nav.shown = new NavigationTransition(construction, { navigationType: type, from, finished: nav.transition.promise });
        }
        plan.running = true;
        const focused = g.document.activeElement;
        const run = plan.handlers.map((handler) => {
            try {
                return Promise.resolve(handler());
            } catch (e) {
                return Promise.reject(e);
            }
        });
        Promise.all(run).then(() => {
            if (ongoing !== nav || nav.abort.signal.aborted) return;
            if (plan.intercepted) {
                if (plan.focusReset === 'after-transition' && g.document.activeElement === focused) resetFocus();
                if (plan.scroll === 'after-transition' && !plan.scrolled && type !== 'traverse') scrollFor(event, plan);
            }
            plan.running = false;
            ongoing = null;
            navigation.dispatchEvent(new g.Event('navigatesuccess'));
            if (request) request.finished.resolve(entry);
            if (nav.transition) nav.transition.resolve();
        }, (reason) => {
            if (ongoing === nav) fail(nav, reason);
        });
    }

    function resetFocus() {
        const doc = g.document;
        const first = doc.querySelector('[autofocus]');
        if (first) first.focus();
        else if (doc.activeElement && doc.activeElement !== doc.body) doc.activeElement.blur();
    }

    // To the fragment of the new URL, or the top.
    function scrollFor(event, plan) {
        plan.scrolled = true;
        const hash = event.destination.url.indexOf('#');
        const name = hash < 0 ? '' : event.destination.url.slice(hash + 1);
        let target = null;
        if (name) {
            target = g.document.getElementById(name);
            if (!target) {
                try {
                    target = g.document.getElementById(decodeURIComponent(name));
                } catch (e) { /* no such name */ }
            }
        }
        if (target) target.scrollIntoView();
        else if (event.navigationType !== 'traverse') g.scrollTo(0, 0);
    }

    // ---- navigation ---------------------------------------------------------------

    // What a method answers with: {committed, finished}.
    function begin(options, go) {
        const request = { info: options ? options.info : undefined, state: undefined, committed: deferred(), finished: deferred() };
        const answer = { committed: request.committed.promise, finished: request.finished.promise };
        const refuse = (e) => {
            request.committed.reject(e);
            request.finished.reject(e);
            return answer;
        };
        if (options && options.state !== undefined) {
            try {
                request.state = g.structuredClone(options.state);
            } catch (e) {
                return refuse(e);
            }
        }
        requested = request;
        try {
            const refused = go(request);
            if (refused) return refuse(refused);
        } finally {
            if (requested === request) requested = null;
        }
        return answer;
    }

    function traverse(options, find, what) {
        return begin(options, (request) => {
            const h = native.history();
            const to = find(h);
            if (!(to >= 0 && to < h.entries.length)) return error('InvalidStateError', what + ': there is no such entry');
            if (to === h.index) {
                const entry = entryObject(h.entries[to]);
                request.committed.resolve(entry);
                request.finished.resolve(entry);
            } else {
                native.go(to - h.index);
            }
            return null;
        });
    }

    const listeners = [];   // what a reload takes off again

    class Navigation extends g.EventTarget {
        constructor(key) {
            illegal(key);
            super();
        }
        addEventListener(type, fn, options) {
            super.addEventListener(type, fn, options);
            listeners.push([type, fn, options]);
        }
        entries() { return native.history().entries.map(entryObject); }
        get currentEntry() { return entryObject(currentAt()); }
        get transition() { return ongoing && ongoing.shown || null; }
        get activation() { return null; }
        get canGoBack() { return native.history().index > 0; }
        get canGoForward() {
            const h = native.history();
            return h.index + 1 < h.entries.length;
        }
        updateCurrentEntry(options) {
            if (!options || options.state === undefined) throw new TypeError('updateCurrentEntry: state is needed');
            const at = currentAt();
            states.set(at.id, g.structuredClone(options.state));
            const from = entryObject(at);
            this.dispatchEvent(new NavigationCurrentEntryChangeEvent('currententrychange', { navigationType: null, from }));
        }
        navigate(url, options) {
            if (arguments.length < 1) throw new TypeError('navigate: a URL is needed');
            url = String(url);
            const history = options && options.history !== undefined ? String(options.history) : 'auto';
            if (!['auto', 'push', 'replace'].includes(history)) throw new TypeError("navigate: '" + history + "' is no way to navigate");
            return begin(options, () => {
                let href;
                try {
                    href = new g.URL(url, g.document.baseURI).href;
                } catch (e) {
                    return error('SyntaxError', "navigate: '" + url + "' is not a URL");
                }
                if (/^javascript:/i.test(href)) return error('NotSupportedError', 'navigate: no script runs out of a URL');
                native.navigate(href, history === 'replace' || (history === 'auto' && href === currentAt().url));
                return null;
            });
        }
        reload(options) {
            return begin(options, () => {
                native.reload();
                return null;
            });
        }
        traverseTo(key, options) {
            if (arguments.length < 1) throw new TypeError('traverseTo: a key is needed');
            key = String(key);
            return traverse(options, (h) => h.entries.findIndex((e) => uuid(e.key) === key), 'traverseTo');
        }
        back(options) { return traverse(options, (h) => h.index - 1, 'back'); }
        forward(options) { return traverse(options, (h) => h.index + 1, 'forward'); }
        get [Symbol.toStringTag]() { return 'Navigation'; }
    }
    for (const type of ['navigate', 'navigatesuccess', 'navigateerror', 'currententrychange']) {
        handlerAttribute(Navigation.prototype, type);
    }

    const navigation = new Navigation(construction);

    native.on((what, value) => {
        if (what === 'ask') {
            ask(value);
        } else if (what === 'committed') {
            committed(value);
        } else if (what === 'reset') {
            for (const [type, fn, options] of listeners.splice(0)) navigation.removeEventListener(type, fn, options);
            for (const map of [states, objects, uuids]) map.clear();
            requested = ongoing = null;
        }
    });

    g.navigation = navigation;
    g.Navigation = Navigation;
    g.NavigateEvent = NavigateEvent;
    g.NavigationCurrentEntryChangeEvent = NavigationCurrentEntryChangeEvent;
    g.NavigationDestination = NavigationDestination;
    g.NavigationHistoryEntry = NavigationHistoryEntry;
    g.NavigationTransition = NavigationTransition;
})();
