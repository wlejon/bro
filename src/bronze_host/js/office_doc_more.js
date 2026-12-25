// What a docx has beside paragraphs and tables, for the writer of office_doc.js:
// comments, tracked changes, formulas, boxes to tick, fields and references,
// captions and their lists, text boxes, and sections with columns. `settle` turns
// all of it into plain blocks for the formats that have less.

(function () {
    const office = globalThis.__bro_office;
    const { HEAD, el, esc, textEl, xmlns, kids, points, emu, needColor, color, tied, sig, NS } = office;
    const { runsOf, blocksOf, listItem, tableRows, cellBlocks, DocWriter, TYPE, twips, filled, paragraphProperties, runProperties, bookmark } = office.doc;
    const TICKED = '\u2611', OPEN = '\u2610';

    // ---- what is in a document -----------------------------------------------------------

    const changesOf = (x) => !x || !x.changes ? [] : Array.isArray(x.changes) ? x.changes : [x.changes];
    // Whether, with the changes accepted, a run, a paragraph's end or a row is no more.
    const isGone = (x) => changesOf(x).some((c) => c.kind === 'delete' || c.kind === 'moveFrom');
    const isCheck = (r) => !!r && typeof r.check === 'boolean';
    const signOf = (r) => r.check ? TICKED : OPEN;
    // What of a run is told by the elements around it, not by itself.
    const bare = (r) => ({ ...r, comments: undefined, changes: undefined });
    const runKey = (r) => sig({ ...r, text: undefined, instr: undefined, ref: undefined, show: undefined, comments: undefined, changes: changesOf(r).filter((c) => c.kind === 'format') });
    const runSig = (runs) => sig(runs.map(bare));
    const wordsOf = (runs) => runs.filter((r) => !isGone(r)).map((r) => isCheck(r) ? signOf(r) : office.math.isMath(r) ? office.math.plain(r) : r.text === undefined ? '' : String(r.text)).join('');
    const textRuns = (b) => runsOf(b.runs !== undefined ? b.runs : b.text);
    const SEQ = /^\s*SEQ\s+"?([^\s"\\]+)"?/i;

    // A caption as the paragraph it is: its label, its number as a field, its words.
    const captionPara = (b, number) => {
        const { type, label = 'Figure', separator = ': ', text, runs, ...rest } = b, words = textRuns(b);
        return { style: 'caption', ...rest, type: 'paragraph', runs: [{ text: label + ' ' }, { instr: 'SEQ ' + String(label).replace(/\s+/g, '_') + ' \\* ARABIC', text: String(number) }, ...(words.length ? [{ text: separator }, ...words] : [])] };
    };

    // ---- headings with numbers ----

    const NUMBERS = { 1: 'decimal', a: 'lowerLetter', A: 'upperLetter', i: 'lowerRoman', I: 'upperRoman' };
    // What a document's `numbering` says of the six levels: { text, format, start, legal } or null.
    const numberingOf = (given) => {
        if (!given) return null;
        const list = given === true ? Array.from({ length: 6 }, () => ({})) : given;
        if (!Array.isArray(list)) throw new TypeError("doc: numbering is true, or what the numbers of each level of headings are: ['%1', '%1.%2']");
        return Array.from({ length: 6 }, (_, i) => {
            const x = list[i], o = typeof x === 'string' ? { text: x } : x;
            if (!o || o.text === '') return null;
            const format = String(o.format === undefined ? 1 : o.format), text = o.text === undefined ? Array.from({ length: i + 1 }, (_, k) => '%' + (k + 1)).join('.') : String(o.text);
            if (!Object.hasOwn(NUMBERS, format)) throw new TypeError("doc: the numbers of headings are of the format 1, a, A, i or I, not '" + o.format + "'");
            return { text, format, start: o.start === undefined ? 1 : Math.max(0, Math.floor(o.start)), legal: !!o.legal };
        });
    };
    const ROMAN = [[1000, 'm'], [900, 'cm'], [500, 'd'], [400, 'cd'], [100, 'c'], [90, 'xc'], [50, 'l'], [40, 'xl'], [10, 'x'], [9, 'ix'], [5, 'v'], [4, 'iv'], [1, 'i']];
    const numberIn = (n, format) => {
        if (format === '1' || n < 1 || n > 3999) return String(n);
        let out = '';
        if (/a/i.test(format)) out = String.fromCharCode(97 + (n - 1) % 26).repeat(Math.floor((n - 1) / 26) + 1);
        else for (const [value, sign] of ROMAN) for (; n >= value; n -= value) out += sign;
        return /[AI]/.test(format) ? out.toUpperCase() : out;
    };

    // The numbers of the headings and the captions, what references to an id say, and
    // what a list of figures lists.
    const survey = (blocks, numbering) => {
        const counts = new Map(), numbers = new Map(), texts = new Map(), figures = [];
        const levels = numberingOf(numbering), heads = new Map(), numbered = new Map(), at = [];
        const count = (b) => {
            const l = Math.max(1, Math.min(6, b.level || 1)) - 1, spec = levels && levels[l];
            if (!spec || b.numbered === false) return;
            at[l] = at[l] === undefined ? spec.start : at[l] + 1;
            at.length = l + 1;
            const text = spec.text.replace(/%([1-9])/g, (_, n) => {
                const s = levels[n - 1];
                return numberIn(at[n - 1] === undefined ? (s ? s.start : 1) : at[n - 1], spec.legal || !s ? '1' : s.format);
            });
            heads.set(b, text);
            if (b.id !== undefined) numbered.set(String(b.id), text);
        };
        const walk = (list) => {
            for (const b of list) {
                if (!b || typeof b !== 'object') continue;
                if (b.type === 'heading') count(b);
                if (b.type === 'caption') {
                    const label = b.label || 'Figure', n = (counts.get(label) || 0) + 1;
                    counts.set(label, n);
                    numbers.set(b, n);
                    figures.push({ block: b, label, text: wordsOf(captionPara(b, n).runs) });
                    if (b.id !== undefined) texts.set(String(b.id), label + ' ' + n);
                } else if (b.type === 'paragraph' || b.type === 'heading') {
                    const runs = textRuns(b), at = runs.findIndex((r) => r.instr && SEQ.test(r.instr));
                    if (at >= 0) {
                        const label = SEQ.exec(runs[at].instr)[1];
                        counts.set(label, Number(runs[at].text) || (counts.get(label) || 0) + 1);
                        figures.push({ block: b, label, text: wordsOf(runs) });
                    }
                    if (b.id !== undefined) texts.set(String(b.id), wordsOf(at >= 0 ? runs.slice(0, at + 1) : runs));
                } else if (b.type === 'list') {
                    for (const i of b.items || []) walk(listItem(i));
                } else if (b.type === 'table') {
                    for (const r of tableRows(b)) for (const c of r.cells || []) walk(cellBlocks(c));
                } else if (b.blocks) {
                    walk(blocksOf(b.blocks));
                }
            }
        };
        walk(blocks);
        const said = (r) => r.text !== undefined ? String(r.text) : r.show === 'page' ? '1' : (r.show === 'number' && numbered.get(String(r.ref))) || texts.get(String(r.ref)) || '';
        return { numbers, figures, said, heads, numbered: (id) => numbered.has(String(id)), known: (id) => texts.has(String(id)), of: (label) => figures.filter((f) => f.label === (label || 'Figure')) };
    };

    // Blocks for a writer that has a word only for what `keep` names among 'math',
    // 'check', 'ref', 'fields', 'comments', 'changes', 'section', 'textbox' and 'chart'.
    // The numbers that `numbering` gives headings become text, a chart a table.
    const settle = (blocks, keep = [], numbering = undefined) => {
        const has = (k) => keep.includes(k), plan = survey(blocks, numbering);
        const run = (r) => {
            if (!has('changes') && isGone(r)) return [];
            if (r.chart !== undefined && !has('chart')) return [];
            const { comments, changes, instr, ref, show, ...o } = r;
            if (has('changes') && changes) o.changes = changesOf(r);
            if (has('comments') && comments) o.comments = comments;
            if (has('fields') && instr !== undefined) o.instr = instr;
            if (office.math.isMath(o)) {
                o.text = office.math.plain(o);
                if (!has('math')) {
                    delete o.math;
                    delete o.latex;
                    delete o.display;
                }
            }
            if (isCheck(o)) {
                o.text = signOf(o);
                if (!has('check')) delete o.check;
            }
            if (ref !== undefined) {
                o.text = plan.said(r);
                if (has('ref') && !(show === 'number' && plan.numbered(ref))) Object.assign(o, { ref, ...(show ? { show } : {}) });
                else if (!o.link && plan.known(ref)) o.link = '#' + ref;
            }
            if (o.note !== undefined) o.note = runs(o.note);
            return [o];
        };
        const runs = (x) => runsOf(x).flatMap(run);
        const text = (b) => {
            const { changes, text: words, ...o } = b;
            if (has('changes') && changes) o.changes = changesOf(b);
            const all = runsOf(b.runs !== undefined ? b.runs : words), charts = has('chart') ? [] : all.filter((r) => r.chart !== undefined && !isGone(r)), left = runs(all);
            return [...(charts.length && !left.length ? [] : [{ ...o, runs: left }]), ...charts.map((r) => chartTable(r.chart))];
        };
        const heading = (b) => {
            const { numbered, ...o } = b, n = plan.heads.get(b);
            return text(n ? { ...o, text: undefined, runs: [{ text: n + ' ' }, ...textRuns(b)] } : o);
        };
        const one = (b) => {
            switch (b.type) {
                case 'paragraph': return text(b);
                case 'heading': return heading(b);
                case 'chart': return text(chartPara(b));
                case 'caption': return text(captionPara(b, plan.numbers.get(b) || 1));
                case 'math': return text(mathPara(b));
                case 'textbox': return has('textbox') ? [{ ...b, blocks: all(inBox(b)) }] : all(inBox(b));
                case 'section': return has('section') ? [b] : b.start === 'continuous' ? [] : [{ type: 'pageBreak' }];
                case 'columnBreak': return has('section') ? [b] : [];
                case 'figures': return [...(b.title ? [{ type: 'paragraph', runs: [{ text: b.title, bold: true }] }] : []), ...plan.of(b.label).map((f) => ({ type: 'paragraph', runs: [{ text: f.text, ...(f.block.id !== undefined ? { link: '#' + f.block.id } : {}) }] }))];
                case 'list': return [{ ...b, items: (b.items || []).map((i) => ({ blocks: all(listItem(i)) })) }];
                case 'quote': return [{ type: 'quote', blocks: all(blocksOf(b.blocks || b.runs || b.text)) }];
                case 'table': {
                    const { header, ...t } = b;
                    return [{ ...t, rows: tableRows(b).filter((r) => has('changes') || !isGone(r)).map((r) => {
                        const { changes, ...row } = r;
                        return { ...row, ...(has('changes') && changes ? { changes: changesOf(r) } : {}), cells: (r.cells || []).map((c) => {
                            const { runs: _, text: words, ...cell } = c && typeof c === 'object' && !Array.isArray(c) && !c.type ? c : {};
                            return { ...cell, blocks: all(cellBlocks(c)) };
                        }) };
                    }) }];
                }
                default: return [b];
            }
        };
        // A paragraph whose end is gone goes on in the next.
        const all = (list) => {
            const out = [];
            let held = null;
            for (const b of list) for (const x of one(b)) {
                if (held) {
                    if (x.runs && (x.type === 'paragraph' || x.type === 'heading')) x.runs = [...held.runs, ...x.runs];
                    else if (held.runs.length) out.push(held);
                    held = null;
                }
                if (!has('changes') && x.runs && isGone(b)) held = x;
                else out.push(x);
            }
            if (held && held.runs.length) out.push(held);
            return out;
        };
        return all(blocks);
    };
    const mathPara = (b) => {
        const { type, math, latex, ...rest } = b;
        return { align: 'center', ...rest, type: 'paragraph', runs: [{ ...(math !== undefined ? { math } : { latex }), display: true }] };
    };
    const chartPara = (b) => {
        const { type, chart, width, height, alt, ...rest } = b;
        return { ...rest, type: 'paragraph', runs: [{ chart, width, height, alt }] };
    };
    // A chart that was read of a kind that is not written, as the nearest that is; one
    // of several kinds as its first.
    const NEAR = { radar: 'line', stock: 'line', surface: 'column', bubble: 'scatter', ofPie: 'pie' };
    const nearChart = (chart) => {
        if (!chart || typeof chart !== 'object') return chart;
        const mixed = Array.isArray(chart.series) && chart.series.some((s) => s && s.type);
        return { ...chart, ...(NEAR[chart.type] ? { type: NEAR[chart.type] } : {}), ...(mixed ? { series: chart.series.map((s) => ({ ...s, type: undefined })) } : {}) };
    };
    // A chart's numbers as a table: a column of categories and one for each series.
    const chartTable = (chart) => {
        const c = chart || {}, list = (v) => typeof v === 'string' || !v ? [] : Array.from(v), columns = [];
        const said = (v) => v === null || v === undefined ? '' : v instanceof Date ? v.toISOString().slice(0, 10) : String(v);
        if (Array.isArray(c.data)) {
            const [head = [], ...rows] = c.data;
            for (let i = 0; i < head.length; i++) columns.push([head[i], ...rows.map((r) => r[i])]);
        } else {
            if (c.categories) columns.push(['', ...list(c.categories)]);
            for (const s of c.series || []) {
                if (s.categories) columns.push(['', ...list(s.categories)]);
                columns.push([s.name, ...list(s.values)]);
            }
        }
        if (!columns.length) columns.push(['']);
        const [header, ...rows] = Array.from({ length: Math.max(...columns.map((x) => x.length)) }, (_, r) => columns.map((x) => said(x[r])));
        return { type: 'table', ...(c.title ? { caption: String(c.title) } : {}), rows: [{ header: true, cells: header }, ...rows.map((cells) => ({ cells }))] };
    };
    const inBox = (b) => blocksOf(b.blocks !== undefined ? b.blocks : b.runs !== undefined ? b.runs : b.text);
    // { count, gap, line } of a section's columns.
    const columnsOf = (c) => {
        const o = c && typeof c === 'object' ? c : { count: c }, count = o.count === undefined ? 1 : o.count;
        if (!(count >= 1 && count <= 45 && Number.isInteger(count))) throw new RangeError('doc: a section has 1 to 45 columns, not ' + count);
        return { count, gap: o.gap === undefined ? 36 : points(o.gap, 'pt'), line: !!o.line };
    };

    // ---- the writer's part of it ------------------------------------------------------------

    const KINDS = { insert: 'w:ins', delete: 'w:del', moveFrom: 'w:moveFrom', moveTo: 'w:moveTo' }, ORDER = ['delete', 'moveFrom', 'insert', 'moveTo'];
    const STARTS = { page: 'nextPage', continuous: 'continuous', even: 'evenPage', odd: 'oddPage', column: 'nextColumn' };
    const stamp = (v) => {
        const d = v === undefined || v === null ? null : new Date(v);
        return d && !Number.isNaN(d.getTime()) ? d.toISOString().replace(/\.\d+Z$/, 'Z') : undefined;
    };
    const NO_NUMBER = '<w:numPr><w:ilvl w:val="0"/><w:numId w:val="0"/></w:numPr>';

    // What a field gathers from the document: { kind, instr, levels, label }, or null.
    const listingOf = (instr) => {
        const code = instr.trim(), m = /^(TOC|INDEX|BIBLIOGRAPHY|ADDIN\s+ZOTERO_BIBL|ADDIN\s+EN\.REFLIST)(?=\s|$)/i.exec(code);
        if (!m) return null;
        const name = m[1].toUpperCase();
        if (name === 'INDEX') return { kind: 'index', instr: code };
        if (name !== 'TOC') return { kind: 'sources', instr: code };
        const label = /\\[ca]\s+(?:"([^"]*)"|([^\s"\\]+))/i.exec(code), levels = /\\o\s+"?\s*\d\s*-\s*(\d)/i.exec(code);
        if (!label) return { kind: 'contents', instr: code, ...(levels ? { levels: Number(levels[1]) } : {}) };
        const of = label[1] !== undefined ? label[1] : label[2];
        return { kind: TABLE.test(of) ? 'tables' : 'figures', instr: code, label: of };
    };
    const TABLE = /^(table|tab|tabelle|tableau|tabla|tabella|tabela|tabel|tabell|taulukko|tabulka|t\u00e1bl\u00e1zat|tablo|\u0442\u0430\u0431\u043b\u0438\u0446\u0430|\u8868|\u8868\u683c|\ud45c)$/i;
    const instrFor = ({ kind, levels, label }) => {
        switch (kind) {
            case 'contents': return 'TOC \\o "1-' + Math.max(1, Math.min(9, levels || 3)) + '" \\h \\z \\u';
            case 'figures': case 'tables': return 'TOC \\h \\z \\c "' + String(label || (kind === 'tables' ? 'Table' : 'Figure')).replace(/[\s"\\]+/g, '_') + '"';
            case 'index': return 'INDEX \\c "1"';
            case 'sources': return 'BIBLIOGRAPHY';
        }
        throw new TypeError("doc: a listing is of contents, figures, tables, index or sources, not '" + kind + "'");
    };
    const commentSig = (c) => sig([c.author, c.initials, c.date, c.text, c.runs, c.blocks]);

    // Markers that say where something begins and ends are written around each run it
    // is on; of each, the first start and the last end stay. `valid`: the comments
    // there are, by number.
    const tidyMarks = (xml, valid) => {
        const marker = /<w:(comment|moveFrom|moveTo)(RangeStart|RangeEnd|Reference)\b[^<>]*?\bw:id="([^"]*)"[^<>]*?(?:\/>|><\/w:\1\2>)/g, first = new Map(), last = new Map();
        let n = 0;
        for (const m of xml.matchAll(marker)) {
            const key = m[1] + m[2] + m[3];
            if (m[2] === 'RangeStart' && !first.has(key)) first.set(key, n);
            last.set(key, n++);
        }
        if (!n) return xml;
        n = 0;
        return xml.replace(marker, (m, what, half, id) => {
            const at = n++, start = first.get(what + 'RangeStart' + id), end = last.get(what + 'RangeEnd' + id);
            if (what === 'comment' && !valid.has(id)) return '';
            if (half === 'Reference') return last.get(what + half + id) === at ? m : '';
            return start !== undefined && end !== undefined && start < end && at === (half === 'RangeStart' ? start : end) ? m : '';
        });
    };

    Object.assign(DocWriter.prototype, {
        // The declarations a part needs for what is in it.
        roots(xml) {
            const more = [['m', '<m:'], ['w14', 'w14:'], ['wps', '<wps:']].filter(([, sign]) => xml.includes(sign)).map(([name]) => name);
            return more.length ? [...more, 'mc'] : [];
        },
        root(name, xml) {
            const more = this.roots(xml);
            return HEAD + el(name, { ...xmlns('w', 'r', 'a', 'pic', 'wp', ...more), 'mc:Ignorable': more.includes('w14') ? 'w14' : undefined }, xml);
        },

        // ---- changes ----

        who(c) {
            return { 'w:id': String(++this.ids), 'w:author': c.author || 'Unknown', 'w:date': stamp(c.date) };
        },
        moveId(kind, name) {
            this.moves = this.moves || new Map();
            const key = kind + ' ' + name;
            if (!this.moves.has(key)) this.moves.set(key, String(++this.ids));
            return this.moves.get(key);
        },
        // A run, or a formula, inside the elements that say who put it there or took it away.
        changed(r, xml) {
            const list = changesOf(r).filter((c) => c.kind !== 'format');
            for (const c of list) if (!KINDS[c.kind]) throw new TypeError("doc: a change is an insert, delete, moveFrom, moveTo or format, not '" + c.kind + "'");
            for (const c of list.sort((a, b) => ORDER.indexOf(a.kind) - ORDER.indexOf(b.kind))) {
                xml = el(KINDS[c.kind], this.who(c), xml);
                if (c.kind !== 'moveFrom' && c.kind !== 'moveTo') continue;
                const name = String(c.move || 'move1'), id = this.moveId(c.kind, name);
                xml = el(KINDS[c.kind] + 'RangeStart', { ...this.who(c), 'w:id': id, 'w:name': name }) + xml + el(KINDS[c.kind] + 'RangeEnd', { 'w:id': id });
            }
            return xml;
        },
        // A run's properties, with what they were before a change to them.
        looks(r, style) {
            const now = runProperties(r, style), c = changesOf(r).find((x) => x.kind === 'format');
            if (!c) return now;
            const was = el('w:rPrChange', this.who(c), runProperties(c.was || {}) || '<w:rPr/>');
            return now ? now.replace(/<\/w:rPr>$/, () => was + '</w:rPr>') : el('w:rPr', {}, was);
        },
        // What a paragraph's properties end with: the changes to its end and its looks.
        paraTail(b, o) {
            const list = changesOf(b), format = list.find((c) => c.kind === 'format'), old = o && o.props ? o.props : null, rPr = kids(old, 'w:rPr')[0];
            const marks = list.filter((c) => KINDS[c.kind]).sort((a, c) => (c.kind === 'insert') - (a.kind === 'insert')).map((c) => el(KINDS[c.kind], this.who(c))).join('');
            const looks = marks + (rPr ? o.tree.raws(kids(rPr).filter((n) => !/^w:(ins|del|moveFrom|moveTo)$/.test(n.name))) : ''), was = format && (format.was || {});
            return (looks ? el('w:rPr', {}, looks) : '') + (old ? o.tree.raws(kids(old, 'w:sectPr')) : '')
                + (format ? el('w:pPrChange', this.who(format), paragraphProperties(was, { style: was.style && this.styleId(was.style) }) || '<w:pPr/>') : '');
        },
        rowChanges(row) { return changesOf(row).filter((c) => c.kind === 'insert' || c.kind === 'delete').map((c) => el(KINDS[c.kind], this.who(c))).join(''); },

        // ---- comments ----

        commentFrom() { return null; },
        planComments() {
            const list = [], ids = new Map();
            let next = this.commentBase || 0;
            const one = (c, parent) => {
                const origin = this.commentFrom(c), item = { c, parent, origin, n: origin ? Number(origin.id) : next++ };
                item.para = origin && origin.para ? origin.para : (0x7A000000 + item.n % 0x1000000).toString(16).toUpperCase();
                list.push(item);
                return [item.n, ...(c.replies || []).flatMap((r) => one(r, parent || item))];
            };
            for (const c of this.options.comments || []) {
                if (!c || c.id === undefined) throw new TypeError('doc: a comment has an id, which the runs it is on name in `comments`');
                ids.set(String(c.id), one(c, null));
            }
            this.commentPlan = { list, ids, valid: new Set(list.map((x) => String(x.n))) };
        },
        commented(r, xml) {
            if (!r.comments || this.part !== this.main) return xml;
            const all = [].concat(r.comments).flatMap((id) => this.commentPlan.ids.get(String(id)) || []);
            return all.map((n) => el('w:commentRangeStart', { 'w:id': n })).join('') + xml + all.map((n) => el('w:commentRangeEnd', { 'w:id': n }) + el('w:r', {}, el('w:commentReference', { 'w:id': n }))).join('');
        },
        // A comment that is new in a thread of the file goes where the thread is.
        withReplies(xml) {
            for (const [first, ...rest] of this.commentPlan.ids.values()) for (const n of rest) {
                const comment = this.commentPlan.list.find((x) => x.n === n);
                if (!comment || comment.origin || xml.includes('<w:commentReference w:id="' + n + '"/>')) continue;
                const at = (half) => new RegExp('<w:commentRange' + half + '\\b[^<>]*?\\bw:id="' + first + '"[^<>]*?(?:/>|></w:commentRange' + half + '>)', 'g');
                xml = xml.replace(at('Start'), (m) => m + el('w:commentRangeStart', { 'w:id': n })).replace(at('End'), (m) => m + el('w:commentRangeEnd', { 'w:id': n }) + el('w:r', {}, el('w:commentReference', { 'w:id': n })));
            }
            return xml;
        },
        commentXml(item) {
            const { c, n, para, origin } = item, threaded = !!item.parent || !!c.done || !!(c.replies || []).length;
            if (origin && origin.sig === commentSig(c) && (origin.para || !threaded)) {
                item.named = !!origin.para;
                return origin.tree.raw(origin.node);
            }
            item.named = true;
            const author = c.author || 'Unknown', initials = c.initials || author.split(/\s+/).map((w) => w[0] || '').join('').slice(0, 9);
            const inner = filled(this.blocks(blocksOf(c.blocks || c.runs || c.text || ''), { width: 300, para: {}, run: {} })), at = inner.lastIndexOf('<w:p>');
            const attrs = '<w:p w14:paraId="' + para + '" w14:textId="77777777"', whole = at >= 0 ? inner.slice(0, at) + attrs + inner.slice(at + 4) : inner.replace(/<w:p\/>$/, () => attrs + '/>');
            return el('w:comment', { 'w:id': n, 'w:author': author, 'w:date': stamp(c.date), 'w:initials': initials }, whole);
        },
        // `tree`, `extended`: the parts of the file being rewritten, if it has them.
        writeComments(tree, extended) {
            const { list } = this.commentPlan, was = this.part;
            if (!list.length && !tree) return;
            const part = tree ? tree.part : this.pkg.add('word/comments.xml', '', TYPE + 'comments+xml');
            this.part = part;
            const inner = list.map((x) => this.commentXml(x)).join(''), had = tree ? kids(tree.root) : [];
            this.part = was;
            this.pkg.parts.get(part).data = had.length ? tree.whole(['w', 'r', 'a', 'pic', 'wp', 'w14', ...this.roots(inner)], [{ from: had[0].from, to: had[had.length - 1].to, xml: inner }]) : this.root('w:comments', inner);
            if (!tree) this.pkg.relate(this.main, 'comments', part);
            if (!extended && !list.some((x) => x.parent || x.c.done)) return;
            const more = extended || this.pkg.add('word/commentsExtended.xml', '', TYPE + 'commentsExtended+xml');
            this.pkg.parts.get(more).data = HEAD + el('w15:commentsEx', { ...xmlns('w15', 'mc'), 'mc:Ignorable': 'w15' }, list.filter((x) => x.named).map((x) => el('w15:commentEx', { 'w15:paraId': x.para, 'w15:paraIdParent': x.parent ? x.parent.para : undefined, 'w15:done': (x.parent || x).c.done ? '1' : '0' })));
            if (!extended) this.pkg.relate(this.main, 'http://schemas.microsoft.com/office/2011/relationships/commentsExtended', more);
        },

        // ---- runs of other kinds ----

        // A formula or a box to tick; '' for other runs.
        special(r) {
            if (office.math.isMath(r)) {
                const { tree, display } = office.math.formula(r);
                return this.changed(r, office.math.toOmml(tree, display));
            }
            if (!isCheck(r)) return '';
            const font = '<w:rFonts w:ascii="MS Gothic" w:eastAsia="MS Gothic" w:hAnsi="MS Gothic" w:hint="eastAsia"/>', state = (name, code) => el('w14:' + name, { 'w14:val': code, 'w14:font': 'MS Gothic' });
            const run = el('w:r', {}, el('w:rPr', {}, font) + textEl(isGone(r) ? 'w:delText' : 'w:t', r.check ? '\u2612' : OPEN));
            return el('w:sdt', {}, el('w:sdtPr', {}, el('w:id', { 'w:val': String(900000000 + ++this.ids) }) + el('w14:checkbox', {}, el('w14:checked', { 'w14:val': r.check ? '1' : '0' }) + state('checkedState', '2612') + state('uncheckedState', '2610'))) + el('w:sdtContent', {}, this.changed(r, run)));
        },
        // A run as the result of the field it is.
        fielded(r, run) {
            if (r.instr === undefined && r.ref === undefined) return run;
            const code = r.instr !== undefined ? String(r.instr).trim() : (r.show === 'page' ? 'PAGEREF ' : 'REF ') + bookmark(r.ref) + (r.show === 'number' ? ' \\r' : '') + ' \\h';
            return el('w:fldSimple', { 'w:instr': ' ' + code + ' ' }, run);
        },
        // Where the bookmark of a caption ends: after its number, so that a reference says that much.
        labelEnd(runs) { return runs.findIndex((r) => r.instr && SEQ.test(r.instr)) + 1; },

        // ---- the numbers of headings, listings and the language ----

        // The levels of headings are those of one list, which their styles are in.
        planNumbers() {
            this.levels = numberingOf(this.options.numbering);
            if (this.levels) this.headNum = this.numBase + this.nums.push({ a: this.abstracts.push(this.levels) - 1, level: 0, start: null });
        },
        // What the style of a level of headings says of it, or ''.
        styleNumbers(level) {
            return this.levels && this.levels[level - 1] ? el('w:numPr', {}, el('w:ilvl', { 'w:val': String(level - 1) }) + el('w:numId', { 'w:val': this.headNum })) : '';
        },
        // What a heading says of it itself.
        headNumbers(b, level) { return b.numbered === false && this.levels && this.levels[level - 1] ? NO_NUMBER : ''; },
        headingList(levels, id) {
            return el('w:abstractNum', { 'w:abstractNumId': String(id) }, '<w:multiLevelType w:val="multilevel"/>' + Array.from({ length: 9 }, (_, l) => {
                const s = levels[l], name = (tag, v) => el(tag, { 'w:val': String(v) });
                if (!s) return el('w:lvl', { 'w:ilvl': String(l) }, '<w:start w:val="1"/><w:numFmt w:val="none"/><w:suff w:val="nothing"/><w:lvlText w:val=""/><w:lvlJc w:val="left"/><w:pPr><w:ind w:left="0" w:firstLine="0"/></w:pPr>');
                // After a word ("Chapter 1") the text goes on; a number alone has the text beside it.
                const worded = /\p{L}/u.test(s.text.replace(/%[1-9]/g, '')), room = 432 + 144 * l;
                return el('w:lvl', { 'w:ilvl': String(l) }, [
                    name('w:start', s.start), name('w:numFmt', NUMBERS[s.format]), name('w:pStyle', this.styleId('heading ' + (l + 1))), s.legal && '<w:isLgl/>', worded && '<w:suff w:val="space"/>', name('w:lvlText', s.text), '<w:lvlJc w:val="left"/>',
                    el('w:pPr', {}, worded ? '<w:ind w:left="0" w:firstLine="0"/>' : el('w:ind', { 'w:left': room, 'w:hanging': room })),
                ]);
            }).join(''));
        },
        // The field around the lines of a listing: what goes in its first and in its last.
        listingField(listing) {
            const mark = (type) => '<w:r><w:fldChar w:fldCharType="' + type + '"/></w:r>', code = listing.instr || instrFor(listing);
            return { begin: mark('begin') + '<w:r>' + textEl('w:instrText', ' ' + code + ' ') + '</w:r>' + mark('separate'), end: mark('end') };
        },
        languageXml() {
            const { language } = this.options;
            if (!language) return '';
            if (!/^[A-Za-z]{2,3}(-[A-Za-z0-9]{1,8})*$/.test(language)) throw new TypeError("doc: a language is a tag like 'en-GB', not '" + language + "'");
            return el('w:lang', { 'w:val': language, 'w:eastAsia': /^(zh|ja|ko)\b/i.test(language) ? language : undefined, 'w:bidi': /^(ar|he|fa|ur|yi)\b/i.test(language) ? language : undefined });
        },
        // Properties of runs with the language after the others.
        spoken(rPr, lang = this.languageXml()) {
            if (!lang) return rPr;
            return rPr && !/^<w:rPr\s*\/>$/.test(rPr) ? rPr.replace(/<\/w:rPr>$/, () => lang + '</w:rPr>') : '<w:rPr>' + lang + '</w:rPr>';
        },

        // A chart in the text, with the workbook its numbers are in.
        chart(r, width) {
            void globalThis.bro.sheet;  // which is made at its first use
            const { xml, book } = office.chartWith(nearChart(r.chart), r, 'doc'), pkg = this.pkg, px = (v, usual) => (v === undefined ? usual : points(v)) / 0.75;
            let w = px(r.width, 432), h = px(r.height, w * 0.75 * 0.6);
            if (!(w > 0 && h > 0)) throw new RangeError('doc: a chart has a width and a height');
            if (w > width / 0.75) {
                h *= width / 0.75 / w;
                w = width / 0.75;
            }
            const part = pkg.add(pkg.free('word/charts/chart', '.xml'), xml, office.CHART), id = ++this.ids;
            pkg.relate(part, 'package', pkg.add(pkg.free('word/embeddings/Microsoft_Excel_Sheet', '.xlsx'), book.toBytes(), office.BOOK), { id: 'rId1' });
            return el('w:drawing', {}, el('wp:inline', { distT: '0', distB: '0', distL: '0', distR: '0' }, [
                el('wp:extent', { cx: emu(w), cy: emu(h) }), '<wp:effectExtent l="0" t="0" r="0" b="0"/>', el('wp:docPr', { id, name: 'Chart ' + id, descr: r.alt }), '<wp:cNvGraphicFramePr/>',
                el('a:graphic', {}, el('a:graphicData', { uri: NS.c }, el('c:chart', { 'xmlns:c': NS.c, 'r:id': this.relate('chart', part) }))),
            ]));
        },

        // ---- blocks of other kinds ----

        // The XML of a block that office_doc.js has no word for, or null.
        other(b, at) {
            switch (b.type) {
                case 'caption': {
                    const p = captionPara(b, this.survey.numbers.get(b) || 1);
                    if (this.listed.has(b)) this.listed.set(p, this.listed.get(b));
                    return this.para(p, at);
                }
                case 'math': return this.para(mathPara(b), at);
                case 'chart': return this.para(chartPara(b), at);
                case 'figures': return this.figures(b, at);
                case 'textbox': return this.textbox(b, at);
                case 'columnBreak': return '<w:p><w:r><w:br w:type="column"/></w:r></w:p>';
                case 'section': throw new TypeError('doc: a section begins between the blocks of the document itself, not inside of another');
            }
            return null;
        },
        figures(b, at) {
            const label = b.label || 'Figure', mark = (type) => '<w:r><w:fldChar w:fldCharType="' + type + '"/></w:r>', list = this.survey.of(label);
            const title = b.title ? this.para({ type: 'paragraph', runs: [{ text: b.title, bold: true, size: 14 }] }, at) : '';
            const begin = mark('begin') + '<w:r>' + textEl('w:instrText', ' TOC \\h \\z \\n \\c "' + label.replace(/\s+/g, '_') + '" ') + '</w:r>' + mark('separate');
            return title + list.map((f, i) => el('w:p', {}, el('w:pPr', {}, el('w:pStyle', { 'w:val': this.styleId('toc 1') })) + (i ? '' : begin)
                + el('w:hyperlink', { 'w:anchor': this.listed.get(f.block), 'w:history': 1 }, el('w:r', {}, textEl('w:t', f.text))) + (i === list.length - 1 ? mark('end') : ''))).join('');
        },
        textbox(b, at) {
            if (at.boxed) return this.blocks(inBox(b), at);  // Word has none inside another
            const width = points(b.width === undefined ? Math.min(216, at.width) : b.width, 'pt'), height = points(b.height === undefined ? 36 : b.height, 'pt');
            if (!(width > 0 && height > 0)) throw new RangeError('doc: a text box has a width and a height in points');
            const cx = emu(width, 'pt'), cy = emu(height, 'pt'), id = ++this.ids, name = 'Text Box ' + id;
            const inner = filled(this.blocks(inBox(b), { width: Math.max(9, width - 14.4), para: {}, run: {}, boxed: true }));
            const paint = (v) => '<a:solidFill>' + el('a:srgbClr', { val: needColor(v, 'doc') }) + '</a:solidFill>', edge = b.border === false ? '<a:ln><a:noFill/></a:ln>' : el('a:ln', { w: 6350 }, paint(typeof b.border === 'string' ? b.border : '#000000'));
            const shape = el('wps:wsp', {}, ['<wps:cNvSpPr txBox="1"/>', el('wps:spPr', {}, [el('a:xfrm', {}, '<a:off x="0" y="0"/>' + el('a:ext', { cx, cy })), '<a:prstGeom prst="rect"><a:avLst/></a:prstGeom>', b.fill ? paint(b.fill) : '<a:noFill/>', edge]),
                el('wps:txbx', {}, el('w:txbxContent', {}, inner)), el('wps:bodyPr', { rot: '0', vert: 'horz', wrap: 'square', lIns: 91440, tIns: 45720, rIns: 91440, bIns: 45720, anchor: 't' }, b.height === undefined ? '<a:spAutoFit/>' : '<a:noAutofit/>')]);
            const graphic = el('a:graphic', {}, el('a:graphicData', { uri: office.WPS }, shape)), extent = el('wp:extent', { cx, cy }), label = el('wp:docPr', { id, name }) + '<wp:cNvGraphicFramePr/>';
            const offset = (v) => el('wp:posOffset', {}, String(emu(v, 'pt'))), placed = b.x !== undefined || b.y !== undefined;
            const drawing = !b.float && !placed ? el('wp:inline', { distT: '0', distB: '0', distL: '0', distR: '0' }, [extent, label, graphic])
                : el('wp:anchor', { distT: 45720, distB: 45720, distL: 114300, distR: 114300, simplePos: '0', relativeHeight: 251659264 + id % 1000, behindDoc: '0', locked: '0', layoutInCell: '1', allowOverlap: '1' }, [
                    '<wp:simplePos x="0" y="0"/>',
                    el('wp:positionH', { relativeFrom: placed ? 'page' : 'column' }, placed ? offset(b.x || 0) : el('wp:align', {}, b.float === 'left' || b.float === 'center' ? b.float : 'right')),
                    el('wp:positionV', { relativeFrom: placed ? 'page' : 'paragraph' }, offset(placed ? b.y || 0 : 0)), extent, '<wp:effectExtent l="0" t="0" r="0" b="0"/>', b.wrap === false ? '<wp:wrapNone/>' : '<wp:wrapSquare wrapText="bothSides"/>', label, graphic,
                ]);
            return el('w:p', {}, paragraphProperties({ align: b.align }) + '<w:r><mc:AlternateContent><mc:Choice Requires="wps">' + el('w:drawing', {}, drawing) + '</mc:Choice></mc:AlternateContent></w:r>');
        },

        // ---- sections ----

        room({ page, columns }) {
            const { count, gap } = columnsOf(columns), width = (page.w - page.left - page.right - gap * (count - 1)) / count;
            if (!(width >= 36)) throw new RangeError('doc: the margins leave no room for text');
            return width;
        },
        // The document's blocks, section by section. Each but the last ends in a
        // paragraph that says what it was; the last does in the body itself.
        body(blocks) {
            const o = this.options, parts = [[]];
            this.sections = [{ page: this.page(o.page), columns: o.columns }];
            for (const b of blocks) {
                if (b.type !== 'section') {
                    parts[parts.length - 1].push(b);
                    continue;
                }
                if (b.start !== undefined && !STARTS[b.start]) throw new TypeError("doc: a section starts on a page, continuous, even, odd or column, not '" + b.start + "'");
                parts.push([]);
                this.sections.push({ block: b, page: b.page ? this.page(b.page) : this.sections[this.sections.length - 1].page, columns: b.columns, start: b.start || 'page' });
            }
            this.survey = survey(blocks, o.numbering);
            this.planNumbers();
            this.listed = new Map();
            this.planComments();
            if (blocks.some((b) => b.type === 'toc')) for (const b of blocks) if (b.type === 'heading') this.contents.set(b, '_Toc' + (100000000 + this.contents.size));
            for (const b of blocks) if (b.type === 'figures') for (const f of this.survey.of(b.label)) if (!this.listed.has(f.block)) this.listed.set(f.block, '_Toc' + (200000000 + this.listed.size));
            let out = '';
            parts.forEach((part, i) => {
                const xml = this.seal(this.blocks(part, { width: this.room(this.sections[i]), para: {}, run: {} }));
                out += i < parts.length - 1 ? xml + this.sectionEnd(i) : xml.endsWith('</w:tbl>') || !xml ? xml + '<w:p/>' : xml;
            });
            return tidyMarks(this.withReplies(out), this.commentPlan.valid);
        },
        seal(xml) { return xml; },
        sectionEnd(i) { return '<w:p><w:pPr><w:spacing w:before="0" w:after="0" w:line="20" w:lineRule="exact"/>' + this.sectionXml(i) + '</w:pPr></w:p>'; },
        // What a w:sectPr says beside headers and footers, by the names of its elements.
        sectionParts({ page, columns, start }) {
            const { count, gap, line } = columnsOf(columns), t = (v) => String(twips(v));
            return {
                'w:type': start && start !== 'page' ? el('w:type', { 'w:val': STARTS[start] }) : '',
                'w:pgSz': el('w:pgSz', { 'w:w': twips(page.w), 'w:h': twips(page.h), 'w:orient': page.w > page.h ? 'landscape' : undefined }),
                'w:pgMar': el('w:pgMar', { 'w:top': t(page.top), 'w:right': t(page.right), 'w:bottom': t(page.bottom), 'w:left': t(page.left), 'w:header': t(Math.min(36, page.top / 2)), 'w:footer': t(Math.min(36, page.bottom / 2)), 'w:gutter': '0' }),
                'w:cols': count > 1 ? el('w:cols', { 'w:num': count, 'w:space': t(gap), 'w:sep': line ? 1 : undefined }) : '',
            };
        },
        sectionXml(i) {
            const s = this.sections[i], o = this.options, width = s.page.w - s.page.left - s.page.right, parts = this.sectionParts(s), edges = [];
            const edge = (kind, type, content) => {
                if (content !== undefined) edges.push(el('w:' + kind + 'Reference', { 'w:type': type, 'r:id': this.edge(kind, content, width) }));
            };
            if (i === 0) {
                edge('header', 'default', o.header);
                edge('footer', 'default', o.footer);
                edge('header', 'first', o.firstHeader);
                edge('footer', 'first', o.firstFooter);
            }
            return el('w:sectPr', {}, [...edges, parts['w:type'], parts['w:pgSz'], parts['w:pgMar'], parts['w:cols'], i === 0 && (o.firstHeader !== undefined || o.firstFooter !== undefined) && '<w:titlePg/>']);
        },
    });

    // ---- reading's part of it ---------------------------------------------------------------------

    const attrOf = (n, name) => {
        for (const k in n.attrs) if (k === name || k.endsWith(':' + name)) return n.attrs[k];
        return undefined;
    };
    const dated = (n) => {
        const d = n.attrs['w:date'] ? new Date(n.attrs['w:date']) : null;
        return d && !Number.isNaN(d.getTime()) ? { date: d } : {};
    };
    // Who made a change, and when.
    const changeOf = (kind, n, more) => ({ kind, author: n.attrs['w:author'] || '', ...dated(n), ...more });
    // The threads of comments in a file: { list, roots, tree }, `roots` the ids of
    // those that are not replies.
    const readComments = (reader, main) => {
        const part = reader.related(main, 'comments'), out = { list: [], roots: new Set(), tree: null, extended: null };
        if (!part) return out;
        const tree = out.tree = reader.tree(part), states = new Map(), byPara = new Map(), extended = out.extended = reader.related(main, 'commentsExtended');
        if (extended) for (const n of kids(reader.xml(extended))) states.set(attrOf(n, 'paraId'), { parent: attrOf(n, 'paraIdParent'), done: attrOf(n, 'done') === '1' || attrOf(n, 'done') === 'true' });
        const all = kids(tree.root, 'w:comment').map((n) => {
            const paras = kids(n, 'w:p'), last = paras[paras.length - 1], para = last && attrOf(last, 'paraId'), c = { id: n.attrs['w:id'], author: n.attrs['w:author'] || '' };
            if (n.attrs['w:initials']) c.initials = n.attrs['w:initials'];
            Object.assign(c, dated(n), { text: textIn(n) });
            const state = states.get(para) || {};
            if (state.done) c.done = true;
            office.tie(c, { tree, node: n, id: c.id, para, sig: commentSig(c) });
            if (para) byPara.set(para, c);
            return { c, parent: state.parent };
        });
        for (const { c, parent } of all) {
            const to = parent && byPara.get(parent);
            if (to && to !== c) {
                delete c.done;
                (to.replies = to.replies || []).push(c);
            } else {
                out.roots.add(c.id);
                out.list.push(c);
            }
        }
        return out;
    };
    // A part's text, its paragraphs parted by line ends.
    const textIn = (node) => {
        const lines = [];
        const walk = (n) => {
            for (const c of kids(n)) {
                if (c.name === 'w:p') {
                    lines.push('');
                    walk(c);
                } else if (c.name === 'w:t') lines[lines.length - 1] += office.textOf(c);
                else if (c.name === 'w:tab') lines[lines.length - 1] += '\t';
                else if (c.name === 'w:br' || c.name === 'w:cr') lines[lines.length - 1] += '\n';
                else if (c.name !== 'w:pPr' && c.name !== 'w:rPr' && c.name !== 'w:del') walk(c);
            }
        };
        walk(node);
        return lines.join('\n');
    };
    // A field's instruction as a run says it: a reference, or as it is.
    const instrOf = (instr) => {
        const m = /^\s*(REF|PAGEREF)\s+([^\s\\"]+)((?:\s*\\(?:h|r|\*\s*MERGEFORMAT))*)\s*$/i.exec(instr);
        if (!m) return { instr: instr.trim() };
        const show = m[1].toUpperCase() === 'PAGEREF' ? 'page' : /\\r/i.test(m[3]) ? 'number' : undefined;
        return { ref: m[2], ...(show ? { show } : {}) };
    };
    const STARTED = Object.fromEntries(Object.entries(STARTS).map(([k, v]) => [v, k]));

    // Which of the blocks of `list` is tied to `origin`, wherever it is in them.
    const holds = (list, origin) => list.some((b) => {
        if (!b || typeof b !== 'object') return false;
        if (tied(b) === origin) return true;
        if (b.type === 'list') return (b.items || []).some((i) => i && typeof i === 'object' && !Array.isArray(i) && Array.isArray(i.blocks) && holds(i.blocks, origin));
        return Array.isArray(b.blocks) && holds(b.blocks, origin);
    });

    Object.assign(office.doc, {
        changesOf, isGone, isCheck, signOf, runKey, runSig, wordsOf, captionPara, survey, settle, columnsOf, stamp, changeOf, readComments, instrOf, STARTED, holds, mathPara, inBox,
        chartPara, nearChart, numberingOf, listingOf, NUMBERS, NO_NUMBER,
    });
})();
