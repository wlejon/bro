// navigator.wakeLock and IdleDetector over host_presence.cpp.
(function () {
    'use strict';

    const g = globalThis;
    const native = g.__bro_presence;
    if (!native) return;

    const construction = {};
    const domError = (name, message) => new g.DOMException(message, name);
    const hidden = () => g.document.visibilityState === 'hidden';

    // `on<type>` of an EventTarget's class, over a slot of its own.
    function handler(proto, type) {
        const slots = new WeakMap();
        Object.defineProperty(proto, 'on' + type, {
            get() { return slots.get(this) || null; },
            set(fn) {
                const old = slots.get(this);
                if (old) this.removeEventListener(type, old);
                const next = typeof fn === 'function' ? fn : null;
                slots.set(this, next);
                if (next) this.addEventListener(type, next);
            },
            enumerable: true,
            configurable: true,
        });
    }

    // ---- wake locks --------------------------------------------------------

    const held = new Set();
    let watching = false;  // the page's visibility (its listeners go with it in a reload)
    let letGo = null;  // a sentinel's own release, without asking the window

    class WakeLockSentinel extends g.EventTarget {
        #released = false;
        constructor(key) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            super();
        }
        static {
            letGo = (s) => {
                if (s.#released) return;
                s.#released = true;
                held.delete(s);
                s.dispatchEvent(new g.Event('release'));
            };
        }
        get released() { return this.#released; }
        get type() { return 'screen'; }
        async release() {
            if (this.#released) return;
            held.delete(this);
            if (held.size === 0) native.holdAwake(false);
            letGo(this);
        }
        get [Symbol.toStringTag]() { return 'WakeLockSentinel'; }
    }
    handler(WakeLockSentinel.prototype, 'release');

    class WakeLock {
        constructor(key) {
            if (key !== construction) throw new TypeError('Illegal constructor');
        }
        async request(type) {
            const kind = type === undefined ? 'screen' : String(type);
            if (kind !== 'screen') throw new TypeError(`wakeLock.request: '${kind}' is not a wake lock type`);
            if (hidden()) throw domError('NotAllowedError', 'wakeLock.request: the page is hidden');
            if (held.size === 0 && !native.holdAwake(true)) {
                throw domError('NotAllowedError', 'wakeLock.request: this desktop does not let a window keep the screen on');
            }
            if (!watching) {
                watching = true;
                g.document.addEventListener('visibilitychange', () => { if (hidden()) releaseAll(); });
            }
            const sentinel = new WakeLockSentinel(construction);
            held.add(sentinel);
            return sentinel;
        }
        get [Symbol.toStringTag]() { return 'WakeLock'; }
    }

    function releaseAll() {
        if (held.size === 0) return;
        native.holdAwake(false);
        for (const s of [...held]) letGo(s);
    }

    // ---- the idle user -----------------------------------------------------

    const LEAST = 60000;
    const EVERY = 1000;
    const running = new Set();
    let stopAll = null;

    class IdleDetector extends g.EventTarget {
        #user = null;
        #screen = null;
        #threshold = LEAST;
        #timer = 0;
        #signal = null;
        #aborted = null;

        static {
            stopAll = () => { for (const d of [...running]) d.#stop(); };
        }
        // Nothing but the time since the last key press or pointer move is
        // read, and a desktop app has its user's leave for that.
        static async requestPermission() { return 'granted'; }

        get userState() { return this.#user; }
        get screenState() { return this.#screen; }

        async start(options) {
            const o = options || {};
            const threshold = o.threshold === undefined ? LEAST : Number(o.threshold);
            if (!Number.isFinite(threshold) || threshold < LEAST) {
                throw new TypeError(`IdleDetector.start: threshold is at least ${LEAST} ms`);
            }
            if (this.#timer) throw domError('InvalidStateError', 'IdleDetector.start: it is running');
            if (!native.tellsIdle()) {
                throw domError('NotSupportedError', 'IdleDetector.start: this window system does not say when its user last did something');
            }
            const signal = o.signal;
            if (signal !== undefined) {
                if (!(signal instanceof g.AbortSignal)) throw new TypeError('IdleDetector.start: signal is not an AbortSignal');
                if (signal.aborted) throw signal.reason;
                this.#signal = signal;
                this.#aborted = () => this.#stop();
                signal.addEventListener('abort', this.#aborted, { once: true });
            }
            this.#threshold = Math.floor(threshold);
            this.#timer = g.setInterval(() => this.#look(), EVERY);
            running.add(this);
            this.#look();
        }

        #look() {
            const [idleMs, locked] = native.activity();
            const user = idleMs >= this.#threshold ? 'idle' : 'active';
            const screen = locked ? 'locked' : 'unlocked';
            if (user === this.#user && screen === this.#screen) return;
            this.#user = user;
            this.#screen = screen;
            this.dispatchEvent(new g.Event('change'));
        }

        #stop() {
            if (this.#timer) g.clearInterval(this.#timer);
            if (this.#signal) this.#signal.removeEventListener('abort', this.#aborted);
            this.#timer = 0;
            this.#signal = null;
            this.#user = null;
            this.#screen = null;
            running.delete(this);
        }
        get [Symbol.toStringTag]() { return 'IdleDetector'; }
    }
    handler(IdleDetector.prototype, 'change');

    const wakeLock = new WakeLock(construction);

    native.on((what) => {
        if (what !== 'reset') return;
        held.clear();
        stopAll();
        watching = false;
    });

    Object.assign(g, { WakeLock, WakeLockSentinel, IdleDetector });
    Object.defineProperty(g.navigator, 'wakeLock', { value: wakeLock, writable: true, enumerable: true, configurable: true });
})();
