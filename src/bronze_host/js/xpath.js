// XPath 1.0 (W3C) and DOM Level 3 XPath over the DOM: document.evaluate,
// createExpression and createNSResolver, XPathEvaluator, XPathExpression and
// XPathResult.
//
// An expression is parsed once into closures of (node, position, size) that
// answer a value: a boolean, a number, a string, or a node-set, which is an
// array of nodes, each there once, in document order.
//
// In an HTML document a name test without a prefix matches the HTML elements of
// that name, in any case. Every other element with a namespace (an <svg>, all
// of an XHTML document) takes a prefix the resolver knows, or local-name().
(function () {
    'use strict';

    const g = globalThis;
    const host = __bro_dom_extras;

    const ELEMENT = 1, ATTRIBUTE = 2, TEXT = 3, CDATA = 4, PI = 7, COMMENT = 8, DOCUMENT = 9, FRAGMENT = 11;
    const NAMESPACE = 13;
    const XHTML = 'http://www.w3.org/1999/xhtml';
    const XML = 'http://www.w3.org/XML/1998/namespace';
    const XMLNS = 'http://www.w3.org/2000/xmlns/';

    function domException(message, name) {
        return typeof g.DOMException === 'function' ? new g.DOMException(message, name) : new Error(message);
    }
    function syntaxError(source, why) {
        return domException("The string '" + source + "' is not a valid XPath expression: " + why + '.', 'SyntaxError');
    }

    // ---- the tree, as XPath sees it ------------------------------------------

    // The namespace node of an element (XPath 1.0 §5.4): `name` its prefix,
    // '' for the default one.
    class XPathNamespace {
        constructor(owner, prefix, uri) {
            this.ownerElement = owner;
            this.prefix = prefix || null;
            this.nodeName = this.localName = prefix;
            this.namespaceURI = this.nodeValue = this.textContent = uri;
            this.nodeType = NAMESPACE;
        }
        get ownerDocument() { return this.ownerElement.ownerDocument; }
        get parentNode() { return null; }
        get childNodes() { return []; }
    }

    function parentOf(n) {
        return n.nodeType === ATTRIBUTE || n.nodeType === NAMESPACE ? n.ownerElement : n.parentNode;
    }
    // The children XPath has: a doctype is none.
    function childrenOf(n) {
        const t = n.nodeType;
        if (t !== ELEMENT && t !== DOCUMENT && t !== FRAGMENT) return [];
        const kids = Array.from(n.childNodes);
        return t === DOCUMENT ? kids.filter((k) => k.nodeType !== 10) : kids;
    }
    function attributesOf(n) {
        if (n.nodeType !== ELEMENT) return [];
        return Array.from(n.attributes).filter((a) => a.name !== 'xmlns' && !a.name.startsWith('xmlns:'));
    }
    function namespacesOf(n) {
        if (n.nodeType !== ELEMENT) return [];
        const found = new Map([['xml', XML]]);
        for (let e = n; e && e.nodeType === ELEMENT; e = e.parentNode) {
            const declare = (prefix, uri) => { if (!found.has(prefix)) found.set(prefix, uri); };
            for (const a of e.attributes) {
                if (a.name === 'xmlns') declare('', a.value);
                else if (a.name.startsWith('xmlns:')) declare(a.name.slice(6), a.value);
            }
            if (e.namespaceURI) declare(e.prefix || '', e.namespaceURI);
        }
        const out = [];
        for (const [prefix, uri] of found) if (uri) out.push(new XPathNamespace(n, prefix, uri));
        return out;
    }
    function rootOf(n) {
        for (let p = parentOf(n); p; p = parentOf(n)) n = p;
        return n;
    }
    function documentOf(n) { return n.nodeType === DOCUMENT ? n : n.ownerDocument; }

    function textBelow(n, out) {
        for (const k of childrenOf(n)) {
            if (k.nodeType === TEXT || k.nodeType === CDATA) out.push(k.nodeValue);
            else if (k.nodeType === ELEMENT) textBelow(k, out);
        }
        return out;
    }
    function stringValue(n) {
        switch (n.nodeType) {
            case ELEMENT: case DOCUMENT: case FRAGMENT: return textBelow(n, []).join('');
            default: return n.nodeValue === null || n.nodeValue === undefined ? '' : n.nodeValue;
        }
    }

    // A node's place: the index at each level from the root down. Namespace
    // nodes come before attributes and attributes before children.
    function makeOrder() {
        const indexes = new Map();
        const places = new Map();
        function indexIn(parent, n) {
            let m = indexes.get(parent);
            if (!m) {
                m = new Map();
                childrenOf(parent).forEach((k, i) => m.set(k, i));
                indexes.set(parent, m);
            }
            return m.get(n);
        }
        function placeOf(n) {
            let p = places.get(n);
            if (p) return p;
            const parent = parentOf(n);
            if (!parent) p = [];
            else if (n.nodeType === NAMESPACE) p = placeOf(parent).concat(-2, n.nodeName);
            else if (n.nodeType === ATTRIBUTE) p = placeOf(parent).concat(-1, attributesOf(parent).findIndex((a) => a.name === n.name));
            else p = placeOf(parent).concat(indexIn(parent, n));
            places.set(n, p);
            return p;
        }
        return (a, b) => {
            const x = placeOf(a), y = placeOf(b);
            for (let i = 0; i < x.length && i < y.length; i++) if (x[i] !== y[i]) return x[i] < y[i] ? -1 : 1;
            return x.length - y.length;
        };
    }

    // Each node once, in document order.
    function sorted(nodes) {
        if (nodes.length < 2) return nodes;
        const seen = new Set(), names = new Map();
        const once = nodes.filter((n) => {
            if (n.nodeType === NAMESPACE) {
                // Made afresh at each step: the same one is the same prefix of the same element.
                let of = names.get(n.ownerElement);
                if (!of) names.set(n.ownerElement, of = new Set());
                if (of.has(n.nodeName)) return false;
                of.add(n.nodeName);
                return true;
            }
            if (seen.has(n)) return false;
            seen.add(n);
            return true;
        });
        return once.sort(makeOrder());
    }

    // ---- axes ------------------------------------------------------------------

    function descend(n, out) {
        for (const k of childrenOf(n)) {
            out.push(k);
            descend(k, out);
        }
        return out;
    }
    function siblings(n, after) {
        const parent = n.nodeType === ATTRIBUTE || n.nodeType === NAMESPACE ? null : n.parentNode;
        if (!parent) return [];
        const kids = childrenOf(parent), at = kids.indexOf(n);
        return after ? kids.slice(at + 1) : kids.slice(0, at).reverse();
    }
    function ancestors(n) {
        const out = [];
        for (let p = parentOf(n); p; p = parentOf(p)) out.push(p);
        return out;
    }

    // Nodes nearest first, which is what position() counts in: the reverse
    // axes run backwards through the document.
    const AXES = {
        'child': childrenOf,
        'descendant': (n) => descend(n, []),
        'descendant-or-self': (n) => descend(n, [n]),
        'parent': (n) => { const p = parentOf(n); return p ? [p] : []; },
        'ancestor': ancestors,
        'ancestor-or-self': (n) => [n].concat(ancestors(n)),
        'self': (n) => [n],
        'following-sibling': (n) => siblings(n, true),
        'preceding-sibling': (n) => siblings(n, false),
        'following': (n) => {
            const out = [];
            // What follows an attribute begins with its element's content.
            if (n.nodeType === ATTRIBUTE || n.nodeType === NAMESPACE) descend(n = n.ownerElement, out);
            for (let e = n; e; e = e.parentNode) for (const s of siblings(e, true)) descend(s, (out.push(s), out));
            return out;
        },
        'preceding': (n) => {
            const out = [];
            if (n.nodeType === ATTRIBUTE || n.nodeType === NAMESPACE) n = n.ownerElement;
            for (let e = n; e; e = e.parentNode)
                for (const s of siblings(e, false)) for (const d of descend(s, [s]).reverse()) out.push(d);
            return out;
        },
        'attribute': attributesOf,
        'namespace': namespacesOf,
    };
    const REVERSE = [AXES.ancestor, AXES['ancestor-or-self'], AXES['preceding-sibling'], AXES.preceding];

    // ---- values -----------------------------------------------------------------

    const isSet = Array.isArray;

    function toNumber(v) {
        if (typeof v === 'number') return v;
        if (typeof v === 'boolean') return v ? 1 : 0;
        const m = /^[ \t\r\n]*(-?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+))[ \t\r\n]*$/.exec(toStr(v));
        return m ? parseFloat(m[1]) : NaN;
    }
    function numberText(v) {
        if (Number.isNaN(v)) return 'NaN';
        if (v === 0) return '0';
        if (!Number.isFinite(v)) return v < 0 ? '-Infinity' : 'Infinity';
        const s = String(v), e = s.indexOf('e');
        if (e < 0) return s;
        // XPath writes no exponents.
        const sign = v < 0 ? '-' : '';
        const mantissa = s.slice(sign.length, e), power = Number(s.slice(e + 1));
        const [whole, part = ''] = mantissa.split('.');
        const digits = whole + part, point = whole.length + power;
        if (point <= 0) return sign + '0.' + '0'.repeat(-point) + digits;
        if (point >= digits.length) return sign + digits + '0'.repeat(point - digits.length);
        return sign + digits.slice(0, point) + '.' + digits.slice(point);
    }
    function toStr(v) {
        if (typeof v === 'string') return v;
        if (typeof v === 'number') return numberText(v);
        if (typeof v === 'boolean') return v ? 'true' : 'false';
        return v.length ? stringValue(v[0]) : '';
    }
    function toBool(v) {
        if (typeof v === 'boolean') return v;
        if (typeof v === 'number') return v !== 0 && !Number.isNaN(v);
        return v.length > 0;
    }

    const COMPARE = {
        '=': (a, b) => a === b,
        '!=': (a, b) => a !== b,
        '<': (a, b) => a < b,
        '<=': (a, b) => a <= b,
        '>': (a, b) => a > b,
        '>=': (a, b) => a >= b,
    };
    // A comparison with a node-set holds when it does for some node (§3.4).
    function compare(op, a, b) {
        const test = COMPARE[op], equality = op === '=' || op === '!=';
        if (isSet(a) && isSet(b)) {
            const convert = equality ? stringValue : (n) => toNumber(stringValue(n));
            const right = b.map(convert);
            return a.some((n) => { const x = convert(n); return right.some((y) => test(x, y)); });
        }
        if (isSet(a) || isSet(b)) {
            const other = isSet(a) ? b : a;
            if (typeof other === 'boolean')
                return equality ? test(toBool(a), toBool(b)) : test(toNumber(toBool(a)), toNumber(toBool(b)));
            const convert = equality && typeof other === 'string' ? stringValue : (n) => toNumber(stringValue(n));
            const fixed = equality ? other : toNumber(other);
            return isSet(a) ? a.some((n) => test(convert(n), fixed)) : b.some((n) => test(fixed, convert(n)));
        }
        if (!equality) return test(toNumber(a), toNumber(b));
        if (typeof a === 'boolean' || typeof b === 'boolean') return test(toBool(a), toBool(b));
        if (typeof a === 'number' || typeof b === 'number') return test(toNumber(a), toNumber(b));
        return test(a, b);
    }

    // ---- the function library (§4) -------------------------------------------------

    function round(v) { return Number.isFinite(v) ? Math.floor(v + 0.5) : v; }
    // Characters as XPath counts them: code points.
    const chars = (s) => Array.from(s);

    function nameOf(set, read) { return set.length ? read(set[0]) || '' : ''; }
    function qualifiedName(n) {
        switch (n.nodeType) {
            case ELEMENT: return n.prefix ? n.prefix + ':' + n.localName : n.localName;
            case ATTRIBUTE: case PI: case NAMESPACE: return n.nodeName;
            default: return '';
        }
    }
    function localName(n) {
        return n.nodeType === PI ? n.nodeName : n.nodeType === ELEMENT || n.nodeType === ATTRIBUTE || n.nodeType === NAMESPACE ? n.localName : '';
    }
    function namespaceName(n) { return n.nodeType === ELEMENT || n.nodeType === ATTRIBUTE ? n.namespaceURI : ''; }

    function languageOf(n) {
        for (let e = n.nodeType === ELEMENT ? n : parentOf(n); e && e.nodeType === ELEMENT; e = e.parentNode) {
            const v = e.getAttribute('xml:lang');
            if (v !== null) return v;
            const html = e.namespaceURI === XHTML ? e.getAttribute('lang') : null;
            if (html !== null) return html;
        }
        return null;
    }

    function elementsById(value, context) {
        const doc = documentOf(context);
        const ids = (isSet(value) ? value.map(stringValue).join(' ') : toStr(value)).split(/[ \t\r\n]+/).filter((s) => s);
        const out = [];
        for (const id of ids) {
            const el = doc && doc.getElementById(id);
            if (el) out.push(el);
        }
        return sorted(out);
    }

    // name: [fewest arguments, most, (args, node, position, size) => value,
    //        the arguments that must be node-sets]
    const FUNCTIONS = {
        'last': [0, 0, (a, n, pos, size) => size],
        'position': [0, 0, (a, n, pos) => pos],
        'count': [1, 1, (a) => a[0].length, [0]],
        'id': [1, 1, (a, n) => elementsById(a[0], n)],
        'local-name': [0, 1, (a, n) => nameOf(a.length ? a[0] : [n], localName), [0]],
        'namespace-uri': [0, 1, (a, n) => nameOf(a.length ? a[0] : [n], namespaceName), [0]],
        'name': [0, 1, (a, n) => nameOf(a.length ? a[0] : [n], qualifiedName), [0]],
        'string': [0, 1, (a, n) => (a.length ? toStr(a[0]) : stringValue(n))],
        'concat': [2, Infinity, (a) => a.map(toStr).join('')],
        'starts-with': [2, 2, (a) => toStr(a[0]).startsWith(toStr(a[1]))],
        'contains': [2, 2, (a) => toStr(a[0]).includes(toStr(a[1]))],
        'substring-before': [2, 2, (a) => { const s = toStr(a[0]); return s.slice(0, Math.max(0, s.indexOf(toStr(a[1])))); }],
        'substring-after': [2, 2, (a) => {
            const s = toStr(a[0]), t = toStr(a[1]), i = s.indexOf(t);
            return i < 0 ? '' : s.slice(i + t.length);
        }],
        'substring': [2, 3, (a) => {
            const from = round(toNumber(a[1])), to = a.length > 2 ? from + round(toNumber(a[2])) : Infinity;
            return chars(toStr(a[0])).filter((c, i) => i + 1 >= from && i + 1 < to).join('');
        }],
        'string-length': [0, 1, (a, n) => chars(a.length ? toStr(a[0]) : stringValue(n)).length],
        'normalize-space': [0, 1, (a, n) =>
            (a.length ? toStr(a[0]) : stringValue(n)).split(/[ \t\r\n]+/).filter((s) => s).join(' ')],
        'translate': [3, 3, (a) => {
            const from = chars(toStr(a[1])), to = chars(toStr(a[2]));
            return chars(toStr(a[0])).map((c) => { const i = from.indexOf(c); return i < 0 ? c : i < to.length ? to[i] : ''; }).join('');
        }],
        'boolean': [1, 1, (a) => toBool(a[0])],
        'not': [1, 1, (a) => !toBool(a[0])],
        'true': [0, 0, () => true],
        'false': [0, 0, () => false],
        'lang': [1, 1, (a, n) => {
            const have = languageOf(n), want = toStr(a[0]).toLowerCase();
            return have !== null && (have.toLowerCase() === want || have.toLowerCase().startsWith(want + '-'));
        }],
        'number': [0, 1, (a, n) => toNumber(a.length ? a[0] : stringValue(n))],
        'sum': [1, 1, (a) => a[0].reduce((t, n) => t + toNumber(stringValue(n)), 0), [0]],
        'floor': [1, 1, (a) => Math.floor(toNumber(a[0]))],
        'ceiling': [1, 1, (a) => Math.ceil(toNumber(a[0]))],
        'round': [1, 1, (a) => round(toNumber(a[0]))],
    };

    // ---- tokens (§3.7) -----------------------------------------------------------------

    const NCNAME = '[\\p{L}_][\\p{L}\\p{N}\\p{M}_.\\-\\u00B7]*';
    const TOKEN = new RegExp(
        '[ \\t\\r\\n]*(?:' +
        '([0-9]+(?:\\.[0-9]*)?|\\.[0-9]+)' +                          // 1 a number
        '|"([^"]*)"|\'([^\']*)\'' +                                   // 2, 3 a literal
        '|(\\.\\.|::|//|!=|<=|>=|[()\\[\\].@,/|+\\-=<>*$])' +         // 4 a symbol
        '|(' + NCNAME + ')(?::(?!:)(?:(' + NCNAME + ')|(\\*)))?' +    // 5 a name, 6 its local part, 7 prefix:*
        ')', 'uy');
    const OPERATOR_NAMES = ['and', 'or', 'mod', 'div'];
    const NODE_TYPES = ['comment', 'text', 'processing-instruction', 'node'];

    // {t: 'number' | 'literal' | 'op' | 'name' | 'end', v, prefix}: an 'op' is a
    // symbol or an operator, a 'name' anything else spelled in letters; a name
    // test's star is the name '*'.
    function tokenize(source) {
        const out = [];
        let at = 0;
        const end = source.replace(/[ \t\r\n]+$/, '').length;
        while (at < end) {
            TOKEN.lastIndex = at;
            const m = TOKEN.exec(source);
            if (!m) throw syntaxError(source, "unexpected character '" + source.slice(at).trim().charAt(0) + "'");
            at = TOKEN.lastIndex;
            const last = out[out.length - 1];
            // A star or an operator's name is an operator after anything that
            // can end an operand.
            const operand = last && !(last.t === 'op' && !(last.v === ')' || last.v === ']' || last.v === '.' || last.v === '..'));
            if (m[1] !== undefined) out.push({ t: 'number', v: parseFloat(m[1]) });
            else if (m[2] !== undefined || m[3] !== undefined) out.push({ t: 'literal', v: m[2] !== undefined ? m[2] : m[3] });
            else if (m[4] !== undefined) {
                if (m[4] === '*' && !operand) out.push({ t: 'name', v: '*', prefix: null });
                else out.push({ t: 'op', v: m[4] });
            } else if (operand && m[6] === undefined && m[7] === undefined) {
                if (!OPERATOR_NAMES.includes(m[5])) throw syntaxError(source, "'" + m[5] + "' is not an operator");
                out.push({ t: 'op', v: m[5] });
            } else if (m[6] !== undefined || m[7] !== undefined) out.push({ t: 'name', v: m[6] || '*', prefix: m[5] });
            else out.push({ t: 'name', v: m[5], prefix: null });
        }
        out.push({ t: 'end', v: 'the end' });
        return out;
    }

    // ---- the grammar (§2, §3) ------------------------------------------------------------

    // A parsed expression is {set, run}: whether it answers a node-set, which is
    // known from the grammar alone, and the closure that evaluates it. The
    // closure of the whole expression is what parse answers.
    function parse(source, resolve) {
        const tokens = tokenize(source);
        let at = 0;
        const peek = (v) => tokens[at].t === 'op' && tokens[at].v === v;
        const take = (v) => (peek(v) ? (at++, true) : false);
        const expect = (v) => { if (!take(v)) throw syntaxError(source, "expected '" + v + "' before '" + tokens[at].v + "'"); };
        const needSet = (e) => { if (!e.set) throw syntaxError(source, 'a node-set is needed here'); return e; };
        const value = (fn) => ({ set: false, run: fn });
        const nodes = (fn) => ({ set: true, run: fn });

        function namespaceFor(prefix) {
            const uri = resolve(prefix);
            if (!uri) throw domException("The prefix '" + prefix + "' does not resolve to a namespace.", 'NamespaceError');
            return uri;
        }

        function binary(next, ops, make) {
            return () => {
                let left = next();
                while (tokens[at].t === 'op' && ops.includes(tokens[at].v)) {
                    const op = tokens[at++].v;
                    left = make(op, left.run, next().run);
                }
                return left;
            };
        }

        const unary = () => {
            let minus = 0;
            while (take('-')) minus++;
            const e = union();
            if (!minus) return e;
            const sign = minus % 2 ? -1 : 1;
            return value((n, p, s) => sign * toNumber(e.run(n, p, s)));
        };
        const multiplicative = binary(unary, ['*', 'div', 'mod'], (op, a, b) => value((n, p, s) => {
            const x = toNumber(a(n, p, s)), y = toNumber(b(n, p, s));
            return op === '*' ? x * y : op === 'div' ? x / y : x % y;
        }));
        const additive = binary(multiplicative, ['+', '-'], (op, a, b) => value((n, p, s) => {
            const x = toNumber(a(n, p, s)), y = toNumber(b(n, p, s));
            return op === '+' ? x + y : x - y;
        }));
        const relational = binary(additive, ['<', '<=', '>', '>='], (op, a, b) => value((n, p, s) => compare(op, a(n, p, s), b(n, p, s))));
        const equality = binary(relational, ['=', '!='], (op, a, b) => value((n, p, s) => compare(op, a(n, p, s), b(n, p, s))));
        const and = binary(equality, ['and'], (op, a, b) => value((n, p, s) => toBool(a(n, p, s)) && toBool(b(n, p, s))));
        const or = binary(and, ['or'], (op, a, b) => value((n, p, s) => toBool(a(n, p, s)) || toBool(b(n, p, s))));

        function union() {
            let left = path();
            while (take('|')) {
                const a = needSet(left).run, b = needSet(path()).run;
                left = nodes((n, p, s) => sorted(a(n, p, s).concat(b(n, p, s))));
            }
            return left;
        }

        function startsStep() {
            const k = tokens[at];
            return k.t === 'name' || (k.t === 'op' && (k.v === '.' || k.v === '..' || k.v === '@'));
        }
        function startsFilter() {
            const k = tokens[at], next = tokens[at + 1];
            if (k.t === 'number' || k.t === 'literal') return true;
            if (k.t === 'op') return k.v === '(' || k.v === '$';
            return k.t === 'name' && next.t === 'op' && next.v === '(' && !(k.prefix === null && NODE_TYPES.includes(k.v));
        }

        function path() {
            if (startsFilter()) {
                let e = primary();
                if (peek('[')) {
                    const inner = needSet(e).run, tests = predicates();
                    e = nodes((n, p, s) => filter(inner(n, p, s), tests));
                }
                if (!peek('/') && !peek('//')) return e;
                return steps(needSet(e).run);
            }
            if (peek('/') || peek('//')) {
                const root = (n) => [rootOf(n)];
                if (peek('/') && !(at++, startsStep())) return nodes(root);
                if (!peek('//')) at--;
                return steps(root);
            }
            return relative((n) => [n]);
        }

        // The steps after a '/' or a '//', from the nodes `from` answers.
        function steps(from) {
            const deep = peek('//');
            at++;
            return relative(from, deep);
        }
        function relative(from, deep = false) {
            for (;;) {
                from = step(from, deep);
                if (!peek('/') && !peek('//')) return nodes(from);
                deep = peek('//');
                at++;
            }
        }

        // One step from the nodes `from` answers, or, `deep`, from each of them
        // and everything below it.
        function step(from, deep) {
            const above = from;
            if (deep) from = walk(above, AXES['descendant-or-self'], () => true, []);
            if (take('.')) return walk(from, AXES.self, () => true, []);
            if (take('..')) return walk(from, AXES.parent, () => true, []);
            let axis = 'child';
            if (take('@')) axis = 'attribute';
            else if (tokens[at].t === 'name' && tokens[at + 1].t === 'op' && tokens[at + 1].v === '::') {
                const k = tokens[at];
                if (k.prefix !== null || !Object.prototype.hasOwnProperty.call(AXES, k.v)) throw syntaxError(source, "there is no axis '" + k.v + "'");
                axis = k.v;
                at += 2;
            }
            const test = nodeTest(axis), tests = predicates();
            // Without a position to count, all the children of everything below
            // are the descendants.
            if (deep && axis === 'child' && !tests.length) return walk(above, AXES.descendant, test, tests);
            return walk(from, AXES[axis], test, tests);
        }

        function nodeTest(axis) {
            const k = tokens[at];
            if (k.t !== 'name') throw syntaxError(source, "expected a node test before '" + k.v + "'");
            at++;
            if (k.prefix === null && NODE_TYPES.includes(k.v) && take('(')) {
                let target = null;
                if (k.v === 'processing-instruction' && tokens[at].t === 'literal') target = tokens[at++].v;
                expect(')');
                switch (k.v) {
                    case 'node': return () => true;
                    case 'text': return (n) => n.nodeType === TEXT || n.nodeType === CDATA;
                    case 'comment': return (n) => n.nodeType === COMMENT;
                    default: return (n) => n.nodeType === PI && (target === null || n.nodeName === target);
                }
            }
            const principal = axis === 'attribute' ? ATTRIBUTE : axis === 'namespace' ? NAMESPACE : ELEMENT;
            const uri = k.prefix === null ? null : namespaceFor(k.prefix);
            if (k.v === '*') return (n) => n.nodeType === principal && (uri === null || n.namespaceURI === uri);
            const name = k.v, folded = name.toLowerCase();
            if (principal === NAMESPACE) return (n) => n.nodeType === NAMESPACE && uri === null && n.localName === name;
            return (n) => {
                if (n.nodeType !== principal || (n.localName !== name && n.localName !== folded)) return false;
                if (uri !== null) return n.localName === name && n.namespaceURI === uri;
                // The names of an HTML element and of its attributes have no case.
                const el = principal === ATTRIBUTE ? n.ownerElement : n;
                if (el && el.namespaceURI === XHTML && isHtmlDocument(documentOf(el)))
                    return n.localName === folded && (principal === ELEMENT || !n.namespaceURI);
                return n.localName === name && !n.namespaceURI;
            };
        }

        function predicates() {
            const out = [];
            while (take('[')) {
                out.push(or().run);
                expect(']');
            }
            return out;
        }

        function primary() {
            const k = tokens[at++];
            if (k.t === 'number' || k.t === 'literal') return value(() => k.v);
            if (k.t === 'op' && k.v === '(') {
                const e = or();
                expect(')');
                return e;
            }
            // No variable is ever bound: the DOM has no way to give one.
            if (k.t === 'op') throw syntaxError(source, tokens[at].t === 'name' ? "the variable '$" + tokens[at].v + "' is not bound" : "a name is needed after '$'");
            const known = k.prefix === null && Object.prototype.hasOwnProperty.call(FUNCTIONS, k.v) ? FUNCTIONS[k.v] : null;
            if (!known) throw syntaxError(source, "there is no function '" + (k.prefix === null ? '' : k.prefix + ':') + k.v + "'");
            const [fewest, most, call, sets = []] = known;
            expect('(');
            const args = [];
            if (!peek(')')) do args.push(or()); while (take(','));
            expect(')');
            if (args.length < fewest || args.length > most) throw syntaxError(source, "'" + k.v + "' was given " + args.length + ' arguments');
            for (const i of sets) if (args[i]) needSet(args[i]);
            const runs = args.map((e) => e.run);
            const fn = (n, p, s) => call(runs.map((run) => run(n, p, s)), n, p, s);
            return k.v === 'id' ? nodes(fn) : value(fn);
        }

        const e = or();
        if (tokens[at].t !== 'end') throw syntaxError(source, "unexpected '" + tokens[at].v + "'");
        return e.run;
    }

    function isHtmlDocument(doc) { return !!doc && (doc.contentType === undefined || doc.contentType === 'text/html'); }

    // The nodes every predicate keeps; a number is a position.
    function filter(list, tests) {
        for (const test of tests) {
            const size = list.length;
            list = list.filter((n, i) => {
                const v = test(n, i + 1, size);
                return typeof v === 'number' ? v === i + 1 : toBool(v);
            });
        }
        return list;
    }

    // One location step from each node `from` answers.
    function walk(from, axis, test, tests) {
        const reverse = REVERSE.includes(axis);
        return (n, p, s) => {
            const start = from(n, p, s);
            // From one node an axis is in order already, or exactly backwards.
            if (start.length === 1) {
                const kept = filter(axis(start[0]).filter(test), tests);
                return reverse ? kept.reverse() : kept;
            }
            let out = [];
            for (const node of start) {
                const kept = filter(axis(node).filter(test), tests);
                out = out.length ? out.concat(kept) : kept;
            }
            return sorted(out);
        };
    }

    // ---- DOM Level 3 XPath ---------------------------------------------------------------------

    const TYPES = {
        ANY_TYPE: 0, NUMBER_TYPE: 1, STRING_TYPE: 2, BOOLEAN_TYPE: 3,
        UNORDERED_NODE_ITERATOR_TYPE: 4, ORDERED_NODE_ITERATOR_TYPE: 5,
        UNORDERED_NODE_SNAPSHOT_TYPE: 6, ORDERED_NODE_SNAPSHOT_TYPE: 7,
        ANY_UNORDERED_NODE_TYPE: 8, FIRST_ORDERED_NODE_TYPE: 9,
    };

    function wrongType(what) {
        return new TypeError("Failed to read the '" + what + "' property from 'XPathResult': The result type is not one that has it.");
    }
    // What the tree's version is counted for: any node of the document.
    function versionOf(node) {
        const doc = documentOf(node);
        return host.treeVersion(node.nodeType === DOCUMENT || node.nodeType === ATTRIBUTE ? doc && doc.documentElement : node);
    }

    class XPathResult {
        constructor() { throw new TypeError('Illegal constructor'); }
        get resultType() { return this._type; }
        get numberValue() {
            if (this._type !== TYPES.NUMBER_TYPE) throw wrongType('numberValue');
            return this._value;
        }
        get stringValue() {
            if (this._type !== TYPES.STRING_TYPE) throw wrongType('stringValue');
            return this._value;
        }
        get booleanValue() {
            if (this._type !== TYPES.BOOLEAN_TYPE) throw wrongType('booleanValue');
            return this._value;
        }
        get singleNodeValue() {
            if (this._type !== TYPES.ANY_UNORDERED_NODE_TYPE && this._type !== TYPES.FIRST_ORDERED_NODE_TYPE) throw wrongType('singleNodeValue');
            return this._value.length ? this._value[0] : null;
        }
        get snapshotLength() {
            if (this._type !== TYPES.UNORDERED_NODE_SNAPSHOT_TYPE && this._type !== TYPES.ORDERED_NODE_SNAPSHOT_TYPE) throw wrongType('snapshotLength');
            return this._value.length;
        }
        get invalidIteratorState() { return isIterator(this._type) && versionOf(this._context) !== this._version; }
        snapshotItem(index) {
            if (this._type !== TYPES.UNORDERED_NODE_SNAPSHOT_TYPE && this._type !== TYPES.ORDERED_NODE_SNAPSHOT_TYPE)
                throw new TypeError("Failed to execute 'snapshotItem' on 'XPathResult': The result type is not a snapshot.");
            const n = this._value[Number(index) >>> 0];
            return n === undefined ? null : n;
        }
        iterateNext() {
            if (!isIterator(this._type)) throw new TypeError("Failed to execute 'iterateNext' on 'XPathResult': The result type is not an iterator.");
            if (this.invalidIteratorState)
                throw domException("Failed to execute 'iterateNext' on 'XPathResult': The document has mutated since the result was returned.", 'InvalidStateError');
            const n = this._value[this._next];
            if (n === undefined) return null;
            this._next++;
            return n;
        }
    }
    for (const name of Object.keys(TYPES)) {
        for (const target of [XPathResult, XPathResult.prototype])
            Object.defineProperty(target, name, { value: TYPES[name], writable: false, configurable: false, enumerable: true });
    }

    function isIterator(type) { return type === TYPES.UNORDERED_NODE_ITERATOR_TYPE || type === TYPES.ORDERED_NODE_ITERATOR_TYPE; }

    function makeResult(value, type, context) {
        if (type === TYPES.ANY_TYPE)
            type = isSet(value) ? TYPES.UNORDERED_NODE_ITERATOR_TYPE
                : typeof value === 'number' ? TYPES.NUMBER_TYPE
                : typeof value === 'string' ? TYPES.STRING_TYPE : TYPES.BOOLEAN_TYPE;
        else if (type === TYPES.NUMBER_TYPE) value = toNumber(value);
        else if (type === TYPES.STRING_TYPE) value = toStr(value);
        else if (type === TYPES.BOOLEAN_TYPE) value = toBool(value);
        else if (!isSet(value)) throw new TypeError("Failed to execute 'evaluate': The result is not a node set, and therefore cannot be converted to the desired type.");
        const r = Object.create(XPathResult.prototype);
        const own = { _type: type, _value: value, _next: 0, _context: context, _version: isIterator(type) ? versionOf(context) : 0 };
        for (const key of Object.keys(own)) Object.defineProperty(r, key, { value: own[key], writable: true, enumerable: false });
        return r;
    }

    // prefix -> namespace URI, from an XPathNSResolver (an object with
    // lookupNamespaceURI, or a function), or null for none.
    function resolverOf(resolver, method) {
        if (resolver === null || resolver === undefined) return () => null;
        if (typeof resolver !== 'function' && typeof resolver !== 'object')
            throw new TypeError("Failed to execute '" + method + "': The resolver provided is not an object.");
        return (prefix) => {
            const uri = typeof resolver === 'function' ? resolver(prefix) : resolver.lookupNamespaceURI(prefix);
            return uri === null || uri === undefined || uri === '' ? null : String(uri);
        };
    }

    // The namespace `prefix` stands for at a node: what xmlns attributes say,
    // and what the elements above are named by.
    function lookupNamespace(node, prefix) {
        prefix = prefix === null || prefix === undefined ? '' : String(prefix);
        if (prefix === 'xml') return XML;
        if (prefix === 'xmlns') return XMLNS;
        const start = node.nodeType === DOCUMENT ? node.documentElement : node.nodeType === ELEMENT ? node : parentOf(node);
        for (let e = start; e && e.nodeType === ELEMENT; e = e.parentNode) {
            if (e.namespaceURI && (e.prefix || '') === prefix) return e.namespaceURI;
            const v = e.getAttribute(prefix ? 'xmlns:' + prefix : 'xmlns');
            if (v !== null) return v || null;
        }
        return null;
    }
    // A DOM node is a resolver too, whether or not it has the method.
    function resolverFor(resolver, method) {
        if (resolver && typeof resolver === 'object' && typeof resolver.nodeType === 'number' && typeof resolver.lookupNamespaceURI !== 'function')
            return (prefix) => lookupNamespace(resolver, prefix);
        return resolverOf(resolver, method);
    }

    const CONTEXTS = [ELEMENT, ATTRIBUTE, TEXT, CDATA, PI, COMMENT, DOCUMENT, FRAGMENT, NAMESPACE];
    function checkContext(node) {
        if (!node || typeof node !== 'object' || typeof node.nodeType !== 'number')
            throw new TypeError("Failed to execute 'evaluate': The context node provided is not of type 'Node'.");
        if (!CONTEXTS.includes(node.nodeType))
            throw domException("Failed to execute 'evaluate': The node provided is a node XPath has no use for.", 'NotSupportedError');
    }
    function resultType(type) {
        type = type === undefined ? 0 : Number(type) & 0xffff;
        if (type > 9) throw domException("Failed to execute 'evaluate': The result type is not one of XPathResult's.", 'NotSupportedError');
        return type;
    }

    class XPathExpression {
        constructor() { throw new TypeError('Illegal constructor'); }
        // `result`, an XPathResult to use again, is taken and left alone.
        evaluate(contextNode, type, result) {
            checkContext(contextNode);
            const wanted = resultType(type);
            return makeResult(this._run(contextNode, 1, 1), wanted, contextNode);
        }
    }

    function createExpression(expression, resolver) {
        if (arguments.length < 1) throw new TypeError("Failed to execute 'createExpression': 1 argument required, but only 0 present.");
        const e = Object.create(XPathExpression.prototype);
        Object.defineProperty(e, '_run', { value: parse(String(expression), resolverFor(resolver, 'createExpression')) });
        return e;
    }
    function evaluate(expression, contextNode, resolver, type, result) {
        if (arguments.length < 2) throw new TypeError("Failed to execute 'evaluate': 2 arguments required, but only " + arguments.length + ' present.');
        checkContext(contextNode);
        const wanted = resultType(type);
        return makeResult(parse(String(expression), resolverFor(resolver, 'evaluate'))(contextNode, 1, 1), wanted, contextNode);
    }
    function createNSResolver(node) {
        if (!node || typeof node.nodeType !== 'number') throw new TypeError("Failed to execute 'createNSResolver': parameter 1 is not of type 'Node'.");
        return { lookupNamespaceURI(prefix) { return lookupNamespace(node, prefix); } };
    }

    class XPathEvaluator {}
    for (const target of [XPathEvaluator.prototype, g.Document && g.Document.prototype, g.document]) {
        if (!target) continue;
        for (const [name, fn] of Object.entries({ createExpression, evaluate, createNSResolver }))
            Object.defineProperty(target, name, { value: fn, writable: true, configurable: true, enumerable: true });
    }

    g.XPathResult = XPathResult;
    g.XPathExpression = XPathExpression;
    g.XPathEvaluator = XPathEvaluator;
})();
