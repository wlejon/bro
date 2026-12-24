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
    const inner = new WeakMap();   // FontFace -> { family, style, weight, display, status, bytes, urls, loaded, settle, fail, css }

    function domException(message, name) {
        return typeof g.DOMException === 'function' ? new g.DOMException(message, name) : Object.assign(new Error(message), { name });
    }
    function of(face) {
        const s = inner.get(face);
        if (!s) throw new TypeError('not a FontFace');
        return s;
    }
    function weightOf(w) {
        const text = String(w).trim();
        const n = text === 'normal' ? 400 : text === 'bold' ? 700 : parseFloat(text);
        if (!(n >= 1 && n <= 1000)) throw domException("FontFace: weight '" + text + "' is not 1 to 1000, normal or bold", 'SyntaxError');
        return n;
    }
    const unquote = (name) => name.trim().replace(/^(["'])(.*)\1$/, '$2');

    class FontFace {
        constructor(family, source, descriptors) {
            if (arguments.length < 2) throw new TypeError('new FontFace(family, source, descriptors): a family and a source (a font file\'s bytes, or url(...)) are needed');
            const d = descriptors || {}, s = {
                family: unquote(String(family)), style: String(d.style ?? 'normal'), weight: String(d.weight ?? 'normal'),
                display: String(d.display ?? 'auto'), status: 'unloaded', bytes: null, urls: [], css: false,
            };
            weightOf(s.weight);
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
        get style() { return of(this).style; }
        get weight() { return of(this).weight; }
        get display() { return of(this).display; }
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
        s.registered = hooks.add(s.family, weightOf(s.weight), s.style !== 'normal', s.bytes);
        s.bytes = null;   // the engine has them
    }
    /** A @font-face rule's face. */
    function cssFace(f) {
        const face = Object.create(FontFace.prototype), loaded = f.loaded ? Promise.resolve(face)
            : Promise.reject(domException("@font-face '" + f.family + "': no source of it could be loaded", 'NetworkError'));
        loaded.catch(() => {});
        inner.set(face, { family: f.family, style: f.italic ? 'italic' : 'normal', weight: String(f.weight), display: 'auto', status: f.loaded ? 'loaded' : 'error', loaded, css: true });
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
            const key = [f.family, f.weight, f.italic, f.loaded].join('\n'), face = s.css.get(key) ?? cssFace(f);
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
            if (of(face).registered) throw domException("document.fonts.delete: '" + face.family + "' is in use; a loaded face stays until the page is loaded again. Give the next one another family name", 'NotSupportedError');
            of(face).sets = of(face).sets.filter((s) => s !== this);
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
