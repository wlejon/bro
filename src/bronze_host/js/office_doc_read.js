// Reads docx into the blocks of docs/doc-api.js, for js/office_doc.js.

(function () {
    const office = globalThis.__bro_office;
    const { kids, kid, path, textOf, flag, tie, tied, sig, Package } = office;
    // What a block says beside its text, to tell whether its looks were changed.
    const lookOf = (b) => sig({ ...b, runs: undefined, text: undefined, id: undefined });
    const cellLook = (c) => sig({ ...c, blocks: undefined });
    const tableLook = (t) => sig([t.align, t.border]);
    const listLook = (l) => sig([l.ordered, l.start, l.format]);

    const attr = (node, name) => node ? node.attrs[name] : undefined, attrsOf = (node) => node ? node.attrs : {};
    const FORMATS = { decimal: '1', lowerLetter: 'a', upperLetter: 'A', lowerRoman: 'i', upperRoman: 'I' };  // of the numbers of headings
    const pts = (v) => Math.round(Number(v) / 20 * 100) / 100;
    const hex = (v) => /^[0-9a-f]{6}$/i.test(v || '') ? '#' + v.toUpperCase() : undefined;
    const HIGHLIGHT = {
        yellow: '#FFFF00', green: '#00FF00', cyan: '#00FFFF', magenta: '#FF00FF', blue: '#0000FF', red: '#FF0000', darkBlue: '#00008B', darkCyan: '#008B8B',
        darkGreen: '#006400', darkMagenta: '#8B008B', darkRed: '#8B0000', darkYellow: '#808000', darkGray: '#A9A9A9', lightGray: '#D3D3D3', black: '#000000', white: '#FFFFFF',
    };

    const runLook = (n) => {
        const p = {};
        if (!n) return p;
        const on = (name, key) => {
            const k = kid(n, name);
            if (k) p[key] = flag(k, 'w:val');
        };
        on('w:b', 'bold');
        on('w:i', 'italic');
        on('w:strike', 'strike');
        on('w:caps', 'caps');
        on('w:smallCaps', 'smallCaps');
        on('w:u', 'underline');
        on('w:vanish', 'hidden');
        const c = hex(attr(kid(n, 'w:color'), 'w:val')), size = attr(kid(n, 'w:sz'), 'w:val'), font = attr(kid(n, 'w:rFonts'), 'w:ascii');
        const back = HIGHLIGHT[attr(kid(n, 'w:highlight'), 'w:val')] || hex(attr(kid(n, 'w:shd'), 'w:fill')), script = attr(kid(n, 'w:vertAlign'), 'w:val');
        if (c) p.color = c;
        if (size) p.size = Number(size) / 2;
        if (font) p.font = font;
        if (back) p.background = back;
        if (script === 'superscript' || script === 'subscript') p.script = script === 'subscript' ? 'sub' : 'super';
        return p;
    };
    const paraLook = (n) => {
        const p = {};
        if (!n) return p;
        const jc = attr(kid(n, 'w:jc'), 'w:val'), s = kid(n, 'w:spacing'), ind = kid(n, 'w:ind'), fill = hex(attr(kid(n, 'w:shd'), 'w:fill'));
        const align = { left: 'left', start: 'left', center: 'center', right: 'right', end: 'right', both: 'justify', distribute: 'justify' }[jc];
        if (align) p.align = align;
        if (s) {
            if (s.attrs['w:before'] !== undefined) p.before = pts(s.attrs['w:before']);
            if (s.attrs['w:after'] !== undefined) p.after = pts(s.attrs['w:after']);
            if (s.attrs['w:line'] !== undefined && (s.attrs['w:lineRule'] || 'auto') === 'auto') p.line = Math.round(Number(s.attrs['w:line']) / 2.4) / 100;
        }
        if (ind) {
            const left = ind.attrs['w:left'] !== undefined ? ind.attrs['w:left'] : ind.attrs['w:start'];
            if (left !== undefined) p.indent = pts(left);
            if (Number(ind.attrs['w:firstLine'])) p.firstIndent = pts(ind.attrs['w:firstLine']);
            if (Number(ind.attrs['w:hanging'])) p.firstIndent = -pts(ind.attrs['w:hanging']);
        }
        if (fill) p.fill = fill;
        if (flag(kid(n, 'w:keepNext'), 'w:val')) p.keepNext = true;
        if (flag(kid(n, 'w:pageBreakBefore'), 'w:val')) p.pageBreakBefore = true;
        return p;
    };

    // What a w:sectPr says: { page, columns }, `columns` when there are several.
    const sectionLook = (node) => {
        const out = { page: {} }, size = kid(node, 'w:pgSz'), margin = kid(node, 'w:pgMar'), cols = kid(node, 'w:cols'), count = Number(attr(cols, 'w:num') || kids(cols, 'w:col').length || 1);
        if (size) {
            out.page.size = [pts(size.attrs['w:w']), pts(size.attrs['w:h'])];
            out.page.landscape = out.page.size[0] > out.page.size[1];
        }
        if (margin) {
            out.page.margin = {};
            for (const side of ['top', 'right', 'bottom', 'left']) out.page.margin[side] = Math.abs(pts(margin.attrs['w:' + side] || 0));
        }
        if (count > 1 && count <= 45) out.columns = { count, gap: pts(attr(cols, 'w:space') || 720), ...(cols.attrs['w:sep'] !== undefined && flag(cols, 'w:sep') ? { line: true } : {}) };
        return out;
    };

    // Beside FILE: markers after the last block, the text box a block is in, the
    // content controls around it, outermost first, the control, or the field with
    // settings of its own, that a run is in, and the controls around a row or a cell.
    const AFTER = Symbol('after'), BOX = Symbol('box'), INSIDE = Symbol('inside'), CONTROL = Symbol('run control'), HELD = Symbol('held');

    // The changes of its text or its looks that an element's properties tell of.
    const CHANGES = { 'w:ins': 'insert', 'w:del': 'delete', 'w:moveFrom': 'moveFrom', 'w:moveTo': 'moveTo' };
    const marksOf = (props) => kids(props).filter((n) => CHANGES[n.name]).map((n) => office.doc.changeOf(CHANGES[n.name], n));
    // Whether a paragraph's end was taken away, for a reader to whom that counts.
    const isGone = (p, tracked) => !tracked && kids(path(p, 'w:pPr', 'w:rPr')).some((n) => n.name === 'w:del' || n.name === 'w:moveFrom');

    class DocReader {
        // `changes`: tracked changes are given, not taken as accepted; without it, what
        // has them says so when it is written. `boxes`: text boxes as blocks of their
        // own, not as what is in them.
        constructor(source, { changes, boxes = false } = {}) {
            this.tracked = !!changes;
            this.silent = changes === undefined;
            this.boxed = boxes;
            this.reader = new Package.Reader(source, 'bro.doc.read');
            this.main = this.reader.main('bro.doc.read');
            this.comments = office.doc.readComments(this.reader, this.main);
            this.open = new Set();     // the comments the text now read is under
            this.placed = new Set();   // those that have a range
            this.moving = {};          // the names of the moves it is in
            this.sections = [];        // what ends a section before the last: { node, block, carrier, own }
            this.tree = this.reader.tree(this.main);
            this.mainTree = this.tree;
            this.root = this.tree.root;
            if (this.root.name !== 'w:document') throw new Error('bro.doc.read: this is not a Word document');
            this.styles = new Map();
            this.levels = new Map();
            this.notes = new Map();
            this.used = new Set();
            this.spoken = new Map();   // languages, to how much text is in them
            this.readStyles();
            this.readNumbering();
            this.findHeads();
        }
        part(type) {
            const p = this.reader.related(this.main, type);
            return p ? this.reader.xml(p) : null;
        }
        readStyles() {
            const root = this.part('styles');
            const defaults = kid(root, 'w:docDefaults');
            this.defaults = { ...paraLook(path(defaults, 'w:pPrDefault', 'w:pPr')), ...runLook(path(defaults, 'w:rPrDefault', 'w:rPr')) };
            for (const s of kids(root, 'w:style')) {
                const p = kid(s, 'w:pPr'), num = kid(p, 'w:numPr');
                this.styles.set(s.attrs['w:styleId'], {
                    name: attr(kid(s, 'w:name'), 'w:val') || s.attrs['w:styleId'], type: s.attrs['w:type'], base: attr(kid(s, 'w:basedOn'), 'w:val'),
                    first: flag({ attrs: s.attrs }, 'w:default') && s.attrs['w:default'] !== undefined, run: runLook(kid(s, 'w:rPr')), para: paraLook(p),
                    outline: attr(kid(p, 'w:outlineLvl'), 'w:val'), num: attr(kid(num, 'w:numId'), 'w:val'), level: attr(kid(num, 'w:ilvl'), 'w:val'),
                });
            }
            const usual = kids(root, 'w:style').find((s) => s.attrs['w:type'] === 'paragraph' && s.attrs['w:default'] !== undefined && flag(s, 'w:default'));
            this.tongue = { ...attrsOf(path(defaults, 'w:rPrDefault', 'w:rPr', 'w:lang')), ...attrsOf(path(usual, 'w:rPr', 'w:lang')) };
        }
        // Counts text for the language that a run's properties, or else the styles, say it is in.
        speak(t, rPr) {
            const kind = /[\u3040-\u30ff\u3400-\u9fff\uac00-\ud7af]/.test(t) ? 'w:eastAsia' : /[\u0590-\u08ff]/.test(t) ? 'w:bidi' : 'w:val', own = attr(kid(rPr, 'w:lang'), kind), language = own || this.tongue[kind];
            if (language && !/^(x-none|zxx)$/i.test(language)) this.spoken.set(language, (this.spoken.get(language) || 0) + t.length);
        }
        // The language most of the text is in.
        language() {
            let out = this.tongue['w:val'], most = 0;
            for (const [language, n] of this.spoken) if (n > most) [out, most] = [language, n];
            return out;
        }
        // The level of the headings a paragraph is one of, or 0.
        headingLevel(props, chain, name) {
            const outline = attr(kid(props, 'w:outlineLvl'), 'w:val') || chain.reduce((v, s) => s.outline !== undefined ? s.outline : v, undefined), named = /^heading ?([1-9])$/i.exec(name);
            return named || (outline !== undefined && Number(outline) < 9) ? Math.min(6, named ? Number(named[1]) : Number(outline) + 1) : 0;
        }
        // What numbers each level of headings: { num, depth, direct }, from its style,
        // or `direct` from the headings themselves.
        findHeads() {
            this.heads = [];
            const real = (num) => num !== undefined && num !== '0' && this.levels.has(num);
            for (const [id, s] of this.styles) {
                const m = s.type === 'paragraph' && /^heading ?([1-6])$/i.exec(s.name);
                if (!m) continue;
                const chain = this.chain(id), last = (k) => chain.reduce((v, x) => x[k] !== undefined ? x[k] : v, undefined), num = last('num');
                if (!real(num)) continue;
                const linked = [...this.levels.get(num)].find(([, l]) => l.style === id);
                this.heads[m[1] - 1] = { num, depth: linked ? linked[0] : Number(last('level') || 0), direct: false };
            }
            for (const p of kids(kid(this.root, 'w:body'), 'w:p')) {
                const props = kid(p, 'w:pPr'), own = kid(props, 'w:numPr'), num = attr(kid(own, 'w:numId'), 'w:val');
                if (!real(num)) continue;
                const chain = this.chain(attr(kid(props, 'w:pStyle'), 'w:val')), style = chain[chain.length - 1], level = this.headingLevel(props, chain, style ? style.name : '');
                if (level && !this.heads[level - 1]) this.heads[level - 1] = { num, depth: Number(attr(kid(own, 'w:ilvl'), 'w:val') || 0), direct: true };
            }
        }
        // The same as a document's `numbering`, or undefined.
        numbering() {
            const { heads } = this, out = Array.from({ length: 6 }, (_, i) => {
                const h = heads[i], l = h && this.levels.get(h.num).get(h.depth);
                if (!l || !l.text) return null;
                const format = FORMATS[l.format] || '1', text = l.text.replace(/%([1-9])/g, (m, n) => {
                    if (l.format === 'none' && Number(n) === h.depth + 1) return '';
                    const j = Array.from({ length: 6 }, (_, k) => heads[k]).findIndex((x) => x && x.num === h.num && x.depth === n - 1);
                    return j < 0 ? m : '%' + (j + 1);
                });
                if (!text) return null;
                return format === '1' && l.start === 1 && !l.legal ? text : { text, ...(format === '1' ? {} : { format }), ...(l.start === 1 ? {} : { start: l.start }), ...(l.legal ? { legal: true } : {}) };
            });
            while (out.length && !out[out.length - 1]) out.pop();
            return out.length ? out : undefined;
        }
        // A style after those it is based on, the default one left out.
        chain(id) {
            const out = [];
            for (let s = this.styles.get(id); s && !out.includes(s) && !s.first; s = this.styles.get(s.base)) out.unshift(s);
            return out;
        }
        readNumbering() {
            const root = this.part('numbering'), abstracts = new Map(), links = new Map();
            const levelOf = (l) => ({
                format: attr(kid(l, 'w:numFmt'), 'w:val') || 'decimal', start: Number(attr(kid(l, 'w:start'), 'w:val') || 1), text: attr(kid(l, 'w:lvlText'), 'w:val') || '',
                style: attr(kid(l, 'w:pStyle'), 'w:val'), legal: flag(kid(l, 'w:isLgl'), 'w:val'),
            });
            for (const a of kids(root, 'w:abstractNum')) {
                const levels = new Map(), link = attr(kid(a, 'w:numStyleLink'), 'w:val');
                for (const l of kids(a, 'w:lvl')) levels.set(Number(l.attrs['w:ilvl']), levelOf(l));
                abstracts.set(a.attrs['w:abstractNumId'], levels);
                if (link) links.set(levels, link);
            }
            // One that only names a style of lists has the levels that style's list has.
            for (const [levels, link] of links) {
                const s = this.styles.get(link), num = s && kids(root, 'w:num').find((n) => n.attrs['w:numId'] === s.num), of = num && abstracts.get(attr(kid(num, 'w:abstractNumId'), 'w:val'));
                if (of && !levels.size) for (const [i, l] of of) levels.set(i, l);
            }
            for (const n of kids(root, 'w:num')) {
                const levels = new Map(abstracts.get(attr(kid(n, 'w:abstractNumId'), 'w:val')) || []);
                for (const o of kids(n, 'w:lvlOverride')) {
                    const i = Number(o.attrs['w:ilvl']), start = attr(kid(o, 'w:startOverride'), 'w:val'), own = kid(o, 'w:lvl');
                    if (own) levels.set(i, levelOf(own));
                    if (start !== undefined) levels.set(i, { ...(levels.get(i) || { format: 'decimal' }), start: Number(start) });
                }
                this.levels.set(n.attrs['w:numId'], levels);
            }
        }

        // One part's blocks, with its own relationships.
        body(root, tree) {
            const rels = this.rels, fields = this.fields, was = this.tree;
            this.tree = tree;
            this.rels = new Map(this.reader.rels(tree.part).map((r) => [r.id, r]));
            this.fields = [];
            const out = this.blocks(root);
            this.rels = rels;
            this.fields = fields;
            this.tree = was;
            return out;
        }
        // The blocks of a paragraph's or table's parent. The first block of each
        // paragraph is tied to { tree, nodes, count, sig, where, ... }: the elements
        // it came from and what `count` blocks were then (office_doc_keep.js).
        blocks(node) {
            const out = [], tree = this.tree;
            let fence = 0;   // no paragraph joins a block before this one
            let lists = [];  // the open list of each level, outermost first
            let loose = [];  // markers between blocks; they go before the next
            const take = () => {
                const l = loose;
                loose = [];
                return l;
            };
            // `gone`: the paragraphs before it whose ends were taken away, so that
            // they go on in this one.
            const paragraph = (c, gone = []) => {
                const { list, boxes, origin } = this.paragraph(c, gone), nodes = [...gone, c];
                const next = origin.section && tree === this.mainTree ? { type: 'section' } : null;
                const section = next && { node: origin.section, block: next, carrier: null, own: null };
                const end = () => {
                    if (!next) return;
                    this.sections.push(section);
                    out.push(next);
                    lists = [];
                    fence = out.length;
                };
                if (list.length === 1 && list[0].runs && !list[0].runs.length && !boxes.length && (next || isGone(c, this.tracked))) {
                    // Nothing but the end of a section, or of what was taken away.
                    if (next) section.own = { tree, nodes, before: take() };
                    else loose.push(...nodes);
                    end();
                    return;
                }
                const { into, where, block, merged } = this.place(list[0], out, lists, (l) => { lists = l; }, fence);
                const rest = list.slice(1).map(({ num, depth, key, ...b }) => b);
                const held = boxes.map((b) => {
                    const box = { node: b.node, fallback: b.fallback, sig: sig(b.blocks) };
                    b.shown = this.boxed ? [{ type: 'textbox', ...b.look, blocks: b.blocks }] : b.blocks;
                    for (const x of b.shown) tie(x, box, BOX);
                    return box;
                });
                into.push(...rest, ...boxes.flatMap((b) => b.shown));
                if (rest.some((b) => b.type === 'pageBreak') && into === out) lists = [];
                const before = take();
                if (merged) {  // one more line of a code block
                    if (!merged.nodes) return;
                    merged.nodes.push(...nodes);
                    merged.sig = sig([block]);
                    merged.boxes.push(...held);
                    merged.unsaid = merged.unsaid || origin.unsaid;
                    for (const m of origin.mute) merged.mute.add(m);
                    for (const k of ['before', 'starts', 'ends']) merged[k].push(...(k === 'before' ? before : origin[k]));
                    if (next) section.carrier = merged;
                    end();
                    return;
                }
                const data = {
                    ...origin, tree, nodes, before, where, count: list.length, sig: sig([block, ...rest]), boxes: held, look: lookOf(block), id: block.id,
                };
                tie(block, data);
                if (next) section.carrier = data;
                end();
            };
            const walk = (n) => {
                let gone = [];
                const flush = () => {
                    const last = gone.pop();
                    if (last) paragraph(last, gone);
                    gone = [];
                };
                for (const c of kids(n)) {
                    if (c.name === 'w:p' && isGone(c, this.tracked)) {
                        gone.push(c);
                        continue;
                    }
                    if (c.name === 'w:p') {
                        paragraph(c, gone);
                        gone = [];
                        continue;
                    }
                    flush();
                    if (c.name === 'w:tbl') {
                        lists = [];
                        const t = this.table(c), o = tied(t);
                        if (!t.rows.length) {
                            loose.push(c);
                            continue;
                        }
                        Object.assign(o, { nodes: [c], before: take(), starts: [], ends: [], count: 1, sig: sig([t]), boxes: [] });
                        out.push(t);
                    } else if (c.name === 'w:sdt' || c.name === 'w:customXml') {
                        lists = [];
                        const from = fence = out.length, before = take();
                        walk(c.name === 'w:sdt' ? kid(c, 'w:sdtContent') : c);
                        lists = [];
                        fence = out.length;
                        const made = out.slice(from);
                        if (made.length) {
                            const group = { tree, nodes: [c], before, count: made.length, sig: sig(made), split: made.some((b) => b.type === 'section') };
                            for (const b of made) tie(b, [group, ...(tied(b, INSIDE) || [])], INSIDE);
                        } else loose = [...before, c, ...loose];
                    } else if (c.name === 'w:ins' || c.name === 'w:moveTo') {
                        walk(c);
                    } else if (c.name === 'mc:AlternateContent') {
                        walk(kid(c, 'mc:Choice') || kid(c, 'mc:Fallback'));
                    } else if (/^w:(bookmark|commentRange|perm|moveFromRange|moveToRange)(Start|End)$|^w:altChunk$/.test(c.name)) {
                        this.range(c);
                        loose.push(c);
                    }
                }
                flush();
            };
            if (node) walk(node);
            if (loose.length && out.length) tie(out[out.length - 1], { tree, nodes: loose }, AFTER);
            return out;
        }
        // Puts a paragraph where it belongs: in a list, a quote, code, or the page.
        // Answers the list it went in, what that means for it, and the block.
        place(b, out, lists, set, fence) {
            const { num, depth: level, key, ...block } = b;
            const last = out.length > fence ? out[out.length - 1] : undefined;
            if (num !== undefined) {
                const info = (this.levels.get(num) || new Map()).get(level) || { format: 'bullet', start: 1 };
                let open = lists.slice(0, level + 1);
                while (open.length && open[open.length - 1].level > level) open.pop();
                const top = open[open.length - 1];
                if (!top || top.level < level || top.num !== num) {
                    if (top && top.level === level) open.pop();
                    const ordered = info.format !== 'bullet' && info.format !== 'none', list = { type: 'list', ordered, items: [] };
                    if (ordered && info.start !== 1) list.start = info.start;
                    const format = { lowerLetter: 'a', upperLetter: 'A', lowerRoman: 'i', upperRoman: 'I' }[info.format];
                    if (format) list.format = format;
                    tie(list, { tree: this.tree, num, level, look: listLook(list) });
                    const parent = open[open.length - 1];
                    (parent ? parent.list.items[parent.list.items.length - 1].blocks : out).push(list);
                    open = [...open, { num, level, list }];
                }
                const item = { blocks: [block] };
                open[open.length - 1].list.items.push(item);
                set(open);
                return { into: item.blocks, where: 'num ' + num + ' ' + level, block };
            }
            if (key === 'listparagraph' && lists.length) {
                const { indent, ...rest } = block, items = lists[lists.length - 1].list.items, into = items[items.length - 1].blocks;
                into.push(rest);
                return { into, where: 'more', block: rest };
            }
            set([]);
            if (key === 'quote' || key === 'intensequote') {
                const quote = last && last.type === 'quote' ? last : { type: 'quote', blocks: [] };
                if (quote !== last) out.push(quote);
                quote.blocks.push(block);
                return { into: quote.blocks, where: 'quote', block };
            }
            if (key === 'codeblock' || key === 'sourcecode' || key === 'htmlpreformatted') {
                const text = (block.runs || []).map((r) => r.text || '').join('');
                if (last && last.type === 'code') {
                    last.text += '\n' + text;
                    return { into: out, block: last, merged: tied(last) || {} };
                }
                const code = { type: 'code', text };
                out.push(code);
                return { into: out, where: 'body', block: code };
            }
            out.push(block);
            return { into: out, where: 'body', block };
        }
        // A paragraph as blocks (page breaks split it), those of its text boxes, and
        // what of it the blocks do not say: pieces for its start and its end.
        paragraph(p, gone = []) {
            const outer = this.now, now = this.now = { starts: [], ends: [], controls: [], mute: new Set(), unsaid: this.silent && gone.length > 0 };
            const props = kid(p, 'w:pPr'), id = attr(kid(props, 'w:pStyle'), 'w:val'), chain = this.chain(id), style = chain[chain.length - 1];
            const look = paraLook(props), find = (k) => chain.reduce((v, s) => s[k] !== undefined ? s[k] : v, undefined);
            const name = style ? style.name : '', key = office.doc.styleKey(name);
            const block = { type: 'paragraph', ...look };
            const named = /^heading ?([1-9])$/i.test(name), deep = this.headingLevel(props, chain, name);
            if (deep) {
                block.type = 'heading';
                block.level = deep;
            }
            const hidden = ['', 'listparagraph', 'quote', 'intensequote', 'codeblock', 'sourcecode', 'htmlpreformatted', 'header', 'footer', 'footnotetext', 'endnotetext'];
            if (style && !named && !hidden.includes(key)) {
                block.style = name;
                this.used.add(id);
            }
            const numbers = kid(props, 'w:numPr'), num = attr(kid(numbers, 'w:numId'), 'w:val') || find('num');
            const level = Number(attr(kid(numbers, 'w:ilvl'), 'w:val') || find('level') || 0);
            const more = { key };
            if (num !== undefined && num !== '0' && block.type !== 'heading') {
                more.num = num;
                more.depth = level;
                delete block.indent;
                delete block.firstIndent;
            }
            if (deep && this.heads[deep - 1] && (num === undefined || num === '0')) block.numbered = false;
            if (this.tracked) {
                const was = kid(props, 'w:pPrChange'), changes = marksOf(kid(props, 'w:rPr'));
                if (was) {
                    const old = kid(was, 'w:pPr'), named = this.styles.get(attr(kid(old, 'w:pStyle'), 'w:val'));
                    changes.push(office.doc.changeOf('format', was, { was: { ...paraLook(old), ...(named && !named.first ? { style: named.name } : {}) } }));
                }
                if (changes.length) block.changes = changes;
            }
            const items = [], boxes = [];
            for (const n of [...gone, p]) this.inline(n, items, {}, block, boxes);
            if (now.listing && block.type === 'paragraph') block.listing = now.listing;
            const rule = kid(kid(props, 'w:pBdr'), 'w:bottom');
            const out = [];
            let runs = [];
            const flush = (last) => {
                if (runs.length || (last && !out.length)) out.push({ ...block, runs, ...more });
                runs = [];
            };
            for (const r of items) {
                if (r.page) {
                    flush(false);
                    out.push({ type: r.page });
                    continue;
                }
                const prev = runs[runs.length - 1];
                const whole = [prev, r].some((x) => x && tied(x) && tied(x).node) || (prev && tied(prev, CONTROL) !== tied(r, CONTROL));
                if (prev && !whole && prev.text !== undefined && r.text !== undefined && office.doc.sameLook(prev, r)) prev.text += r.text;
                else runs.push(r);
            }
            for (const f of this.fields) if (f.p === now) now.starts.push(...f.parts);  // it ends in a later paragraph
            this.now = outer;
            const origin = { props, section: kid(props, 'w:sectPr'), starts: now.starts, ends: now.ends, mute: now.mute, unsaid: now.unsaid, unsaidLook: this.silent && (marksOf(kid(props, 'w:rPr')).length > 0 || !!kid(props, 'w:pPrChange')) };
            if (!runs.length && !out.length && rule && more.num === undefined) return { list: [{ type: 'rule' }], boxes, origin };
            flush(true);
            for (const c of now.controls) c.sig = office.doc.runSig(out.flatMap((b) => b.runs || []).filter((r) => tied(r, CONTROL) === c));
            return { list: out, boxes, origin };
        }
        inline(node, out, props, block, boxes) {
            const under = (had) => {  // the comments that what was just read is under
                if (this.open.size) for (const r of out.slice(had)) if (!r.page && !r.comments) r.comments = [...this.open];
            };
            for (const c of kids(node)) {
                const had = out.length;
                switch (c.name) {
                    case 'w:r': this.here = { holder: node, run: c }; this.run(c, out, props, boxes); under(Math.min(had, out.length)); break;
                    case 'w:hyperlink': {
                        const r = this.rels.get(c.attrs['r:id']), to = (r ? r.target : '') + (c.attrs['w:anchor'] ? '#' + c.attrs['w:anchor'] : '');
                        this.inline(c, out, to ? { ...props, link: to } : props, block, boxes);
                        break;
                    }
                    case 'w:bookmarkStart':
                        if (!block.id && !/^_(?!Ref)/.test(c.attrs['w:name'] || '_')) {
                            block.id = c.attrs['w:name'];
                            this.now.mark = c.attrs['w:id'];
                        }
                        this.now.starts.push({ node: c, mark: this.now.mark === c.attrs['w:id'] });
                        break;
                    case 'w:bookmarkEnd': this.now.ends.push({ node: c, mark: this.now.mark === c.attrs['w:id'] }); break;
                    case 'w:permStart': this.now.starts.push({ node: c }); break;
                    case 'w:permEnd': this.now.ends.push({ node: c }); break;
                    case 'w:commentRangeStart': case 'w:commentRangeEnd': case 'w:moveFromRangeStart': case 'w:moveFromRangeEnd': case 'w:moveToRangeStart': case 'w:moveToRangeEnd': this.range(c); break;
                    case 'w:fldSimple': {
                        const instr = c.attrs['w:instr'] || '', field = this.fieldOf(instr);
                        if (field.field) out.push({ ...props, field: field.field });
                        else this.inline(c, out, field.link ? { ...props, link: field.link } : props, block, boxes);
                        if (!field.field && !field.link && !office.doc.listingOf(instr)) this.result(out, had, instr, props);
                        // As one, the field and the looks of its result stay as they are.
                        if (out.length === had + 1 && !field.link && (field.field || out[had].instr !== undefined || out[had].ref !== undefined) && sig(out[had].changes) === sig(props.changes)
                            && kids(c).every((n) => n.name === 'w:r' && !kid(n, 'w:commentReference'))) this.whole(out.slice(had), c);
                        under(had);
                        break;
                    }
                    case 'w:sdt': {
                        const box = kids(kid(c, 'w:sdtPr')).find((n) => /:checkbox$/.test(n.name)), state = kids(box).find((n) => /:checked$/.test(n.name)), inside = kid(c, 'w:sdtContent') || { children: [] };
                        if (box && kids(inside).every((n) => n.name === 'w:r')) {
                            const v = state ? Object.values(state.attrs)[0] : '0', check = v !== '0' && v !== 'false' && v !== 'off';
                            out.push(...this.whole([{ ...props, check, text: office.doc.signOf({ check }) }], c));
                        } else {
                            const boxed = boxes.length, open = this.fields.length;
                            this.inline(inside, out, props, block, boxes);
                            if (boxes.length === boxed && this.fields.length === open) this.control(out, had, props, { nodes: [c], pr: kid(c, 'w:sdtPr'), end: kid(c, 'w:sdtEndPr') });
                            else this.now.mute.add('a content control around a text box or a part of a field');
                        }
                        under(had);
                        break;
                    }
                    case 'w:ins': case 'w:del': case 'w:moveFrom': case 'w:moveTo': {
                        const kind = CHANGES[c.name], move = this.moving[kind];
                        if (this.silent) this.now.unsaid = true;
                        if (this.tracked) this.inline(c, out, { ...props, changes: [...(props.changes || []), office.doc.changeOf(kind, c, move ? { move } : {})] }, block, boxes);
                        else if (kind === 'insert' || kind === 'moveTo') this.inline(c, out, props, block, boxes);
                        break;
                    }
                    case 'w:smartTag': this.inline(c, out, props, block, boxes); break;
                    case 'w:customXml': case 'w:dir': case 'w:bdo': {
                        const boxed = boxes.length, open = this.fields.length;
                        this.inline(c, out, props, block, boxes);
                        if (out.length > had && boxes.length === boxed && this.fields.length === open) this.control(out, had, props, { nodes: [c], wrap: true });
                        under(had);
                        break;
                    }
                    case 'm:oMath': case 'm:oMathPara':
                        out.push(...this.whole([{ ...props, math: office.math.fromOmml(c), ...(c.name === 'm:oMathPara' ? { display: true } : {}), text: textOf(c) }], c));
                        under(had);
                        break;
                }
            }
        }
        // Ties the runs from `at` on to the elements they are in, `data.nodes`, with the
        // markers in there; an empty run is made where there are none.
        control(out, at, props, data) {
            const { now } = this, first = data.nodes[0], last = data.nodes[data.nodes.length - 1], within = (x) => x.node.from >= first.from && x.node.to <= last.to;
            if (out.slice(at).some((r) => r.page)) {
                now.mute.add((data.pr ? 'a content control' : data.wrap ? 'custom XML or a direction of text' : 'a field with settings') + ' around a page break');
                return;
            }
            if (out.length === at) out.push({ ...props, text: '' });
            const c = { tree: this.tree, props, mute: new Set(out.slice(at).some((r) => tied(r, CONTROL)) ? ['a content control or a field inside another'] : []), starts: now.starts.filter(within), ends: now.ends.filter(within), ...data };
            for (const k of ['starts', 'ends']) now[k] = now[k].filter((x) => !within(x));
            now.controls.push(c);
            for (const r of out.slice(at)) tie(r, c, CONTROL);
        }
        // Where a comment or a move begins or ends.
        range(c) {
            const id = c.attrs['w:id'], m = /^w:(comment|moveFrom|moveTo)Range(Start|End)$/.exec(c.name);
            if (!m) return;
            if (m[1] !== 'comment') this.moving[m[1]] = m[2] === 'Start' ? c.attrs['w:name'] : undefined;
            else if (m[2] === 'End') this.open.delete(id);
            else if (this.comments.roots.has(id)) {
                this.open.add(id);
                this.placed.add(id);
            }
        }
        // The runs from `at` on as one with the instruction they are the result of,
        // when they are only text.
        result(out, at, instr, props) {
            const made = out.slice(at), first = made[0] || { ...props };
            if (!instr.trim() || !made.every((r) => r.text !== undefined && !tied(r, CONTROL) && !['instr', 'ref', 'math', 'check'].some((k) => r[k] !== undefined))) return;
            out.splice(at, made.length, { ...first, text: made.map((r) => r.text).join(''), ...office.doc.instrOf(instr) });
        }
        fieldOf(instr) {
            const m = /^\s*(\w+)(?:\s+(?:(\\l)\s+)?"([^"]*)")?/.exec(instr);
            const name = m ? m[1].toUpperCase() : '';
            if (name === 'PAGE') return { field: 'page' };
            if (name === 'NUMPAGES') return { field: 'pages' };
            if (name === 'HYPERLINK' && m[3]) return { link: (m[2] ? '#' : '') + m[3] };
            return {};
        }
        // Ties runs to the element that says all of them. `inRun`: it stands in a w:r
        // with `props`; `box`: there is a text box in it too.
        whole(runs, node, inRun, props, box) {
            const data = { tree: this.tree, node, inRun: !!inRun, props, box: !!box, sig: office.doc.runSig(runs) };
            for (const r of runs) tie(r, data);
            return runs;
        }
        run(r, out, given, boxes) {
            const props = { ...given }, rPr = kid(r, 'w:rPr'), id = attr(kid(rPr, 'w:rStyle'), 'w:val');
            for (const s of this.chain(id)) {
                const key = office.doc.styleKey(s.name);
                if (/^(code|codechar|htmlcode|verbatimchar|inlinecode|sourcetext)$/.test(key)) props.code = true;
                else if (!/^(hyperlink|followedhyperlink|footnotereference|endnotereference|defaultparagraphfont)$/.test(key)) Object.assign(props, s.run);
            }
            Object.assign(props, runLook(rPr));
            for (const k in props) if (props[k] === false && k !== 'bold' && k !== 'italic') delete props[k];
            const hidden = props.hidden, was = this.tracked && kid(rPr, 'w:rPrChange');
            delete props.hidden;
            if (was) props.changes = [...(props.changes || []), office.doc.changeOf('format', was, { was: runLook(kid(was, 'w:rPr')) })];
            const text = (t) => {
                if (hidden && t) this.now.mute.add('hidden text');
                if (hidden || !t || this.fields.some((f) => !f.shown || f.field)) return;
                const listed = this.fields.find((f) => f.listing);
                if (listed) this.now.listing = listed.listing;
                this.speak(t, rPr);
                const link = this.fields.reduce((l, f) => f.link || l, props.link);
                const run = link ? { ...props, link, text: t } : { ...props, text: t };
                out.push(tie(run, { tree: this.tree, props: rPr, look: office.doc.runKey(run) }));
            };
            // What the text does not say all of stays the element it is until the text is new.
            const sign = (c, t) => {
                const had = out.length;
                text(t);
                if (out.length > had) this.whole(out.slice(had), c, true, rPr);
            };
            const drawing = (c, around) => {
                const had = out.length, boxed = boxes.length, node = around || c;
                this.drawing(c, out, props, boxes, kid(around, 'mc:Fallback'));
                if (out.length > had) this.whole(out.slice(had), node, true, rPr, boxes.length > boxed);
                else this.now.ends.push({ node, inRun: true, props: rPr });
            };
            const visit = (n, around) => {
                for (const c of kids(n)) {
                    switch (c.name) {
                        case 'w:t': case 'w:delText': text(textOf(c)); break;
                        case 'w:tab': text('\t'); break;
                        case 'w:cr': text('\n'); break;
                        case 'w:br':
                            if (c.attrs['w:type'] === 'page' || c.attrs['w:type'] === 'column') out.push({ page: c.attrs['w:type'] === 'page' ? 'pageBreak' : 'columnBreak' });
                            else text('\n');
                            break;
                        case 'w:noBreakHyphen': text('\u2011'); break;
                        case 'w:softHyphen': text('\u00ad'); break;
                        case 'w:sym': sign(c, String.fromCharCode(parseInt(c.attrs['w:char'] || '20', 16))); break;
                        case 'w:ptab': sign(c, '\t'); break;
                        case 'w:ruby': sign(c, textOf(kid(c, 'w:rubyBase'))); break;
                        case 'w:instrText':
                            if (!this.fields.length) break;
                            this.fields[this.fields.length - 1].instr += textOf(c);
                            this.fields[this.fields.length - 1].parts.push({ node: c, inRun: true, props: rPr });
                            break;
                        case 'w:fldChar': this.fieldChar(c.attrs['w:fldCharType'], out, props, { node: c, inRun: true, props: rPr }); break;
                        case 'w:footnoteReference': case 'w:endnoteReference': {
                            const kind = c.name === 'w:footnoteReference' ? 'footnote' : 'endnote';
                            out.push(...this.whole([{ note: this.note(kind, c.attrs['w:id']), ...(props.changes ? { changes: props.changes } : {}) }], c, true, rPr));
                            break;
                        }
                        case 'w:commentReference': {
                            // One on no text of its own is on what is before it.
                            const id = c.attrs['w:id'], last = out[out.length - 1];
                            if (!this.comments.roots.has(id) || this.placed.has(id)) break;
                            if (last && !last.page) last.comments = [...(last.comments || []), id];
                            else this.now.ends.push({ node: c, inRun: true, props: rPr });
                            break;
                        }
                        case 'w:drawing': case 'w:pict': case 'w:object': drawing(c, around); break;
                        case 'mc:AlternateContent': visit(kid(c, 'mc:Choice') || kid(c, 'mc:Fallback'), c); break;
                    }
                }
            };
            visit(r);
        }
        fieldChar(type, out, props, part) {
            const top = this.fields[this.fields.length - 1];
            const { here } = this;
            if (type === 'begin') {
                const own = kids(part.node).length > 0;
                this.fields.push({ instr: '', shown: false, p: this.now, parts: [part], out, own, set: own || part.node.attrs['w:dirty'] !== undefined || part.node.attrs['w:fldLock'] !== undefined, here });
            }
            else if (top && top.p !== this.now) this.now[type === 'end' ? 'ends' : 'starts'].push(part);
            else if (top) top.parts.push(part);
            if (type === 'begin') return;
            if (top && type === 'separate') top.mid = here.run;
            if (top && !top.known) {
                Object.assign(top, this.fieldOf(top.instr), { known: true, shown: true, at: out.length, listing: office.doc.listingOf(top.instr) });
                if (top.field) out.push({ ...props, field: top.field });
            }
            if (type !== 'end') return;
            this.fields.pop();
            if (top && top.listing) {  // of one line: its marks stay around what the line says
                if (top.p !== this.now) return;
                this.now.starts.push(...top.parts.slice(0, -1));
                this.now.ends.push(part);
                return;
            }
            if (!top || top.p !== this.now || top.out !== out || top.field || top.link || !this.fields.every((f) => f.shown && !f.field)) return;
            if (!top.own) this.result(out, top.at, top.instr, props);
            if (!top.set || top.here.holder !== here.holder) return;
            // Its settings are in the marks themselves, which stay as they are.
            const all = kids(here.holder), from = all.indexOf(top.here.run), to = all.indexOf(here.run), marks = [top.here.run, top.mid, here.run].filter((n) => n);
            if (to <= from || !marks.every((n) => kids(n).every((k) => /^w:(rPr|fldChar|instrText)$/.test(k.name)))) return;
            this.control(out, top.at, props, { nodes: all.slice(from, to + 1), until: top.mid ? all.indexOf(top.mid) - from : undefined, instr: out.length > top.at ? out[top.at].instr : undefined });
        }
        note(kind, id) {
            if (!this.notes.has(kind)) {
                const all = new Map();
                for (const n of kids(this.part(kind + 's'))) all.set(n.attrs['w:id'], textOf({ children: kids(n, 'w:p').flatMap((p) => [...kids(p).filter((r) => r.name !== 'w:pPr'), '\n']) }).trim());
                this.notes.set(kind, all);
            }
            return this.notes.get(kind).get(id) || '';
        }
        // The pictures in a drawing, and its boxes, whose text goes after the paragraph.
        // `other`: what a program that cannot show the drawing has instead of it.
        drawing(node, out, props, boxes, other) {
            let extent = null, alt = '';
            const look = {};  // a box's
            const walk = (n, other) => {
                for (const c of kids(n)) {
                    if (c.name === 'wp:positionH' && /^(left|center|right)$/.test(textOf(kid(c, 'wp:align')))) look.float = textOf(kid(c, 'wp:align'));
                    else if (/:spPr$/.test(c.name)) {
                        const fill = hex(attr(path(c, 'a:solidFill', 'a:srgbClr'), 'val')), line = kid(c, 'a:ln');
                        if (fill) look.fill = fill;
                        if (line && kid(line, 'a:noFill')) look.border = false;
                    }
                    if (c.name === 'wp:extent') extent = c.attrs;
                    else if (c.name === 'wp:docPr') alt = c.attrs.descr || '';
                    if (c.name === 'c:chart' && c.attrs['r:id']) {
                        const r = this.rels.get(c.attrs['r:id']);
                        void globalThis.bro.sheet;  // which reads charts, and is made at its first use
                        const chart = r && !r.external && this.reader.has(r.target) ? office.chartValues(this.reader.xml(r.target)) : null;
                        if (!chart) continue;
                        const run = { chart };
                        if (extent && Number(extent.cx) > 0) Object.assign(run, { width: Math.round(Number(extent.cx) / 9525), height: Math.round(Number(extent.cy) / 9525) });
                        if (alt) run.alt = alt;
                        if (props.changes) run.changes = props.changes;
                        out.push(run);
                    } else if (c.name === 'a:blip' || c.name === 'v:imagedata') {
                        const r = this.rels.get(c.attrs['r:embed'] || c.attrs['r:id']);
                        if (!r || r.external || !this.reader.has(r.target)) continue;
                        const run = { image: this.reader.bytes(r.target) };
                        if (extent && Number(extent.cx) > 0) Object.assign(run, { width: Math.round(Number(extent.cx) / 9525), height: Math.round(Number(extent.cy) / 9525) });
                        if (alt) run.alt = alt;
                        if (props.link) run.link = props.link;
                        if (props.changes) run.changes = props.changes;
                        out.push(run);
                    } else if (c.name === 'w:txbxContent') {
                        const size = extent && Number(extent.cx) > 0 ? { width: Math.round(Number(extent.cx) / 1270) / 10, height: Math.round(Number(extent.cy) / 1270) / 10 } : {};
                        boxes.push({ node: c, fallback: other || null, blocks: this.blocks(c), look: { ...size, ...look } });
                    } else if (c.name === 'mc:AlternateContent' && kid(c, 'mc:Choice')) {
                        walk(kid(c, 'mc:Choice'), other || kid(c, 'mc:Fallback'));
                    } else {
                        walk(c, other);
                    }
                }
            };
            walk(node, other);
        }
        table(node) {
            const props = kid(node, 'w:tblPr'), t = { type: 'table', rows: [] }, open = new Map(), all = [], tree = this.tree;
            const widths = kids(kid(node, 'w:tblGrid'), 'w:gridCol').map((g) => pts(g.attrs['w:w']));
            if (widths.length && widths.every((w) => w > 0)) t.widths = widths;
            const align = attr(kid(props, 'w:jc'), 'w:val');
            if (align === 'center' || align === 'right') t.align = align;
            if (attr(kid(props, 'w:tblStyle'), 'w:val') === 'TablePlain') t.border = false;
            // Each with the controls around it, `held`, which know what is in them.
            // Markers between rows or cells are the `lead` of the next, or of the control it
            // is in; those after the last are the `tail` of what they are in.
            const controls = [], within = (name) => (parent) => {
                const list = [];
                let end = [];
                const walk = (n, held) => {
                    let lead = [];
                    for (const c of kids(n)) {
                        if (/^w:(bookmark|commentRange|perm|moveFromRange|moveToRange)(Start|End)$/.test(c.name)) {
                            list.push({ mark: c });
                            if (/^w:(bookmark|perm)/.test(c.name)) lead.push(c);
                        } else if (c.name === name) {
                            list.push({ node: c, held, lead });
                            lead = [];
                        } else if (c.name === 'w:sdt' || c.name === 'w:customXml') {
                            const h = { tree, node: c, items: [], lead, tail: [] };
                            lead = [];
                            controls.push(h);
                            walk(c.name === 'w:sdt' ? kid(c, 'w:sdtContent') : c, [...held, h]);
                        } else if (c.name === 'w:ins') walk(c, held);
                    }
                    if (held.length) held[held.length - 1].tail.push(...lead);
                    else end = [...end, ...lead];
                };
                walk(parent, []);
                return { list, end };
            };
            const more = new Map();  // of a cell over several rows, what is in its place in the later ones
            const rows = within('w:tr')(node), cells = within('w:tc');
            let left = [];  // the markers before rows that were taken away
            const put = (x, held) => {
                for (const h of held) h.items.push(x);
                if (held.length) tie(x, held, HELD);
            };
            let unsaid = false;  // rows were taken away
            const goes = (tr) => {
                if (this.tracked || !path(tr, 'w:trPr', 'w:del')) return false;
                unsaid = this.silent;
                return true;
            };
            for (const { node: tr, held, mark, lead } of rows.list) {
                if (mark) this.range(mark);
                else left.push(...lead);
                if (mark || goes(tr)) continue;
                const row = { cells: [] }, trPr = kid(tr, 'w:trPr'), inside = cells(tr), before = left;
                let inner = [];
                left = [];
                if (flag(kid(trPr, 'w:tblHeader'), 'w:val')) row.header = true;
                let col = Number(attr(kid(trPr, 'w:gridBefore'), 'w:val') || 0);
                for (const { node: tc, held, mark, lead } of inside.list) {
                    if (mark) {
                        this.range(mark);
                        continue;
                    }
                    inner.push(...lead);
                    const p = kid(tc, 'w:tcPr'), span = Number(attr(kid(p, 'w:gridSpan'), 'w:val') || 1), merge = kid(p, 'w:vMerge');
                    if (merge && merge.attrs['w:val'] !== 'restart' && open.has(col)) {
                        const over = open.get(col);
                        over.rowspan = (over.rowspan || 1) + 1;
                        if (!more.has(over)) more.set(over, []);
                        more.get(over).push({ props: p, nodes: kids(tc).filter((n) => n !== p) });
                        col += span;
                        continue;
                    }
                    const cell = { blocks: this.blocks(tc) }, fill = hex(attr(kid(p, 'w:shd'), 'w:fill')), v = attr(kid(p, 'w:vAlign'), 'w:val');
                    if (span > 1) cell.colspan = span;
                    if (fill) cell.fill = fill;
                    if (v === 'center' || v === 'bottom') cell.valign = v === 'center' ? 'middle' : v;
                    if (merge) open.set(col, cell);
                    else open.delete(col);
                    row.cells.push(cell);
                    put(cell, held);
                    all.push([cell, p, inner]);
                    inner = [];
                    col += span;
                }
                const changes = this.tracked ? marksOf(trPr) : [];
                if (changes.length) row.changes = changes;
                t.rows.push(tie(row, { tree, props: trPr, look: sig([!!row.header, row.changes]), lead: before, tail: [...inner, ...inside.end], except: kid(tr, 'w:tblPrEx') }));
                put(row, held);
            }
            for (const h of controls) h.sig = sig(h.items);
            for (const [cell, p, lead] of all) tie(cell, { tree, props: p, look: cellLook(cell), lead, more: more.get(cell) || [] });
            return tie(t, { tree, props, unsaid, tail: [...left, ...rows.end], look: tableLook(t), grid: kid(node, 'w:tblGrid'), columns: widths.length, widths: sig(t.widths) });
        }

        read() {
            const body = kid(this.root, 'w:body'), file = { reader: this.reader, tree: this.mainTree, body, edges: {}, styles: {} };
            if (!body) throw new Error('bro.doc.read: the document has no body');
            const out = { blocks: this.body(body, this.mainTree), properties: office.readProperties(this.reader), page: {}, styles: {} };
            // The page is that of the first section; what the next ones have of their
            // own is in the blocks they begin with.
            const all = [...this.sections.map((s) => s.node), kid(body, 'w:sectPr')], looks = all.map(sectionLook);
            const rels = new Map(this.reader.rels(this.main).map((r) => [r.id, r]));
            Object.assign(out, looks[0]);
            this.sections.forEach((s, i) => {
                const { page, columns } = looks[i + 1], start = office.doc.STARTED[attr(kid(all[i + 1], 'w:type'), 'w:val')];
                s.block.start = start || 'page';
                if (sig(page) !== sig(looks[i].page)) s.block.page = page;
                if (columns) s.block.columns = columns;
                Object.assign(s, { tree: this.mainTree, index: i, at: all[i + 1], sig: sig(s.block) });
                tie(s.block, s);
            });
            for (const section of all) {
                const first = flag(kid(section, 'w:titlePg'), 'w:val');
                for (const e of kids(section)) {
                    const kind = e.name === 'w:headerReference' ? 'header' : e.name === 'w:footerReference' ? 'footer' : null, type = e.attrs['w:type'];
                    const r = kind && rels.get(e.attrs['r:id']), key = type === 'first' ? (kind === 'header' ? 'firstHeader' : 'firstFooter') : kind;
                    if (!r || !this.reader.has(r.target) || type === 'even' || (type === 'first' && !first) || file.edges[key]) continue;
                    const tree = this.reader.tree(r.target);
                    out[key] = this.body(tree.root, tree);
                    file.edges[key] = { node: e, tree, sig: sig(out[key]) };
                }
            }
            if (this.comments.list.length) out.comments = this.comments.list;
            file.comments = { sig: sig(this.comments.list), tree: this.comments.tree, extended: this.comments.extended };
            const numbering = this.numbering(), language = this.language();
            if (numbering) out.numbering = numbering;
            if (language) out.language = language;
            file.numbering = { levels: numbering, heads: this.heads };
            file.language = language;
            const normal = [...this.styles.values()].find((s) => s.first && s.type === 'paragraph');
            out.styles.Normal = { ...this.defaults, ...(normal ? { ...normal.para, ...normal.run } : {}) };
            for (const [id, s] of this.styles) {
                if (!this.used.has(id) && !/^heading ?[1-6]$/i.test(s.name)) continue;
                out.styles[s.name] = Object.assign({}, ...this.chain(id).map((c) => ({ ...c.para, ...c.run })));
            }
            for (const name in out.styles) {
                delete out.styles[name].hidden;
                file.styles[name] = { ...out.styles[name] };
            }
            file.names = [...this.styles].map(([id, s]) => ({ id, name: s.name, type: s.type }));
            file.section = all[0];
            file.sections = this.sections;
            file.page = sig([out.page, out.columns]);
            return tie(out, file);
        }
    }

    Object.assign(office.doc, { AFTER, BOX, INSIDE, CONTROL, HELD,lookOf, cellLook, tableLook, listLook });
    office.readDocument = (source, options) => new DocReader(source, options).read();
})();
