// Rich Text Format (.rtf) for bro.doc, and lists put together from numbered
// paragraphs, which the old Word format needs too.

(function () {
    const office = globalThis.__bro_office;
    const { needColor, points } = office;
    const { runsOf, blocksOf, styleKey, STYLES } = office.doc;

    // Paragraphs with `item` { key, level, ordered, format, start } as lists.
    office.nestLists = (blocks) => {
        const out = [], next = new Map();
        let open = [];  // { list, level, key }, the outer ones first
        for (const b of blocks) {
            if (!b.item) {
                open = [];
                out.push(b);
                continue;
            }
            const { item, ...plain } = b, { key, level, ordered, format, start = 1 } = item;
            delete plain.indent;
            delete plain.firstIndent;
            while (open.length && (open[open.length - 1].level > level || (open[open.length - 1].level === level && open[open.length - 1].key !== key))) open.pop();
            let top = open[open.length - 1];
            if (!top || top.level < level) {
                const list = { type: 'list', ordered: !!ordered, items: [] }, from = next.has(key + '/' + level) ? next.get(key + '/' + level) : start;
                if (ordered && from !== 1) list.start = from;
                if (ordered && format && format !== '1') list.format = format;
                if (top) top.list.items[top.list.items.length - 1].blocks.push(list);
                else out.push(list);
                open.push(top = { list, level, key, at: from });
            }
            top.list.items.push({ blocks: [plain] });
            next.set(key + '/' + level, ++top.at);
            for (let deeper = level + 1; deeper < 9; deeper++) next.delete(key + '/' + deeper);
        }
        return out;
    };
    // Paragraphs in the styles for quotes and code as such blocks.
    office.nestStyles = (blocks) => {
        const out = [];
        for (const b of blocks) {
            const key = b.type === 'paragraph' && b.style ? styleKey(b.style) : '', last = out[out.length - 1];
            if (key === 'quote') {
                delete b.style;
                if (last && last.type === 'quote') last.blocks.push(b);
                else out.push({ type: 'quote', blocks: [b] });
            } else if (key === 'codeblock' && b.runs.every((r) => r.text !== undefined)) {
                const text = b.runs.map((r) => r.text).join('');
                if (last && last.type === 'code') last.text += '\n' + text;
                else out.push({ type: 'code', text });
            } else out.push(b);
        }
        return out;
    };
    office.nestAll = (blocks) => office.nestLists(office.nestStyles(blocks));
    // A table of rows { header, cells: [{ from, to, blocks, first, more, fill, valign,
    // lined }] }: `from` and `to` in twentieths of a point, `first` and `more` for one
    // that goes on downwards.
    office.tableOf = (rows) => {
        const edges = [];
        for (const x of rows.flatMap((r) => r.cells.flatMap((c) => [c.from, c.to])).sort((a, b) => a - b)) if (!edges.length || x - edges[edges.length - 1] > 20) edges.push(x);
        const place = (x) => edges.reduce((best, e, i) => Math.abs(e - x) < Math.abs(edges[best] - x) ? i : best, 0);
        const t = { type: 'table', widths: edges.slice(1).map((e, i) => (e - edges[i]) / 20), rows: rows.map((r, k) => {
            const cells = r.cells.filter((c) => !c.more).map((c) => {
                const cell = { blocks: office.nestAll(c.blocks) }, span = place(c.to) - place(c.from);
                if (span > 1) cell.colspan = span;
                if (c.first) {
                    let down = 1;
                    while (rows[k + down] && rows[k + down].cells.some((x) => x.more && place(x.from) === place(c.from))) down++;
                    if (down > 1) cell.rowspan = down;
                }
                if (c.fill) cell.fill = c.fill;
                if (c.valign) cell.valign = c.valign;
                return cell;
            });
            return r.header ? { header: true, cells } : { cells };
        }) };
        if (!rows.some((r) => r.cells.some((c) => c.lined))) t.border = false;
        return t;
    };
    // What a field's instruction makes of it: { field } or { link }, or neither.
    office.fieldOf = (text) => {
        const m = /^\s*(\w+)/.exec(text), field = m ? { PAGE: 'page', NUMPAGES: 'pages', DATE: 'date' }[m[1].toUpperCase()] : undefined;
        if (field) return { field };
        const l = /^\s*HYPERLINK\s+(?:(\\l)\s+)?(?:"([^"]*)"|([^\s\\]\S*))?(?:\s*\\l\s+"([^"]*)")?/i.exec(text), link = l ? (l[1] ? '#' : '') + (l[2] || l[3] || '') + (l[4] ? '#' + l[4] : '') : '';
        return link ? { link } : {};
    };

    // ---- reading -----------------------------------------------------------------------------

    const CHARSETS = { 0: 1252, 128: 932, 129: 949, 134: 936, 136: 950, 161: 1253, 162: 1254, 163: 1258, 177: 1255, 178: 1256, 186: 1257, 204: 1251, 222: 874, 238: 1250 };
    const SIGNS = {
        emdash: '\u2014', endash: '\u2013', lquote: '\u2018', rquote: '\u2019', ldblquote: '\u201c', rdblquote: '\u201d', bullet: '\u2022', tab: '\t', line: '\n', lbr: '\n', emspace: '\u2003', enspace: '\u2002', qmspace: '\u2005', '~': '\u00a0', _: '\u2011', '-': '',
        softline: '\n', zwj: '\u200d', zwnj: '\u200c', ltrmark: '\u200e', rtlmark: '\u200f',
    };
    const INFO = { title: 'title', subject: 'subject', author: 'creator', keywords: 'keywords', doccomm: 'description' };
    const SKIP = new Set(['listtext', 'pntext', 'nonshppict', 'shprslt', 'nonesttables', 'headerl', 'footerl', 'xe', 'tc', 'rxe', 'filetbl', 'revtbl', 'private', 'objdata', 'do', 'template', 'bkmkend', 'pntxta', 'pntxtb', 'themedata', 'colorschememapping', 'datastore', 'annotation', 'operator', 'company', 'ftnsep', 'ftnsepc', 'ftncn', 'aftnsep', 'aftnsepc', 'aftncn']);
    const EDGES = { header: 'header', headerr: 'header', headerf: 'firstHeader', footer: 'footer', footerr: 'footer', footerf: 'firstFooter' };
    const NUMBERS = { 0: '1', 1: 'I', 2: 'i', 3: 'A', 4: 'a', 22: '1' };
    office.numberFormats = NUMBERS;

    // What a stretch of text, or a header, or a note, is gathered in.
    const sink = () => ({ blocks: [], runs: [], cell: [], row: [], rows: [], defs: [], def: {}, header: false, id: null });

    class RtfReader {
        constructor(text) {
            this.s = text;
            this.fonts = new Map();
            this.colors = [];
            this.styles = new Map();
            this.lists = new Map();
            this.list = { id: 0, levels: [{}] };
            this.override = null;
            this.font = {};
            this.color = null;
            this.boxes = [];
            this.flow = false;
            this.overrides = new Map();
            this.properties = {};
            this.page = { size: [612, 792], margin: { top: 72, right: 90, bottom: 72, left: 90 } };
            this.edges = {};
            this.codePage = 1252;
            this.at = sink();
            this.state = { dest: 'body', run: {}, para: {}, uc: 1 };
            this.stack = [];
            this.bytes = '';
        }
        read() {
            const s = this.s, WORD = /([a-zA-Z]+)(-?\d+)? ?/y, PLAIN = /[^\\{}\r\n]+/y;
            let i = 0, skip = 0;  // characters that stand in for a \u
            while (i < s.length) {
                const c = s[i];
                if (c === '{') {
                    this.flush();
                    skip = 0;
                    this.stack.push(this.state);
                    this.state = { ...this.state, began: null, star: false };
                    i++;
                } else if (c === '}') {
                    this.flush();
                    skip = 0;
                    if (this.stack.length <= 1) break;
                    this.leave();
                    i++;
                } else if (c === '\r' || c === '\n') {
                    i++;
                } else if (c !== '\\') {
                    PLAIN.lastIndex = i;
                    let text = PLAIN.exec(s)[0];
                    i += text.length;
                    const drop = Math.min(skip, text.length);
                    skip -= drop;
                    text = text.slice(drop);
                    if (text) this.text(text);
                } else if (s[i + 1] === "'") {
                    const code = parseInt(s.slice(i + 2, i + 4), 16);
                    i += 4;
                    if (skip > 0) skip--;
                    else if (code >= 0) this.text(String.fromCharCode(code));
                } else {
                    WORD.lastIndex = i + 1;
                    const m = WORD.exec(s);
                    if (!m) {
                        const sign = s[i + 1];
                        i += 2;
                        if (skip > 0) skip--;
                        else if (sign === '*') this.state.star = true;
                        else if (sign === '\n' || sign === '\r') this.word('par', undefined);
                        else if (sign === '\\' || sign === '{' || sign === '}') this.text(sign);
                        else if (SIGNS[sign] !== undefined) this.sign(SIGNS[sign]);
                        continue;
                    }
                    i = WORD.lastIndex;
                    const n = m[2] === undefined ? undefined : Number(m[2]);
                    if (m[1] === 'bin') {
                        const raw = s.slice(i, i + Math.max(0, n || 0));
                        if (this.state.pict) this.state.pict.raw = raw;
                        i += raw.length;
                    } else if (skip > 0) {
                        skip--;
                    } else if (m[1] === 'u' && n !== undefined) {
                        this.sign(String.fromCharCode(n < 0 ? n + 65536 : n));
                        skip = this.state.uc;
                    } else {
                        this.word(m[1], n);
                    }
                }
            }
            this.flush();
            while (this.stack.length > 1) this.leave();  // a file cut short
            if (this.at.runs.length) this.endPara();
            this.endTable();
            return this.finish();
        }
        leave() {
            this.close();
            const inner = this.state;
            this.state = this.stack.pop();
            // An old list says what it is in a group of its own.
            if (inner.dest === 'pn' && inner.para.pn) this.state.para = { ...this.state.para, pn: inner.para.pn };
        }
        text(t) {
            if (/^[^\u0080-\u00ff]*$/.test(t) && !this.bytes) this.sign(t);
            else this.bytes += t;
        }
        // The bytes gathered so far, by the code page of their font.
        flush() {
            if (!this.bytes) return;
            const t = this.bytes, font = this.fonts.get(this.state.run.f === undefined ? this.deff : this.state.run.f);
            this.bytes = '';
            this.put(office.fromCodePage(t, (font && font.page) || this.codePage));
        }
        sign(t) {
            this.flush();
            this.put(t);
        }
        put(t) {
            const st = this.state;
            if (st.dest === 'body') {
                if (!st.run.hidden && t) this.at.runs.push({ text: t, look: st.run });
            } else if (st.dest === 'fonttbl') {
                this.font.name = (this.font.name || '') + t;
            } else if (st.dest === 'colortbl') {
                for (const c of t) if (c === ';') {
                    this.colors.push(this.color || null);
                    this.color = null;
                }
            } else if (st.dest === 'style') {
                if (st.began) st.began.name += t;
            } else if (st.dest === 'info') {
                this.properties[st.info] = (this.properties[st.info] || '') + t;
            } else if (st.dest === 'fldinst') {
                if (st.field) st.field.inst += t;
            } else if (st.dest === 'pict') {
                st.pict.hex += t;
            } else if (st.dest === 'bkmkstart') {
                this.at.id = t.trim();
            }
        }
        // Another place for what the group has in it, until it closes.
        divert(kind) {
            this.state.began = { kind, sink: this.at };
            this.at = sink();
            Object.assign(this.state, { dest: 'body', para: {}, run: {} });
        }
        close() {
            const st = this.state, b = st.began;
            if (!b) return;
            if (b.kind === 'pict') this.picture(st.pict);
            else if (b.kind === 'style') {
                const name = b.name.replace(/;\s*$/, '').trim();
                if (name && !b.character) this.styles.set(b.number, { name, run: st.run, para: st.para });
            } else if (b.kind === 'field') {
                if (!st.field.done) this.field(st.field);
            } else if (b.kind === 'list') {
                this.lists.set(this.list.id, this.list);
            } else if (b.kind === 'override') {
                this.overrides.set(this.override.ls, this.override.id);
            } else if (b.sink) {
                if (this.at.runs.length) this.endPara();
                this.endTable();
                const got = this.finished(this.at.blocks);
                this.at = b.sink;
                if (b.kind === 'note') {
                    const note = got.flatMap((x, i) => [...(i ? [{ text: '\n' }] : []), ...(x.runs || [])]);
                    if (note.length && note[0].text) note[0].text = note[0].text.replace(/^\s+/, '');
                    this.at.runs.push({ note });
                } else if (b.kind === 'box') this.boxes.push(...got);
                else if (got.some((x) => x.type !== 'paragraph' || x.runs.length)) this.edges[b.kind] = got;
            }
        }
        // What a field shows: its number, or a link around its result.
        field(f) {
            f.done = true;
            const { field, link } = office.fieldOf(f.inst);
            if (field) this.at.runs.push({ field, look: this.state.run });
            if (link) this.state.run = { ...this.state.run, link };
            return !!field;
        }
        picture(p) {
            const bytes = office.fromLatin(p.raw !== undefined ? p.raw : p.hex.replace(/[^0-9a-fA-F]/g, '').replace(/../g, (h) => String.fromCharCode(parseInt(h, 16)))), info = office.imageInfo(bytes);
            if (!info || !(this.state.dest === 'pict')) return;
            const px = (goal, scale, own) => Math.round((goal ? goal / 15 : own) * (scale || 100)) / 100;
            this.at.runs.push({ image: bytes, width: px(p.picwgoal, p.picscalex, info.width), height: px(p.pichgoal, p.picscaley, info.height), look: { link: this.state.run.link } });
        }

        word(w, n) {
            const st = this.state, on = n !== 0;
            if (st.dest === 'skip') return;
            this.flush();
            if (SIGNS[w] !== undefined) return this.sign(SIGNS[w]);
            if (SKIP.has(w)) {
                st.dest = 'skip';
                return undefined;
            }
            if (EDGES[w]) {
                this.divert(EDGES[w]);
                return undefined;
            }
            switch (w) {
                // Where text goes.
                case 'fonttbl': st.dest = 'fonttbl'; this.font = {}; return undefined;
                case 'colortbl': st.dest = 'colortbl'; return undefined;
                case 'stylesheet': st.dest = 'stylesheet'; return undefined;
                case 'info': st.dest = 'infos'; return undefined;
                case 'pict': st.dest = 'pict'; st.pict = { hex: '' }; st.began = { kind: 'pict' }; return undefined;
                case 'shppict': st.star = false; return undefined;
                case 'shpinst': case 'sp': case 'sn': case 'sv': st.dest = 'shape'; st.star = false; return undefined;
                case 'shptxt': st.star = false; this.divert('box'); return undefined;
                case 'field': st.field = { inst: '', done: false }; st.began = { kind: 'field' }; return undefined;
                case 'fldinst': st.dest = 'fldinst'; return undefined;
                case 'fldrslt':
                    if (st.field && this.field(st.field)) st.dest = 'skip';
                    return undefined;
                case 'footnote': this.divert('note'); return undefined;
                case 'bkmkstart': st.dest = 'bkmkstart'; return undefined;
                case 'listtable': case 'listoverridetable': st.dest = w; return undefined;
                case 'list': this.list = { id: 0, levels: [] }; st.began = { kind: 'list' }; return undefined;
                case 'listlevel': if (st.dest === 'listtable' && this.list) this.list.levels.push({ start: 1, kind: 23 }); return undefined;
                case 'levelnfc': case 'levelnfcn': case 'levelstartat': {
                    const level = st.dest === 'listtable' && this.list && this.list.levels[this.list.levels.length - 1];
                    if (level) level[w === 'levelstartat' ? 'start' : 'kind'] = n;
                    return undefined;
                }
                case 'levelnumbers': case 'leveltext': case 'listname': st.dest = 'skip'; return undefined;
                case 'listid':
                    if (st.dest === 'listtable' && this.list) this.list.id = n;
                    else if (this.override) this.override.id = n;
                    return undefined;
                case 'ls':
                    if (st.dest === 'listoverridetable' && this.override) this.override.ls = n;
                    else st.para = { ...st.para, ls: n };
                    return undefined;
                case 'listoverride': this.override = { ls: 0, id: 0 }; st.began = { kind: 'override' }; return undefined;
                case 'pn': st.star = false; st.dest = 'pn'; return undefined;
                case 'pnlvlblt': case 'pnlvlbody': case 'pndec': case 'pnlcltr': case 'pnucltr': case 'pnlcrm': case 'pnucrm':
                    st.para.pn = { ...st.para.pn, kind: { pnlvlblt: 23, pnlvlbody: 0, pndec: 0, pnlcltr: 4, pnucltr: 3, pnlcrm: 2, pnucrm: 1 }[w] };
                    return undefined;
                case 'pnstart': st.para.pn = { ...st.para.pn, start: n }; return undefined;
                // The document.
                case 'ansicpg': this.codePage = n; return undefined;
                case 'deff': this.deff = n; return undefined;
                case 'uc': st.uc = Math.max(0, n || 0); return undefined;
                case 'paperw': case 'pgwsxn': this.page.size[0] = n / 20; return undefined;
                case 'paperh': case 'pghsxn': this.page.size[1] = n / 20; return undefined;
                case 'margl': this.page.margin.left = n / 20; return undefined;
                case 'margr': this.page.margin.right = n / 20; return undefined;
                case 'margt': this.page.margin.top = Math.abs(n / 20); return undefined;
                case 'margb': this.page.margin.bottom = Math.abs(n / 20); return undefined;
                case 'fcharset': if (st.dest === 'fonttbl') this.font.page = CHARSETS[n]; return undefined;
                case 'red': case 'green': case 'blue': (this.color = this.color || {})[w] = n; return undefined;
                case 'chpgn': this.at.runs.push({ field: 'page', look: st.run }); return undefined;
                // Paragraphs.
                case 'par': if (st.dest === 'body') this.endPara(); return undefined;
                case 'pard': st.para = {}; return undefined;
                case 'page': case 'sect':
                    if (st.dest !== 'body') return undefined;
                    if (this.at.runs.length) this.endPara();
                    if (w === 'page' || !this.flow) {
                        this.endTable();
                        this.at.blocks.push({ type: 'pageBreak' });
                    }
                    return undefined;
                case 'sectd': this.flow = false; return undefined;
                case 'sbknone': this.flow = true; return undefined;
                case 'cell': case 'nestcell': this.endPara(true); if (w === 'cell') this.at.row.push(this.at.cell.splice(0)); return undefined;
                case 'row': this.endRow(); return undefined;
                case 'trowd': Object.assign(this.at, { defs: [], def: {}, header: false }); return undefined;
                case 'trhdr': this.at.header = true; return undefined;
                case 'trleft': this.at.left = n; return undefined;
                case 'clvmgf': this.at.def.first = true; return undefined;
                case 'clvmrg': this.at.def.more = true; return undefined;
                case 'clmrg': this.at.def.joined = true; return undefined;
                case 'clvertalc': this.at.def.valign = 'middle'; return undefined;
                case 'clvertalb': this.at.def.valign = 'bottom'; return undefined;
                case 'clcbpat': this.at.def.fill = this.colorAt(n); return undefined;
                case 'clbrdrt': case 'clbrdrl': case 'clbrdrb': case 'clbrdrr': this.at.def.edge = true; return undefined;
                case 'brdrs': case 'brdrsh': case 'brdrth': case 'brdrdb': if (this.at.def.edge) this.at.def.lined = true; return undefined;
                case 'cellx': this.at.defs.push({ ...this.at.def, to: n }); this.at.def = {}; return undefined;
                // Fonts and styles by number, which open an entry in their tables.
                case 'f':
                    if (st.dest === 'fonttbl') this.fonts.set(n, this.font = {});
                    else st.run = { ...st.run, f: n };
                    return undefined;
                case 's': case 'cs': case 'ds': case 'ts':
                    if (st.dest === 'stylesheet') {
                        st.dest = 'style';
                        st.began = { kind: 'style', number: n, name: '', character: w !== 's' };
                        Object.assign(st, { run: {}, para: {} });
                    } else if (w === 's') st.para = { ...st.para, s: n };
                    return undefined;
            }
            if (st.dest === 'infos' && INFO[w]) {
                st.dest = 'info';
                st.info = INFO[w];
                return undefined;
            }
            if (st.dest === 'pict') {
                if (/^pic(w|h)goal$|^picscale[xy]$/.test(w)) st.pict[w] = n;
                else if (st.star) st.dest = 'skip';
                return undefined;
            }
            if (st.dest === 'stylesheet' && !st.began && this.stack.length > 2) {  // {\qc Normal;}: style 0
                st.dest = 'style';
                st.began = { kind: 'style', number: 0, name: '', character: false };
                Object.assign(st, { run: {}, para: {} });
            }
            if (this.look(w, n, on)) return undefined;
            if (st.star) st.dest = 'skip';  // a destination that is not known
            return undefined;
        }
        colorAt(n) {
            const c = this.colors[n], two = (v) => (v || 0).toString(16).padStart(2, '0').toUpperCase();
            return c ? '#' + two(c.red) + two(c.green) + two(c.blue) : undefined;
        }
        look(w, n, on) {
            const r = this.state.run = { ...this.state.run }, set = (more) => {  // the runs before keep theirs
                this.state.para = { ...this.state.para, ...more };
                return true;
            };
            switch (w) {
                case 'plain': this.state.run = r.link ? { link: r.link } : {}; return true;
                case 'b': r.bold = on; return true;
                case 'i': r.italic = on; return true;
                case 'ul': case 'uld': case 'uldb': case 'ulw': case 'ulwave': r.underline = on; return true;
                case 'ulnone': r.underline = false; return true;
                case 'strike': case 'striked': r.strike = on; return true;
                case 'caps': r.caps = on; return true;
                case 'scaps': r.smallCaps = on; return true;
                case 'super': r.script = on ? 'super' : undefined; return true;
                case 'sub': r.script = on ? 'sub' : undefined; return true;
                case 'nosupersub': r.script = undefined; return true;
                case 'v': r.hidden = on; return true;
                case 'deleted': r.hidden = on; return true;
                case 'fs': r.size = n / 2; return true;
                case 'cf': r.color = this.colorAt(n); return true;
                case 'highlight': case 'chcbpat': case 'cb': r.background = this.colorAt(n); return true;
                case 'ql': return set({ align: undefined });
                case 'qc': return set({ align: 'center' });
                case 'qr': return set({ align: 'right' });
                case 'qj': return set({ align: 'justify' });
                case 'li': case 'lin': return set({ indent: n / 20 });
                case 'fi': return set({ firstIndent: n / 20 });
                case 'sb': return set({ before: n / 20 });
                case 'sa': return set({ after: n / 20 });
                case 'sl': return set({ sl: n });
                case 'slmult': return set({ mult: n });
                case 'keepn': return set({ keepNext: on });
                case 'pagebb': return set({ pageBreakBefore: on });
                case 'cbpat': return set({ fill: this.colorAt(n) });
                case 'brdrb': return set({ rule: true });
                case 'outlinelevel': return set({ outline: n });
                case 'intbl': return set({ intbl: true });
                case 'ilvl': return set({ ilvl: n });
            }
            return false;
        }
        looks(run, para) {
            const out = {}, font = run.f === undefined ? undefined : this.fonts.get(run.f);
            for (const k of ['bold', 'italic', 'underline', 'strike', 'caps', 'smallCaps', 'script', 'size', 'color', 'background']) if (run[k]) out[k] = run[k];
            if (font && font.name) out.font = font.name.replace(/;.*$/, '').trim();
            if (!para) return out;
            for (const k of ['align', 'before', 'after', 'indent', 'firstIndent', 'keepNext', 'pageBreakBefore', 'fill']) if (para[k]) out[k] = para[k];
            if (para.sl > 0 && para.mult) out.line = Math.round(para.sl / 2.4) / 100;
            return out;
        }
        endPara(cell) {
            const at = this.at, p = this.state.para, style = this.styles.get(p.s === undefined ? 0 : p.s), named = style ? this.looks(style.run, style.para) : {};
            const base = { size: 12, ...(this.fonts.get(this.deff) ? this.looks({ f: this.deff }) : {}), ...named };
            const own = this.looks({}, p), level = style && /^heading ?([1-9])$/i.exec(style.name), b = { type: level ? 'heading' : 'paragraph' };
            for (const k in own) if (own[k] !== named[k]) b[k] = own[k];
            const runs = at.runs.splice(0).map(({ look, ...r }) => {
                if (!look) return r;
                const l = this.looks(look);
                for (const k in l) if (l[k] !== base[k]) r[k] = l[k];
                for (const k of ['bold', 'italic', 'underline', 'strike']) if (named[k] && !look[k]) r[k] = false;
                if (look.link) {
                    r.link = look.link;
                    delete r.color;  // a link's own look
                    delete r.underline;
                }
                return r;
            });
            b.runs = office.joined(runs);
            if (level) b.level = Math.min(6, Number(level[1]));
            else if (style && p.s && !/^(normal|list ?paragraph|header|footer|footnote text|body text)$/i.test(style.name)) b.style = style.name;
            if (at.id) b.id = at.id;
            at.id = null;
            const list = this.lists.get(this.overrides.get(p.ls)), lvl = list && list.levels[p.ilvl || 0];
            const item = lvl ? { key: 'l' + list.id, level: p.ilvl || 0, kind: lvl.kind, start: lvl.start } : p.pn ? { key: 'pn', level: 0, ...p.pn } : null;
            if (item && item.kind !== 255 && !level) b.item = { key: item.key, level: item.level, ordered: item.kind !== 23, format: NUMBERS[item.kind] || '1', start: item.start };
            if (p.rule && !b.runs.length && !cell && !p.intbl) {
                this.endTable();
                at.blocks.push({ type: 'rule' });
                return;
            }
            if (cell || p.intbl) {
                if (b.runs.length || !cell || !at.cell.length) at.cell.push(b);
            } else {
                this.endTable();
                at.blocks.push(b);
            }
            if (!cell && !p.intbl) at.blocks.push(...this.boxes.splice(0));
        }
        endRow() {
            const at = this.at, cells = [];
            let from = at.left || 0;
            at.row.forEach((blocks, i) => {
                const d = at.defs[i] || { to: from + 1440 };
                if (d.joined && cells.length) cells[cells.length - 1].to = d.to;
                else cells.push({ ...d, from, blocks });
                from = d.to;
            });
            if (cells.length) at.rows.push({ header: at.header, cells });
            at.row = [];
            at.cell = [];
        }
        endTable() {
            const at = this.at;
            if (at.row.length) this.endRow();
            if (!at.rows.length) return;
            at.blocks.push(office.tableOf(at.rows.splice(0)));
        }
        finished(blocks) { return office.nestAll(blocks); }
        finish() {
            const styles = {}, base = { size: 12, ...(this.fonts.get(this.deff) ? this.looks({ f: this.deff }) : {}) };
            for (const [n, s] of this.styles) if (n === 0 || /^heading ?[1-6]$/i.test(s.name) || this.at.blocks.some((b) => b.style === s.name)) styles[n === 0 ? 'Normal' : s.name] = { ...(n === 0 ? base : {}), ...this.looks(s.run, s.para) };
            if (!styles.Normal) styles.Normal = base;
            for (const k in this.properties) this.properties[k] = this.properties[k].trim();
            this.page.landscape = this.page.size[0] > this.page.size[1];
            return office.documentOf(this.finished(this.at.blocks), { properties: this.properties, page: this.page, styles, ...this.edges });
        }
    }
    office.readRtf = (text) => new RtfReader(text).read();

    // ---- writing -------------------------------------------------------------------------------

    const tw = (v) => Math.round(v * 20);
    const plain = (s) => String(s).replace(/[\\{}]/g, '\\$&').replace(/\r?\n/g, '\\line ').replace(/\t/g, '\\tab ').replace(/[\u0080-\uffff]/g, (c) => '\\u' + (c.charCodeAt(0) > 32767 ? c.charCodeAt(0) - 65536 : c.charCodeAt(0)) + '?').replace(/[\u0000-\u001f]/g, '');
    const KINDS = { 1: [0, 4, 2], a: [4], A: [3], i: [2], I: [1] };
    const numeral = (n, kind) => {
        if (kind === 3 || kind === 4) {
            const s = String.fromCharCode(97 + (n - 1) % 26).repeat(Math.min(40, Math.floor((n - 1) / 26) + 1));
            return kind === 3 ? s.toUpperCase() : s;
        }
        if (kind !== 1 && kind !== 2) return String(n);
        let out = '';
        for (const [v, t] of [[1000, 'm'], [900, 'cm'], [500, 'd'], [400, 'cd'], [100, 'c'], [90, 'xc'], [50, 'l'], [40, 'xl'], [10, 'x'], [9, 'ix'], [5, 'v'], [4, 'iv'], [1, 'i']]) for (; n >= v; n -= v) out += t;
        return kind === 1 ? out.toUpperCase() : out;
    };

    class RtfWriter {
        constructor(content, options) {
            this.o = { ...content, ...options };
            this.blocksIn = blocksOf(content.blocks);
            this.fonts = [];
            this.colors = [];
            this.lists = [];
            this.named = new Map();
            for (const set of [STYLES, content.styles, options.styles]) for (const name in set || {}) {
                const key = styleKey(name), have = this.named.get(key);
                if (have) Object.assign(have.look, set[name]);
                else this.named.set(key, { name, look: { ...set[name] }, number: key === 'normal' ? 0 : this.named.size + 1 });
            }
        }
        index(list, v) {
            const i = list.indexOf(v);
            return i >= 0 ? i : list.push(v) - 1;
        }
        colorOf(v) { return this.index(this.colors, needColor(v, 'doc')) + 1; }
        // A style with what it is based on.
        whole(name) {
            const s = this.named.get(styleKey(name));
            if (!s) throw new TypeError("doc: there is no style '" + name + "'; give it in options.styles");
            if (s.whole) return s.whole;
            s.whole = this.named.get('normal').look;  // which also ends a style based on itself
            const base = s.look.basedOn ? this.whole(s.look.basedOn) : this.named.get('normal').look;
            s.whole = { ...base, ...s.look };
            return s.whole;
        }
        char(r) {
            return (r.font ? '\\f' + this.index(this.fonts, r.font) : '') + (r.size ? '\\fs' + Math.round(r.size * 2) : '') + (r.bold ? '\\b' : '') + (r.italic ? '\\i' : '') + (r.underline ? '\\ul' : '') + (r.strike ? '\\strike' : '') + (r.caps ? '\\caps' : '') + (r.smallCaps ? '\\scaps' : '')
                + (r.script ? '\\' + r.script : '') + (r.color ? '\\cf' + this.colorOf(r.color) : '') + (r.background ? '\\chshdng0\\chcbpat' + this.colorOf(r.background) : '');
        }
        paraLook(p) {
            if (p.align && !/^(left|center|right|justify)$/.test(p.align)) throw new TypeError("doc: align is left, center, right or justify, not '" + p.align + "'");
            return { center: '\\qc', right: '\\qr', justify: '\\qj' }[p.align] || '\\ql';
        }
        para(b, at, style, more = '') {
            const name = b.style || style || at.style || 'Normal', look = { ...this.whole(name), ...at.para, ...b, style: undefined };
            const indent = b.indent === undefined ? (at.indent || 0) + (at.item ? 0 : look.indent || 0) : b.indent;
            const head = '\\pard\\plain' + (at.cell ? '\\intbl' : '') + '\\s' + this.named.get(styleKey(name)).number + this.paraLook(look) + (indent ? '\\li' + tw(indent) : '') + (at.item && !at.later ? '\\fi-360' : look.firstIndent ? '\\fi' + tw(look.firstIndent) : '') + '\\sb' + tw(look.before || 0) + '\\sa' + tw(at.cell ? 0 : look.after || 0)
                + (look.line ? '\\sl' + Math.round(look.line * 240) + '\\slmult1' : '') + (look.keepNext ? '\\keepn' : '') + (look.pageBreakBefore ? '\\pagebb' : '') + (look.fill ? '\\cbpat' + this.colorOf(look.fill) : '') + more;
            const mark = b.id ? '{\\*\\bkmkstart ' + this.bookmark(b.id) + '}{\\*\\bkmkend ' + this.bookmark(b.id) + '}' : '';
            return head + this.char({ ...look, background: undefined }) + ' ' + mark + this.runs(b.runs !== undefined ? b.runs : b.text, look, at.width);
        }
        bookmark(id) { return String(id).replace(/[^A-Za-z0-9_]/g, '_').slice(0, 40); }
        runs(list, base, width) {
            return runsOf(list).map((r) => {
                if (r.note !== undefined) return '{\\super\\chftn}{\\footnote' + this.para({ runs: [] }, { width }, 'footnote text') + '{\\super\\chftn} ' + this.runs(runsOf(r.note).filter((n) => n.note === undefined), this.whole('footnote text'), width) + '}';
                const look = { ...(r.link ? this.named.get('hyperlink').look : {}), ...(r.code ? this.named.get('code').look : {}), ...(r.style ? this.whole(r.style) : {}), ...r };
                const off = ['bold', 'italic', 'underline', 'strike'].filter((k) => base[k] && r[k] === false).map((k) => '\\' + { bold: 'b0', italic: 'i0', underline: 'ulnone', strike: 'strike0' }[k]).join('');
                let body;
                if (r.image !== undefined) body = this.picture(r, width);
                else if (r.field) {
                    const name = { page: 'PAGE', pages: 'NUMPAGES', date: 'DATE' }[r.field];
                    if (!name) throw new TypeError("doc: a field is page, pages or date, not '" + r.field + "'");
                    body = '{\\field{\\*\\fldinst ' + name + '}{\\fldrslt ' + (r.field === 'date' ? plain(new Date().toLocaleDateString()) : '1') + '}}';
                } else body = plain(r.text === undefined ? '' : r.text);
                const one = '{' + (this.char(look) + off + ' ').replace(/^ $/, '') + body + '}';
                if (!r.link) return one;
                const to = r.link.startsWith('#') ? '\\\\l "' + this.bookmark(r.link.slice(1)) + '"' : '"' + plain(r.link.replace(/"/g, '%22')) + '"';
                return '{\\field{\\*\\fldinst HYPERLINK ' + to + '}{\\fldrslt ' + one + '}}';
            }).join('');
        }
        picture(r, width) {
            const bytes = office.imageBytes(r.image), info = bytes && office.imageInfo(bytes);
            if (!info || (info.type !== 'png' && info.type !== 'jpeg')) throw new TypeError('doc: a picture in an RTF is a PNG or a JPEG');
            const px = (v) => v === undefined ? undefined : points(v) / 0.75, ratio = info.height / info.width;
            let w = px(r.width) || (r.height !== undefined ? px(r.height) / ratio : info.width), h = px(r.height) || w * ratio;
            const fit = Math.min(1, width / 0.75 / w);
            w *= fit;
            h *= fit;
            const hex = [];
            for (let i = 0; i < bytes.length; i += 64) hex.push(Array.from(bytes.subarray(i, i + 64), (b) => (b < 16 ? '0' : '') + b.toString(16)).join(''));
            return '{\\*\\shppict{\\pict\\' + info.type + 'blip\\picw' + info.width + '\\pich' + info.height + '\\picwgoal' + Math.round(w * 15) + '\\pichgoal' + Math.round(h * 15) + '\n' + hex.join('\n') + '}}';
        }
        // Each paragraph without its end, and { table } for tables, which have one.
        list(b, at) {
            const formats = b.ordered ? KINDS[String(b.format || 1)] : [23];
            if (!formats) throw new TypeError("doc: a list's format is 1, a, A, i or I, not '" + b.format + "'");
            const level = Math.min(8, at.level === undefined ? 0 : at.level + 1), kind = b.ordered && b.format === undefined ? formats[level % 3] : formats[0], start = b.start === undefined ? 1 : b.start, ls = this.lists.push({ level, kind, start });
            const indent = 36 * (level + 1);
            return (b.items || []).flatMap((i, n) => {
                const blocks = office.itemBlocks(i), starts = blocks[0] && (blocks[0].type === 'paragraph' || blocks[0].type === 'heading'), [first, ...rest] = starts ? blocks : [{ type: 'paragraph', runs: [] }, ...blocks];
                const mark = '{\\listtext ' + (kind === 23 ? '\\u8226?' : numeral(start + n, kind) + '.') + '\\tab}', inside = { ...at, item: true, later: false, level, indent, style: 'List Paragraph' };
                return [mark + this.para(first, inside, first.type === 'heading' ? 'heading ' + (first.level || 1) : undefined, '\\ls' + ls + '\\ilvl' + level), ...this.blocks(rest, { ...inside, later: true })];
            });
        }
        table(t, at) {
            const rows = office.tableRows(t);
            if (!rows.some((r) => (r.cells || []).length)) throw new TypeError('doc: a table needs rows with cells');
            const grid = office.gridOf(rows.map((r) => r.cells || [])), widths = office.widthsOf(t.widths, grid[0].length, at.width), edge = ['t', 'l', 'b', 'r'].map((s) => '\\clbrdr' + s + '\\brdrs\\brdrw10\\brdrcf' + this.colorOf('#A6A6A6')).join('');
            const line = grid.map((g, r) => {
                let defs = '\\trowd\\trgaph108\\trleft0' + (rows[r].header ? '\\trhdr' : '') + ({ center: '\\trqc', right: '\\trqr' }[t.align] || ''), body = '', right = 0;
                g.forEach((p, c) => {
                    right += widths[c];
                    const place = p.cover || p;
                    if (c + 1 < g.length && (g[c + 1].cover === place && !g[c + 1].first)) return;  // it goes on to the right
                    const o = place.cell && typeof place.cell === 'object' && !Array.isArray(place.cell) && !place.cell.type ? place.cell : {}, fill = o.fill || (rows[r].header && t.border !== false ? '#F2F2F2' : null), top = !g.slice(0, c + 1).some((x) => x.cover === place && x.first);
                    defs += (place.down > 1 ? (top ? '\\clvmgf' : '\\clvmrg') : '') + ({ middle: '\\clvertalc', bottom: '\\clvertalb' }[o.valign] || '\\clvertalt') + (t.border === false ? '' : edge) + (fill ? '\\clcbpat' + this.colorOf(fill) : '') + '\\cellx' + tw(right);
                    const width = widths.slice(c + 1 - place.across, c + 1).reduce((s, w) => s + w, 0) - 10.8;
                    const parts = top ? this.blocks(office.cellBlocks(place.cell), { width: Math.max(9, width), cell: true, para: { ...(o.align ? { align: o.align } : {}), ...(o.header || rows[r].header ? { bold: true } : {}) } }) : [];
                    body += (parts.length ? parts.map((x) => x.table || x).join('\\par\n') : '\\pard\\plain\\intbl ') + '\\cell\n';
                });
                return defs + '\n' + body + '\\row\n';
            }).join('');
            return [...(t.caption ? [this.para({ runs: [t.caption] }, at, 'caption')] : []), { table: line }];
        }
        blocks(list, at) {
            return list.flatMap((b) => {
                switch (b.type) {
                    case 'paragraph': return [this.para(b, at)];
                    case 'heading': {
                        const level = b.level === undefined ? 1 : b.level;
                        if (!(level >= 1 && level <= 6)) throw new RangeError('doc: a heading is of level 1 to 6, not ' + level);
                        return [this.para(b, at, 'heading ' + level, '\\outlinelevel' + (level - 1))];
                    }
                    case 'list': return this.list(b, at);
                    case 'table':
                        // One in a cell is its rows as lines.
                        return at.cell ? office.tableRows(b).map((r) => this.para({ runs: r.cells.flatMap((c, i) => [...(i ? ['\t'] : []), ...office.cellBlocks(c).flatMap((x) => runsOf(x.runs !== undefined ? x.runs : x.text))]) }, at)) : this.table(b, at);
                    case 'quote': return this.blocks(blocksOf(b.blocks || b.runs || b.text), { ...at, style: 'Quote' });
                    case 'code': return [this.para({ runs: [{ text: b.text || '' }] }, at, b.style || 'Code Block')];
                    case 'rule': return [this.para({ runs: [] }, at, undefined, '\\brdrb\\brdrs\\brdrw15\\brsp20\\brdrcf' + this.colorOf('#A6A6A6'))];
                    case 'pageBreak': return [{ table: '\\pard\\plain\\page\n' }];
                    case 'image': return [this.para({ align: b.align, runs: [{ ...b, type: undefined, align: undefined, image: b.image !== undefined ? b.image : b.data }] }, at)];
                    case 'toc': {
                        const heads = this.blocksIn.filter((h) => h.type === 'heading' && (h.level || 1) <= (b.levels || 3));
                        return [...(b.title ? [this.para({ runs: [{ text: b.title, bold: true, size: 14 }] }, at)] : []), ...heads.map((h) => this.para({ runs: [{ text: runsOf(h.runs !== undefined ? h.runs : h.text).map((r) => r.text || '').join('') }] }, at, 'toc ' + Math.min(3, h.level || 1)))];
                    }
                    default: throw new TypeError("doc: there is no block of type '" + b.type + "'; there are paragraph, heading, list, table, image, quote, code, rule, pageBreak and toc");
                }
            });
        }
        join(parts) { return parts.map((p) => p.table || p + '\\par\n').join(''); }
        write() {
            const o = this.o, page = office.pageOf(o.page), at = { width: page.w - page.left - page.right, para: {} };
            if (at.width < 36) throw new RangeError('doc: the margins leave no room for text');
            this.index(this.fonts, this.whole('Normal').font || 'Calibri');
            const body = this.join(this.blocks(this.blocksIn, at));
            const edge = (word, content) => content === undefined ? '' : '{\\' + word + ' ' + this.join(this.blocks(office.withFields(typeof content === 'string' && /<[a-z][^>]*>/i.test(content) ? globalThis.bro.doc.fromHTML(content, { base: o.base }) : blocksOf(content)), { ...at, style: word.slice(0, 6) })) + '}\n';
            const first = o.firstHeader !== undefined || o.firstFooter !== undefined;
            const edges = edge('header', o.header) + edge('footer', o.footer) + (first ? '\\titlepg\n' + edge('headerf', o.firstHeader) + edge('footerf', o.firstFooter) : '');
            const styles = [...this.named.values()].filter((s) => !s.look.character).map((s) => {
                const look = this.whole(s.name);
                return '{\\s' + s.number + this.paraLook(look) + (look.indent ? '\\li' + tw(look.indent) : '') + '\\sb' + tw(look.before || 0) + '\\sa' + tw(look.after || 0) + (look.line ? '\\sl' + Math.round(look.line * 240) + '\\slmult1' : '') + (look.keepNext ? '\\keepn' : '') + (look.fill ? '\\cbpat' + this.colorOf(look.fill) : '') + this.char(look) + (s.number ? '\\sbasedon0' : '') + '\\snext0 ' + plain(s.name) + ';}';
            }).join('\n');
            const lists = this.lists.map((l, i) => '{\\list\\listtemplateid' + (i + 1) + '\\listhybrid' + Array.from({ length: 9 }, (_, k) => '{\\listlevel\\levelnfc' + l.kind + '\\levelnfcn' + l.kind + '\\leveljc0\\levelfollow0\\levelstartat' + (k === l.level ? l.start : 1)
                + '{\\leveltext' + (l.kind === 23 ? "\\'01\\u8226?" : "\\'02\\'0" + k + '.') + ';}{\\levelnumbers' + (l.kind === 23 ? '' : "\\'01") + ';}\\fi-360\\li' + 720 * (k + 1) + '}').join('') + '{\\listname ;}\\listid' + (1000 + i) + '}');
            const p = o.properties || {}, info = Object.entries(INFO).filter(([, k]) => p[k]).map(([w, k]) => '{\\' + w + ' ' + plain(p[k]) + '}').join('');
            const c = (h) => '\\red' + parseInt(h.slice(0, 2), 16) + '\\green' + parseInt(h.slice(2, 4), 16) + '\\blue' + parseInt(h.slice(4), 16) + ';';
            return office.fromLatin('{\\rtf1\\ansi\\ansicpg1252\\deff0\\uc1\n{\\fonttbl' + this.fonts.map((f, i) => '{\\f' + i + '\\fnil\\fcharset0 ' + plain(f) + ';}').join('') + '}\n{\\colortbl ;' + this.colors.map(c).join('') + '}\n{\\stylesheet\n' + styles + '}\n'
                + (lists.length ? '{\\*\\listtable' + lists.join('\n') + '}\n{\\*\\listoverridetable' + lists.map((_, i) => '{\\listoverride\\listid' + (1000 + i) + '\\listoverridecount0\\ls' + (i + 1) + '}').join('') + '}\n' : '') + (info ? '{\\info' + info + '}\n' : '')
                + '\\paperw' + tw(page.w) + '\\paperh' + tw(page.h) + '\\margl' + tw(page.left) + '\\margr' + tw(page.right) + '\\margt' + tw(page.top) + '\\margb' + tw(page.bottom) + (page.w > page.h ? '\\landscape' : '') + '\n\\sectd' + (page.w > page.h ? '\\lndscpsxn' : '') + '\n' + edges + body + '}\n');
        }
    }

    office.addFormat('doc', {
        ext: ['rtf'], is: (p) => p.start.startsWith('{\\rtf'), read: (p) => office.readRtf(office.latin(p.bytes)),
        write: (content, options) => new RtfWriter(office.settled(content, options), options).write(),
    });
})();
