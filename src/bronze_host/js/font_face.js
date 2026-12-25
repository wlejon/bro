// CSS Font Loading, as JavaScript: FontFace and FontFaceSet (document.fonts),
// over `__bro_fonts` (host_font_face_set.cpp). docs/cssom-api.js has the page.
//
// The sheets' @font-face faces are loaded by the engine in the style pass that
// first sees their rule, so the set reads them from it and they are settled
// whenever a script asks. A FontFace a script made is settled by its bytes at
// once, or by load() when its source is a url().
(function () {
    'use strict';

    const g = globalThis;
    const hooks = __bro_fonts;
    const inner = new WeakMap();   // FontFace -> { family, DESCRIPTORS' names, status, bytes, urls, loaded, settle, fail, css }

    function domException(message, name) {
        return typeof g.DOMException === 'function' ? new g.DOMException(message, name) : Object.assign(new Error(message), { name });
    }
    function of(face) {
        const s = inner.get(face);
        if (!s) throw new TypeError('not a FontFace');
        return s;
    }
    /** What a FontFace says of itself: its name in CSS, and what it is unless said. */
    const DESCRIPTORS = {
        style: ['font-style', 'normal'], weight: ['font-weight', 'normal'], stretch: ['font-stretch', 'normal'],
        unicodeRange: ['unicode-range', 'U+0-10FFFF'], featureSettings: ['font-feature-settings', 'normal'],
        variationSettings: ['font-variation-settings', 'normal'], display: ['font-display', 'auto'],
        ascentOverride: ['ascent-override', 'normal'], descentOverride: ['descent-override', 'normal'],
        lineGapOverride: ['line-gap-override', 'normal'], sizeAdjust: ['size-adjust', '100%'],
    };
    function descriptor(name, given) {
        const css = DESCRIPTORS[name][0], text = String(given).trim();
        const value = hooks.descriptor(css, text);
        if (value === undefined) throw domException("FontFace: '" + text + "' is no " + css, 'SyntaxError');
        return value;
    }
    const unquote = (name) => name.trim().replace(/^(["'])(.*)\1$/, '$2');

    class FontFace {
        constructor(family, source, descriptors) {
            if (arguments.length < 2) throw new TypeError('new FontFace(family, source, descriptors): a family and a source (a font file\'s bytes, or url(...)) are needed');
            const d = descriptors || {}, s = {
                family: unquote(String(family)), status: 'unloaded', bytes: null, urls: [], css: false,
            };
            for (const name in DESCRIPTORS) s[name] = d[name] === undefined ? DESCRIPTORS[name][1] : descriptor(name, d[name]);
            s.loaded = new Promise((settle, fail) => { s.settle = settle; s.fail = fail; });
            s.loaded.catch(() => {});   // a page that never looks is not told of an unhandled rejection
            inner.set(this, s);
            if (source instanceof ArrayBuffer || ArrayBuffer.isView(source)) {
                // Its own copy: the page may write over the buffer.
                take(this, s, source instanceof ArrayBuffer ? source.slice(0) : source.buffer.slice(source.byteOffset, source.byteOffset + source.byteLength));
                return;
            }
            const url = /url\(\s*(?:"([^"]*)"|'([^']*)'|([^)\s]*))\s*\)/g, text = String(source);
            for (let m = url.exec(text); m; m = url.exec(text)) s.urls.push(m[1] ?? m[2] ?? m[3]);
            if (!s.urls.length) throw domException("FontFace: source '" + text.slice(0, 60) + "' is not a font file's bytes and names no url(...)", 'SyntaxError');
        }
        get family() { return of(this).family; }
        set family(name) { change(this, 'family', unquote(String(name))); }
        get status() { return of(this).status; }
        get loaded() { return of(this).loaded; }
        load() {
            const s = of(this);
            if (s.status === 'unloaded') {
                s.status = 'loading';
                (async () => {
                    let why = '';
                    for (const url of s.urls) {
                        try {
                            const r = await g.fetch(url);
                            if (!r.ok) { why = url + ' answered ' + r.status; continue; }
                            const bytes = await r.arrayBuffer();
                            if (hooks.readable(bytes)) { take(this, s, bytes); return; }
                            why = url + ' is not a font file';
                        } catch (e) { why = url + ': ' + ((e && e.message) || e); }
                    }
                    s.status = 'error';
                    s.fail(domException("FontFace '" + s.family + "': " + why, 'NetworkError'));
                })();
            }
            return s.loaded;
        }
    }

    for (const name in DESCRIPTORS) {
        Object.defineProperty(FontFace.prototype, name, {
            get() { return of(this)[name]; },
            set(value) { change(this, name, descriptor(name, value)); },
            enumerable: true, configurable: true,
        });
    }
    /** What is drawn follows what a script's face says of itself; a rule's own is not to be changed here. */
    function change(face, name, value) {
        const s = of(face);
        if (s.css) throw domException("FontFace: '" + s.family + "' is a @font-face rule's: change the rule", 'InvalidModificationError');
        s[name] = value;
        if (!s.registered) return;
        hooks.remove(s.registered);
        s.registered = 0;
        register(null, s);
    }

    function take(face, s, bytes) {
        if (!hooks.readable(bytes)) {
            s.status = 'error';
            s.fail(domException("FontFace '" + s.family + "': the bytes are not a font file", 'SyntaxError'));
            return;
        }
        s.bytes = bytes; s.status = 'loaded'; s.settle(face);
        for (const set of s.sets ?? []) register(set, s);
    }
    function register(set, s) {
        if (s.registered) return;
        const says = Object.keys(DESCRIPTORS).map((name) => DESCRIPTORS[name][0] + ':' + s[name].replace(/\n/g, ' ')).join('\n');
        s.registered = hooks.add(s.family, says, s.bytes);
    }
    /** A @font-face rule's face. */
    function cssFace(f) {
        const face = Object.create(FontFace.prototype), loaded = f.loaded ? Promise.resolve(face)
            : Promise.reject(domException("@font-face '" + f.family + "': no source of it could be loaded", 'NetworkError'));
        loaded.catch(() => {});
        inner.set(face, { ...f, status: f.loaded ? 'loaded' : 'error', loaded, css: true });
        return face;
    }

    /** The families a CSS font value names, lower case. */
    function familiesOf(font) {
        const m = /(?:^|\s)[\d.]+(?:px|pt|em|rem|%|vh|vw|ex|ch|pc|in|cm|mm|q)(?:\s*\/\s*\S+)?\s+(.+)$/i.exec(String(font).trim());
        if (!m) throw domException("document.fonts: '" + font + "' is not a CSS font, as in '16px Inter'", 'SyntaxError');
        return m[1].split(',').map((n) => unquote(n).toLowerCase());
    }

    const sets = new WeakMap();    // FontFaceSet -> { native, own: Set, css: Map }
    function facesOf(set) {
        const s = sets.get(set), seen = new Map();
        const css = s.native.faces().map((f) => {
            // One object for a rule as long as it says the same.
            const key = JSON.stringify(f), face = s.css.get(key) ?? cssFace(f);
            seen.set(key, face);
            return face;
        });
        s.css = seen;
        return [...new Set(css), ...s.own];
    }
    class FontFaceSet extends EventTarget {
        constructor(token, native) {
            if (token !== hooks) throw new TypeError('Illegal constructor');
            super();
            sets.set(this, { native, own: new Set(), css: new Map() });
        }
        get status() { return [...sets.get(this).own].some((f) => f.status === 'loading') ? 'loading' : 'loaded'; }
        get size() { return facesOf(this).length; }
        /** Resolves to the set once nothing in it is loading. */
        get ready() { return Promise.allSettled([...sets.get(this).own].filter((f) => f.status === 'loading').map((f) => f.loaded)).then(() => this); }
        add(face) {
            const s = of(face), mine = sets.get(this).own;
            if (s.css) throw domException("document.fonts.add: '" + s.family + "' is a @font-face rule's, and is in the set already", 'InvalidModificationError');
            if (mine.has(face)) return this;
            mine.add(face);
            (s.sets ??= []).push(this);
            if (s.status === 'loaded') register(this, s);
            return this;
        }
        delete(face) {
            const mine = sets.get(this).own;
            if (!mine.has(face)) return false;
            const s = of(face);
            s.sets = s.sets.filter((set) => set !== this);
            if (s.registered && !s.sets.length) { hooks.remove(s.registered); s.registered = 0; }
            return mine.delete(face);
        }
        clear() { for (const f of [...sets.get(this).own]) this.delete(f); }
        has(face) { return facesOf(this).includes(face); }
        /** False when a face of a family the font names is not loaded; a family with no face here is the system's. */
        check(font) {
            const want = familiesOf(font);
            return facesOf(this).every((f) => !want.includes(f.family.toLowerCase()) || f.status === 'loaded');
        }
        load(font) {
            let want;
            try { want = familiesOf(font); } catch (e) { return Promise.reject(e); }
            return Promise.all(facesOf(this).filter((f) => want.includes(f.family.toLowerCase())).map((f) => (of(f).css ? f.loaded : f.load())));
        }
        forEach(fn, self) { for (const f of facesOf(this)) fn.call(self, f, f, this); }
        values() { return facesOf(this)[Symbol.iterator](); }
        keys() { return this.values(); }
        entries() { return facesOf(this).map((f) => [f, f])[Symbol.iterator](); }
        [Symbol.iterator]() { return this.values(); }
    }

    hooks.makeSet = (native) => new FontFaceSet(hooks, native);
    g.FontFace = FontFace;
    g.FontFaceSet = FontFaceSet;
})();
