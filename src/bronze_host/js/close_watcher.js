// CloseWatcher over the list in host_close_watcher.cpp, which Escape goes
// through. See docs/close-watcher-api.js.
(function () {
    'use strict';

    const g = globalThis;
    const native = g.__bro_close_watcher;
    if (!native) return;

    const active = new Map();  // number -> CloseWatcher

    class CloseWatcher extends g.EventTarget {
        #id = 0;
        #asking = false;
        #handlers = { cancel: null, close: null };
        #signal = null;
        #onabort = null;
        constructor(options) {
            const signal = options === undefined || options === null ? undefined : options.signal;
            if (signal !== undefined && !(signal instanceof g.AbortSignal)) {
                throw new TypeError('CloseWatcher: the signal is not an AbortSignal');
            }
            super();
            if (signal && signal.aborted) return;
            this.#id = native.open();
            if (this.#id) active.set(this.#id, this);
            if (signal) {
                this.#signal = signal;
                this.#onabort = () => this.destroy();
                signal.addEventListener('abort', this.#onabort, { once: true });
            }
        }
        #handle(type, fn) {
            const was = this.#handlers[type];
            if (was) this.removeEventListener(type, was);
            const now = typeof fn === 'function' ? fn : null;
            this.#handlers[type] = now;
            if (now) this.addEventListener(type, now);
        }
        get oncancel() { return this.#handlers.cancel; }
        set oncancel(fn) { this.#handle('cancel', fn); }
        get onclose() { return this.#handlers.close; }
        set onclose(fn) { this.#handle('close', fn); }
        requestClose() {
            if (!active.has(this.#id) || this.#asking) return;
            this.#asking = true;
            let go = true;
            try {
                go = this.dispatchEvent(new g.Event('cancel', { cancelable: true }));
            } finally {
                this.#asking = false;
            }
            if (go) this.close();
        }
        close() {
            if (!active.has(this.#id)) return;
            this.destroy();
            this.dispatchEvent(new g.Event('close'));
        }
        destroy() {
            if (!active.delete(this.#id)) return;
            native.close(this.#id);
            if (this.#signal) this.#signal.removeEventListener('abort', this.#onabort);
        }
        get [Symbol.toStringTag]() { return 'CloseWatcher'; }
    }

    native.on((what) => {
        if (what === 'reset') {
            active.clear();
            return;
        }
        const watcher = active.get(what);
        if (watcher) watcher.requestClose();
    });

    g.CloseWatcher = CloseWatcher;
})();
