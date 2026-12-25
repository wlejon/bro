// Formulas for bro.doc: MathML to and from Office's own markup (OMML), and MathML
// as LaTeX. `office.math` has what the documents' modules use.

(function () {
    const office = globalThis.__bro_office;
    const { esc, el, kids, kid, textOf } = office;

    // ---- MathML as a tree ----------------------------------------------------------------

    const local = (name) => name.slice(name.indexOf(':') + 1);
    // Without prefixes, annotations and the white space between elements.
    const tidy = (n) => {
        const name = local(n.name), leaf = /^(mi|mn|mo|mtext|ms)$/.test(name), children = [];
        for (const c of n.children) {
            if (typeof c === 'string') {
                if (leaf) children.push(c);
            } else if (!/^annotation/.test(local(c.name))) {
                children.push(leaf ? textOf(c) : tidy(c));
            }
        }
        if (name === 'semantics' && children.length) return children[0];
        const attrs = {};
        for (const k in n.attrs) attrs[local(k)] = n.attrs[k];
        return { name, attrs, children: leaf ? [children.join('').replace(/[ \t\r\n]+/g, ' ').replace(/^ | $/g, '')] : children };
    };
    const find = (n) => {
        if (local(n.name) === 'math') return n;
        for (const c of kids(n)) {
            const m = find(c);
            if (m) return m;
        }
        return null;
    };
    // MathML, a string or a node that was read, as such a tree.
    const treeOf = (x) => {
        const node = typeof x === 'string' ? find(/<[\w.-]+:math[\s>]/.test(x) ? office.parseXml(x.slice(x.search(/<[\w.-]+:math[\s>]/))) : office.parseHtml(x)) : find(x);
        if (!node) throw new TypeError('doc: a formula is a <math> element, or LaTeX in `latex`');
        return tidy(node);
    };
    const said = (n) => typeof n === 'string' ? n : n.children.map(said).join('');
    // The formula of a run or a block: { tree, display }.
    const formula = (r) => {
        const source = r.math !== undefined ? r.math : globalThis.bro.math.fromLatex(String(r.latex), { display: r.type === 'math' || !!r.display }), tree = treeOf(source);
        return { tree, display: r.type === 'math' || !!r.display || tree.attrs.display === 'block' };
    };

    const NARY = /^[\u2211\u220f\u2210\u22c0-\u22c3\u222b-\u2233\u2a00-\u2a1c]$/;
    const RELATION = /^[=<>\u2208-\u220d\u223c-\u228b\u2190-\u21ff\u27f5-\u27ff\u2a7d\u2a7e:;,]$/;
    const COMBINING = { '^': '\u0302', '\u02c6': '\u0302', '~': '\u0303', '\u02dc': '\u0303', '\u00af': '\u0304', '\u02c9': '\u0304', '\u02d9': '\u0307', '\u00a8': '\u0308', '\u02c7': '\u030c', '\u02d8': '\u0306', '\u00b4': '\u0301', '`': '\u0300', '\u02da': '\u030a', '\u2192': '\u20d7', '\u2190': '\u20d6', '\u2194': '\u20e1' };
    const SPACING = Object.fromEntries(Object.entries(COMBINING).reverse().map(([k, v]) => [v, k]));
    Object.assign(SPACING, { '\u0302': '^', '\u0303': '~', '\u0304': '\u00af', '\u0305': '\u203e' });
    const BRACES = /^[\u23de\u23df\u23b4\u23b5\u23dc\u23dd]$/;

    // ---- MathML to OMML --------------------------------------------------------------------

    const FONT = '<w:rFonts w:ascii="Cambria Math" w:hAnsi="Cambria Math"/>';
    const mval = (name, v) => el('m:' + name, { 'm:val': String(v) });
    const part = (name, inner) => el('m:' + name, {}, inner);
    const run = (text, look, at) => {
        if (!text) return '';
        const color = at.color && office.color(at.color);
        return el('m:r', {}, (look ? part('rPr', look) : '') + el('w:rPr', {}, FONT + (color ? el('w:color', { 'w:val': color }) : '')) + '<m:t' + (/^\s|\s$/.test(text) ? ' xml:space="preserve"' : '') + '>' + esc(text) + '</m:t>');
    };
    // A letter's variant as OMML's script and style.
    const lookOf = (variant) => {
        const v = variant || '', script = ['double-struck', 'script', 'fraktur', 'sans-serif', 'monospace'].find((s) => v.includes(s));
        const style = v.includes('bold') ? (v.includes('italic') ? 'bi' : 'b') : v.includes('italic') ? 'i' : v ? 'p' : '';
        return (script ? mval('scr', script) : '') + (style ? mval('sty', style) : '');
    };
    const widthOf = (v) => {
        const m = /^(-?[\d.]+)(em|ex|pt|px)?$/.exec(v || '');
        return m ? Number(m[1]) * ({ ex: 0.5, pt: 1 / 11, px: 1 / 15 }[m[2]] || 1) : 0;
    };
    const blank = (w) => w <= 0.05 ? '' : w < 0.2 ? '\u2009' : w < 0.24 ? '\u205f' : w < 0.4 ? '\u2005' : w < 0.8 ? '\u2002' : '\u2003'.repeat(Math.min(8, Math.round(w)));
    // Rows and styles that only group hold what is beside them.
    const flat = (list) => list.flatMap((n) => (n.name === 'mrow' && !fences(n)) || n.name === 'mpadded' ? flat(n.children) : [n]);
    const isFence = (n, form) => !!n && n.name === 'mo' && (n.attrs.fence === 'true' || n.attrs.stretchy === 'true') && n.attrs.form === form;
    const OPEN = /^[([{\u27e8\u230a\u2308\u27e6\u27ee]$/, CLOSE = /^[)\]}\u27e9\u230b\u2309\u27e7\u27ef]$/;
    // A row between brackets that grow with it: { open, close, inner }.
    const fences = (n) => {
        const c = n.children, first = c[0], last = c[c.length - 1];
        if (n.name !== 'mrow' || !c.length) return null;
        const plain = (x, re) => !!x && x.name === 'mo' && re.test(said(x)) && x.attrs.stretchy !== 'false' && x.attrs.form === undefined;
        if (c.length > 1 && plain(first, OPEN) && plain(last, CLOSE)) return { open: said(first), close: said(last), inner: c.slice(1, -1) };
        const a = isFence(first, 'prefix'), b = c.length > 1 && isFence(last, 'postfix'), sure = (x) => x.attrs.fence === 'true';
        return (a && b) || (a && sure(first)) || (b && sure(last)) ? { open: a ? said(first) : '', close: b ? said(last) : '', inner: c.slice(a ? 1 : 0, b ? -1 : undefined) } : null;
    };
    const delimited = (open, close, parts, separator) => part('d', part('dPr', mval('begChr', open) + (parts.length > 1 ? mval('sepChr', separator) : '') + mval('endChr', close)) + parts.map((p) => part('e', p)).join(''));

    const row = (list, at) => {
        const nodes = flat(list);
        let out = '';
        for (let i = 0; i < nodes.length; i++) {
            const n = nodes[i], base = /^m(sub|sup|subsup|under|over|underover)$/.test(n.name) ? flat([n.children[0] || { name: 'mrow', children: [] }])[0] : n;
            if (!base || base.name !== 'mo' || !NARY.test(said(base))) {
                out += one(n, at);
                continue;
            }
            // A sum has what comes after it, up to the next relation, as its own.
            const inside = [];
            while (i + 1 < nodes.length && !(nodes[i + 1].name === 'mo' && RELATION.test(said(nodes[i + 1])))) inside.push(nodes[++i]);
            const c = n.children, under = /sub|under/.test(n.name) ? c[1] : null, over = /subsup|underover/.test(n.name) ? c[2] : /^m(sup|over)$/.test(n.name) ? c[1] : null;
            out += part('nary', [
                part('naryPr', mval('chr', said(base)) + mval('limLoc', /under|over/.test(n.name) ? 'undOvr' : 'subSup') + (under ? '' : mval('subHide', 1)) + (over ? '' : mval('supHide', 1))),
                part('sub', under ? row([under], at) : ''), part('sup', over ? row([over], at) : ''), part('e', row(inside, at)),
            ]);
        }
        return out;
    };
    const table = (n, at) => {
        const rows = n.children.filter((r) => /^m(tr|labeledtr)$/.test(r.name)).map((r) => r.children.filter((c) => c.name === 'mtd').slice(r.name === 'mlabeledtr' ? 1 : 0).map((c) => row(c.children, at)));
        const count = Math.max(1, ...rows.map((r) => r.length)), sides = (n.attrs.columnalign || 'center').trim().split(/\s+/), gaps = (n.attrs.columnspacing || '').trim().split(/\s+/);
        if ((sides[0] === 'right' && sides[1] === 'left' && widthOf(gaps[0]) === 0) || (count === 1 && (sides[0] === 'left' || n.attrs.displaystyle === 'true'))) return part('eqArr', rows.map((r) => part('e', r.join(run('&', '', {})))).join(''));
        const mcs = Array.from({ length: count }, (_, i) => part('mc', part('mcPr', mval('count', 1) + mval('mcJc', sides[Math.min(i, sides.length - 1)]))));
        return part('m', part('mPr', part('mcs', mcs.join(''))) + rows.map((r) => part('mr', Array.from({ length: count }, (_, i) => part('e', r[i] || '')).join(''))).join(''));
    };
    const one = (n, at) => {
        const c = n.children, a = n.attrs, arg = (i) => c[i] ? row([c[i]], at) : '', variant = a.mathvariant === undefined ? at.variant : a.mathvariant, here = a.mathcolor || a.color ? { ...at, color: a.mathcolor || a.color } : at;
        const scripts = (name, ...parts) => part(name, parts.map(([k, x]) => part(k, x)).join(''));
        switch (n.name) {
            case 'mi': {
                const t = said(n);
                return run(t, lookOf(variant || (Array.from(t).length > 1 ? 'normal' : '')), here);
            }
            case 'mn': return run(said(n), lookOf(variant), here);
            case 'mo': return run(said(n), lookOf(variant), here);
            case 'mtext': return run(said(n), '<m:nor/>', here);
            case 'ms': return run('"' + said(n) + '"', '<m:nor/>', here);
            case 'mspace': return run(blank(widthOf(a.width)), '', at);
            case 'mrow': {
                const f = fences(n);
                if (!f) return row(c, here);
                const parts = [[]];
                let separator = '|';
                for (const x of f.inner) {
                    if (isFence(x, 'infix')) {
                        separator = said(x);
                        parts.push([]);
                    } else parts[parts.length - 1].push(x);
                }
                return delimited(f.open, f.close, parts.map((p) => row(p, here)), separator);
            }
            case 'mfenced': return delimited(a.open === undefined ? '(' : a.open, a.close === undefined ? ')' : a.close, c.length ? c.map((x) => row([x], here)) : [''], (a.separators === undefined ? ',' : a.separators.trim())[0] || '');
            case 'mfrac': {
                const type = /^0(\.0*)?[a-z]*$/.test(a.linethickness || '') ? 'noBar' : a.bevelled === 'true' ? 'skw' : '';
                return part('f', (type ? part('fPr', mval('type', type)) : '') + part('num', arg(0)) + part('den', arg(1)));
            }
            case 'msqrt': return part('rad', part('radPr', mval('degHide', 1)) + '<m:deg/>' + part('e', row(c, here)));
            case 'mroot': return part('rad', part('deg', arg(1)) + part('e', arg(0)));
            case 'msup': return scripts('sSup', ['e', arg(0)], ['sup', arg(1)]);
            case 'msub': return scripts('sSub', ['e', arg(0)], ['sub', arg(1)]);
            case 'msubsup': return scripts('sSubSup', ['e', arg(0)], ['sub', arg(1)], ['sup', arg(2)]);
            case 'mmultiscripts': {
                const mark = c.findIndex((x) => x.name === 'mprescripts'), after = (mark < 0 ? c.slice(1) : c.slice(1, mark)), before = mark < 0 ? [] : c.slice(mark + 1), get = (x) => x && x.name !== 'none' ? row([x], at) : '';
                let out = arg(0);
                for (let i = 0; i < after.length; i += 2) out = scripts('sSubSup', ['e', out], ['sub', get(after[i])], ['sup', get(after[i + 1])]);
                for (let i = 0; i < before.length; i += 2) out = scripts('sPre', ['sub', get(before[i])], ['sup', get(before[i + 1])], ['e', out]);
                return out;
            }
            case 'munder': case 'mover': {
                const below = n.name === 'munder', sign = c[1] && c[1].name === 'mo' ? said(c[1]) : '', pos = mval('pos', below ? 'bot' : 'top');
                if (/^[_\u203e\u0332\u0305]$/.test(sign) || (sign === '\u00af' && (below || (c[1].attrs.stretchy === 'true')))) return part('bar', part('barPr', pos) + part('e', arg(0)));
                if (BRACES.test(sign)) return part('groupChr', part('groupChrPr', mval('chr', sign) + pos + mval('vertJc', below ? 'top' : 'bot')) + part('e', arg(0)));
                if (!below && COMBINING[sign] && (a.accent === 'true' || !/[\u2190-\u21ff]/.test(sign))) return part('acc', part('accPr', mval('chr', COMBINING[sign])) + part('e', arg(0)));
                return below ? scripts('limLow', ['e', arg(0)], ['lim', arg(1)]) : scripts('limUpp', ['e', arg(0)], ['lim', arg(1)]);
            }
            case 'munderover': return scripts('limUpp', ['e', scripts('limLow', ['e', arg(0)], ['lim', arg(1)])], ['lim', arg(2)]);
            case 'mtable': return table(n, here);
            case 'menclose': {
                const kinds = (a.notation || 'longdiv').split(/\s+/), has = (k) => kinds.includes(k), box = has('box') || has('roundedbox') || has('circle');
                const hidden = ['top', 'bottom', 'left', 'right'].map((s) => box || has(s) ? '' : mval('hide' + { top: 'Top', bottom: 'Bot', left: 'Left', right: 'Right' }[s], 1)).join('');
                const struck = [['horizontalstrike', 'strikeH'], ['verticalstrike', 'strikeV'], ['updiagonalstrike', 'strikeBLTR'], ['downdiagonalstrike', 'strikeTLBR']].map(([k, m]) => has(k) ? mval(m, 1) : '').join('');
                return part('borderBox', (hidden || struck ? part('borderBoxPr', hidden + struck) : '') + part('e', row(c, here)));
            }
            case 'mphantom': return part('phant', part('phantPr', mval('show', 0)) + part('e', row(c, here)));
            case 'mstyle': case 'math': return row(c, { ...here, variant });
            case 'maction': return arg(0);
            case 'none': case 'mprescripts': case 'maligngroup': case 'malignmark': return '';
            default: return row(c.filter((x) => typeof x !== 'string'), here);
        }
    };
    // `display`: on a line of its own, at `align`.
    const toOmml = (tree, display, align) => {
        const math = part('oMath', row(tree.children, {}));
        return display ? part('oMathPara', (align && align !== 'center' && align !== 'justify' ? part('oMathParaPr', mval('jc', align)) : '') + math) : math;
    };

    // ---- OMML to MathML -------------------------------------------------------------------------

    const attrOf = (n, ...names) => {
        for (const name of names) n = kid(n, 'm:' + name);
        return n ? n.attrs['m:val'] : undefined;
    };
    const on = (n, ...names) => {
        let x = n;
        for (const name of names) x = kid(x, 'm:' + name);
        return !!x && !/^(0|off|false)$/.test(x.attrs['m:val'] === undefined ? '1' : x.attrs['m:val']);
    };
    const mo = (t, attrs) => el('mo', attrs || {}, esc(t));
    const TOKEN = /\d+(?:[.,]\d+)*|\p{L}\p{M}*|\s+|[^]/gu;
    const tokens = (r) => {
        const text = kids(r).map((c) => c.name === 'm:t' ? textOf(c) : c.name === 'w:br' ? '\n' : '').join(''), p = kid(r, 'm:rPr'), style = attrOf(p, 'sty'), script = attrOf(p, 'scr');
        if (!text) return [];
        if (on(p, 'nor')) return ['<mtext>' + esc(text.replace(/^ | $/g, '\u00a0')) + '</mtext>'];
        const bold = style === 'b' || style === 'bi', variant = script && script !== 'roman' ? (bold ? 'bold-' : '') + script : { p: 'normal', b: 'bold', bi: 'bold-italic' }[style];
        const out = [], word = variant && variant !== 'bold-italic' ? /\p{L}+/gu : null;
        const push = (t) => {
            if (/^\d/.test(t)) out.push(el('mn', { mathvariant: bold ? 'bold' : undefined }, esc(t)));
            else if (/^\p{L}/u.test(t)) out.push(el('mi', { mathvariant: variant === 'normal' && Array.from(t).length > 1 ? undefined : variant }, esc(t)));
            else if (/^\s/.test(t)) out.push(...(/[\u2002-\u200a\u205f\u00a0]/.test(t) ? Array.from(t, (c) => el('mspace', { width: ({ '\u2003': 1, '\u2002': 0.5, '\u2004': 0.33, '\u2005': 0.25, '\u205f': 0.222, '\u2009': 0.167 }[c] || 0.25) + 'em' })) : []));
            else out.push(mo(t));
        };
        if (!word) for (const m of text.match(TOKEN)) push(m);
        else {
            let at = 0;
            for (const m of text.matchAll(word)) {
                for (const t of text.slice(at, m.index).match(TOKEN) || []) push(t);
                push(m[0]);
                at = m.index + m[0].length;
            }
            for (const t of text.slice(at).match(TOKEN) || []) push(t);
        }
        return out;
    };
    const items = (n) => kids(n).flatMap((c) => element(c));
    const wrap = (list) => list.length === 1 ? list[0] : '<mrow>' + list.join('') + '</mrow>';
    const arg = (n, name) => wrap(items(kid(n, 'm:' + name)));
    // The cells of an equation array, which its text parts by '&'.
    const cells = (e) => {
        const out = [[]];
        for (const c of kids(e)) {
            if (c.name !== 'm:r' || !/&/.test(textOf(kid(c, 'm:t')))) {
                out[out.length - 1].push(...element(c));
                continue;
            }
            textOf(kid(c, 'm:t')).split('&').forEach((t, i) => {
                if (i) out.push([]);
                if (t) out[out.length - 1].push(...tokens({ children: [...kids(c, 'm:rPr'), { name: 'm:t', attrs: {}, children: [t] }] }));
            });
        }
        return out;
    };
    const element = (n) => {
        const two = (name, ...parts) => [el(name, {}, parts.map((p) => arg(n, p)))];
        switch (n.name) {
            case 'm:r': return tokens(n);
            case 'm:f': {
                const type = attrOf(n, 'fPr', 'type');
                if (type === 'lin') return [arg(n, 'num'), mo('/'), arg(n, 'den')];
                return [el('mfrac', { linethickness: type === 'noBar' ? '0' : undefined, bevelled: type === 'skw' ? 'true' : undefined }, arg(n, 'num') + arg(n, 'den'))];
            }
            case 'm:rad': return on(n, 'radPr', 'degHide') || !items(kid(n, 'm:deg')).length ? [el('msqrt', {}, items(kid(n, 'm:e')))] : two('mroot', 'e', 'deg');
            case 'm:sSup': return two('msup', 'e', 'sup');
            case 'm:sSub': return two('msub', 'e', 'sub');
            case 'm:sSubSup': return two('msubsup', 'e', 'sub', 'sup');
            case 'm:sPre': return [el('mmultiscripts', {}, arg(n, 'e') + '<mprescripts/>' + arg(n, 'sub') + arg(n, 'sup'))];
            case 'm:nary': {
                const chr = attrOf(n, 'naryPr', 'chr') || '\u222b', sub = !on(n, 'naryPr', 'subHide') && items(kid(n, 'm:sub')).length > 0, sup = !on(n, 'naryPr', 'supHide') && items(kid(n, 'm:sup')).length > 0;
                const limits = attrOf(n, 'naryPr', 'limLoc') === undefined ? !/[\u222b-\u2233]/.test(chr) : attrOf(n, 'naryPr', 'limLoc') === 'undOvr', name = 'm' + (limits ? (sub ? 'under' : '') + (sup ? 'over' : '') : (sub ? 'sub' : '') + (sup ? 'sup' : ''));
                return [sub || sup ? el(name, {}, mo(chr) + (sub ? arg(n, 'sub') : '') + (sup ? arg(n, 'sup') : '')) : mo(chr), ...items(kid(n, 'm:e'))];
            }
            case 'm:d': {
                const p = kid(n, 'm:dPr'), sign = (name, usual) => kid(p, 'm:' + name) ? attrOf(p, name) || '' : usual, fence = (t, form) => t ? mo(t, { form, fence: 'true', stretchy: 'true' }) : '';
                const open = sign('begChr', '('), close = sign('endChr', ')'), between = fence(sign('sepChr', '|'), 'infix');
                return ['<mrow>' + fence(open, 'prefix') + kids(n, 'm:e').map((e) => items(e).join('')).join(between) + fence(close, 'postfix') + '</mrow>'];
            }
            case 'm:acc': {
                const chr = attrOf(n, 'accPr', 'chr') || '\u0302', sign = SPACING[chr] || chr;
                return [el('mover', { accent: 'true' }, arg(n, 'e') + mo(sign, { stretchy: sign === '\u203e' ? 'true' : 'false' }))];
            }
            case 'm:bar': return attrOf(n, 'barPr', 'pos') === 'top' ? [el('mover', { accent: 'true' }, arg(n, 'e') + mo('\u203e', { stretchy: 'true' }))] : [el('munder', { accentunder: 'true' }, arg(n, 'e') + mo('_', { stretchy: 'true' }))];
            case 'm:groupChr': {
                const top = attrOf(n, 'groupChrPr', 'pos') === 'top', chr = attrOf(n, 'groupChrPr', 'chr') || '\u23df';
                return [el(top ? 'mover' : 'munder', {}, arg(n, 'e') + mo(chr, { stretchy: 'true' }))];
            }
            case 'm:limLow': return two('munder', 'e', 'lim');
            case 'm:limUpp': {
                const inner = kids(kid(n, 'm:e'));
                return inner.length === 1 && inner[0].name === 'm:limLow' ? [el('munderover', {}, arg(inner[0], 'e') + arg(inner[0], 'lim') + arg(n, 'lim'))] : two('mover', 'e', 'lim');
            }
            case 'm:func': return [arg(n, 'fName'), '<mspace width="0.167em"/>', ...items(kid(n, 'm:e'))];
            case 'm:m': {
                const sides = kids(kid(kid(n, 'm:mPr'), 'm:mcs'), 'm:mc').flatMap((c) => new Array(Math.min(64, Number(attrOf(c, 'mcPr', 'count') || 1))).fill(attrOf(c, 'mcPr', 'mcJc') || 'center'));
                return [el('mtable', { columnalign: sides.some((s) => s !== 'center') ? sides.join(' ') : undefined }, kids(n, 'm:mr').map((r) => el('mtr', {}, kids(r, 'm:e').map((e) => el('mtd', {}, items(e))))))];
            }
            case 'm:eqArr': {
                const rows = kids(n, 'm:e').map(cells), count = Math.max(1, ...rows.map((r) => r.length));
                return [el('mtable', count > 1 ? { columnalign: Array.from({ length: count }, (_, i) => i % 2 ? 'left' : 'right').join(' '), columnspacing: Array.from({ length: count - 1 }, (_, i) => i % 2 ? '2em' : '0em').join(' '), displaystyle: 'true' } : { columnalign: 'left' }, rows.map((r) => el('mtr', {}, r.map((c) => el('mtd', {}, c)))))];
            }
            case 'm:borderBox': {
                const p = kid(n, 'm:borderBoxPr'), kinds = [['strikeH', 'horizontalstrike'], ['strikeV', 'verticalstrike'], ['strikeBLTR', 'updiagonalstrike'], ['strikeTLBR', 'downdiagonalstrike']].filter(([k]) => on(p, k)).map(([, v]) => v);
                const sides = [['hideTop', 'top'], ['hideBot', 'bottom'], ['hideLeft', 'left'], ['hideRight', 'right']].filter(([k]) => !on(p, k)).map(([, v]) => v);
                return [el('menclose', { notation: [...(sides.length === 4 ? ['box'] : sides), ...kinds].join(' ') || 'none' }, items(kid(n, 'm:e')))];
            }
            case 'm:phant': return on(n, 'phantPr', 'show') || !kid(kid(n, 'm:phantPr'), 'm:show') ? items(kid(n, 'm:e')) : [el('mphantom', {}, items(kid(n, 'm:e')))];
            case 'm:box': return items(kid(n, 'm:e'));
            case 'm:oMath': case 'w:ins': case 'w:moveTo': case 'w:smartTag': case 'w:sdt': case 'w:sdtContent': return items(n);
            default: return [];
        }
    };
    const mathml = (inner, display) => {
        const tree = tidy(office.parseXml('<math>' + inner + '</math>'));
        return el('math', { xmlns: 'http://www.w3.org/1998/Math/MathML', display: display ? 'block' : undefined, alttext: toLatex(tree) }, inner);
    };
    const fromOmml = (node) => {
        const display = node.name === 'm:oMathPara', all = display ? kids(node, 'm:oMath') : [node];
        const lines = all.map((m) => items(m).join(''));
        return mathml(lines.length > 1 ? '<mtable columnalign="left">' + lines.map((l) => '<mtr><mtd>' + l + '</mtd></mtr>').join('') + '</mtable>' : lines[0] || '', display);
    };

    // ---- MathML as LaTeX ---------------------------------------------------------------------------

    const NAMED = {};
    const words = ('\u03b1 alpha \u03b2 beta \u03b3 gamma \u03b4 delta \u03f5 epsilon \u03b5 varepsilon \u03b6 zeta \u03b7 eta \u03b8 theta \u03d1 vartheta \u03b9 iota \u03ba kappa \u03bb lambda \u03bc mu \u03bd nu \u03be xi \u03c0 pi \u03c1 rho \u03c3 sigma \u03c4 tau \u03c5 upsilon \u03d5 phi \u03c6 varphi '
        + '\u03c7 chi \u03c8 psi \u03c9 omega \u0393 Gamma \u0394 Delta \u0398 Theta \u039b Lambda \u039e Xi \u03a0 Pi \u03a3 Sigma \u03a6 Phi \u03a8 Psi \u03a9 Omega \u2202 partial \u2207 nabla \u221e infty \u2205 emptyset \u210f hbar \u2113 ell \u2026 ldots \u22ef cdots \u22ee vdots \u22f1 ddots '
        + '\u00b1 pm \u2213 mp \u00d7 times \u00f7 div \u22c5 cdot \u00b7 cdot \u2217 ast \u2218 circ \u2295 oplus \u2297 otimes \u222a cup \u2229 cap \u2227 land \u2228 lor \u2216 setminus \u00ac neg \u2200 forall \u2203 exists \u2264 leq \u2265 geq \u2260 neq \u2261 equiv \u2248 approx \u2245 cong \u223c sim \u221d propto \u226a ll \u226b gg '
        + '\u2282 subset \u2283 supset \u2286 subseteq \u2287 supseteq \u2208 in \u2209 notin \u22a5 perp \u2225 parallel \u2223 mid \u2192 to \u2190 leftarrow \u2194 leftrightarrow \u21d2 Rightarrow \u21d0 Leftarrow \u21d4 Leftrightarrow \u21a6 mapsto \u2234 therefore '
        + '\u2211 sum \u220f prod \u222b int \u222c iint \u222d iiint \u222e oint \u22c3 bigcup \u22c2 bigcap \u27e8 langle \u27e9 rangle \u230a lfloor \u230b rfloor \u2308 lceil \u2309 rceil \u2016 | \u00b0 degree \u2032 prime').split(' ');
    for (let i = 0; i + 1 < words.length; i += 2) NAMED[words[i]] = '\\' + words[i + 1];
    const FUNCTIONS = /^(arccos|arcsin|arctan|arg|cos|cosh|cot|coth|csc|deg|det|dim|exp|gcd|hom|inf|ker|lg|lim|ln|log|max|min|Pr|sec|sin|sinh|sup|tan|tanh)$/;
    const VARIANTS = { normal: 'mathrm', bold: 'mathbf', 'bold-italic': 'boldsymbol', italic: 'mathit', 'double-struck': 'mathbb', script: 'mathcal', fraktur: 'mathfrak', 'sans-serif': 'mathsf', monospace: 'mathtt', 'bold-script': 'mathbfcal', 'bold-fraktur': 'mathfrak', 'bold-sans-serif': 'mathsf' };
    const ACCENTS = { '^': 'hat', '~': 'tilde', '\u00af': 'bar', '\u203e': 'overline', '\u02d9': 'dot', '\u00a8': 'ddot', '\u02c7': 'check', '\u02d8': 'breve', '\u00b4': 'acute', '`': 'grave', '\u02da': 'mathring', '\u2192': 'vec', '\u23de': 'overbrace', '\u23b4': 'overbracket' };
    const signs = (t) => Array.from(t, (c) => NAMED[c] ? NAMED[c] + ' ' : c === '\u2212' ? '-' : c === '\u2061' || c === '\u2062' || c === '\u2063' ? '' : /[#$%&_{}]/.test(c) ? '\\' + c : c === '\\' ? '\\backslash ' : c).join('');
    const group = (s) => '{' + s.trim() + '}';
    const based = (s) => /^(\\?[A-Za-z]+ ?|.)$/.test(s) && !/^[A-Za-z]{2,}$/.test(s) ? s.trim() : /^\\[a-z]+\{[^{}]*\}$/i.test(s) ? s : group(s);
    const delimiter = (t) => !t ? '.' : t === '{' || t === '}' ? '\\' + t : (NAMED[t] || t) + (NAMED[t] && t !== '\u2016' ? ' ' : '');
    // The thin spaces beside a function's name are LaTeX's own.
    const thin = (n) => !!n && n.name === 'mspace' && widthOf(n.attrs.width) > 0.1 && widthOf(n.attrs.width) < 0.2, named = (n) => !!n && n.name === 'mi' && Array.from(said(n)).length > 1;
    const latexRow = (list) => list.filter((n, i) => !thin(n) || !(named(list[i - 1]) || named(list[i + 1]))).map(latexOf).join('').replace(/(\\[A-Za-z]+) (?![A-Za-z])/g, '$1');
    const latexTable = (n) => n.children.map((r) => r.children.map((c) => latexRow(c.children).trim()).join(' & ')).join(' \\\\ ');
    const latexOf = (n) => {
        if (typeof n === 'string') return signs(n);
        const c = n.children, a = n.attrs, arg = (i) => c[i] ? latexOf(c[i]) : '', text = /^(mi|mn|mo|mtext|ms)$/.test(n.name) ? said(n) : '';
        const signed = (i) => c[i] && c[i].name === 'mo' ? said(c[i]) : '';
        switch (n.name) {
            case 'mi': {
                const long = Array.from(text).length > 1;
                if (long && FUNCTIONS.test(text)) return '\\' + text + ' ';
                if (long && !a.mathvariant) return '\\operatorname' + group(signs(text));
                return VARIANTS[a.mathvariant] && !(a.mathvariant === 'normal' && NAMED[text]) ? '\\' + VARIANTS[a.mathvariant] + group(signs(text)) : signs(text);
            }
            case 'mn': return VARIANTS[a.mathvariant] ? '\\' + VARIANTS[a.mathvariant] + group(text) : text;
            case 'mo': {
                if (Array.from(text).length > 1 && /^[\w ]+$/.test(text)) return FUNCTIONS.test(text) ? '\\' + text + ' ' : '\\operatorname*' + group(text);
                return signs(text);
            }
            case 'mtext': case 'ms': return '\\text{' + text.replace(/([#$%&_{}])/g, '\\$1').replace(/\u00a0/g, ' ') + '}';
            case 'mspace': {
                const w = widthOf(a.width);
                return w <= 0.05 ? '' : w < 0.2 ? '\\,' : w < 0.25 ? '\\:' : w < 0.4 ? '\\;' : w < 0.8 ? '\\ ' : w < 1.5 ? '\\quad ' : '\\qquad ';
            }
            case 'mrow': {
                const f = fences(n);
                if (!f) return latexRow(c);
                const inside = f.inner.map((x) => isFence(x, 'infix') ? '\\middle' + delimiter(said(x)) : latexOf(x)).join(''), only = f.inner.length === 1 ? f.inner[0] : null;
                if (only && only.name === 'mtable') {
                    const kind = { '()': 'pmatrix', '[]': 'bmatrix', '{}': 'Bmatrix', '||': 'vmatrix', '\u2016\u2016': 'Vmatrix', '{': 'cases' }[f.open + f.close];
                    if (kind) return '\\begin{' + kind + '} ' + latexTable(only) + ' \\end{' + kind + '}';
                }
                if (only && only.name === 'mfrac' && f.open === '(' && f.close === ')' && /^0/.test(only.attrs.linethickness || '')) return '\\binom' + group(latexOf(only.children[0])) + group(latexOf(only.children[1]));
                return '\\left' + delimiter(f.open) + inside + '\\right' + delimiter(f.close);
            }
            case 'mfenced': return '\\left' + delimiter(a.open === undefined ? '(' : a.open) + c.map(latexOf).join((a.separators === undefined ? ',' : a.separators)[0] || '') + '\\right' + delimiter(a.close === undefined ? ')' : a.close);
            case 'mfrac': return /^0/.test(a.linethickness || '') ? '{' + arg(0) + ' \\atop ' + arg(1) + '}' : '\\frac' + group(arg(0)) + group(arg(1));
            case 'msqrt': return '\\sqrt' + group(latexRow(c));
            case 'mroot': return '\\sqrt[' + arg(1).trim() + ']' + group(arg(0));
            case 'msup': return based(arg(0)) + '^' + group(arg(1));
            case 'msub': return based(arg(0)) + '_' + group(arg(1));
            case 'msubsup': case 'munderover': return based(arg(0)) + '_' + group(arg(1)) + '^' + group(arg(2));
            case 'munder': {
                const s = signed(1);
                if (/^[_\u23df\u23b5]$/.test(s)) return { _: '\\underline', '\u23df': '\\underbrace', '\u23b5': '\\underbracket' }[s] + group(arg(0));
                return c[0] && (c[0].name === 'mo' || c[0].name === 'mi' || c[0].name === 'munder') ? based(arg(0)) + '_' + group(arg(1)) : '\\underset' + group(arg(1)) + group(arg(0));
            }
            case 'mover': {
                const s = signed(1), base = signed(0);
                if (ACCENTS[s]) return '\\' + ACCENTS[s] + group(arg(0));
                if (NARY.test(base)) return arg(0).trim() + '^' + group(arg(1));
                return base === '\u2192' || base === '\u2190' ? '\\x' + (base === '\u2192' ? 'right' : 'left') + 'arrow' + group(arg(1)) : '\\overset' + group(arg(1)) + group(arg(0));
            }
            case 'mmultiscripts': {
                const mark = c.findIndex((x) => x.name === 'mprescripts'), get = (x) => x && x.name !== 'none' ? latexOf(x) : '', pair = (list) => (get(list[0]) ? '_' + group(get(list[0])) : '') + (get(list[1]) ? '^' + group(get(list[1])) : '');
                return (mark < 0 ? '' : '{}' + pair(c.slice(mark + 1))) + based(arg(0)) + pair(mark < 0 ? c.slice(1) : c.slice(1, mark));
            }
            case 'mtable': {
                const aligned = /^right left/.test(a.columnalign || '') && /^0(em)?( |$)/.test(a.columnspacing || ''), kind = aligned ? 'aligned' : 'matrix';
                return '\\begin{' + kind + '} ' + latexTable(n) + ' \\end{' + kind + '}';
            }
            case 'menclose': return (/updiagonal.*downdiagonal/.test(a.notation) ? '\\xcancel' : /updiagonal/.test(a.notation) ? '\\cancel' : /downdiagonal/.test(a.notation) ? '\\bcancel' : '\\boxed') + group(latexRow(c));
            case 'mphantom': return '\\phantom' + group(latexRow(c));
            case 'none': case 'mprescripts': return '';
            default: return latexRow(c);
        }
    };
    const toLatex = (tree) => tree.attrs.alttext && globalThis.bro.math && isLatex(tree) ? tree.attrs.alttext : latexRow(tree.children).replace(/ {2,}/g, ' ').trim();
    // Whether the text a formula is known by is LaTeX: what bro.math.fromLatex left there.
    const isLatex = (tree) => /\\[A-Za-z]|[\^_]/.test(tree.attrs.alttext) || tree.attrs.alttext.replace(/\s/g, '') === latexRow(tree.children).replace(/\s/g, '');

    // A tree as MathML again, with its LaTeX as the text it is known by.
    const markup = (n) => typeof n === 'string' ? esc(n) : el(n.name, n.attrs, n.children.map(markup));
    const toMathML = (tree, display) => el('math', { ...tree.attrs, xmlns: 'http://www.w3.org/1998/Math/MathML', display: display ? 'block' : undefined, alttext: toLatex(tree) }, tree.children.map(markup));
    // The formula as a line of plain text.
    const plain = (r) => r.text !== undefined ? String(r.text) : r.latex !== undefined ? String(r.latex) : said(treeOf(r.math));

    office.math = { formula, toOmml, fromOmml, toLatex, toMathML, treeOf, plain, isMath: (r) => !!r && typeof r === 'object' && (r.math !== undefined || r.latex !== undefined) };
})();
