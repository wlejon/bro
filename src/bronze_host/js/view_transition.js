// View transitions as script sees them (CSS View Transitions 1 and 2):
// document.startViewTransition, document.activeViewTransition, ViewTransition
// and its promises and types, over `__bro_view_transition`
// (host_view_transition.cpp). The transition itself (the pictures, the
// pseudo-elements, their animations) is the engine's; it tells this file what
// becomes of the ones it was given, by number.
(function () {
    'use strict';

    const g = globalThis;
    const host = __bro_view_transition;

    function noop() {}
    function hidden(target, name, value) {
        Object.defineProperty(target, name, { value: value, writable: true, configurable: true, enumerable: false });
    }
    function domException(message, name) {
        return typeof g.DOMException === 'function' ? new g.DOMException(message, name) : new Error(message);
    }
    function deferred() {
        const d = {};
        d.promise = new Promise((resolve, reject) => { d.resolve = resolve; d.reject = reject; });
        return d;
    }

    // The transitions the engine or a queued callback has yet to finish with,
    // by number.
    const live = new Map();
    let active = null;
    let lastId = 0;

    // ViewTransition.types: a Set whose every change :active-view-transition-type()
    // sees while the transition is on.
    class ViewTransitionTypeSet extends Set {
        add(type) {
            super.add(String(type));
            sendTypes(this);
            return this;
        }
        delete(type) {
            const had = super.delete(String(type));
            if (had) sendTypes(this);
            return had;
        }
        clear() {
            super.clear();
            sendTypes(this);
        }
    }
    function sendTypes(set) {
        const s = set._transition;
        if (s && !s.over) host.setTypes(s.id, Array.from(set));
    }

    class ViewTransition {
        constructor() { throw new TypeError('Illegal constructor'); }
        get ready() { return this._state.ready.promise; }
        get updateCallbackDone() { return this._state.updated.promise; }
        get finished() { return this._state.finished.promise; }
        get types() { return this._state.types; }
        skipTransition() {
            const s = this._state;
            if (s.over) return;
            host.skip(s.id, 'AbortError', 'the transition was skipped');
        }
        // `finished`, and the pictures' end, wait for the promise to settle.
        waitUntil(promise) {
            if (arguments.length < 1)
                throw new TypeError("Failed to execute 'waitUntil' on 'ViewTransition': 1 argument required, but only 0 present.");
            const s = this._state;
            const settle = () => { if (--s.waits === 0 && !s.over) host.hold(s.id, false); };
            if (++s.waits === 1 && !s.over) host.hold(s.id, true);
            Promise.resolve(promise).then(settle, settle);
        }
    }

    function settled(s) {
        s.over = true;
        if (active === s) active = null;
        if (s.called) live.delete(s.id);
    }

    // The page's callback, in a task of its own.
    function update(s) {
        s.called = true;
        if (s.over) live.delete(s.id);
        const callback = s.callback;
        s.callback = null;
        let result;
        try {
            result = Promise.resolve(callback ? callback.call(undefined) : undefined);
        } catch (e) {
            result = Promise.reject(e);
        }
        result.then(() => {
            s.done = true;
            s.updated.resolve();
            if (s.over) s.finished.resolve();
            else host.updateDone(s.id, true);
        }, (reason) => {
            s.updated.reject(reason);
            s.finished.reject(reason);
            if (s.over) return;
            settled(s);
            s.ready.reject(reason);
            host.updateDone(s.id, false);
        });
    }

    // Over without its animation (or the rest of it): the page is as the
    // callback leaves it, and `finished` follows the callback.
    function skipped(s, name, message) {
        if (s.over) return;
        settled(s);
        s.ready.reject(domException(message, name));
        if (s.done) s.finished.resolve();
    }

    host.onEvent(function (kind, id, name, message) {
        const s = live.get(id);
        if (!s) return;
        if (kind === 'update') update(s);
        else if (kind === 'ready') s.ready.resolve();
        else if (kind === 'skipped') skipped(s, name, message);
        else if (kind === 'finished' && !s.over) {
            settled(s);
            s.finished.resolve();
        }
    });

    const what = "Failed to execute 'startViewTransition' on 'Document': ";

    function startViewTransition(options) {
        if (!this || this.nodeType !== 9) throw new TypeError('Illegal invocation');
        let callback = null;
        let types = [];
        if (typeof options === 'function') {
            callback = options;
        } else if (options !== undefined && options !== null) {
            if (typeof options !== 'object') throw new TypeError(what + 'parameter 1 is not of type \'Function\'.');
            const { update: given, types: named } = options;
            if (given !== undefined && given !== null) {
                if (typeof given !== 'function') throw new TypeError(what + "member update is not of type 'Function'.");
                callback = given;
            }
            if (named !== undefined && named !== null) types = Array.from(named, String);
        }

        const s = {
            // `called`: the callback has begun; `done`: it succeeded; `over`:
            // the engine has no more to do with the transition.
            id: ++lastId, callback, called: false, done: false, over: false, waits: 0,
            ready: deferred(), updated: deferred(), finished: deferred(), types: new ViewTransitionTypeSet(),
        };
        for (const t of types) s.types.add(t);
        hidden(s.types, '_transition', s);
        // A skipped transition is no error, and one whose callback failed is
        // reported once, by updateCallbackDone.
        s.ready.promise.catch(noop);
        s.finished.promise.catch(noop);

        const t = Object.create(ViewTransition.prototype);
        hidden(t, '_state', s);
        s.transition = t;
        live.set(s.id, s);

        if (this === g.document && host.available()) {
            active = s;
            host.start(s.id, Array.from(s.types));
        } else {
            // A document that is not the window's page is changed and no more.
            g.setTimeout(() => update(s), 0);
            skipped(s, 'InvalidStateError', 'only the page of the main window has view transitions');
        }
        return t;
    }

    const proto = g.Document && g.Document.prototype;
    for (const d of [proto, g.document]) {
        if (!d) continue;
        Object.defineProperty(d, 'startViewTransition', {
            value: startViewTransition, writable: true, configurable: true, enumerable: true,
        });
        Object.defineProperty(d, 'activeViewTransition', {
            get() { return active && this === g.document ? active.transition : null; }, configurable: true, enumerable: true,
        });
    }

    g.ViewTransition = ViewTransition;
    g.ViewTransitionTypeSet = ViewTransitionTypeSet;
})();
