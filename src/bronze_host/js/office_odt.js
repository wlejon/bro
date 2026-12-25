// OpenDocument text (.odt) for bro.doc.

(function () {
    const office = globalThis.__bro_office;
    const Odf = office.Odf;
    const { esc, el, kids, kid, textOf } = office;
    const { pt, pts, rgb, fromRgb, encode, decode, textAttrs, paraAttrs, readText, readPara, clean, any, spaces } = Odf;
    const HEAD = '<?xml version="1.0" encoding="UTF-8"?>\n', SEQ = /^\s*SEQ\s+"?([^\s"\\]+)"?/i;
    const MARK = /\u0001([se])(\d+)\u0002/g;  // where a comment begins and ends, around each run it is on
    const { runsOf, blocksOf, styleKey, STYLES } = office.doc;

    // bro.doc's names of styles by the ones LibreOffice has for the same.
    const TITLES = {
        Standard: 'Normal', Quotations: 'Quote', 'Preformatted Text': 'Code Block', Footnote: 'footnote text', Header: 'header', Footer: 'footer', Caption: 'caption',
        'Contents 1': 'toc 1', 'Contents 2': 'toc 2', 'Contents 3': 'toc 3', 'Source Text': 'Code', 'Internet link': 'Hyperlink', 'Footnote anchor': 'footnote reference',
    };
    for (let i = 1; i <= 6; i++) TITLES['Heading ' + i] = 'heading ' + i;
    const ODF_NAMES = Object.fromEntries(Object.entries(TITLES).map(([k, v]) => [styleKey(v), k]));
    const BULLETS = ['\u2022', '\u25e6', '\u25aa'], NUMBERS = { 1: ['1', 'a', 'i'], a: ['a'], A: ['A'], i: ['i'], I: ['I'] };

    // 'en-GB' as the attributes of the usual style, and back.
    const spokenIn = (tag) => {
        const [language, ...rest] = String(tag || '').split('-'), country = rest.find((x) => /^([A-Za-z]{2}|\d{3})$/.test(x)) || 'none';
        if (!language) return {};
        const as = /^(zh|ja|ko)$/i.test(language) ? ['style:language-asian', 'style:country-asian'] : /^(ar|he|fa|ur|yi)$/i.test(language) ? ['style:language-complex', 'style:country-complex'] : null;
        return { 'fo:language': language, 'fo:country': country, ...(as ? { [as[0]]: language, [as[1]]: country } : {}) };
    };
    const languageIn = ({ 'fo:language': language, 'fo:country': country }) => !language || /^(none|zxx)$/i.test(language) ? undefined : language + (country && country !== 'none' ? '-' + country : '');

    // ---- writing ---------------------------------------------------------------------------

    class TextWriter extends Odf.Writer {
        constructor(content, options) {
            super();
            const c = Array.isArray(content.blocks) ? content : { blocks: [] };
            this.content = c;
            this.o = { ...c, ...options };
            this.named = new Map();
            for (const set of [STYLES, c.styles, options.styles]) for (const name in set || {}) {
                const key = styleKey(name), have = this.named.get(key), title = ODF_NAMES[key] || name;
                this.named.set(key, { title, id: encode(title), look: { ...(have ? have.look : {}), ...set[name] } });
            }
            this.codeStyle = this.id('Code');
            this.lists = [];
            this.listIds = new Map();
            this.tables = 0;
            this.broken = false;  // a page break, or 'column', waits for the next paragraph
            this.first = '';      // the master page the next paragraph begins
            this.pages = [];      // those of sections with a page of their own: { name, layout, page }
            this.sequences = new Set();
            this.sections = 0;
            this.known = office.doc.survey(blocksOf(c.blocks)).known;
            this.comments = [].concat(this.o.comments || []);
            this.commentAt = new Map(this.comments.map((x, i) => [String(x.id), i]));
        }
        // Formulas, boxes to tick, references and numbers of captions are elements of
        // their own; the other runs are Odf.Writer's.
        runs(list, base = {}, width = 1000) {
            return list.map((given) => {
                const r = { ...base, ...given }, own = this.own(r, width), xml = own === null ? super.runs([given], base, width) : own;
                const on = [].concat(r.comments || []).map((id) => this.commentAt.get(String(id))).filter((n) => n !== undefined);
                return on.map((n) => '\u0001s' + n + '\u0002').join('') + xml + on.map((n) => '\u0001e' + n + '\u0002').join('');
            }).join('');
        }
        own(r, width) {
            const attrs = textAttrs(r), dress = (inner) => any(attrs) ? el('text:span', { 'text:style-name': this.auto('text', el('style:text-properties', attrs)) }, inner) : inner;
            if (office.math.isMath(r)) {
                const { tree, display } = office.math.formula(r), xml = office.math.toMathML(tree, display), long = xml.replace(/<[^>]*>/g, '').replace(/&\w+;/g, ' ').length;
                const tall = /<(mfrac|munder|mover|munderover|mtable|mroot)[\s>]/.test(xml), name = this.object(HEAD + xml, 'application/vnd.oasis.opendocument.formula');
                return el('draw:frame', { 'draw:name': 'Formula ' + ++this.count, 'text:anchor-type': 'as-char', 'svg:width': pt(Math.min(width, Math.max(10, 7 * long))), 'svg:height': pt(tall ? 32 : 14) },
                    el('draw:object', { 'xlink:href': './' + name, 'xlink:type': 'simple', 'xlink:show': 'embed', 'xlink:actuate': 'onLoad' }) + '<svg:desc>' + esc(office.math.toLatex(tree)) + '</svg:desc>');
            }
            if (r.chart !== undefined) {
                const w = Math.min(width, r.width === undefined ? 432 : office.points(r.width)), h = (r.height === undefined ? 259.2 : office.points(r.height)) * w / (r.width === undefined ? 432 : office.points(r.width));
                if (!(w > 0 && h > 0)) throw new RangeError('doc: a chart has a width and a height');
                return Odf.chartFrame(this, { 'text:anchor-type': 'as-char', 'svg:width': pt(w), 'svg:height': pt(h) }, Odf.chartXml(Odf.chartOf(r.chart && r.chart.type && !Odf.hasChart(r.chart.type) ? office.doc.nearChart(r.chart) : r.chart), w, h, () => null, r), r.alt);
            }
            if (office.doc.isCheck(r)) return el('loext:content-control', { 'loext:checkbox': 'true', 'loext:checked': r.check ? 'true' : 'false', 'loext:checked-state': '\u2612', 'loext:unchecked-state': '\u2610' }, dress(r.check ? '\u2612' : '\u2610'));
            if (r.ref !== undefined && this.known(r.ref)) return dress(el('text:bookmark-ref', { 'text:reference-format': r.show === 'page' || r.show === 'number' ? r.show : 'text', 'text:ref-name': encode(r.ref) }, spaces(r.text || '')));
            const counted = r.instr !== undefined && SEQ.exec(r.instr);
            if (!counted) return null;
            this.sequences.add(counted[1]);
            return dress(el('text:sequence', { 'text:ref-name': 'ref' + counted[1] + ++this.count, 'text:name': counted[1], 'text:formula': 'ooow:' + counted[1] + '+1', 'style:num-format': '1' }, esc(r.text || '')));
        }
        // Puts the comments where their first runs begin and their last ones end.
        annotated(xml) {
            const first = new Map(), last = new Map();
            let n = 0;
            for (const m of xml.matchAll(MARK)) {
                if (m[1] === 's' && !first.has(m[2])) first.set(m[2], n);
                last.set(m[1] + m[2], n++);
            }
            const one = (c, name, parent) => {
                const date = office.doc.stamp(c.date), text = c.text !== undefined ? String(c.text) : globalThis.bro.doc.toText(blocksOf(c.blocks || c.runs)), author = c.author || 'Unknown';
                return el('office:annotation', { 'office:name': name, 'loext:resolved': c.done ? 'true' : undefined, 'loext:parent-name': parent }, [
                    el('dc:creator', {}, esc(author)), date && el('dc:date', {}, date.replace(/Z$/, '')), c.initials && el('meta:creator-initials', {}, esc(c.initials)), ...text.split('\n').map((t) => el('text:p', {}, spaces(t))),
                ]);
            };
            n = 0;
            return xml.replace(MARK, (m, half, i) => {
                const at = n++, name = 'comment' + i, c = this.comments[Number(i)];
                if (half === 'e') return last.get('e' + i) === at ? el('office:annotation-end', { 'office:name': name }) : '';
                if (first.get(i) !== at) return '';
                const replies = (list, parent) => (list || []).map((r, k) => one(r, parent + '.' + (k + 1), name) + replies(r.replies, parent + '.' + (k + 1))).join('');
                return one(c, name) + replies(c.replies, name);
            });
        }
        textbox(b, at) {
            if (at.boxed) return this.blocks(office.doc.inBox(b), at);
            const { attrs, props } = this.start(), width = office.points(b.width === undefined ? Math.min(216, at.width) : b.width, 'pt'), height = office.points(b.height === undefined ? 36 : b.height, 'pt'), placed = b.x !== undefined || b.y !== undefined, floats = placed || !!b.float;
            if (!(width > 0 && height > 0)) throw new RangeError('doc: a text box has a width and a height in points');
            const look = this.auto('graphic', el('style:graphic-properties', {
                'fo:background-color': b.fill ? rgb(b.fill) : undefined, 'draw:fill': b.fill ? 'solid' : undefined, 'draw:fill-color': b.fill ? rgb(b.fill) : undefined, 'fo:border': b.border === false ? 'none' : '0.5pt solid ' + rgb(typeof b.border === 'string' ? b.border : '#000000'), 'fo:padding': '4pt',
                'style:wrap': floats ? b.wrap === false ? 'run-through' : 'parallel' : undefined, 'style:horizontal-pos': placed ? 'from-left' : floats ? (b.float === 'left' || b.float === 'center' ? b.float : 'right') : undefined, 'style:horizontal-rel': placed ? 'page' : floats ? 'paragraph' : undefined,
                'style:vertical-pos': placed ? 'from-top' : 'top', 'style:vertical-rel': placed ? 'page' : floats ? 'paragraph' : 'baseline',
            }));
            const inner = this.blocks(office.doc.inBox(b), { width: Math.max(9, width - 8), para: {}, run: {}, boxed: true }) || '<text:p/>', style = this.auto('paragraph', el('style:paragraph-properties', { ...paraAttrs({ align: b.align }), ...props }), { 'style:parent-style-name': 'Standard', ...attrs });
            return el('text:p', { 'text:style-name': style }, el('draw:frame', {
                'draw:style-name': look, 'draw:name': 'Text Box ' + ++this.count, 'text:anchor-type': floats ? 'paragraph' : 'as-char', 'svg:x': placed ? pt(office.points(b.x || 0, 'pt')) : undefined, 'svg:y': placed ? pt(office.points(b.y || 0, 'pt')) : undefined, 'svg:width': pt(width), 'svg:height': b.height === undefined ? undefined : pt(height),
            }, el('draw:text-box', { 'fo:min-height': b.height === undefined ? pt(height) : undefined }, inner)));
        }
        // The document's blocks, section by section.
        body(blocks) {
            const parts = [{ columns: this.o.columns, blocks: [] }];
            for (const b of blocks) {
                if (b.type === 'section') parts.push({ ...b, blocks: [] });
                else parts[parts.length - 1].blocks.push(b);
            }
            let page = office.pageOf(this.o.page), out = '';
            parts.forEach((part, i) => {
                if (part.page && part.start !== 'continuous') {
                    page = office.pageOf(part.page);
                    this.pages.push({ name: 'Section' + i, layout: 'Mpm' + (i + 1), page });
                    this.first = 'Section' + i;
                } else if (i && part.start !== 'continuous') {
                    this.broken = part.start === 'column' ? 'column' : 'page';
                }
                const { count, gap, line } = office.doc.columnsOf(part.columns), width = (page.w - page.left - page.right - gap * (count - 1)) / count;
                if (!(width >= 36)) throw new RangeError('doc: the margins leave no room for text');
                const xml = this.blocks(part.blocks, { width, para: {}, run: {} });
                if (count === 1 || !xml) {
                    out += xml;
                    return;
                }
                const columns = Array.from({ length: count }, (_, k) => el('style:column', { 'style:rel-width': '1000*', 'fo:start-indent': pt(k ? gap / 2 : 0), 'fo:end-indent': pt(k < count - 1 ? gap / 2 : 0) }));
                const style = this.auto('section', el('style:section-properties', { 'text:dont-balance-text-columns': 'false', 'style:editable': 'false' }, el('style:columns', { 'fo:column-count': count, 'fo:column-gap': pt(gap) }, [line && '<style:column-sep style:width="0.5pt" style:color="#000000" style:height="100%"/>', ...columns])));
                out += el('text:section', { 'text:style-name': style, 'text:name': 'Section' + ++this.sections }, xml);
            });
            return out;
        }
        id(name) {
            const s = this.named.get(styleKey(name));
            if (!s) throw new TypeError("doc: there is no style '" + name + "'; give it in options.styles");
            return s.id;
        }
        namedStyles() {
            return [...this.named.values()].map(({ title, id, look }) => {
                const level = /^Heading ([1-6])$/.exec(title), standard = title === 'Standard';
                const text = el('style:text-properties', { ...textAttrs(look), ...(standard ? spokenIn(this.o.language) : {}) }), attrs = { 'style:name': id, 'style:display-name': title };
                if (look.character) return el('style:style', { ...attrs, 'style:family': 'text' }, text);
                return el('style:style', {
                    ...attrs, 'style:family': 'paragraph', 'style:parent-style-name': standard ? undefined : look.basedOn ? this.id(look.basedOn) : 'Standard', 'style:next-style-name': level ? 'Standard' : undefined, 'style:default-outline-level': level ? level[1] : undefined, 'style:class': 'text',
                }, el('style:paragraph-properties', paraAttrs(look)) + text);
            }).join('') + '<style:style style:name="Horizontal_20_Line" style:display-name="Horizontal Line" style:family="paragraph" style:parent-style-name="Standard"><style:paragraph-properties fo:margin-top="0pt" fo:margin-bottom="12pt" fo:border-bottom="0.75pt solid #a6a6a6" fo:padding="0pt"/></style:style>'
                + '<style:style style:name="Table_20_Contents" style:display-name="Table Contents" style:family="paragraph" style:parent-style-name="Standard"><style:paragraph-properties fo:margin-top="0pt" fo:margin-bottom="0pt" fo:line-height="100%"/></style:style>'
                + '<style:style style:name="Table_20_Heading" style:display-name="Table Heading" style:family="paragraph" style:parent-style-name="Table_20_Contents"><style:text-properties fo:font-weight="bold"/></style:style>'
                + '<text:notes-configuration text:note-class="footnote" style:num-format="1" text:start-value="0" text:footnotes-position="page" text:start-numbering-at="document"/>';
        }
        // What the next paragraph or table begins: { attrs, props }.
        start() {
            const out = { attrs: this.first ? { 'style:master-page-name': this.first } : {}, props: this.broken && !this.first ? { 'fo:break-before': this.broken === 'column' ? 'column' : 'page' } : {} };
            this.broken = false;
            this.first = '';
            return out;
        }
        para(b, at, parent, outline) {
            const { attrs, props } = this.start(), own = { ...at.para, ...b }, all = { ...paraAttrs(own), ...(b.pageBreakBefore ? { 'fo:break-before': 'page' } : {}), ...props };
            const base = b.style ? this.id(b.style) : parent || at.style || 'Standard';
            const style = any(all) || any(attrs) ? this.auto('paragraph', el('style:paragraph-properties', all), { 'style:parent-style-name': base, ...attrs }) : base;
            // A caption's bookmark ends after its number, so that a reference says that much.
            const runs = runsOf(b.runs !== undefined ? b.runs : b.text), end = runs.findIndex((r) => r.instr && SEQ.test(r.instr)) + 1 || runs.length, mark = (half) => b.id ? el('text:bookmark-' + half, { 'text:name': encode(b.id) }) : '';
            const inner = mark('start') + this.runs(runs.slice(0, end), at.run, at.width) + mark('end') + this.runs(runs.slice(end), at.run, at.width);
            return el(outline ? 'text:h' : 'text:p', { 'text:style-name': style, 'text:outline-level': outline }, inner);
        }
        listStyle(key) {
            if (this.listIds.has(key)) return this.listIds.get(key);
            const name = this.prefix + 'L' + (this.listIds.size + 1), formats = NUMBERS[key];
            this.listIds.set(key, name);
            this.list.push(el('text:list-style', { 'style:name': name }, Array.from({ length: 10 }, (_, i) => {
                const place = '<style:list-level-properties text:list-level-position-and-space-mode="label-alignment">' + el('style:list-level-label-alignment', { 'text:label-followed-by': 'listtab', 'text:list-tab-stop-position': pt(36 * (i + 1)), 'fo:text-indent': '-18pt', 'fo:margin-left': pt(36 * (i + 1)) }) + '</style:list-level-properties>';
                return formats ? el('text:list-level-style-number', { 'text:level': i + 1, 'style:num-suffix': '.', 'style:num-format': formats[i % formats.length] }, place) : el('text:list-level-style-bullet', { 'text:level': i + 1, 'text:bullet-char': BULLETS[i % 3] }, place);
            })));
            return name;
        }
        items(b, at) {
            const key = b.ordered ? String(b.format || 1) : 'bullet';
            if (key !== 'bullet' && !(key in NUMBERS)) throw new TypeError("doc: a list's format is 1, a, A, i or I, not '" + b.format + "'");
            const inside = { ...at, style: this.id('List Paragraph'), item: true };
            return el('text:list', { 'text:style-name': this.listStyle(key) }, (b.items || []).map((i, n) => {
                const blocks = office.itemBlocks(i), starts = blocks[0] && (blocks[0].type === 'paragraph' || blocks[0].type === 'heading');
                return el('text:list-item', { 'text:start-value': b.ordered && n === 0 && b.start !== undefined ? String(b.start) : undefined }, this.blocks(starts ? blocks : [{ type: 'paragraph', runs: [] }, ...blocks], inside));
            }));
        }
        table(t, at) {
            const rows = office.tableRows(t);
            if (!rows.some((r) => (r.cells || []).length)) throw new TypeError('doc: a table needs rows with cells');
            const { attrs, props } = this.start(), grid = office.gridOf(rows.map((r) => r.cells || [])), widths = office.widthsOf(t.widths, grid[0].length, at.width), total = widths.reduce((s, w) => s + w, 0);
            const style = this.auto('table', el('style:table-properties', { 'style:width': pt(total), 'table:align': t.align === 'center' || t.align === 'right' ? t.align : 'left', 'table:border-model': 'collapsing', 'fo:margin-bottom': '8pt', ...props }), attrs);
            const cell = (place, row, c) => {
                if (place.cover) return '<table:covered-table-cell/>';
                const o = place.cell && typeof place.cell === 'object' && !Array.isArray(place.cell) && !place.cell.type ? place.cell : {}, width = widths.slice(c, c + place.across).reduce((s, w) => s + w, 0);
                const look = this.auto('table-cell', el('style:table-cell-properties', {
                    'fo:padding': '3pt', 'fo:border': t.border === false ? 'none' : '0.5pt solid #a6a6a6', 'fo:background-color': o.fill ? rgb(o.fill) : row.header && t.border !== false ? '#f2f2f2' : undefined, 'style:vertical-align': o.valign,
                }));
                const inside = { ...at, item: false, style: o.header || row.header ? 'Table_20_Heading' : 'Table_20_Contents', width: Math.max(9, width - 6), para: o.align ? { align: o.align } : {} };
                return el('table:table-cell', { 'table:style-name': look, 'office:value-type': 'string', 'table:number-columns-spanned': place.across > 1 ? place.across : undefined, 'table:number-rows-spanned': place.down > 1 ? place.down : undefined }, this.blocks(office.cellBlocks(place.cell), inside) || '<text:p/>');
            };
            const line = grid.map((g, r) => el('table:table-row', {}, g.map((p, c) => cell(p, rows[r], c))));
            let head = 0;
            while (head < rows.length && rows[head].header) head++;
            const xml = el('table:table', { 'table:name': 'Table' + ++this.tables, 'table:style-name': style }, [
                ...widths.map((w) => el('table:table-column', { 'table:style-name': this.auto('table-column', el('style:table-column-properties', { 'style:column-width': pt(w) })) })),
                head && el('table:table-header-rows', {}, line.slice(0, head)), ...line.slice(head),
            ]);
            const caption = t.caption ? this.para({ runs: [t.caption] }, { ...at, item: false }, this.id('caption')) : '';
            // An item of a list has no tables but in a frame.
            return caption + (at.item ? '<text:p>' + el('draw:frame', { 'text:anchor-type': 'as-char', 'svg:width': pt(total) }, el('draw:text-box', { 'fo:min-height': '12pt' }, xml)) + '</text:p>' : xml);
        }
        toc(b, at) {
            const levels = Math.max(1, Math.min(9, b.levels || 3)), heads = this.headings.filter((h) => (h.level || 1) <= levels), name = 'Table of Contents' + ++this.count;
            const lines = heads.map((h) => el('text:p', { 'text:style-name': this.id('toc ' + Math.min(3, h.level || 1)) }, esc(runsOf(h.runs !== undefined ? h.runs : h.text).map((r) => r.text || '').join(''))));
            return el('text:table-of-content', { 'text:name': name, 'text:protected': 'true' }, [
                el('text:table-of-content-source', { 'text:outline-level': levels }, el('text:index-title-template', {}, esc(b.title || ''))),
                el('text:index-body', {}, (b.title ? el('text:index-title', { 'text:name': name + ' Head' }, this.para({ runs: [{ text: b.title, bold: true, size: 14 }] }, at)) : '') + lines.join('')),
            ]);
        }
        blocks(list, at) {
            return list.map((b) => {
                switch (b.type) {
                    case 'paragraph': return this.para(b, at);
                    case 'heading': {
                        const level = b.level === undefined ? 1 : b.level;
                        if (!(level >= 1 && level <= 6)) throw new RangeError('doc: a heading is of level 1 to 6, not ' + level);
                        return this.para(b, at, this.id('heading ' + level), level);
                    }
                    case 'list': return this.items(b, at);
                    case 'table': return this.table(b, at);
                    case 'quote': return this.blocks(blocksOf(b.blocks || b.runs || b.text), { ...at, style: this.id('Quote') });
                    case 'code': return this.para({ runs: [{ text: b.text || '' }], style: b.style }, at, this.id('Code Block'));
                    case 'rule': return '<text:p text:style-name="Horizontal_20_Line"/>';
                    case 'pageBreak': this.broken = 'page'; return '';
                    case 'columnBreak': this.broken = 'column'; return '';
                    case 'textbox': return this.textbox(b, at);
                    case 'section': throw new TypeError('doc: a section begins between the blocks of the document itself, not inside of another');
                    case 'image': return this.para({ align: b.align, runs: [{ ...b, type: undefined, image: b.image !== undefined ? b.image : b.data }] }, at);
                    case 'toc': return this.toc(b, at);
                    default: throw new TypeError("doc: there is no block of type '" + b.type + "'; there are paragraph, heading, list, table, image, quote, code, rule, pageBreak and toc");
                }
            }).join('');
        }
        write() {
            const o = this.o, blocks = [...blocksOf(this.content.blocks)];
            // A section that begins the document says what its first pages are.
            while (blocks[0] && blocks[0].type === 'section') {
                const s = blocks.shift();
                o.columns = s.columns;
                if (s.page) o.page = s.page;
            }
            const page = office.pageOf(o.page), width = page.w - page.left - page.right, at = { width, para: {}, run: {} };
            if (width < 36) throw new RangeError('doc: the margins leave no room for text');
            this.headings = blocks.filter((b) => b.type === 'heading');
            const first = o.firstHeader !== undefined || o.firstFooter !== undefined;
            if (first) this.first = 'First_20_Page';
            const text = this.body(blocks) + (this.broken || this.first ? this.para({ runs: [] }, at) : ''), body = [this.sequences.size && el('text:sequence-decls', {}, [...this.sequences].map((name) => el('text:sequence-decl', { 'text:display-outline-level': '0', 'text:name': name }))), this.annotated(text)];
            const edge = (kind, content, room = width) => content === undefined || content === '' ? '' : el('style:' + kind, {}, this.blocks(office.withFields(typeof content === 'string' && /<[a-z][^>]*>/i.test(content) ? globalThis.bro.doc.fromHTML(content, { base: o.base }) : blocksOf(content)), { ...at, width: room, style: this.id(kind) }).replace(MARK, ''));
            const pages = [{ name: 'Standard', layout: 'Mpm1', page }, ...this.pages];
            const [masters, masterStyles] = this.apart(() => {
                this.listIds = new Map();
                return pages.map((m) => el('style:master-page', { 'style:name': m.name, 'style:page-layout-name': m.layout }, edge('header', o.header, m.page.w - m.page.left - m.page.right) + edge('footer', o.footer, m.page.w - m.page.left - m.page.right))).join('')
                    + (first ? el('style:master-page', { 'style:name': 'First_20_Page', 'style:display-name': 'First Page', 'style:page-layout-name': 'Mpm1', 'style:next-style-name': 'Standard' }, edge('header', o.firstHeader) + edge('footer', o.firstFooter)) : '');
            });
            // Headers and footers stand inside the margins.
            const zone = (kind, side, room) => room > 0 ? el('style:' + kind + '-style', {}, el('style:header-footer-properties', { 'fo:min-height': pt(room), ['fo:margin-' + side]: '0pt', 'style:dynamic-spacing': 'false' })) : '';
            const layout = ({ layout: name, page }) => {
                const head = o.header || o.firstHeader ? Math.min(36, page.top / 2) : page.top, foot = o.footer || o.firstFooter ? Math.min(36, page.bottom / 2) : page.bottom;
                return el('style:page-layout', { 'style:name': name }, el('style:page-layout-properties', {
                    'fo:page-width': pt(page.w), 'fo:page-height': pt(page.h), 'style:print-orientation': page.w > page.h ? 'landscape' : 'portrait', 'fo:margin-top': pt(head), 'fo:margin-right': pt(page.right), 'fo:margin-bottom': pt(foot), 'fo:margin-left': pt(page.left),
                }) + zone('header', 'bottom', page.top - head) + zone('footer', 'top', page.bottom - foot));
            };
            return this.finish('text', el('office:text', {}, body), o.properties, { styles: this.namedStyles(), masterStyles: [...pages.map(layout), ...masterStyles], master: masters });
        }
    }

    // ---- reading ---------------------------------------------------------------------------------

    class TextReader extends Odf.Reader {
        // `boxes`: text boxes are blocks of their own, not what is in them.
        constructor(archive, { boxes = false } = {}) {
            super(archive);
            this.boxed = boxes;
            this.comments = new Map();  // by name
            this.open = new Set();      // those the text now read is under
            this.ended = new Set();     // those that say where they end
            const walk = (n) => {
                for (const c of kids(n)) {
                    if (c.name === 'office:annotation-end') this.ended.add(c.attrs['office:name']);
                    else walk(c);
                }
            };
            walk(this.body('text'));
        }
        special(c, props, out) {
            const a = c.attrs;
            if (c.name === 'draw:frame' && kid(c, 'draw:object')) {
                const root = Odf.objectOf(this.archive, c), read = root && Odf.readChart(root), chart = read && Odf.valuesOf(read);
                if (chart) {
                    const w = pts(a['svg:width']), h = pts(a['svg:height']), alt = textOf(kid(c, 'svg:desc'));
                    out.push({ chart, ...(w && h ? { width: Math.round(w / 0.75), height: Math.round(h / 0.75) } : {}), ...(alt ? { alt } : {}) });
                    return true;
                }
                if (!root || !/(^|:)math$/.test(root.name)) return false;
                const tree = office.math.treeOf(root), display = tree.attrs.display === 'block', math = office.math.toMathML(tree, display);
                out.push({ ...props, math, ...(display ? { display } : {}), text: office.math.plain({ math }) });
                return true;
            }
            if (c.name === 'loext:content-control' && a['loext:checkbox'] === 'true') {
                const check = a['loext:checked'] === 'true';
                out.push({ ...props, check, text: office.doc.signOf({ check }) });
                return true;
            }
            if (c.name === 'text:bookmark-ref') {
                const how = a['text:reference-format'] || '', show = how === 'page' ? 'page' : how.startsWith('number') ? 'number' : null;
                out.push({ ...props, ref: decode(a['text:ref-name'] || ''), ...(show ? { show } : {}), text: textOf(c) });
                return true;
            }
            if (c.name === 'text:sequence') {
                out.push({ ...props, instr: 'SEQ ' + (a['text:name'] || 'Figure') + ' \\* ARABIC', text: textOf(c) });
                return true;
            }
            if (c.name === 'office:annotation-end') {
                out.push({ comment: a['office:name'], end: true });
                return true;
            }
            if (c.name !== 'office:annotation') return false;
            const id = a['office:name'] || 'comment-' + (this.comments.size + 1), said = (name) => textOf(kid(c, name)), date = said('dc:date') ? new Date(said('dc:date').replace(/(\.\d{3})\d+/, '$1').replace(/^([^Z+]*)$/, '$1Z')) : null;
            const text = kids(c, 'text:p').map((p) => {
                const runs = [];
                this.inline(p, {}, runs);
                return runs.map((r) => r.text || '').join('');
            }).join('\n');
            const one = { id, author: said('dc:creator'), ...(said('meta:creator-initials') ? { initials: said('meta:creator-initials') } : {}), ...(date && !Number.isNaN(date.getTime()) ? { date } : {}), text, ...(a['loext:resolved'] === 'true' ? { done: true } : {}) }, to = this.comments.get(a['loext:parent-name']);
            this.comments.set(id, one);
            if (to) (to.replies = to.replies || []).push(one);
            else {
                one.root = true;
                out.push({ comment: id });
            }
            return true;
        }
        // Gives the runs the comments that are on them.
        finished(runs) {
            const out = [];
            let next = [];  // comments at a place with no text before it
            for (const r of runs) {
                const last = out[out.length - 1];
                if (r.comment === undefined) {
                    const on = [...this.open, ...next];
                    next = [];
                    out.push(on.length ? { ...r, comments: on } : r);
                } else if (r.end) this.open.delete(r.comment);
                else if (this.ended.has(r.comment)) this.open.add(r.comment);
                else if (last) last.comments = [...(last.comments || []), r.comment];
                else next.push(r.comment);
            }
            return super.finished(out);
        }
        // A text box's content, or the box itself when boxes are asked for.
        boxOf(box) {
            const blocks = this.blocks(box);
            if (!this.boxed || !box.frame) return blocks;
            const a = box.frame.attrs, g = this.properties(this.chain('graphic', a['draw:style-name']), 'graphic'), round = (v) => Math.round(v * 100) / 100, out = { type: 'textbox' }, width = pts(a['svg:width']), height = pts(a['svg:height'] || box.attrs['fo:min-height']), fill = fromRgb(g['fo:background-color']) || (g['draw:fill'] === 'solid' ? fromRgb(g['draw:fill-color']) : undefined), edge = /^\S+\s+\S+\s+(#\w+)/.exec(g['fo:border'] || '');
            if (width) out.width = round(width);
            if (height) out.height = round(height);
            if (a['text:anchor-type'] !== 'as-char') {
                if (/^(left|center|right)$/.test(g['style:horizontal-pos'] || '')) out.float = g['style:horizontal-pos'];
                else if (g['style:horizontal-rel'] === 'page' && pts(a['svg:x']) !== undefined) Object.assign(out, { x: round(pts(a['svg:x'])), y: round(pts(a['svg:y']) || 0) });
                else out.float = 'left';
                if (g['style:wrap'] === 'run-through') out.wrap = false;
            }
            if (fill) out.fill = fill;
            if (!edge) out.border = false;
            else if (!/^#0{6}$/.test(edge[1])) out.border = fromRgb(edge[1]);
            return [{ ...out, blocks }];
        }
        // The page a master page has.
        pageFor(master, head = kid(master, 'style:header'), foot = kid(master, 'style:footer')) {
            const layout = master && kids(kid(this.styles, 'office:automatic-styles'), 'style:page-layout').find((l) => l.attrs['style:name'] === master.attrs['style:page-layout-name']), p = (kid(layout, 'style:page-layout-properties') || { attrs: {} }).attrs;
            if (!pts(p['fo:page-width'])) return {};
            const zone = (kind, side) => {
                const z = (kid(kid(layout, 'style:' + kind + '-style'), 'style:header-footer-properties') || { attrs: {} }).attrs;
                return (pts(z['fo:min-height'] || z['svg:height']) || 0) + (pts(z['fo:margin-' + side]) || 0);
            };
            const m = (side) => pts(p['fo:margin-' + side] || p['fo:margin']) || 0, round = (v) => Math.round(v * 100) / 100, size = [round(pts(p['fo:page-width'])), round(pts(p['fo:page-height']))];
            return { size, margin: { top: round(m('top') + (head ? zone('header', 'bottom') : 0)), right: round(m('right')), bottom: round(m('bottom') + (foot ? zone('footer', 'top') : 0)), left: round(m('left')) }, landscape: size[0] > size[1] };
        }
        // What a paragraph or table of a style begins by going to another master page:
        // a section with a page of its own, or a new page; null when it stays.
        turned(family, name) {
            const s = this.known.get(family + '/' + name), to = s && s.auto && s.node.attrs['style:master-page-name'], master = to && this.masters.find((m) => m.attrs['style:name'] === to);
            if (!master) return null;
            const page = this.pageFor(master), was = this.page;
            this.page = page;
            return JSON.stringify(page) === JSON.stringify(was) ? { type: 'pageBreak' } : { type: 'section', start: 'page', page };
        }
        // The columns of a text:section, or null for one.
        columnsOf(name) {
            const node = this.chain('section', name).map((s) => kid(kid(s.node, 'style:section-properties'), 'style:columns')).filter((n) => n).pop(), count = node ? Number(node.attrs['fo:column-count'] || 1) : 1;
            if (!(count > 1)) return null;
            const inner = kids(node, 'style:column'), gap = pts(node.attrs['fo:column-gap']) || (pts((inner[0] || { attrs: {} }).attrs['fo:end-indent']) || 0) * 2;
            return { count, gap: Math.round(gap * 100) / 100, ...(kid(node, 'style:column-sep') ? { line: true } : {}) };
        }
        // A paragraph's style: the name of the first that is not automatic, and what the automatic ones add.
        look(name) {
            const chain = this.chain('paragraph', name), own = chain.filter((s) => s.auto), named = chain.filter((s) => !s.auto).pop(), para = this.properties(own, 'paragraph');
            const title = named ? named.title : 'Standard', bdoc = TITLES[title] || title;
            if (named) (this.used = this.used || new Map()).set(bdoc, named);
            return { name: bdoc, para: clean(readPara(para)), run: clean(readText(this.properties(own, 'text'))), broken: para['fo:break-before'] === 'page', column: para['fo:break-before'] === 'column', after: para['fo:break-after'] === 'page', line: !!named && title === 'Horizontal Line' };
        }
        level(list, depth, inherited) {
            const style = this.lists.get(this.scope + list.attrs['text:style-name']) || this.lists.get(list.attrs['text:style-name']) || inherited;
            const at = kids(style).find((n) => n.attrs['text:level'] === String(depth + 1)), format = at && at.name === 'text:list-level-style-number' ? at.attrs['style:num-format'] : undefined;
            return { style, ordered: !!format, format, start: at ? Number(at.attrs['text:start-value'] || 1) : 1 };
        }
        readList(node, depth, inherited) {
            const { style, ordered, format, start } = this.level(node, depth, inherited), out = { type: 'list', ordered, items: [] };
            if (ordered && format !== '1') out.format = format;
            const key = node.attrs['text:style-name'];
            let from = ordered && node.attrs['text:continue-numbering'] === 'true' && this.last && this.last.key === key ? this.last.next : start;
            for (const item of kids(node)) {
                if (item.name !== 'text:list-item' && item.name !== 'text:list-header') continue;
                if (item.attrs['text:start-value'] !== undefined && !out.items.length) from = Number(item.attrs['text:start-value']);
                out.items.push({ blocks: this.blocks(item, depth + 1, style) });
            }
            if (ordered && from !== 1) out.start = from;
            if (depth === 0) this.last = { key, next: from + out.items.length };
            return out;
        }
        readTable(node) {
            const t = { type: 'table', rows: [] }, widths = [];
            const columns = (n) => {
                for (const c of kids(n)) {
                    if (/^table:table-(header-)?column(s|-group)$/.test(c.name)) columns(c);
                    if (c.name !== 'table:table-column') continue;
                    const w = pts(this.properties(this.chain('table-column', c.attrs['table:style-name']), 'table-column')['style:column-width']);
                    for (let i = 0; i < Math.min(1000, Number(c.attrs['table:number-columns-repeated'] || 1)); i++) widths.push(w);
                }
            };
            columns(node);
            let bordered = false;
            const rows = (n, header) => {
                for (const c of kids(n)) {
                    if (c.name === 'table:table-header-rows') rows(c, true);
                    else if (c.name === 'table:table-rows' || c.name === 'table:table-row-group') rows(c, header);
                    if (c.name !== 'table:table-row') continue;
                    const cells = [];
                    for (const d of kids(c, 'table:table-cell')) {
                        const cell = { blocks: this.blocks(d, 0) }, p = this.properties(this.chain('table-cell', d.attrs['table:style-name']), 'table-cell'), a = d.attrs, fill = fromRgb(p['fo:background-color']);
                        for (const [k, to] of [['columns', 'colspan'], ['rows', 'rowspan']]) if (Number(a['table:number-' + k + '-spanned']) > 1) cell[to] = Number(a['table:number-' + k + '-spanned']);
                        if (fill) cell.fill = fill;
                        if (/^(middle|bottom)$/.test(p['style:vertical-align'] || '')) cell.valign = p['style:vertical-align'];
                        bordered = bordered || Object.keys(p).some((k) => /^fo:border/.test(k) && p[k] !== 'none');
                        for (let i = 0; i < Math.min(1000, Number(a['table:number-columns-repeated'] || 1)); i++) cells.push(cell);
                    }
                    for (let i = 0; i < Math.min(1000, Number(c.attrs['table:number-rows-repeated'] || 1)); i++) t.rows.push(header ? { header: true, cells } : { cells });
                }
            };
            rows(node, false);
            if (widths.length && widths.every((w) => w > 0)) t.widths = widths.map((w) => Math.round(w * 100) / 100);
            if (!bordered) t.border = false;
            const align = this.properties(this.chain('table', node.attrs['table:style-name']), 'table')['table:align'];
            if (align === 'center' || align === 'right') t.align = align;
            return t;
        }
        blocks(root, depth = 0, list) {
            const out = [], push = (b, quote) => {
                const last = out[out.length - 1];
                if (!quote) out.push(b);
                else if (last && last.type === 'quote') last.blocks.push(b);
                else out.push({ type: 'quote', blocks: [b] });
            };
            const main = root === this.main, fresh = new Set();  // sections begun by columns
            let past = false;                                    // columns ended before what comes now
            const begin = (columns) => {
                past = false;
                const s = { type: 'section', start: 'continuous', ...(columns ? { columns } : {}) };
                fresh.add(s);
                out.push(s);
            };
            const turn = (family, name) => {
                const to = main ? this.turned(family, name) : null;
                if (to && out.length) out.push(to);
                return !!to;
            };
            const walk = (node) => {
                for (const c of kids(node)) {
                    const a = c.attrs, columns = main && c.name === 'text:section' ? this.columnsOf(a['text:style-name']) : null;
                    if (columns) {
                        if (out.length) begin(columns);
                        else this.columns = columns;
                        walk(c);
                        past = true;
                        continue;
                    }
                    if (past && /^(text:(p|h|list|table-of-content)|table:table|draw:.*)$/.test(c.name)) begin(null);
                    if (c.name === 'text:p' || c.name === 'text:h') {
                        const look = this.look(a['text:style-name']), key = styleKey(look.name), runs = [], mark = this.inline(c, look.run, runs), boxes = this.boxes;
                        this.boxes = [];
                        if (!turn('paragraph', a['text:style-name']) && look.broken) out.push({ type: 'pageBreak' });
                        if (main && look.column) out.push({ type: 'columnBreak' });
                        const list = this.finished(runs), level = c.name === 'text:h' ? Math.min(6, Number(a['text:outline-level'] || 1)) : 0, code = key === 'codeblock', last = out[out.length - 1];
                        if (look.line && !list.length) {
                            out.push({ type: 'rule' });
                        } else if (code && list.every((r) => r.text !== undefined)) {
                            const text = list.map((r) => r.text).join('');
                            if (last && last.type === 'code' && last.open) last.text += '\n' + text;
                            else out.push({ type: 'code', text, open: true });
                        } else {
                            // LibreOffice calls every formula one of its own line.
                            if (list.length > 1) for (const r of list) if (r.math) delete r.display;
                            const b = { type: level ? 'heading' : 'paragraph', ...look.para, runs: list };
                            if (level) b.level = level;
                            if (mark.id) b.id = mark.id;
                            if (!level && !/^(normal|textbody|listparagraph|quote|quotations|header|footer|tablecontents|tableheading|footnotetext|heading[1-6]?|horizontalline)$/.test(key)) b.style = look.name;
                            if (list.length || !boxes.length || !this.boxed) push(b, key === 'quote');
                        }
                        for (const box of boxes) out.push(...this.boxOf(box));
                        if (look.after) out.push({ type: 'pageBreak' });
                    } else if (c.name === 'text:list') {
                        let first = c;
                        while (first && first.name !== 'text:p' && first.name !== 'text:h') first = kids(first)[0];
                        if (first) turn('paragraph', first.attrs['text:style-name']);
                        out.push(this.readList(c, depth, list));
                    } else if (c.name === 'table:table') {
                        const p = this.properties(this.chain('table', a['table:style-name']), 'table');
                        if (!turn('table', a['table:style-name']) && p['fo:break-before'] === 'page') out.push({ type: 'pageBreak' });
                        out.push(this.readTable(c));
                    } else if (c.name === 'text:table-of-content') {
                        const source = kid(c, 'text:table-of-content-source'), title = textOf(kid(kid(c, 'text:index-body'), 'text:index-title')).trim(), b = { type: 'toc', levels: Number((source || { attrs: {} }).attrs['text:outline-level'] || 3) };
                        if (title) b.title = title;
                        out.push(b);
                    } else if (/^draw:/.test(c.name)) {
                        const runs = [];
                        this.drawing(c, {}, runs);
                        if (runs.length) out.push({ type: 'paragraph', runs });
                        const boxes = this.boxes;
                        this.boxes = [];
                        for (const box of boxes) out.push(...this.boxOf(box));
                    } else if (/^text:(section|index-body|numbered-paragraph|.*-index|bibliography)$/.test(c.name)) {
                        walk(c);
                    }
                }
            };
            walk(root);
            for (const b of out) if (b.open) delete b.open;
            // A section whose first paragraph begins a page begins with it.
            for (let i = 0; i + 1 < out.length; i++) {
                const s = out[i], next = out[i + 1];
                if (!fresh.has(s) || (next.type !== 'pageBreak' && !(next.type === 'section' && next.page))) continue;
                s.start = 'page';
                if (next.page) s.page = next.page;
                out.splice(i + 1, 1);
            }
            return out;
        }
        read() {
            const body = this.body('text');
            if (!body) throw new Error('bro.doc.read: the file has no text');
            const masters = this.masters = kids(kid(this.styles, 'office:master-styles'), 'style:master-page'), main = masters.find((m) => m.attrs['style:name'] === 'Standard') || masters[0];
            this.main = body;
            this.page = this.pageFor(main);
            const out = { blocks: this.blocks(body), properties: this.meta(), page: {}, styles: {} }, threads = [...this.comments.values()].filter((c) => c.root);
            for (const c of threads) delete c.root;
            const usual = this.known.get('paragraph/Standard'), said = (n) => (kid(n, 'style:text-properties') || { attrs: {} }).attrs, language = languageIn({ ...said(this.defaults.get('paragraph')), ...said(usual && usual.node) });
            if (language) out.language = language;
            if (threads.length) out.comments = threads;
            if (this.columns) out.columns = this.columns;
            this.open.clear();
            this.scope = 'M:';
            const edge = (m, kind) => kid(m, 'style:' + kind) ? this.blocks(kid(m, 'style:' + kind)) : undefined;
            const began = kids(body).find((n) => n.name === 'text:p' || n.name === 'text:h' || n.name === 'text:list' || n.name === 'table:table'), at = began && this.known.get((began.name === 'table:table' ? 'table' : 'paragraph') + '/' + (began.attrs['text:style-name'] || began.attrs['table:style-name']));
            const first = at && masters.find((m) => m !== main && m.attrs['style:name'] === at.node.attrs['style:master-page-name']);
            for (const kind of ['header', 'footer']) {
                const usual = edge(main, kind), other = edge(main, kind + '-first') || (first ? edge(first, kind) || '' : undefined);
                if (usual) out[kind] = usual;
                if (other !== undefined) out[kind === 'header' ? 'firstHeader' : 'firstFooter'] = other;
            }
            this.scope = '';
            out.page = this.pageFor(main, out.header || out.firstHeader, out.footer || out.firstFooter);
            for (const [name, s] of this.used || []) {
                const chain = this.chain('paragraph', s.name);
                out.styles[name] = { ...clean(readPara(this.properties(chain, 'paragraph'))), ...clean(readText(this.properties(chain, 'text'))) };
            }
            const { blocks, ...more } = out;
            return office.documentOf(blocks, more);
        }
    }

    office.addFormat('doc', {
        ext: ['odt', 'ott'], is: (p) => /opendocument\.text/.test(p.mime), read: (p, options) => new TextReader(p.archive, options || {}).read(),
        write: (content, options) => new TextWriter(office.settled(content, options, ['math', 'check', 'ref', 'fields', 'comments', 'section', 'textbox', 'chart']), options).write(),
    });
})();
