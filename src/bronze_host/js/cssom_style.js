// The declaration blocks and media lists of the CSSOM's rules, and the reader
// of rule and declaration lists both are made from: `__bro_cssom.style`, for
// js/cssom_rules.js and js/cssom_sheets.js, which run after this.
//
// What a declaration may say, and how its value is written back, is
// htmlayout's to know (host_cssom_hooks.cpp: declaration, canonical, expand).
(function () {
    'use strict';

    const g = globalThis;
    const hooks = __bro_cssom;
    const T = hooks.text;
    const collapse = T.collapse;

    function domException(message, name) {
        const D = g.DOMException;
        if (typeof D === 'function') return new D(message, name);
        const e = new Error(message);
        e.name = name;
        return e;
    }

    // An object's own fields out of sight of Object.keys and JSON, as a
    // platform object, all of whose members are its prototype's, has none.
    function hideFields(o) {
        for (const k of Object.keys(o))
            Object.defineProperty(o, k, { value: o[k], writable: true, enumerable: false, configurable: true });
        return o;
    }

    // --- Reading -------------------------------------------------------------

    // Index past a comment or string starting at i, or i when there is none.
    function skipQuotedOrComment(text, i) {
        const c = text[i];
        if (c === '/' && text[i + 1] === '*') {
            const end = text.indexOf('*/', i + 2);
            return end < 0 ? text.length : end + 2;
        }
        if (c === '"' || c === "'") {
            let j = i + 1;
            while (j < text.length && text[j] !== c) {
                if (text[j] === '\\') j++;
                j++;
            }
            return Math.min(j + 1, text.length);
        }
        return i;
    }

    function stripComments(text) {
        if (text.indexOf('/*') < 0) return text;
        let out = '';
        let i = 0;
        while (i < text.length) {
            const j = skipQuotedOrComment(text, i);
            if (j === i) { out += text[i++]; continue; }
            if (text[i] !== '/') out += text.slice(i, j);
            i = j;
        }
        return out;
    }

    // The block whose '{' is at i: [the index past it, the end of its inside].
    function blockEnd(text, i) {
        let depth = 0;
        const n = text.length;
        while (i < n) {
            const j = skipQuotedOrComment(text, i);
            if (j !== i) { i = j; continue; }
            const c = text[i];
            if (c === '\\') { i += 2; continue; }
            if (c === '{') depth++;
            else if (c === '}' && --depth === 0) return [i + 1, i];
            i++;
        }
        return [n, n];
    }

    // The parts of a sheet, or (`block`) of what stands in a rule's braces:
    // {decl} for a declaration, {prelude, body} for a rule, whose body is null
    // for an at-rule without one and for text that breaks off.
    function scan(text, block) {
        const out = [];
        const n = text.length;
        let i = 0;
        let start = 0;
        let paren = 0;
        const piece = (end) => stripComments(text.slice(start, end)).trim();
        while (i < n) {
            const j = skipQuotedOrComment(text, i);
            if (j !== i) { i = j; continue; }
            const c = text[i];
            if (c === '\\') { i += 2; continue; }
            if (c === '(' || c === '[') {
                paren++;
            } else if (c === ')' || c === ']') {
                paren = Math.max(0, paren - 1);
            } else if (c === ';' && paren === 0) {
                const p = piece(i);
                if (block || p === '' || p[0] === '@') {
                    if (p[0] === '@') out.push({ prelude: p, body: null });
                    else if (p) out.push({ decl: p });
                    start = ++i;
                    continue;
                }
            } else if (c === '{') {
                let p = piece(i);
                const end = blockEnd(text, i);
                if (block && /^--[^\s:]*\s*:/.test(p)) { i = end[0]; continue; }  // in a custom property's value
                if (!block) p = p.replace(/^(?:(?:<!--|-->)\s*)+/, '');
                out.push({ prelude: p, body: text.slice(i + 1, end[1]) });
                start = i = end[0];
                paren = 0;
                continue;
            }
            i++;
        }
        const rest = piece(n);
        if (rest && !(!block && /^(?:<!--|-->|\s)+$/.test(rest)))
            out.push(rest[0] === '@' || !block ? { prelude: rest, body: null } : { decl: rest });
        return out;
    }

    // --- Declarations ----------------------------------------------------------

    const pageSizes = /^(?:auto|portrait|landscape|(?:a[345]|b[45]|jis-b[45]|letter|legal|ledger)(?: (?:portrait|landscape))?|(?:portrait|landscape) (?:a[345]|b[45]|jis-b[45]|letter|legal|ledger)|(?:0|\d*\.?\d+(?:px|cm|mm|q|in|pt|pc|em|rem|ex|ch|vw|vh))(?: (?:0|\d*\.?\d+(?:px|cm|mm|q|in|pt|pc|em|rem|ex|ch|vw|vh)))?)$/;

    // The value of `name` as it is kept, or null when a block of that kind has
    // no such declaration. Kinds: 'style', 'keyframe', 'page', 'descriptors'
    // (of an at-rule that takes no properties: whatever is written).
    function acceptedValue(kind, name, value) {
        if (name.startsWith('--')) return value;
        if (value === '' || /!/.test(value.replace(/"(?:[^"\\]|\\.)*"|'(?:[^'\\]|\\.)*'/g, ''))) return null;
        if (kind === 'descriptors') return hooks.canonical(name, value);
        if (kind === 'page' && name === 'size') {
            const size = collapse(value).toLowerCase();
            return pageSizes.test(size) ? size : null;
        }
        if (kind === 'page' && name === 'page-orientation')
            return /^(?:upright|rotate-left|rotate-right)$/i.test(value) ? value.toLowerCase() : null;
        if (kind === 'keyframe' && /^animation(?:-|$)/.test(name) && !/^animation-(?:timing-function|composition)$/.test(name))
            return null;
        return hooks.declaration(name, value);
    }

    // `name: value [!important]`, or null.
    function readDeclaration(raw, kind) {
        const id = T.identAt(raw, 0);
        if (!id) return null;
        const rest = /^\s*:([\s\S]*)$/.exec(raw.slice(id[1]));
        if (!rest) return null;
        let value = rest[1].trim();
        const bang = /!\s*important$/i.exec(value);
        if (bang) value = value.slice(0, bang.index).trim();
        if (bang && (kind === 'keyframe' || kind === 'descriptors')) return null;
        const name = id[0].startsWith('--') ? id[0] : id[0].toLowerCase();
        const kept = acceptedValue(kind, name, value);
        return kept === null ? null : { name: name, value: kept, important: !!bang };
    }

    // What a shorthand sets, as {longhand: value}; null for another property.
    const expansions = new Map();
    function expand(name, value) {
        if (name.startsWith('--')) return null;
        const key = name + ':' + value;
        let e = expansions.get(key);
        if (e === undefined) {
            const flat = hooks.expand(name, value);
            e = null;
            if (flat.length > 2 || (flat.length === 2 && flat[0] !== name)) {
                e = {};
                for (let i = 0; i < flat.length; i += 2) e[flat[i]] = flat[i + 1];
            }
            if (expansions.size > 2000) expansions.clear();
            expansions.set(key, e);
        }
        return e;
    }

    const sets = (d, name) => {
        if (d.name === name) return true;
        const e = expand(d.name, d.value);
        return !!e && name in e;
    };

    // Adds `d` to the list as a later declaration: what it overrides goes, and
    // an important one before it that is not to be overridden keeps it out.
    function addDeclaration(decls, d) {
        const wide = expand(d.name, d.value);
        for (let i = decls.length - 1; i >= 0; i--) {
            const old = decls[i];
            if (old.name !== d.name && !(wide && old.name in wide)) continue;
            if (old.important && !d.important) {
                if (old.name === d.name) return;
                continue;
            }
            decls.splice(i, 1);
        }
        decls.push(d);
    }

    function readDeclarations(raws, kind) {
        const decls = [];
        for (const raw of raws) {
            const d = readDeclaration(raw, kind);
            if (d) addDeclaration(decls, d);
        }
        return decls;
    }

    // Of a block's text, leaving out the rules in it.
    const declarationsOf = (text, kind) =>
        readDeclarations(scan(String(text), true).filter((p) => p.decl !== undefined).map((p) => p.decl), kind);

    function camelToCss(name) {
        if (name === 'cssFloat') return 'float';
        if (name.startsWith('webkit')) name = 'Webkit' + name.slice(6);
        return name.replace(/[A-Z]/g, (m) => '-' + m.toLowerCase());
    }

    // A rule's declarations, in order. `onChange` writes the sheet back.
    class CSSStyleDeclaration {
        constructor(decls, parentRule, onChange, kind) {
            this._decls = decls || [];
            this._parentRule = parentRule || null;
            this._onChange = onChange || null;
            this._kind = kind || 'style';
            hideFields(this);
            // camelCase and dashed property access (style.color,
            // style.backgroundColor, style['background-color']).
            return new Proxy(this, {
                get(target, key, receiver) {
                    if (typeof key !== 'string' || key in target) return Reflect.get(target, key, receiver);
                    if (/^\d+$/.test(key)) return Number(key) < target._decls.length ? target.item(Number(key)) : undefined;
                    if (/^[a-zA-Z-]+$/.test(key)) return target.getPropertyValue(key.includes('-') ? key : camelToCss(key));
                    return undefined;
                },
                set(target, key, value, receiver) {
                    if (typeof key !== 'string' || key.startsWith('_')) return Reflect.set(target, key, value, target);
                    if (key in target) return Reflect.set(target, key, value, receiver);
                    if (/^[a-zA-Z-]+$/.test(key)) {
                        target.setProperty(key.includes('-') ? key : camelToCss(key), value);
                        return true;
                    }
                    return Reflect.set(target, key, value, target);
                },
            });
        }
        get length() { return this._decls.length; }
        get parentRule() { return this._parentRule; }
        item(i) { const d = this._decls[i]; return d ? d.name : ''; }
        // The declaration that has the last word on `name`.
        _find(name) {
            name = String(name);
            if (!name.startsWith('--')) name = name.toLowerCase();
            let found = null;
            for (const d of this._decls)
                if (sets(d, name) && !(found && found.important && !d.important)) found = d;
            return found && { decl: found, value: found.name === name ? found.value : expand(found.name, found.value)[name] };
        }
        getPropertyValue(name) { const f = this._find(name); return f ? f.value : ''; }
        getPropertyPriority(name) { const f = this._find(name); return f && f.decl.important ? 'important' : ''; }
        setProperty(name, value, priority) {
            name = String(name);
            if (!name.startsWith('--')) name = name.toLowerCase();
            value = value === null ? '' : String(value).trim();
            if (value === '') {
                this.removeProperty(name);
                return;
            }
            priority = priority === undefined || priority === null ? '' : String(priority).toLowerCase();
            if (priority !== '' && priority !== 'important') return;
            const kept = acceptedValue(this._kind, name, value);
            if (kept === null) return;
            const d = { name: name, value: kept, important: priority !== '' };
            const at = this._decls.findIndex((x) => x.name === name);
            // In its place, unless something after it speaks of it too.
            if (at >= 0 && !expand(name, kept) && !this._decls.some((x, i) => i > at && sets(x, name))) {
                this._decls[at] = d;
            } else {
                const wide = expand(name, kept);
                this._decls = this._decls.filter((x) => x.name !== name && !(wide && x.name in wide));
                this._decls.push(d);
            }
            if (this._onChange) this._onChange();
        }
        removeProperty(name) {
            name = String(name);
            if (!name.startsWith('--')) name = name.toLowerCase();
            const old = this.getPropertyValue(name);
            const before = this._decls;
            const after = [];
            for (const d of before) {
                if (d.name === name || (name === 'all' && !d.name.startsWith('--'))) continue;
                const wide = expand(name, d.value);
                if (wide && d.name in wide) continue;
                const e = expand(d.name, d.value);
                if (!e || !(name in e)) { after.push(d); continue; }
                // Out of a shorthand: its other longhands stay.
                for (const l in e) if (l !== name) after.push({ name: l, value: e[l], important: d.important });
            }
            if (after.length === before.length && after.every((d, i) => d === before[i])) return '';
            this._decls = after;
            if (this._onChange) this._onChange();
            return old;
        }
        get cssText() {
            return this._decls.map((d) => (d.name.startsWith('--') ? '--' + g.CSS.escape(d.name.slice(2) || '') : d.name) + ': ' +
                                          d.value + (d.important ? ' !important' : '') + ';').join(' ');
        }
        set cssText(text) {
            this._decls = declarationsOf(text === null ? '' : text, this._kind);
            if (this._onChange) this._onChange();
        }
        get cssFloat() { return this.getPropertyValue('float'); }
        set cssFloat(v) { this.setProperty('float', v); }
        [Symbol.iterator]() { return this._decls.map((d) => d.name)[Symbol.iterator](); }
    }

    // The blocks of at-rules whose declarations are descriptors: each has its
    // own as attributes, dashed and in camel case.
    function descriptorsClass(C, names) {
        for (const name of names) {
            const camel = name.replace(/-([a-z])/g, (_, c) => c.toUpperCase());
            for (const key of name === camel ? [name] : [name, camel])
                Object.defineProperty(C.prototype, key, {
                    get() { return this.getPropertyValue(name); },
                    set(v) { this.setProperty(name, v); },
                    configurable: true, enumerable: true,
                });
        }
        return C;
    }
    const noFloat = { get() { return undefined; }, set() {}, configurable: true };

    const CSSFontFaceDescriptors = descriptorsClass(class CSSFontFaceDescriptors extends CSSStyleDeclaration {}, [
        'src', 'font-family', 'font-style', 'font-weight', 'font-stretch', 'font-width', 'unicode-range',
        'font-feature-settings', 'font-variation-settings', 'font-named-instance', 'font-display',
        'font-language-override', 'ascent-override', 'descent-override', 'line-gap-override', 'size-adjust']);
    const CSSPageDescriptors = descriptorsClass(class CSSPageDescriptors extends CSSStyleDeclaration {}, [
        'margin', 'margin-top', 'margin-right', 'margin-bottom', 'margin-left', 'size', 'page-orientation', 'marks', 'bleed']);
    const CSSPositionTryDescriptors = class CSSPositionTryDescriptors extends CSSStyleDeclaration {};
    Object.defineProperty(CSSFontFaceDescriptors.prototype, 'cssFloat', noFloat);
    Object.defineProperty(CSSPageDescriptors.prototype, 'cssFloat', noFloat);

    // --- MediaList -----------------------------------------------------------

    // One media query as it is written back; what is none is `not all`.
    function mediaQuery(text) {
        const q = collapse(stripComments(text)).toLowerCase();
        const m = /^(?:(not|only) )?(?!(?:and|or|not|only|layer)(?![-\w]))([a-z][-\w]*)((?: and (?:not )?\(.*\))?)$/.exec(q);
        if (!m && !/^(?:not )?\(.*\)$/.test(q) && !/^\(.*\)$/.test(q)) return 'not all';
        let depth = 0;
        for (const c of q) {
            if (c === '(') depth++;
            else if (c === ')' && --depth < 0) return 'not all';
        }
        if (depth !== 0) return 'not all';
        const spaced = (s) => s.replace(/\(\s+/g, '(').replace(/\s+\)/g, ')').replace(/\s*:\s*/g, ': ')
            .replace(/\s*(<=|>=|<|>|=)\s*/g, ' $1 ');
        if (m && !m[1] && m[2] === 'all' && m[3]) return spaced(m[3].slice(5));
        return spaced(q);
    }

    class MediaList {
        constructor(text, onChange) {
            this._items = MediaList._split(text);
            this._onChange = onChange || null;
            hideFields(this);
            return new Proxy(this, {
                get(target, key, receiver) {
                    if (typeof key === 'string' && /^\d+$/.test(key)) return target._items[Number(key)];
                    return Reflect.get(target, key, receiver);
                },
                has(target, key) {
                    return typeof key === 'string' && /^\d+$/.test(key) ? Number(key) < target._items.length
                                                                        : Reflect.has(target, key);
                },
            });
        }
        static _split(text) {
            text = text === null || text === undefined ? '' : String(text);
            return text.trim() === '' ? [] : T.splitCommas(text).map(mediaQuery);
        }
        _told() { if (this._onChange) this._onChange(); }
        get mediaText() { return this._items.join(', '); }
        set mediaText(v) { this._items = MediaList._split(v); this._told(); }
        get length() { return this._items.length; }
        item(i) { return i >= 0 && i < this._items.length ? this._items[i] : null; }
        appendMedium(m) {
            const add = MediaList._split(m);
            if (add.length !== 1 || this._items.includes(add[0])) return;
            this._items.push(add[0]);
            this._told();
        }
        deleteMedium(m) {
            if (arguments.length === 0)
                throw new TypeError("Failed to execute 'deleteMedium' on 'MediaList': 1 argument required, but only 0 present.");
            const gone = MediaList._split(m);
            const left = gone.length === 1 ? this._items.filter((x) => x !== gone[0]) : this._items;
            if (left.length === this._items.length)
                throw domException("Failed to execute 'deleteMedium' on 'MediaList': Failed to delete '" + m + "'.", 'NotFoundError');
            this._items = left;
            this._told();
        }
        toString() { return this.mediaText; }
        [Symbol.iterator]() { return this._items.slice()[Symbol.iterator](); }
    }

    hooks.style = {
        domException: domException, hideFields: hideFields, scan: scan, stripComments: stripComments, readDeclarations: readDeclarations,
        declarationsOf: declarationsOf, CSSStyleDeclaration: CSSStyleDeclaration,
        CSSFontFaceDescriptors: CSSFontFaceDescriptors, CSSPageDescriptors: CSSPageDescriptors,
        CSSPositionTryDescriptors: CSSPositionTryDescriptors, MediaList: MediaList,
    };
    g.CSSStyleDeclaration = CSSStyleDeclaration;
    g.CSSFontFaceDescriptors = CSSFontFaceDescriptors;
    g.CSSPageDescriptors = CSSPageDescriptors;
    g.CSSPositionTryDescriptors = CSSPositionTryDescriptors;
    g.MediaList = MediaList;
    // element.style and getComputedStyle()'s host declarations are born on it.
    hooks.declarationProto = CSSStyleDeclaration.prototype;
})();
