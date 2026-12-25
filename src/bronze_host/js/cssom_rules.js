// The CSSRule family, and the reading of a sheet's text into it:
// `__bro_cssom.rules`, for js/cssom_sheets.js, which runs after this. A rule changed
// by a script tells its sheet (`_commit`), which writes its text back.
//
// A rule the grammar does not allow is left out, as the engine's own parser
// leaves it out. Texts follow Chromium's shape (`a { color: red; }`).
(function () {
    'use strict';

    const g = globalThis;
    const hooks = __bro_cssom;
    const T = hooks.text;
    const S = hooks.style;
    const collapse = T.collapse;
    const domException = S.domException;
    const CSSStyleDeclaration = S.CSSStyleDeclaration;
    const MediaList = S.MediaList;

    class CSSRuleList {
        constructor(rules) {
            this._rules = rules;
            S.hideFields(this);
            return new Proxy(this, {
                get(target, key, receiver) {
                    if (typeof key === 'string' && /^\d+$/.test(key)) return target._rules[Number(key)];
                    return Reflect.get(target, key, receiver);
                },
                has(target, key) {
                    if (typeof key === 'string' && /^\d+$/.test(key)) return Number(key) < target._rules.length;
                    return Reflect.has(target, key);
                },
            });
        }
        get length() { return this._rules.length; }
        item(i) { return this._rules[i] || null; }
        [Symbol.iterator]() { return this._rules.slice()[Symbol.iterator](); }
    }

    class CSSRule {
        constructor(sheet, parentRule) {
            this._sheet = sheet;
            this._parentRule = parentRule || null;
        }
        get parentStyleSheet() { return this._sheet; }
        get parentRule() { return this._parentRule; }
        get type() { return 0; }
        get cssText() { return this._text || ''; }
        set cssText(v) { /* ignored, as a browser does */ }
        // What the engine is given for it.
        _engineText() { return this.cssText; }
        _changed() { if (this._sheet) this._sheet._commit(); }
        // Taken out of its sheet: the rules inside it stay its own.
        _detach() {
            this._parentRule = null;
            this._leaveSheet();
        }
        _leaveSheet() {
            this._sheet = null;
            if (this._rules) for (const r of this._rules) r._leaveSheet();
        }
    }
    const ruleTypes = { STYLE_RULE: 1, CHARSET_RULE: 2, IMPORT_RULE: 3, MEDIA_RULE: 4, FONT_FACE_RULE: 5, PAGE_RULE: 6,
                        KEYFRAMES_RULE: 7, KEYFRAME_RULE: 8, MARGIN_RULE: 9, NAMESPACE_RULE: 10, COUNTER_STYLE_RULE: 11,
                        SUPPORTS_RULE: 12, FONT_FEATURE_VALUES_RULE: 14 };
    for (const k in ruleTypes) {
        Object.defineProperty(CSSRule, k, { value: ruleTypes[k], enumerable: true });
        Object.defineProperty(CSSRule.prototype, k, { value: ruleTypes[k], enumerable: true });
    }

    // `head { a: b; }`, on one line.
    const inline = (head, inner) => head + ' { ' + (inner ? inner + ' ' : '') + '}';

    // A rule's declaration block of one of the classes in js/cssom_style.js.
    function blockOf(rule, decls, kind, C) {
        return new (C || CSSStyleDeclaration)(decls, rule, () => rule._changed(), kind);
    }

    // --- Where a rule stands -----------------------------------------------------

    // In a style rule selectors are relative to its elements and declarations
    // may stand alone; in an @scope too, but a selector stays as it is written.
    function placeOf(rule) {
        for (let r = rule; r; r = r._parentRule) {
            if (r instanceof CSSStyleRule) return { nested: true, relative: true };
            if (r instanceof CSSScopeRule) return { nested: true, relative: false };
        }
        return { nested: false, relative: false };
    }

    function selectorText(text, sheet, parentRule) {
        const place = placeOf(parentRule);
        return hooks.selectorText(text, place.nested, place.relative, (sheet && sheet._ns) || []);
    }

    // --- Rules with rules in them --------------------------------------------------

    class CSSGroupingRule extends CSSRule {
        constructor(sheet, parentRule) {
            super(sheet, parentRule);
            this._rules = [];
            this._list = new CSSRuleList(this._rules);
        }
        get cssRules() { return this._list; }
        insertRule(text, index) {
            if (arguments.length === 0) throw missing('insertRule', this);
            return insertInto(this._rules, this._sheet, this, text, index);
        }
        deleteRule(index) {
            if (arguments.length === 0) throw missing('deleteRule', this);
            deleteFrom(this._rules, index, this);
            this._changed();
        }
        // Reads what stands in its braces. Declarations before the first rule go
        // to `own` when there is one; others are rules of their own.
        _fill(body, own) {
            const nested = placeOf(this).nested;
            let run = [];
            const flushRun = () => {
                if (run.length === 0) return;
                const decls = own || nested ? S.readDeclarations(run, 'style') : [];
                run = [];
                if (own) own._decls = decls;
                else if (decls.length) this._rules.push(S.hideFields(new CSSNestedDeclarations(this._sheet, this, decls)));
            };
            for (const stmt of S.scan(body, true)) {
                if (stmt.decl !== undefined) { run.push(stmt.decl); continue; }
                const r = makeRule(stmt, this._sheet, this);
                if (!r) continue;
                flushRun();
                own = null;
                this._rules.push(r);
            }
            flushRun();
        }
        _head() { return ''; }
        get cssText() {
            return this._head() + ' {\n' + this._rules.map((r) => '  ' + r.cssText + '\n').join('') + '}';
        }
    }

    class CSSStyleRule extends CSSGroupingRule {
        constructor(sheet, parentRule, selector, body) {
            super(sheet, parentRule);
            this._selector = selector;
            this._style = blockOf(this, [], 'style');
            this._fill(body, this._style);
        }
        get type() { return 1; }
        get selectorText() { return this._selector; }
        set selectorText(v) {
            const text = selectorText(String(v), this._sheet, this._parentRule);
            if (text === null) return;
            this._selector = text;
            this._changed();
        }
        get style() { return this._style; }
        set style(v) { this._style.cssText = v; }
        get cssText() {
            const own = this._style.cssText;
            if (this._rules.length === 0) return inline(this._selector, own);
            return this._selector + ' {\n' + (own ? '  ' + own + '\n' : '') +
                this._rules.map((r) => '  ' + r.cssText + '\n').join('') + '}';
        }
    }

    // Declarations that stand after a rule, or in a conditional rule, inside a
    // style rule.
    class CSSNestedDeclarations extends CSSRule {
        constructor(sheet, parentRule, decls) {
            super(sheet, parentRule);
            this._style = blockOf(this, decls, 'style');
        }
        get style() { return this._style; }
        set style(v) { this._style.cssText = v; }
        get cssText() { return this._style.cssText; }
    }

    class CSSConditionRule extends CSSGroupingRule {
        constructor(sheet, parentRule, condition) {
            super(sheet, parentRule);
            this._condition = collapse(condition);
        }
        get conditionText() { return this._condition; }
    }

    class CSSMediaRule extends CSSConditionRule {
        constructor(sheet, parentRule, prelude, body) {
            super(sheet, parentRule, prelude);
            this._media = new MediaList(prelude, () => this._changed());
            this._fill(body, null);
        }
        get type() { return 4; }
        get media() { return this._media; }
        set media(v) { this._media.mediaText = v; }
        get conditionText() { return this._media.mediaText; }
        get matches() { return g.matchMedia(this._media.mediaText).matches; }
        _head() { return '@media ' + this._media.mediaText; }
    }

    class CSSSupportsRule extends CSSConditionRule {
        constructor(sheet, parentRule, prelude, body) {
            super(sheet, parentRule, prelude);
            this._fill(body, null);
        }
        get type() { return 12; }
        get matches() { return g.CSS.supports(this._condition); }
        _head() { return '@supports ' + this._condition; }
    }

    class CSSContainerRule extends CSSConditionRule {
        constructor(sheet, parentRule, prelude, body) {
            super(sheet, parentRule, prelude);
            // A name is an identifier that opens no function and is no `not`.
            const id = T.identAt(this._condition, 0);
            const named = id && this._condition[id[1]] !== '(' && !/^(?:not|and|or|none)$/i.test(id[0]);
            this._name = named ? id[0] : '';
            this._query = named ? this._condition.slice(id[1]).trim() : this._condition;
            this._fill(body, null);
        }
        get containerName() { return this._name; }
        get containerQuery() { return this._query; }
        _head() { return '@container ' + this._condition; }
    }

    class CSSLayerBlockRule extends CSSGroupingRule {
        constructor(sheet, parentRule, name, body) {
            super(sheet, parentRule);
            this._name = name;
            this._fill(body, null);
        }
        get name() { return this._name; }
        _head() { return '@layer' + (this._name ? ' ' + this._name : ''); }
    }

    class CSSStartingStyleRule extends CSSGroupingRule {
        constructor(sheet, parentRule, body) {
            super(sheet, parentRule);
            this._fill(body, null);
        }
        _head() { return '@starting-style'; }
    }

    // `[(start)] [to (end)]`: [start, end] in canonical text, null for one that
    // is not there; null when it is no such prelude.
    function scopeLimits(prelude, sheet, parentRule) {
        const ns = (sheet && sheet._ns) || [];
        let rest = prelude.trim();
        const out = [null, null];
        if (rest[0] === '(') {
            const end = T.closing(rest, 0);
            out[0] = hooks.selectorText(rest.slice(1, end - 1), placeOf(parentRule).nested, false, ns);
            if (out[0] === null) return null;
            rest = rest.slice(end).trim();
        }
        if (/^to\s*\(/i.test(rest)) {
            rest = rest.slice(2).trim();
            const end = T.closing(rest, 0);
            out[1] = hooks.selectorText(rest.slice(1, end - 1), true, false, ns);
            if (out[1] === null) return null;
            rest = rest.slice(end).trim();
        }
        return rest === '' ? out : null;
    }

    class CSSScopeRule extends CSSGroupingRule {
        constructor(sheet, parentRule, limits, body) {
            super(sheet, parentRule);
            this._start = limits[0];
            this._end = limits[1];
            this._fill(body, null);
        }
        get start() { return this._start; }
        get end() { return this._end; }
        _head() {
            return '@scope' + (this._start !== null ? ' (' + this._start + ')' : '') +
                (this._end !== null ? ' to (' + this._end + ')' : '');
        }
    }

    // --- @keyframes ------------------------------------------------------------

    class CSSKeyframeRule extends CSSRule {
        constructor(sheet, parentRule, key, body) {
            super(sheet, parentRule);
            this._key = key;
            this._style = blockOf(this, S.declarationsOf(body, 'keyframe'), 'keyframe');
        }
        get type() { return 8; }
        get keyText() { return this._key; }
        set keyText(v) {
            const key = T.keyframeSelector(v);
            if (key === null)
                throw domException("Failed to set the 'keyText' property on 'CSSKeyframeRule': The key '" + v +
                                   "' is invalid and cannot be parsed.", 'SyntaxError');
            this._key = key;
            this._changed();
        }
        get style() { return this._style; }
        set style(v) { this._style.cssText = v; }
        get cssText() { return inline(this._key, this._style.cssText); }
    }

    function keyframesOf(text, sheet, parentRule) {
        const out = [];
        for (const stmt of S.scan(String(text), false)) {
            const key = stmt.body === null ? null : T.keyframeSelector(stmt.prelude);
            if (key !== null) out.push(S.hideFields(new CSSKeyframeRule(sheet, parentRule, key, stmt.body)));
        }
        return out;
    }

    class CSSKeyframesRule extends CSSRule {
        constructor(sheet, parentRule, at, name, body) {
            super(sheet, parentRule);
            this._at = at;
            this._name = name;
            this._rules = [];
            this._list = new CSSRuleList(this._rules);
            // Indexed as its cssRules are; its keyframes' parent is this object.
            const self = new Proxy(this, {
                get(target, key, receiver) {
                    if (typeof key === 'string' && /^\d+$/.test(key)) return target._rules[Number(key)];
                    return Reflect.get(target, key, receiver);
                },
                has(target, key) {
                    if (typeof key === 'string' && /^\d+$/.test(key)) return Number(key) < target._rules.length;
                    return Reflect.has(target, key);
                },
            });
            for (const r of keyframesOf(body, sheet, self)) this._rules.push(r);
            return self;
        }
        get type() { return 7; }
        get name() { return this._name; }
        set name(v) { this._name = String(v); this._changed(); }
        get cssRules() { return this._list; }
        get length() { return this._rules.length; }
        findRule(key) {
            key = T.keyframeSelector(key);
            for (let i = this._rules.length - 1; key !== null && i >= 0; i--)
                if (this._rules[i].keyText === key) return this._rules[i];
            return null;
        }
        // One keyframe; anything else is ignored.
        appendRule(text) {
            if (S.scan(String(text), false).length !== 1) return;
            const read = keyframesOf(text, this._sheet, this);
            if (read.length !== 1) return;
            this._rules.push(read[0]);
            this._changed();
        }
        deleteRule(key) {
            const r = this.findRule(key);
            if (!r) return;
            this._rules.splice(this._rules.indexOf(r), 1);
            r._detach();
            this._changed();
        }
        get cssText() {
            return this._at + ' ' + T.keyframesNameText(this._name) + ' {\n' +
                this._rules.map((r) => '  ' + r.cssText + '\n').join('') + '}';
        }
    }

    // --- Rules of descriptors ----------------------------------------------------

    class CSSFontFaceRule extends CSSRule {
        constructor(sheet, parentRule, body) {
            super(sheet, parentRule);
            this._style = blockOf(this, S.declarationsOf(body, 'descriptors'), 'descriptors', S.CSSFontFaceDescriptors);
        }
        get type() { return 5; }
        get style() { return this._style; }
        set style(v) { this._style.cssText = v; }
        get cssText() { return inline('@font-face', this._style.cssText); }
    }

    const marginBoxes = /^@((?:top|bottom)-(?:left-corner|left|center|right|right-corner)|(?:left|right)-(?:top|middle|bottom))$/i;

    class CSSMarginRule extends CSSRule {
        constructor(sheet, parentRule, name, body) {
            super(sheet, parentRule);
            this._name = name;
            this._style = blockOf(this, S.declarationsOf(body, 'style'), 'style');
        }
        get type() { return 9; }
        get name() { return this._name; }
        get style() { return this._style; }
        set style(v) { this._style.cssText = v; }
        get cssText() { return inline('@' + this._name, this._style.cssText); }
    }

    class CSSPageRule extends CSSGroupingRule {
        constructor(sheet, parentRule, selector, body) {
            super(sheet, parentRule);
            this._selector = selector;
            this._style = blockOf(this, S.declarationsOf(body, 'page'), 'page', S.CSSPageDescriptors);
            for (const stmt of S.scan(body, true)) {
                const r = stmt.decl === undefined ? makeRule(stmt, sheet, this) : null;
                if (r) this._rules.push(r);
            }
        }
        get type() { return 6; }
        get selectorText() { return this._selector; }
        set selectorText(v) {
            const text = T.pageSelector(v);
            if (text === null) return;
            this._selector = text;
            this._changed();
        }
        get style() { return this._style; }
        set style(v) { this._style.cssText = v; }
        get cssText() {
            const parts = [this._style.cssText].concat(this._rules.map((r) => r.cssText)).filter((s) => s.length > 0);
            return inline('@page' + (this._selector ? ' ' + this._selector : ''), parts.join(' '));
        }
    }

    // A rule that has its descriptors as attributes. `attributes` pairs each
    // with the descriptor it reads; one with a setter writes it back.
    class DescriptorRule extends CSSRule {
        constructor(sheet, parentRule, at, name, body) {
            super(sheet, parentRule);
            this._at = at;
            this._name = name;
            this._block = blockOf(this, S.declarationsOf(body, 'descriptors'), 'descriptors');
        }
        get cssText() {
            return inline(this._at + (this._name ? ' ' + T.nameText(this._name) : ''), this._block.cssText);
        }
    }
    function descriptorAttributes(C, names, writable) {
        for (const attribute in names) {
            const descriptor = names[attribute];
            Object.defineProperty(C.prototype, attribute, {
                get() { return this._block.getPropertyValue(descriptor); },
                set: writable ? function (v) { if (String(v).trim() !== '') this._block.setProperty(descriptor, v); } : undefined,
                configurable: true, enumerable: true,
            });
        }
        return C;
    }

    const CSSCounterStyleRule = descriptorAttributes(class CSSCounterStyleRule extends DescriptorRule {
        get type() { return 11; }
        get name() { return this._name; }
        set name(v) {
            v = String(v);
            if (/^(?:none|decimal|disc|square|circle|disclosure-open|disclosure-closed|initial|inherit|unset|revert|revert-layer|default|)$/i.test(v)) return;
            this._name = v;
            this._changed();
        }
    }, { system: 'system', symbols: 'symbols', additiveSymbols: 'additive-symbols', negative: 'negative', prefix: 'prefix',
         suffix: 'suffix', range: 'range', pad: 'pad', speakAs: 'speak-as', fallback: 'fallback' }, true);

    const CSSFontPaletteValuesRule = descriptorAttributes(class CSSFontPaletteValuesRule extends DescriptorRule {
        get name() { return this._name; }
    }, { fontFamily: 'font-family', basePalette: 'base-palette', overrideColors: 'override-colors' }, false);

    class CSSPropertyRule extends DescriptorRule {
        get name() { return this._name; }
        get syntax() { const s = T.stringAt(this._block.getPropertyValue('syntax'), 0); return s ? s[0] : ''; }
        get inherits() { return this._block.getPropertyValue('inherits').toLowerCase() === 'true'; }
        get initialValue() {
            return this._block._decls.some((d) => d.name === 'initial-value') ? this._block.getPropertyValue('initial-value') : null;
        }
        _valid() {
            return T.stringAt(this._block.getPropertyValue('syntax'), 0) !== null &&
                /^(?:true|false)$/i.test(this._block.getPropertyValue('inherits'));
        }
    }

    class CSSViewTransitionRule extends DescriptorRule {
        get navigation() { return this._block.getPropertyValue('navigation'); }
        get types() {
            const v = this._block.getPropertyValue('types');
            return Object.freeze(v === '' || v === 'none' ? [] : v.split(/\s+/));
        }
    }

    class CSSPositionTryRule extends CSSRule {
        constructor(sheet, parentRule, name, body) {
            super(sheet, parentRule);
            this._name = name;
            this._style = blockOf(this, S.declarationsOf(body, 'style'), 'style', S.CSSPositionTryDescriptors);
        }
        get name() { return this._name; }
        get style() { return this._style; }
        set style(v) { this._style.cssText = v; }
        get cssText() { return inline('@position-try ' + T.nameText(this._name), this._style.cssText); }
    }

    // --- @font-feature-values ------------------------------------------------------

    class CSSFontFeatureValuesMap {
        constructor(onChange) {
            this._map = new Map();
            this._onChange = onChange;
            S.hideFields(this);
        }
        get size() { return this._map.size; }
        has(name) { return this._map.has(String(name)); }
        get(name) { const v = this._map.get(String(name)); return v && v.slice(); }
        set(name, values) {
            const list = typeof values === 'object' && values !== null ? Array.from(values) : [values];
            this._map.set(String(name), list.map((v) => Number(v) >>> 0));
            this._onChange();
            return this;
        }
        delete(name) {
            const had = this._map.delete(String(name));
            if (had) this._onChange();
            return had;
        }
        clear() { this._map.clear(); this._onChange(); }
        keys() { return this._map.keys(); }
        values() { return this._map.values(); }
        entries() { return this._map.entries(); }
        forEach(fn, thisArg) { this._map.forEach((v, k) => fn.call(thisArg, v, k, this)); }
        [Symbol.iterator]() { return this._map.entries(); }
    }

    const featureBlocks = { annotation: 'annotation', ornaments: 'ornaments', stylistic: 'stylistic', swash: 'swash',
                            'character-variant': 'characterVariant', styleset: 'styleset' };

    class CSSFontFeatureValuesRule extends CSSRule {
        constructor(sheet, parentRule, family, body) {
            super(sheet, parentRule);
            this._family = family;
            this._maps = {};
            for (const at in featureBlocks) this._maps[at] = new CSSFontFeatureValuesMap(() => this._changed());
            for (const stmt of S.scan(body, true)) {
                const map = stmt.prelude && stmt.body !== null && this._maps[stmt.prelude.slice(1).toLowerCase()];
                if (!map || stmt.prelude[0] !== '@') continue;
                for (const line of S.scan(stmt.body, true)) {
                    const id = line.decl ? T.identAt(line.decl, 0) : null;
                    const m = id && /^\s*:\s*(\d+(?:\s+\d+)*)$/.exec(line.decl.slice(id[1]));
                    if (m) map._map.set(id[0], m[1].split(/\s+/).map(Number));
                }
            }
        }
        get type() { return 14; }
        get fontFamily() { return this._family; }
        set fontFamily(v) { this._family = String(v); this._changed(); }
        get cssText() {
            const blocks = [];
            for (const at in featureBlocks) {
                const lines = Array.from(this._maps[at], (e) => T.nameText(e[0]) + ': ' + e[1].join(' ') + ';');
                if (lines.length) blocks.push(inline('@' + at, lines.join(' ')));
            }
            return inline('@font-feature-values ' + this._family, blocks.join(' '));
        }
    }
    for (const at in featureBlocks)
        Object.defineProperty(CSSFontFeatureValuesRule.prototype, featureBlocks[at],
                              { get() { return this._maps[at]; }, configurable: true, enumerable: true });

    // --- Statements ------------------------------------------------------------

    class CSSImportRule extends CSSRule {
        constructor(sheet, read) {
            super(sheet, null);
            this._read = read;
            this._imported = undefined;
            this._media = new MediaList(read.media, () => this._changed());
        }
        get type() { return 3; }
        get href() { return this._read.href; }
        get media() { return this._media; }
        set media(v) { this._media.mediaText = v; }
        get layerName() { return this._read.layer; }
        get supportsText() { return this._read.supports; }
        // The sheet it names, read when it is first asked for (js/cssom_sheets.js).
        get styleSheet() {
            if (this._imported === undefined) this._imported = hooks.rules.importedSheet(this);
            return this._imported;
        }
        _leaveSheet() {
            if (this._imported) this._imported._leaveRule();
            super._leaveSheet();
        }
        get cssText() { return T.importText(this._read, this._media.mediaText); }
        // One whose sheet a script changed names that sheet's text as it is now.
        _engineText() {
            const s = this._imported;
            if (!s || !(s._edited || s._disabled)) return this.cssText;
            const read = Object.assign({}, this._read);
            if (s._edited) read.href = 'data:text/css,' + encodeURIComponent(s._serialize());
            return T.importText(read, s._disabled ? 'not all' : this._media.mediaText);
        }
    }

    class CSSNamespaceRule extends CSSRule {
        constructor(sheet, read) {
            super(sheet, null);
            this._read = read;
        }
        get type() { return 10; }
        get prefix() { return this._read.prefix; }
        get namespaceURI() { return this._read.uri; }
        get cssText() {
            return '@namespace ' + (this._read.prefix ? T.nameText(this._read.prefix) + ' ' : '') + T.url(this._read.uri) + ';';
        }
    }

    class CSSLayerStatementRule extends CSSRule {
        constructor(sheet, parentRule, names) {
            super(sheet, parentRule);
            this._names = Object.freeze(names);
        }
        get nameList() { return this._names; }
        get cssText() { return '@layer ' + this._names.join(', ') + ';'; }
    }

    // A rule other than these that the engine reads: its text, kept as written.
    class CSSOtherRule extends CSSRule {
        constructor(sheet, parentRule, text) {
            super(sheet, parentRule);
            this._text = text;
        }
    }

    // --- Reading rules -----------------------------------------------------------

    const wholeIdent = (text) => {
        const id = T.identAt(text, 0);
        return id && id[1] >= text.length ? id[0] : null;
    };

    // The rule `stmt` (scan's) is as a child of `parentRule`, or null.
    function makeRule(stmt, sheet, parentRule) {
        const r = readRule(stmt, sheet, parentRule);
        return r && S.hideFields(r);
    }
    function readRule(stmt, sheet, parentRule) {
        const p = stmt.prelude;
        const body = stmt.body;
        if (parentRule instanceof CSSPageRule) {
            const box = body === null ? null : marginBoxes.exec(p);
            return box ? new CSSMarginRule(sheet, parentRule, box[1].toLowerCase(), body) : null;
        }
        if (p[0] !== '@') {
            const selector = body === null ? null : selectorText(p, sheet, parentRule);
            return selector === null ? null : new CSSStyleRule(sheet, parentRule, selector, body);
        }
        const id = T.identAt(p, 1);
        if (!id) return null;
        const at = id[0].toLowerCase();
        const rest = p.slice(id[1]).trim();
        if (body === null) {
            if (at === 'layer') {
                const names = T.splitCommas(rest).map(T.layerName);
                return names.includes(null) ? null : new CSSLayerStatementRule(sheet, parentRule, names);
            }
            if (parentRule) return null;
            const read = at === 'import' ? T.importRule(rest) : at === 'namespace' ? T.namespace(rest) : null;
            if (!read) return null;
            return at === 'import' ? new CSSImportRule(sheet, read) : new CSSNamespaceRule(sheet, read);
        }
        switch (at) {
            case 'media': return new CSSMediaRule(sheet, parentRule, rest, body);
            case 'supports': return rest ? new CSSSupportsRule(sheet, parentRule, rest, body) : null;
            case 'container': return rest ? new CSSContainerRule(sheet, parentRule, rest, body) : null;
            case 'layer': {
                const name = rest === '' ? '' : T.layerName(rest);
                return name === null ? null : new CSSLayerBlockRule(sheet, parentRule, name, body);
            }
            case 'scope': {
                const limits = scopeLimits(rest, sheet, parentRule);
                return limits && new CSSScopeRule(sheet, parentRule, limits, body);
            }
            case 'starting-style': return rest ? null : new CSSStartingStyleRule(sheet, parentRule, body);
            default: break;
        }
        // The others hold for the whole tree, and stand in no style rule.
        if (placeOf(parentRule).nested) return null;
        switch (at) {
            case 'keyframes': case '-webkit-keyframes': {
                const name = T.keyframesName(rest);
                return name === null || (rest[0] !== '"' && rest[0] !== "'" && T.keyframesNameText(name)[0] === '"')
                    ? null : new CSSKeyframesRule(sheet, parentRule, '@' + at, name, body);
            }
            case 'font-face': return rest ? null : new CSSFontFaceRule(sheet, parentRule, body);
            case 'page': {
                const selector = T.pageSelector(rest);
                return selector === null ? null : new CSSPageRule(sheet, parentRule, selector, body);
            }
            case 'counter-style': {
                const name = wholeIdent(rest);
                return name === null || /^(?:none|decimal|disc|square|circle|disclosure-open|disclosure-closed)$/i.test(name)
                    ? null : new CSSCounterStyleRule(sheet, parentRule, '@counter-style', name, body);
            }
            case 'font-feature-values': return rest ? new CSSFontFeatureValuesRule(sheet, parentRule, collapse(rest), body) : null;
            case 'view-transition': return rest ? null : new CSSViewTransitionRule(sheet, parentRule, '@view-transition', '', body);
            case 'property': case 'position-try': case 'font-palette-values': {
                const name = wholeIdent(rest);
                if (name === null || !name.startsWith('--')) return null;
                if (at === 'position-try') return new CSSPositionTryRule(sheet, parentRule, name, body);
                if (at === 'font-palette-values') return new CSSFontPaletteValuesRule(sheet, parentRule, '@' + at, name, body);
                const r = new CSSPropertyRule(sheet, parentRule, '@property', name, body);
                return r._valid() ? r : null;
            }
            case 'function': return new CSSOtherRule(sheet, parentRule, inline('@function ' + collapse(rest), collapse(S.stripComments(body))));
            default: return null;
        }
    }

    const early = (r) => r instanceof CSSImportRule || r instanceof CSSNamespaceRule || r instanceof CSSLayerStatementRule;

    // The namespaces a sheet's selectors may name, as the host takes them.
    function namespacesOf(rules) {
        const out = [];
        for (const r of rules) if (r instanceof CSSNamespaceRule) out.push(r.prefix, r.namespaceURI);
        return out;
    }

    // A whole sheet. Imports stand before everything but @layer statements, and
    // namespaces after them before every other rule.
    function parseSheet(text, sheet) {
        const out = [];
        let imports = true;
        let namespaces = true;
        let imported = false;
        sheet._ns = [];
        for (const stmt of S.scan(String(text), false)) {
            const r = makeRule(stmt, sheet, null);
            if (!r) continue;
            if (r instanceof CSSImportRule) {
                if (!imports) continue;
                imported = true;
            } else if (r instanceof CSSNamespaceRule) {
                if (!namespaces) continue;
                imports = false;
                sheet._ns.push(r.prefix, r.namespaceURI);
            } else if (r instanceof CSSLayerStatementRule) {
                if (imported) imports = false;
            } else {
                imports = namespaces = false;
            }
            out.push(r);
        }
        return out;
    }

    // --- insertRule and deleteRule ------------------------------------------------

    const nameOf = (owner) => (owner ? owner.constructor.name : 'CSSStyleSheet');
    const missing = (method, owner) =>
        new TypeError("Failed to execute '" + method + "' on '" + nameOf(owner) + "': 1 argument required, but only 0 present.");

    // The one rule `text` is, or null.
    function parseOne(text, sheet, parentRule) {
        const nested = placeOf(parentRule).nested;
        const stmts = S.scan(text, nested);
        if (nested && stmts.length > 0 && stmts.every((s) => s.decl !== undefined)) {
            const decls = S.readDeclarations(stmts.map((s) => s.decl), 'style');
            return decls.length ? S.hideFields(new CSSNestedDeclarations(sheet, parentRule, decls)) : null;
        }
        return stmts.length === 1 && stmts[0].decl === undefined ? makeRule(stmts[0], sheet, parentRule) : null;
    }

    function insertInto(rules, sheet, parentRule, text, index) {
        const says = (what) => "Failed to execute 'insertRule' on '" + nameOf(parentRule) + "': " + what;
        index = index === undefined ? 0 : Number(index) >>> 0;
        if (index > rules.length)
            throw domException(says('The index provided (' + index + ') is larger than the maximum index (' + rules.length + ').'),
                               'IndexSizeError');
        text = String(text);
        if (parentRule && /^\s*@(?:import|namespace)(?![-\w])/i.test(S.stripComments(text)))
            throw domException(says("'@import' and '@namespace' rules cannot be inserted inside a group rule."), 'HierarchyRequestError');
        const rule = parseOne(text, sheet, parentRule);
        if (!rule || (rule instanceof CSSImportRule && sheet && sheet._constructed))
            throw domException(says("Failed to parse the rule '" + text + "'."), 'SyntaxError');
        if (!parentRule) {
            const before = rules.slice(0, index);
            const after = rules.slice(index);
            const isImport = rule instanceof CSSImportRule;
            const isNamespace = rule instanceof CSSNamespaceRule;
            if (isImport ? before.some((r) => !(r instanceof CSSImportRule || r instanceof CSSLayerStatementRule))
                : isNamespace ? before.some((r) => !early(r)) || after.some((r) => r instanceof CSSImportRule)
                : !(rule instanceof CSSLayerStatementRule) &&
                    after.some((r) => r instanceof CSSImportRule || r instanceof CSSNamespaceRule))
                throw domException(says('Failed to insert the rule.'), 'HierarchyRequestError');
            if (isNamespace && rules.some((r) => !early(r)))
                throw domException(says('Failed to insert the rule: the sheet has rules other than @import and @namespace.'),
                                   'InvalidStateError');
        }
        rules.splice(index, 0, rule);
        if (sheet && rule instanceof CSSNamespaceRule) sheet._ns = namespacesOf(rules);
        if (sheet) sheet._commit();
        return index;
    }

    // `owner` null for a sheet's own rules. The caller writes the sheet back.
    function deleteFrom(rules, index, owner) {
        const says = (what) => "Failed to execute 'deleteRule' on '" + nameOf(owner) + "': " + what;
        index = Number(index) >>> 0;
        if (index >= rules.length)
            throw domException(says('The index provided (' + index + ') is larger than the maximum index (' +
                                    Math.max(0, rules.length - 1) + ').'), 'IndexSizeError');
        const rule = rules[index];
        if (rule instanceof CSSNamespaceRule && rules.some((r) => !early(r)))
            throw domException(says('The sheet has rules other than @import and @namespace.'), 'InvalidStateError');
        const sheet = rule._sheet;
        rules.splice(index, 1);
        if (sheet && rule instanceof CSSNamespaceRule) sheet._ns = namespacesOf(rules);
        rule._detach();
    }

    hooks.rules = {
        CSSRuleList: CSSRuleList, CSSImportRule: CSSImportRule, parseSheet: parseSheet, insertInto: insertInto,
        deleteFrom: deleteFrom, missing: missing,
        importedSheet: () => null,  // js/cssom_sheets.js gives the one that reads it
    };

    const classes = {
        CSSRuleList: CSSRuleList, CSSRule: CSSRule, CSSGroupingRule: CSSGroupingRule, CSSStyleRule: CSSStyleRule,
        CSSNestedDeclarations: CSSNestedDeclarations, CSSConditionRule: CSSConditionRule, CSSMediaRule: CSSMediaRule,
        CSSSupportsRule: CSSSupportsRule, CSSContainerRule: CSSContainerRule, CSSLayerBlockRule: CSSLayerBlockRule,
        CSSLayerStatementRule: CSSLayerStatementRule, CSSStartingStyleRule: CSSStartingStyleRule, CSSScopeRule: CSSScopeRule,
        CSSKeyframesRule: CSSKeyframesRule, CSSKeyframeRule: CSSKeyframeRule, CSSFontFaceRule: CSSFontFaceRule,
        CSSMarginRule: CSSMarginRule, CSSPageRule: CSSPageRule, CSSCounterStyleRule: CSSCounterStyleRule,
        CSSFontPaletteValuesRule: CSSFontPaletteValuesRule, CSSPropertyRule: CSSPropertyRule,
        CSSViewTransitionRule: CSSViewTransitionRule, CSSPositionTryRule: CSSPositionTryRule,
        CSSFontFeatureValuesMap: CSSFontFeatureValuesMap, CSSFontFeatureValuesRule: CSSFontFeatureValuesRule,
        CSSImportRule: CSSImportRule, CSSNamespaceRule: CSSNamespaceRule,
    };
    for (const name in classes) g[name] = classes[name];
})();
