// screen.orientation: which way round the display the window is on stands.
// The desktop turns a display, not the page, so lock() is refused.
(function () {
    'use strict';

    const g = globalThis;
    const native = g.__bro_screen_orientation;
    if (!native) return;

    const construction = {};
    const EVERY = 1000;  // no desktop bro runs on tells a window of it
    let timer = 0;
    let heard = [];
    let last = '';

    const type = () => (g.screen.height > g.screen.width ? 'portrait-primary' : 'landscape-primary');

    function look() {
        const now = type();
        if (now === last) return;
        last = now;
        orientation.dispatchEvent(new g.Event('change'));
    }

    class ScreenOrientation extends g.EventTarget {
        #onchange = null;
        constructor(key) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            super();
        }
        async lock(orientation) {
            const kinds = ['any', 'natural', 'landscape', 'portrait', 'portrait-primary', 'portrait-secondary',
                'landscape-primary', 'landscape-secondary'];
            if (!kinds.includes(String(orientation))) throw new TypeError(`orientation.lock: '${orientation}' is not an orientation`);
            throw new g.DOMException('orientation.lock: a desktop display is not the page\'s to turn', 'NotSupportedError');
        }
        unlock() {}
        get type() { return type(); }
        get angle() { return type() === 'portrait-primary' ? 90 : 0; }
        addEventListener(name, fn, options) {
            super.addEventListener(name, fn, options);
            if (!heard.some((h) => h.name === name && h.fn === fn && h.options === options)) heard.push({ name, fn, options });
            if (timer) return;
            last = type();
            timer = g.setInterval(look, EVERY);
        }
        get onchange() { return this.#onchange; }
        set onchange(fn) {
            if (this.#onchange) this.removeEventListener('change', this.#onchange);
            this.#onchange = typeof fn === 'function' ? fn : null;
            if (this.#onchange) this.addEventListener('change', this.#onchange);
        }
        get [Symbol.toStringTag]() { return 'ScreenOrientation'; }
    }

    const orientation = new ScreenOrientation(construction);
    native.on((what) => {
        if (what !== 'reset') return;
        g.clearInterval(timer);
        timer = 0;
        orientation.onchange = null;
        for (const h of heard) orientation.removeEventListener(h.name, h.fn, h.options);
        heard = [];
    });

    g.ScreenOrientation = ScreenOrientation;
    Object.defineProperty(g.screen, 'orientation', { value: orientation, enumerable: true, configurable: true });
})();
