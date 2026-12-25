// The async Clipboard API's item half: `ClipboardItem`, and
// `navigator.clipboard.write(items)` / `read()` over it. readText/writeText
// are host_navigator.cpp's own; this module adds the two that carry more than
// one representation, built on the synchronous primitives that file puts on
// the same object:
//
//   __writeItems(types, buffers)  replace the clipboard with every
//                                 representation of one item at once
//                                 (platform::Clipboard::setData); false when
//                                 the OS refused the write
//   __readItems()                 [type, ArrayBuffer, type, ArrayBuffer, ...]:
//                                 "text/plain" when there is text, "text/html"
//                                 when there is markup (as it was put there;
//                                 read() sanitizes it), "image/png" when there
//                                 is an image (any format the OS holds it in,
//                                 re-encoded as PNG)
//
// Types are "text/plain", "text/html" and "image/png".
// One item per write, as in every browser; a second is NotAllowedError.
// See docs/clipboard-api.js.
//
// HOW IT IS SHIPPED. Compiled by bronze at build time (bro_compile_js in
// ../CMakeLists.txt, against js/module.globals) and entered from
// installClipboardModule() (host_js_modules.cpp) after brokit's installers,
// so `Blob` and `DOMException` are on globalThis; the installer lifts
// `ClipboardItem` into the host-global registry.
(function () {
    'use strict';

    const g = globalThis;
    const nav = g.navigator;
    const clip = nav ? nav.clipboard : undefined;
    if (!clip || typeof clip.__writeItems !== 'function') return;

    const SUPPORTED = ['text/plain', 'text/html', 'image/png'];

    // A MIME type, or a page's own format: "web " and one.
    const MIME = /^(web )?[!#$%&'*+.^_`|~0-9A-Za-z-]+\/[!#$%&'*+.^_`|~0-9A-Za-z-]+[ \t]*(;.*)?$/;

    // Markup from the clipboard as a page may put it in itself: parsed where
    // nothing loads or runs, without its scripts, handlers and what fetches a
    // resource for the whole document. Markup can come out of a second parse as
    // something else, so it is gone through again until it comes out as it went
    // in; what never does is given as its text.
    const PASTED = { sanitizer: { comments: false, removeElements: ['base', 'link', 'meta'] } };
    function sanitized(html) {
        const holder = g.document.implementation.createHTMLDocument('').createElement('div');
        for (let i = 0; i < 8; ++i) {
            holder.setHTML(html, PASTED);
            const out = holder.innerHTML;
            if (out === html) return out;
            html = out;
        }
        holder.textContent = holder.textContent;
        return holder.innerHTML;
    }

    const decode = (buffer) => new g.TextDecoder().decode(buffer);

    function domError(name, message) {
        const D = g.DOMException;
        if (typeof D === 'function') return new D(message, name);
        const e = new Error(message);
        e.name = name;
        return e;
    }

    function isBlob(v) {
        return typeof g.Blob === 'function' && v instanceof g.Blob;
    }

    // What a representation resolves to, as a Blob of `type`.
    function toBlob(value, type) {
        if (isBlob(value)) return value;
        if (typeof value === 'string') return new g.Blob([value], { type: type });
        throw new TypeError("ClipboardItem: the value for '" + type +
                            "' is not a Blob or a string");
    }

    const state = new WeakMap();  // item -> { map: Map(type -> value), types, style }

    class ClipboardItem {
        constructor(items, options) {
            if (items === null || typeof items !== 'object') {
                throw new TypeError("Failed to construct 'ClipboardItem': " +
                                    'the items argument must be an object');
            }
            const keys = Object.keys(items);
            if (keys.length === 0) {
                throw new TypeError("Failed to construct 'ClipboardItem': " +
                                    'Empty dictionary argument');
            }
            for (const k of keys) {
                if (!MIME.test(k)) {
                    throw new TypeError("Failed to construct 'ClipboardItem': '" + k + "' is not a MIME type");
                }
            }
            const map = new Map();
            for (const k of keys) map.set(k, items[k]);
            let style = 'unspecified';
            if (options && (options.presentationStyle === 'inline' ||
                            options.presentationStyle === 'attachment')) {
                style = options.presentationStyle;
            }
            state.set(this, { map: map, types: Object.freeze(keys.slice()), style: style });
        }

        get types() {
            const s = state.get(this);
            return s ? s.types : Object.freeze([]);
        }

        get presentationStyle() {
            const s = state.get(this);
            return s ? s.style : 'unspecified';
        }

        getType(type) {
            const s = state.get(this);
            const t = String(type);
            if (!MIME.test(t)) {
                return Promise.reject(new TypeError(
                    "Failed to execute 'getType' on 'ClipboardItem': '" + t + "' is not a MIME type"));
            }
            if (!s || !s.map.has(t)) {
                return Promise.reject(domError('NotFoundError',
                    "Failed to execute 'getType' on 'ClipboardItem': The type '" +
                    t + "' was not found"));
            }
            return Promise.resolve(s.map.get(t)).then((v) => toBlob(v, t));
        }

        static supports(type) {
            return SUPPORTED.indexOf(String(type)) !== -1;
        }
    }
    Object.defineProperty(ClipboardItem.prototype, Symbol.toStringTag, {
        value: 'ClipboardItem', configurable: true,
    });

    const PNG_SIGNATURE = [0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A];
    function isPng(buffer) {
        const b = new Uint8Array(buffer);
        if (b.length < 8) return false;
        for (let i = 0; i < 8; ++i) if (b[i] !== PNG_SIGNATURE[i]) return false;
        return true;
    }

    // Every representation is gathered, in order, then written in one go.
    async function write(data) {
        if (data === null || data === undefined || typeof data[Symbol.iterator] !== 'function') {
            throw new TypeError("Failed to execute 'write' on 'Clipboard': " +
                                'the argument is not a sequence of ClipboardItem');
        }
        const list = Array.from(data);
        if (list.length > 1) {
            throw domError('NotAllowedError', 'Support for multiple ClipboardItems is not implemented.');
        }
        const types = [];
        const buffers = [];
        if (list.length === 1) {
            const item = list[0];
            if (!(item instanceof ClipboardItem)) {
                throw new TypeError("Failed to execute 'write' on 'Clipboard': " +
                                    'the item is not a ClipboardItem');
            }
            for (const t of item.types) {
                if (!ClipboardItem.supports(t)) {
                    throw domError('NotAllowedError', 'Type ' + t + ' not supported on write.');
                }
            }
            for (const t of item.types) {
                const blob = await item.getType(t);
                let buffer = await blob.arrayBuffer();
                // (UTF-8 from here on, whatever it was.)
                if (t === 'text/html') buffer = new g.TextEncoder().encode(decode(buffer)).buffer;
                if (t === 'image/png' && !isPng(buffer)) {
                    throw domError('DataError', 'The image/png representation is not a PNG.');
                }
                types.push(t);
                buffers.push(buffer);
            }
        }
        if (!clip.__writeItems(types, buffers)) {
            throw domError('NotAllowedError', 'clipboard write failed');
        }
    }

    // `options.unsanitized`: ['text/html'] for the markup as it was put there.
    async function read(options) {
        const raw = options === undefined || options === null ? undefined : options.unsanitized;
        let asIs = false;
        if (raw !== undefined) {
            if (raw === null || typeof raw !== 'object' || typeof raw[Symbol.iterator] !== 'function') {
                throw new TypeError("Failed to execute 'read' on 'Clipboard': unsanitized is not a sequence");
            }
            for (const t of raw) {
                if (String(t) !== 'text/html') {
                    throw domError('NotAllowedError', 'The unsanitized type ' + t + ' is not supported.');
                }
                asIs = true;
            }
        }
        const flat = clip.__readItems();
        const items = {};
        let n = 0;
        for (let i = 0; i + 1 < flat.length; i += 2) {
            const html = flat[i] === 'text/html' && !asIs;
            items[flat[i]] = new g.Blob([html ? sanitized(decode(flat[i + 1])) : flat[i + 1]], { type: flat[i] });
            ++n;
        }
        return n ? [new ClipboardItem(items)] : [];
    }

    for (const [name, fn] of [['write', write], ['read', read]]) {
        Object.defineProperty(clip, name, {
            value: fn, writable: true, enumerable: true, configurable: true,
        });
    }
    g.ClipboardItem = ClipboardItem;
})();
