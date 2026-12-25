// OpenDocument text (.odt) for bro.doc.

(function () {
    const office = globalThis.__bro_office;
    const Odf = office.Odf;
    const { esc, el, kids, kid, textOf } = office;
    const { pt, pts, rgb, fromRgb, encode, textAttrs, paraAttrs, readText, readPara, clean, any } = Odf;
    const { runsOf, blocksOf, styleKey, STYLES } = office.doc;

    // bro.doc's names of styles by the ones LibreOffice has for the same.
    const TITLES = {
        Standard: 'Normal', Quotations: 'Quote', 'Preformatted Text': 'Code Block', Footnote: 'footnote text', Header: 'header', Footer: 'footer', Caption: 'caption',
        'Contents 1': 'toc 1', 'Contents 2': 'toc 2', 'Contents 3': 'toc 3', 'Source Text': 'Code', 'Internet link': 'Hyperlink', 'Footnote anchor': 'footnote reference',
    };
    for (let i = 1; i <= 6; i++) TITLES['Heading ' + i] = 'heading ' + i;
    const ODF_NAMES = Object.fromEntries(Object.entries(TITLES).map(([k, v]) => [styleKey(v), k]));
    const BULLETS = ['\u2022', '\u25e6', '\u25aa'], NUMBERS = { 1: ['1', 'a', 'i'], a: ['a'], A: ['A'], i: ['i'], I: ['I'] };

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
            this.broken = false;  // a page break waits for the next paragraph
            this.first = '';      // the master page the first paragraph begins
        }
        id(name) {
            const s = this.named.get(styleKey(name));
            if (!s) throw new TypeError("doc: there is no style '" + name + "'; give it in options.styles");
            return s.id;
        }
        namedStyles() {
            return [...this.named.values()].map(({ title, id, look }) => {
                const level = /^Heading ([1-6])$/.exec(title), standard = title === 'Standard';
                const text = el('style:text-properties', textAttrs(look)), attrs = { 'style:name': id, 'style:display-name': title };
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
            const out = { attrs: this.first ? { 'style:master-page-name': this.first } : {}, props: this.broken && !this.first ? { 'fo:break-before': 'page' } : {} };
            this.broken = false;
            this.first = '';
            return out;
        }
        para(b, at, parent, outline) {
            const { attrs, props } = this.start(), own = { ...at.para, ...b }, all = { ...paraAttrs(own), ...(b.pageBreakBefore ? { 'fo:break-before': 'page' } : {}), ...props };
            const base = b.style ? this.id(b.style) : parent || at.style || 'Standard';
            const style = any(all) || any(attrs) ? this.auto('paragraph', el('style:paragraph-properties', all), { 'style:parent-style-name': base, ...attrs }) : base;
            const inner = (b.id ? el('text:bookmark', { 'text:name': encode(b.id) }) : '') + this.runs(runsOf(b.runs !== undefined ? b.runs : b.text), at.run, at.width);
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
                    case 'pageBreak': this.broken = true; return '';
                    case 'image': return this.para({ align: b.align, runs: [{ ...b, type: undefined, image: b.image !== undefined ? b.image : b.data }] }, at);
                    case 'toc': return this.toc(b, at);
                    default: throw new TypeError("doc: there is no block of type '" + b.type + "'; there are paragraph, heading, list, table, image, quote, code, rule, pageBreak and toc");
                }
            }).join('');
        }
        write() {
            const o = this.o, page = office.pageOf(o.page), width = page.w - page.left - page.right, blocks = blocksOf(this.content.blocks), at = { width, para: {}, run: {} };
            if (width < 36) throw new RangeError('doc: the margins leave no room for text');
            this.headings = blocks.filter((b) => b.type === 'heading');
            const first = o.firstHeader !== undefined || o.firstFooter !== undefined;
            if (first) this.first = 'First_20_Page';
            const body = this.blocks(blocks, at) + (this.broken || this.first ? this.para({ runs: [] }, at) : '');
            const edge = (kind, content) => content === undefined || content === '' ? '' : el('style:' + kind, {}, this.blocks(office.withFields(typeof content === 'string' && /<[a-z][^>]*>/i.test(content) ? globalThis.bro.doc.fromHTML(content, { base: o.base }) : blocksOf(content)), { ...at, style: this.id(kind) }));
            const [masters, masterStyles] = this.apart(() => {
                this.listIds = new Map();
                return el('style:master-page', { 'style:name': 'Standard', 'style:page-layout-name': 'Mpm1' }, edge('header', o.header) + edge('footer', o.footer))
                    + (first ? el('style:master-page', { 'style:name': 'First_20_Page', 'style:display-name': 'First Page', 'style:page-layout-name': 'Mpm1', 'style:next-style-name': 'Standard' }, edge('header', o.firstHeader) + edge('footer', o.firstFooter)) : '');
            });
            // Headers and footers stand inside the margins.
            const head = o.header || o.firstHeader ? Math.min(36, page.top / 2) : page.top, foot = o.footer || o.firstFooter ? Math.min(36, page.bottom / 2) : page.bottom;
            const zone = (kind, side, room) => room > 0 ? el('style:' + kind + '-style', {}, el('style:header-footer-properties', { 'fo:min-height': pt(room), ['fo:margin-' + side]: '0pt', 'style:dynamic-spacing': 'false' })) : '';
            const layout = el('style:page-layout', { 'style:name': 'Mpm1' }, el('style:page-layout-properties', {
                'fo:page-width': pt(page.w), 'fo:page-height': pt(page.h), 'style:print-orientation': page.w > page.h ? 'landscape' : 'portrait', 'fo:margin-top': pt(head), 'fo:margin-right': pt(page.right), 'fo:margin-bottom': pt(foot), 'fo:margin-left': pt(page.left),
            }) + zone('header', 'bottom', page.top - head) + zone('footer', 'top', page.bottom - foot));
            return this.finish('text', el('office:text', {}, body), o.properties, { styles: this.namedStyles(), masterStyles: [layout, ...masterStyles], master: masters });
        }
    }

    // ---- reading ---------------------------------------------------------------------------------

    class TextReader extends Odf.Reader {
        // A paragraph's style: the name of the first that is not automatic, and what the automatic ones add.
        look(name) {
            const chain = this.chain('paragraph', name), own = chain.filter((s) => s.auto), named = chain.filter((s) => !s.auto).pop(), para = this.properties(own, 'paragraph');
            const title = named ? named.title : 'Standard', bdoc = TITLES[title] || title;
            if (named) (this.used = this.used || new Map()).set(bdoc, named);
            return { name: bdoc, para: clean(readPara(para)), run: clean(readText(this.properties(own, 'text'))), broken: para['fo:break-before'] === 'page', after: para['fo:break-after'] === 'page', line: !!named && title === 'Horizontal Line' };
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
            const walk = (node) => {
                for (const c of kids(node)) {
                    const a = c.attrs;
                    if (c.name === 'text:p' || c.name === 'text:h') {
                        const look = this.look(a['text:style-name']), key = styleKey(look.name), runs = [], mark = this.inline(c, look.run, runs), boxes = this.boxes;
                        this.boxes = [];
                        if (look.broken) out.push({ type: 'pageBreak' });
                        const list = this.finished(runs), level = c.name === 'text:h' ? Math.min(6, Number(a['text:outline-level'] || 1)) : 0, code = key === 'codeblock', last = out[out.length - 1];
                        if (look.line && !list.length) {
                            out.push({ type: 'rule' });
                        } else if (code && list.every((r) => r.text !== undefined)) {
                            const text = list.map((r) => r.text).join('');
                            if (last && last.type === 'code' && last.open) last.text += '\n' + text;
                            else out.push({ type: 'code', text, open: true });
                        } else {
                            const b = { type: level ? 'heading' : 'paragraph', ...look.para, runs: list };
                            if (level) b.level = level;
                            if (mark.id) b.id = mark.id;
                            if (!level && !/^(normal|textbody|listparagraph|quote|quotations|header|footer|tablecontents|tableheading|footnotetext|heading[1-6]?|horizontalline)$/.test(key)) b.style = look.name;
                            push(b, key === 'quote');
                        }
                        for (const box of boxes) out.push(...this.blocks(box));
                        if (look.after) out.push({ type: 'pageBreak' });
                    } else if (c.name === 'text:list') {
                        out.push(this.readList(c, depth, list));
                    } else if (c.name === 'table:table') {
                        const p = this.properties(this.chain('table', a['table:style-name']), 'table');
                        if (p['fo:break-before'] === 'page') out.push({ type: 'pageBreak' });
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
                        for (const box of boxes) out.push(...this.blocks(box));
                    } else if (/^text:(section|index-body|numbered-paragraph|.*-index|bibliography)$/.test(c.name)) {
                        walk(c);
                    }
                }
            };
            walk(root);
            for (const b of out) if (b.open) delete b.open;
            return out;
        }
        read() {
            const body = this.body('text');
            if (!body) throw new Error('bro.doc.read: the file has no text');
            const out = { blocks: this.blocks(body), properties: this.meta(), page: {}, styles: {} };
            const masters = kids(kid(this.styles, 'office:master-styles'), 'style:master-page'), main = masters.find((m) => m.attrs['style:name'] === 'Standard') || masters[0];
            const layouts = kids(kid(this.styles, 'office:automatic-styles'), 'style:page-layout'), layout = main && layouts.find((l) => l.attrs['style:name'] === main.attrs['style:page-layout-name']), p = (kid(layout, 'style:page-layout-properties') || { attrs: {} }).attrs;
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
            if (pts(p['fo:page-width'])) {
                const zone = (kind, side) => {
                    const z = (kid(kid(layout, 'style:' + kind + '-style'), 'style:header-footer-properties') || { attrs: {} }).attrs;
                    return out[kind] || out[kind === 'header' ? 'firstHeader' : 'firstFooter'] ? (pts(z['fo:min-height'] || z['svg:height']) || 0) + (pts(z['fo:margin-' + side]) || 0) : 0;
                };
                const m = (side) => pts(p['fo:margin-' + side] || p['fo:margin']) || 0, round = (v) => Math.round(v * 100) / 100;
                out.page = { size: [round(pts(p['fo:page-width'])), round(pts(p['fo:page-height']))], margin: { top: round(m('top') + zone('header', 'bottom')), right: round(m('right')), bottom: round(m('bottom') + zone('footer', 'top')), left: round(m('left')) } };
                out.page.landscape = out.page.size[0] > out.page.size[1];
            }
            for (const [name, s] of this.used || []) {
                const chain = this.chain('paragraph', s.name);
                out.styles[name] = { ...clean(readPara(this.properties(chain, 'paragraph'))), ...clean(readText(this.properties(chain, 'text'))) };
            }
            const { blocks, ...more } = out;
            return office.documentOf(blocks, more);
        }
    }

    office.addFormat('doc', {
        ext: ['odt', 'ott'], is: (p) => /opendocument\.text/.test(p.mime), read: (p) => new TextReader(p.archive).read(),
        write: (content, options) => new TextWriter(office.settled(content, options), options).write(),
    });
})();
