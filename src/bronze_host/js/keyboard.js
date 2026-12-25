// navigator.keyboard: getLayoutMap(), which character each writing key types
// in the active keyboard layout, over navigator.__keyboardLayout()
// (host_navigator.cpp), which this takes off navigator. See docs/events-api.js.
//
// Compiled by bronze at build time (bro_compile_js in ../CMakeLists.txt) and
// entered from installKeyboardModule() (host_js_modules.cpp).
(function () {
    'use strict';

    const g = globalThis;
    const nav = g.navigator;
    const layout = nav ? nav.__keyboardLayout : undefined;
    if (typeof layout !== 'function') return;
    delete nav.__keyboardLayout;

    const maps = new WeakMap();  // KeyboardLayoutMap -> Map(code -> character)
    let making = false;          // the constructors run for this file alone

    function mapOf(self) {
        const map = maps.get(self);
        if (!map) throw new TypeError('Illegal invocation');
        return map;
    }

    class KeyboardLayoutMap {
        constructor() {
            if (!making) throw new TypeError('Illegal constructor');
        }
        get size() { return mapOf(this).size; }
        get(code) { return mapOf(this).get(String(code)); }
        has(code) { return mapOf(this).has(String(code)); }
        keys() { return mapOf(this).keys(); }
        values() { return mapOf(this).values(); }
        entries() { return mapOf(this).entries(); }
        forEach(callback, thisArg) {
            if (typeof callback !== 'function') throw new TypeError('KeyboardLayoutMap.forEach: not a function');
            mapOf(this).forEach((character, code) => { callback.call(thisArg, character, code, this); });
        }
    }
    Object.defineProperty(KeyboardLayoutMap.prototype, Symbol.iterator, {
        value: KeyboardLayoutMap.prototype.entries, writable: true, enumerable: false, configurable: true,
    });

    class Keyboard {
        constructor() {
            if (!making) throw new TypeError('Illegal constructor');
        }
        async getLayoutMap() {
            const flat = layout();
            const map = new Map();
            for (let i = 0; i + 1 < flat.length; i += 2) map.set(flat[i], flat[i + 1]);
            making = true;
            const answer = new KeyboardLayoutMap();
            making = false;
            maps.set(answer, map);
            return answer;
        }
    }

    for (const C of [Keyboard, KeyboardLayoutMap]) {
        Object.defineProperty(C.prototype, Symbol.toStringTag, { value: C.name, configurable: true });
        Object.defineProperty(g, C.name, { value: C, writable: true, enumerable: false, configurable: true });
    }
    making = true;
    nav.keyboard = new Keyboard();
    making = false;
})();
