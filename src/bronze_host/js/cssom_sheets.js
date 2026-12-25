// The CSSOM's sheets: document.styleSheets, StyleSheetList, CSSStyleSheet (a
// <style>'s or <link>'s `sheet`, an @import's, and constructable sheets with
// replace / replaceSync) and adoptedStyleSheets on Document and ShadowRoot.
// Runs after js/cssom_text.js, js/cssom_style.js and js/cssom_rules.js.
//
// The sheets are the document's (dom/document_cssom.cpp): a sheet object reads
// its element's CSS text through `__bro_cssom` (host_cssom_hooks.cpp), and every
// change made through the CSSOM (insertRule, deleteRule, a rule's selectorText
// or style, replaceSync, disabled, adoptedStyleSheets) writes the sheet's text
// back, which rebuilds the cascade, so the page restyles. A <style> element's
// own text is left as it was, as in a browser; when that text is changed the
// element has a new sheet, and the old one belongs to nothing.
(function () {
    'use strict';

    const g = globalThis;
    const hooks = __bro_cssom;
    const R = hooks.rules;
    const domException = hooks.style.domException;
    const MediaList = hooks.style.MediaList;

    function resolved(url, base) {
        try {
            return new g.URL(url, base || g.document.baseURI).href;
        } catch (e) {
            return url;
        }
    }

    // The scopes adopting each constructed sheet (null for the document).
    const adopters = new Map();   // sheet -> Set of scopes
    const adoptedOf = new Map();  // scope (null | ShadowRoot) -> array of sheets

    class StyleSheet {
        get type() { return 'text/css'; }
        // The element, while this is still the sheet it has.
        get ownerNode() { return this._isOwned() ? this._owner : null; }
        get parentStyleSheet() { return this._ownerRule ? this._ownerRule._sheet : null; }
        get href() {
            if (this._importHref !== undefined) return this._importHref;
            const o = this._owner;
            return o && o.localName === 'link' ? resolved(o.getAttribute('href') || '') : null;
        }
        get title() { return (this._owner && this._owner.getAttribute('title')) || null; }
        get media() {
            if (!this._media) this._media = new MediaList(this._owner ? this._owner.getAttribute('media') : '', () => this._mediaChanged());
            return this._media;
        }
        set media(v) { this.media.mediaText = v; }
        get disabled() { return this._isOwned() ? hooks.sheetDisabled(this._owner) : !!this._disabled; }
        set disabled(v) {
            this._disabled = !!v;
            if (this._isOwned()) hooks.setSheetDisabled(this._owner, !!v);
            else if (this._ownerRule) this._ownerRule._changed();
            else this._pushAdopters();
        }
    }

    class CSSStyleSheet extends StyleSheet {
        constructor(options) {
            super();
            const o = options === undefined || options === null ? {} : options;
            if (o.baseURL !== undefined) {
                try {
                    new g.URL(String(o.baseURL), g.document.baseURI);
                } catch (e) {
                    throw domException("Failed to construct 'CSSStyleSheet': Constructed style sheets must have a valid base URL.",
                                       'NotAllowedError');
                }
            }
            this._start([]);
            this._constructed = true;
            this._disabled = !!o.disabled;
            const m = o.media;
            this._media = new MediaList(m === undefined || m === null ? '' : typeof m === 'object' ? m.mediaText : m,
                                        () => this._mediaChanged());
        }
        _start(rules) {
            this._owner = null;
            this._ownerRule = null;
            this._constructed = false;
            this._ns = [];
            this._rules = rules;
            this._list = new R.CSSRuleList(rules);
            this._unread = null;  // text whose rules nobody has asked for yet
            this._source = this._importHref = this._base = this._media = undefined;
            this._disabled = this._edited = this._replacing = false;
            hooks.style.hideFields(this);
        }
        // An element's sheet, of the text the document has for it.
        static _forElement(el, text) {
            const s = Object.create(CSSStyleSheet.prototype);
            s._start([]);
            s._owner = el;
            s._source = s._unread = text;
            return s;
        }
        // The sheet an @import names; `base` is what its own imports are against.
        static _forImport(rule, href, text, base) {
            const s = Object.create(CSSStyleSheet.prototype);
            s._start([]);
            s._ownerRule = rule;
            s._importHref = href;
            s._base = base;
            s._unread = text;
            s._media = rule.media;
            return s;
        }
        // Whether the document still has this sheet for its element.
        _isOwned() {
            return !!this._owner && hooks.hasSheet(this._owner) && hooks.sheetText(this._owner) === this._source;
        }
        _leaveRule() { this._ownerRule = null; }
        _read() {
            if (this._unread === null) return;
            const text = this._unread;
            this._unread = null;
            for (const r of R.parseSheet(text, this)) this._rules.push(r);
        }
        _serialize() {
            this._read();
            return this._rules.map((r) => r._engineText()).join('\n');
        }
        // The rules were changed by a script.
        _commit() {
            this._edited = true;
            if (this._owner) {
                if (!this._isOwned()) return;
                this._source = this._serialize();
                hooks.setSheetText(this._owner, this._source);
            } else if (this._ownerRule) {
                this._ownerRule._changed();
            } else {
                this._pushAdopters();
            }
        }
        _mediaChanged() {
            if (this._owner) {
                if (this._isOwned()) hooks.setSheetMedia(this._owner, this._media.mediaText);
            } else {
                this._pushAdopters();
            }
        }
        _pushAdopters() {
            const scopes = adopters.get(this);
            if (scopes) for (const scope of scopes) pushAdopted(scope);
        }
        _modifiable(method) {
            if (this._replacing)
                throw domException("Failed to execute '" + method + "' on 'CSSStyleSheet': Can't modify a sheet while replace() is running.",
                                   'NotAllowedError');
            this._read();
        }
        get ownerRule() { return this._ownerRule; }
        get cssRules() { this._read(); return this._list; }
        get rules() { return this.cssRules; }
        insertRule(text, index) {
            if (arguments.length === 0) throw R.missing('insertRule', null);
            this._modifiable('insertRule');
            return R.insertInto(this._rules, this, null, text, index);
        }
        deleteRule(index) {
            if (arguments.length === 0) throw R.missing('deleteRule', null);
            this._modifiable('deleteRule');
            R.deleteFrom(this._rules, index, null);
            this._commit();
        }
        addRule(selector, style, index) {
            this._read();
            if (index === undefined) index = this._rules.length;
            this.insertRule(String(selector) + ' { ' + (style === undefined ? '' : String(style)) + ' }', index);
            return -1;
        }
        removeRule(index) { this.deleteRule(index === undefined ? 0 : index); }
        // @import is not allowed in a constructed sheet: dropped.
        _replaceRules(text) {
            this._unread = null;
            for (const r of this._rules) r._detach();
            this._rules.length = 0;
            for (const r of R.parseSheet(text, this)) if (!(r instanceof R.CSSImportRule)) this._rules.push(r);
            this._commit();
        }
        _refusal(method) {
            if (this._constructed && !this._replacing) return null;
            return domException("Failed to execute '" + method + "' on 'CSSStyleSheet': Can't call " + method +
                                (this._constructed ? ' while replace() is running.' : ' on non-constructed CSSStyleSheets.'),
                                'NotAllowedError');
        }
        replaceSync(text) {
            const refusal = this._refusal('replaceSync');
            if (refusal) throw refusal;
            this._replaceRules(String(text));
        }
        replace(text) {
            const refusal = this._refusal('replace');
            if (refusal) return Promise.reject(refusal);
            text = String(text);
            this._replacing = true;
            return Promise.resolve().then(() => {
                this._replacing = false;
                this._replaceRules(text);
                return this;
            });
        }
    }

    // CSSImportRule.styleSheet: null where its supports() does not hold.
    R.importedSheet = function (rule) {
        const parent = rule._sheet;
        if (!parent || (rule.supportsText !== null && !g.CSS.supports('(' + rule.supportsText + ')'))) return null;
        const base = parent._owner ? hooks.sheetBase(parent._owner) : parent._base || '';
        const read = hooks.importedSheet(rule.href, base);
        return read && CSSStyleSheet._forImport(rule, resolved(rule.href, parent.href), read[0], read[1]);
    };

    // --- adoptedStyleSheets ------------------------------------------------------

    function pushAdopted(scope) {
        const texts = [];
        for (const s of adoptedOf.get(scope) || []) {
            if (s._disabled) continue;
            const media = s.media.mediaText;
            const text = s._serialize();
            texts.push(media ? '@media ' + media + ' {\n' + text + '\n}' : text);
        }
        hooks.setAdopted(scope, texts);
    }

    function setAdopted(scope, value) {
        if (value === null || value === undefined || typeof value[Symbol.iterator] !== 'function')
            throw new TypeError("Failed to set the 'adoptedStyleSheets' property: The provided value cannot be converted to a sequence.");
        const list = Array.from(value);
        for (const s of list) {
            if (!(s instanceof CSSStyleSheet))
                throw new TypeError("Failed to set the 'adoptedStyleSheets' property: Failed to convert value to 'CSSStyleSheet'.");
            if (!s._constructed)
                throw domException("Failed to set the 'adoptedStyleSheets' property: Can't adopt non-constructed stylesheets.", 'NotAllowedError');
        }
        for (const s of adoptedOf.get(scope) || []) {
            const set = adopters.get(s);
            if (set) set.delete(scope);
        }
        for (const s of list) {
            let set = adopters.get(s);
            if (!set) adopters.set(s, set = new Set());
            set.add(scope);
        }
        const kept = adoptedOf.get(scope);
        if (kept) { kept.length = 0; for (const s of list) kept.push(s); }
        else adoptedOf.set(scope, list);
        pushAdopted(scope);
    }

    // An ObservableArray, as Chromium has it: push(), splice() and index
    // writes on the array adopt as assignment does.
    const adoptedViews = new Map();   // scope -> proxy over adoptedOf(scope)
    function getAdopted(scope) {
        let view = adoptedViews.get(scope);
        if (view) return view;
        if (!adoptedOf.get(scope)) adoptedOf.set(scope, []);
        const repush = () => setAdopted(scope, adoptedOf.get(scope).filter((x) => x !== undefined));
        view = new Proxy([], {
            get(_, key) {
                const list = adoptedOf.get(scope);
                const v = Reflect.get(list, key);
                return typeof v === 'function' ? v.bind(view) : v;
            },
            set(_, key, value) {
                const list = adoptedOf.get(scope);
                if (typeof key === 'string' && /^\d+$/.test(key) &&
                    (!(value instanceof CSSStyleSheet) || !value._constructed))
                    throw domException("Failed to set an indexed property on 'ObservableArray<CSSStyleSheet>': Can't adopt non-constructed stylesheets.", 'NotAllowedError');
                list[key] = value;
                repush();
                return true;
            },
            deleteProperty(_, key) { delete adoptedOf.get(scope)[key]; repush(); return true; },
            has(_, key) { return key in adoptedOf.get(scope); },
            ownKeys() { return Reflect.ownKeys(adoptedOf.get(scope)); },
            getOwnPropertyDescriptor(_, key) {
                const d = Reflect.getOwnPropertyDescriptor(adoptedOf.get(scope), key);
                if (d) d.configurable = true;
                return d;
            },
        });
        adoptedViews.set(scope, view);
        return view;
    }

    // --- The sheets of a tree --------------------------------------------------

    const elementSheets = new WeakMap();
    function sheetOf(el) {
        if (!hooks.hasSheet(el)) return null;
        const text = hooks.sheetText(el);
        let s = elementSheets.get(el);
        if (!s || s._source !== text) elementSheets.set(el, s = CSSStyleSheet._forElement(el, text));
        return s;
    }

    // Always the sheets there are now.
    class StyleSheetList {
        constructor(root) {
            this._root = root;
            hooks.style.hideFields(this);
            return new Proxy(this, {
                get(target, key, receiver) {
                    if (typeof key === 'string' && /^\d+$/.test(key)) return target._sheets()[Number(key)];
                    return Reflect.get(target, key, receiver);
                },
                has(target, key) {
                    return typeof key === 'string' && /^\d+$/.test(key) ? Number(key) < target.length : Reflect.has(target, key);
                },
            });
        }
        _sheets() { return Array.from(this._root.querySelectorAll('style, link'), sheetOf).filter((s) => s !== null); }
        get length() { return this._sheets().length; }
        item(i) { return this._sheets()[i] || null; }
        [Symbol.iterator]() { return this._sheets()[Symbol.iterator](); }
    }

    const lists = new WeakMap();
    function sheetsUnder(root) {
        let list = lists.get(root);
        if (!list) lists.set(root, list = new StyleSheetList(root));
        return list;
    }

    function accessor(proto, name, get, set) {
        if (!proto) return;
        Object.defineProperty(proto, name, { get: get, set: set, configurable: true, enumerable: true });
    }

    const docProto = g.Document && g.Document.prototype;
    accessor(docProto, 'styleSheets', function () { return sheetsUnder(this); });
    accessor(docProto, 'adoptedStyleSheets', function () { return getAdopted(null); },
             function (v) { setAdopted(null, v); });
    const srProto = g.ShadowRoot && g.ShadowRoot.prototype;
    accessor(srProto, 'styleSheets', function () { return sheetsUnder(this); });
    accessor(srProto, 'adoptedStyleSheets', function () { return getAdopted(this); },
             function (v) { setAdopted(this, v); });
    for (const iface of ['HTMLStyleElement', 'HTMLLinkElement', 'SVGStyleElement']) {
        const C = g[iface];
        accessor(C && C.prototype, 'sheet', function () { return sheetOf(this); });
        // (A <link>'s is its attribute.)
        if (iface !== 'HTMLLinkElement')
            accessor(C && C.prototype, 'disabled', function () { const s = sheetOf(this); return !!s && s.disabled; },
                     function (v) { const s = sheetOf(this); if (s) s.disabled = v; });
    }

    g.CSSStyleSheet = CSSStyleSheet;
    g.StyleSheet = StyleSheet;
    g.StyleSheetList = StyleSheetList;
})();
