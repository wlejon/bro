// OpenDocument presentations (.odp) for bro.slides.

(function () {
    const office = globalThis.__bro_office;
    const Odf = office.Odf;
    const { el, kids, kid, textOf } = office;
    const { rgb, fromRgb, pt, pts, paraAttrs, textAttrs, readText, readPara, clean, any } = Odf;
    const { Slides, inches, listOf, runsOf, wrap, has } = office.slides;

    const len = (v) => Math.round(v * 10000) / 10000 + 'in';
    const place = (v) => v === undefined ? undefined : Math.round(pts(v) / 72 * 1000) / 1000;

    // The shapes: OpenDocument's name, and the outline on a square of 21600.
    const polygon = (...p) => 'M ' + p[0] + ' L ' + p.slice(1).join(' ') + ' Z N';
    const round = (n, turn, inner) => polygon(...Array.from({ length: inner ? n * 2 : n }, (_, i) => {
        const a = (inner ? i / 2 : i) * 2 * Math.PI / n + turn, r = inner && i % 2 ? 10800 * inner : 10800;
        return Math.round(10800 + r * Math.sin(a)) + ' ' + Math.round(10800 - r * Math.cos(a));
    }));
    const DISC = 'U 10800 10800 10800 10800 0 360 Z N';
    const SHAPES = {
        rect: ['rectangle', polygon('0 0', '21600 0', '21600 21600', '0 21600')], roundRect: ['round-rectangle', 'M 3600 0 X 0 3600 L 0 18000 Y 3600 21600 L 18000 21600 X 21600 18000 L 21600 3600 Y 18000 0 Z N'], ellipse: ['ellipse', DISC],
        triangle: ['isosceles-triangle', polygon('10800 0', '21600 21600', '0 21600')], rightTriangle: ['right-triangle', polygon('0 0', '21600 21600', '0 21600')], diamond: ['diamond', polygon('10800 0', '21600 10800', '10800 21600', '0 10800')],
        pentagon: ['pentagon', round(5, 0)], hexagon: ['hexagon', polygon('5400 0', '16200 0', '21600 10800', '16200 21600', '5400 21600', '0 10800')], octagon: ['octagon', polygon('6326 0', '15274 0', '21600 6326', '21600 15274', '15274 21600', '6326 21600', '0 15274', '0 6326')],
        star: ['star5', round(5, 0, 0.382)], arrow: ['right-arrow', polygon('0 5400', '16200 5400', '16200 0', '21600 10800', '16200 21600', '16200 16200', '0 16200')], leftArrow: ['left-arrow', polygon('21600 5400', '5400 5400', '5400 0', '0 10800', '5400 21600', '5400 16200', '21600 16200')],
        upArrow: ['up-arrow', polygon('5400 21600', '5400 5400', '0 5400', '10800 0', '21600 5400', '16200 5400', '16200 21600')], downArrow: ['down-arrow', polygon('5400 0', '5400 16200', '0 16200', '10800 21600', '21600 16200', '16200 16200', '16200 0')],
        doubleArrow: ['left-right-arrow', polygon('0 10800', '4300 0', '4300 5400', '17300 5400', '17300 0', '21600 10800', '17300 21600', '17300 16200', '4300 16200', '4300 21600')],
        chevron: ['chevron', polygon('0 0', '16200 0', '21600 10800', '16200 21600', '0 21600', '5400 10800')], process: ['pentagon-right', polygon('0 0', '16200 0', '21600 10800', '16200 21600', '0 21600')],
        cloud: ['cloud', 'M 5400 18000 C 1800 18600 0 15600 1500 13200 C -600 11400 300 8000 3000 7600 C 2600 3800 6400 1800 8800 3800 C 10600 600 14600 900 15400 3800 C 18400 3000 20600 5800 19400 8400 C 22400 10200 21800 14600 18600 14800 C 18400 18200 14400 19600 12400 17400 C 10800 20400 6600 20600 5400 18000 Z N'],
        heart: ['heart', 'M 10800 21600 C 3600 15600 0 11400 0 6200 C 0 2600 2400 0 5400 0 C 8000 0 10000 1600 10800 4000 C 11600 1600 13600 0 16200 0 C 19200 0 21600 2600 21600 6200 C 21600 11400 18000 15600 10800 21600 Z N'],
        callout: ['round-rectangular-callout', 'M 3600 0 X 0 3600 L 0 14400 Y 3600 18000 L 4800 18000 6300 21600 9000 18000 18000 18000 X 21600 14400 L 21600 3600 Y 18000 0 Z N'],
        cylinder: ['can', 'M 0 2700 C 0 -900 21600 -900 21600 2700 L 21600 18900 C 21600 22500 0 22500 0 18900 Z N M 0 2700 C 0 6300 21600 6300 21600 2700 F N'],
        plus: ['cross', polygon('7200 0', '14400 0', '14400 7200', '21600 7200', '21600 14400', '14400 14400', '14400 21600', '7200 21600', '7200 14400', '0 14400', '0 7200', '7200 7200')],
        parallelogram: ['parallelogram', polygon('5400 0', '21600 0', '16200 21600', '0 21600')], trapezoid: ['trapezoid', polygon('5400 0', '16200 0', '21600 21600', '0 21600')], donut: ['ring', 'U 10800 10800 10800 10800 0 360 Z U 10800 10800 5400 5400 0 360 Z N'],
    };
    SHAPES.circle = SHAPES.ellipse;
    const KINDS = Object.fromEntries(Object.entries(SHAPES).reverse().map(([k, [type]]) => [type, k]));
    const LOOKS = ['size', 'bold', 'italic', 'underline', 'strike', 'color', 'font', 'align', 'bullet', 'line', 'before', 'after'];
    const pick = (o, keys = LOOKS) => Object.fromEntries(keys.filter((k) => o[k] !== undefined).map((k) => [k, o[k]]));

    // ---- writing ---------------------------------------------------------------------------

    class PageWriter extends Odf.Writer {
        constructor(slides, options) {
            super();
            const size = new Slides(options);  // which checks the options too
            Object.assign(this, { slides, options, w: size.w, h: size.h, font: size.font, listIds: new Map(), fills: [] });
        }
        listStyle(bullet) {
            const key = String(bullet);
            if (this.listIds.has(key)) return this.listIds.get(key);
            const name = 'L' + (this.listIds.size + 1);
            this.listIds.set(key, name);
            this.list.push(el('text:list-style', { 'style:name': name }, Array.from({ length: 10 }, (_, i) => {
                const room = el('style:list-level-properties', { 'text:space-before': len(0.3 * i), 'text:min-label-width': '0.3in' });
                return bullet === 'number' ? el('text:list-level-style-number', { 'text:level': i + 1, 'style:num-suffix': '.', 'style:num-format': '1' }, room) : el('text:list-level-style-bullet', { 'text:level': i + 1, 'text:bullet-char': typeof bullet === 'string' ? bullet : '\u2022' }, room);
            })));
            return name;
        }
        paragraphs(content, base) {
            let numbered = -1;
            return listOf(content).map((p) => {
                const q = { ...base, ...p }, level = Math.max(0, Math.min(8, q.level || 0)), props = paraAttrs(pick(q, ['align', 'line', 'before', 'after']));
                const runs = runsOf(p).map((r) => ({ ...pick(p), ...r, text: r.text === undefined || r.text === null ? '' : String(r.text) }));
                const look = textAttrs(pick(base));
                const one = el('text:p', { 'text:style-name': any(props) || any(look) ? this.auto('paragraph', el('style:paragraph-properties', props) + el('style:text-properties', look)) : undefined }, this.runs(runs));
                if (!q.bullet) {
                    numbered = -1;
                    return one;
                }
                const again = q.bullet === 'number' && numbered === level;
                numbered = q.bullet === 'number' ? level : -1;
                let xml = one;
                for (let i = level; i >= 0; i--) xml = el('text:list', i ? {} : { 'text:style-name': this.listStyle(q.bullet), 'text:continue-numbering': again ? 'true' : undefined }, '<text:list-item>' + xml + '</text:list-item>');
                return xml;
            }).join('');
        }
        stroke(l) {
            const o = !l ? null : typeof l === 'string' ? { color: l } : l;
            if (!o) return { 'draw:stroke': 'none' };
            const dash = o.dash && o.dash !== 'solid';
            return { 'draw:stroke': dash ? 'dash' : 'solid', 'draw:stroke-dash': dash ? (/dot/i.test(o.dash) ? 'Dots' : 'Dashes') : undefined, 'svg:stroke-width': pt(o.width === undefined ? 1 : o.width), 'svg:stroke-color': rgb(o.color || '#000000'), 'draw:marker-start': o.start ? 'Arrow' : undefined, 'draw:marker-start-width': o.start ? '0.12in' : undefined, 'draw:marker-end': o.end ? 'Arrow' : undefined, 'draw:marker-end-width': o.end ? '0.12in' : undefined };
        }
        look(o, base = {}) {
            const pad = o.padding === undefined ? base.padding : inches(o.padding, 'padding'), valign = o.valign || base.valign || 'top';
            if (!/^(top|middle|bottom)$/.test(valign)) throw new TypeError("slides: valign is top, middle or bottom, not '" + valign + "'");
            const side = pad === undefined ? undefined : len(pad);
            return this.auto('graphic', el('style:graphic-properties', {
                ...(o.fill ? { 'draw:fill': 'solid', 'draw:fill-color': rgb(o.fill) } : { 'draw:fill': 'none' }), ...this.stroke(o.line), 'draw:textarea-vertical-align': valign, 'draw:auto-grow-height': 'false', 'fo:wrap-option': 'wrap',
                'fo:padding-top': side, 'fo:padding-bottom': side, 'fo:padding-left': side, 'fo:padding-right': side, ...base.more,
            }));
        }
        // Where a box is; one that is turned says so by a transform.
        box(b) {
            const size = { 'svg:width': len(b.w), 'svg:height': len(b.h) };
            if (!b.rotate) return { ...size, 'svg:x': len(b.x), 'svg:y': len(b.y) };
            const a = b.rotate * Math.PI / 180, x = b.x + b.w / 2 - b.w / 2 * Math.cos(a) + b.h / 2 * Math.sin(a), y = b.y + b.h / 2 - b.w / 2 * Math.sin(a) - b.h / 2 * Math.cos(a);
            return { ...size, 'draw:transform': 'rotate (' + (-a).toFixed(6) + ') translate (' + len(x) + ' ' + len(y) + ')' };
        }
        at(o, w, h) { return Slides.prototype.place.call(this, o, w, h); }
        textBox(o, b, base, kind) {
            const given = wrap(o);
            return el('draw:frame', { 'draw:style-name': this.look(given, base), 'draw:layer': 'layout', 'presentation:class': kind, 'presentation:user-transformed': kind ? 'true' : undefined, ...this.box(b) }, el('draw:text-box', {}, this.paragraphs(given.text, { ...base.text, ...pick(given) })));
        }
        table(o) {
            const rows = o.table.map((r) => Array.isArray(r) ? r : r.cells), grid = office.gridOf(rows);
            if (!grid.length || !grid[0].length) throw new TypeError('slides: a table needs rows with cells');
            const b = this.at(o, this.w - 1.4, 0.4 * rows.length), widths = office.widthsOf((o.widths || []).map((w) => inches(w, 'a width') * 72), grid[0].length, b.w * 72), header = o.header !== false, line = '0.75pt solid ' + rgb(o.lineColor || '#BFBFBF');
            const high = this.auto('table-row', el('style:table-row-properties', { 'style:row-height': len(b.h / rows.length) }));
            const xml = grid.map((g, r) => el('table:table-row', { 'table:style-name': high }, g.map((p) => {
                if (p.cover) return '<table:covered-table-cell/>';
                const v = p.cell && typeof p.cell === 'object' && !Array.isArray(p.cell) ? p.cell : { text: p.cell }, head = header && r === 0, fill = v.fill || (head ? o.headerFill || '#4472C4' : o.banded && r % 2 === 0 ? '#F2F2F2' : null);
                const style = this.auto('table-cell', el('loext:graphic-properties', { 'draw:fill': fill ? 'solid' : 'none', 'draw:fill-color': fill ? rgb(fill) : undefined, 'draw:textarea-vertical-align': v.valign || 'middle' })
                    + el('style:table-cell-properties', { 'fo:background-color': fill ? rgb(fill) : undefined, 'fo:border': line, 'style:vertical-align': v.valign || 'middle' }) + el('style:paragraph-properties', { 'fo:border': line }));
                const look = { size: o.size || 14, color: head ? '#FFFFFF' : o.color || '#000000', ...(head ? { bold: true } : {}), ...(o.align ? { align: o.align } : {}), ...pick(v, ['size', 'bold', 'italic', 'color', 'font', 'align']) };
                return el('table:table-cell', { 'table:style-name': style, 'table:number-columns-spanned': p.across > 1 ? p.across : undefined, 'table:number-rows-spanned': p.down > 1 ? p.down : undefined }, this.paragraphs(v.runs ? { runs: v.runs } : v.text === undefined || v.text === null ? '' : typeof v.text === 'object' ? v.text : String(v.text), look));
            })));
            return el('draw:frame', { 'draw:layer': 'layout', ...this.box({ ...b, w: widths.reduce((s, w) => s + w, 0) / 72 }) }, el('table:table', { 'table:use-first-row-styles': header ? 'true' : undefined }, [...widths.map((w) => el('table:table-column', { 'table:style-name': this.auto('table-column', el('style:table-column-properties', { 'style:column-width': pt(w) })) })), ...xml]));
        }
        image(o) {
            const m = this.picture(o.image, 'slides'), ratio = m.height / m.width, w = o.w !== undefined ? inches(o.w, 'w') : o.h !== undefined ? inches(o.h, 'h') / ratio : Math.min(m.width / 96, this.w), b = this.at(o, w, w * ratio), have = b.h / b.w;
            let clip;
            if (o.fit === 'cover') {
                const wide = m.width / 96, high = m.height / 96, cut = have > ratio ? wide * (1 - ratio / have) / 2 : high * (1 - have / ratio) / 2;
                clip = have > ratio ? 'rect(0in, ' + len(cut) + ', 0in, ' + len(cut) + ')' : 'rect(' + len(cut) + ', 0in, ' + len(cut) + ', 0in)';
            } else if (o.fit === 'contain') {
                const nw = have > ratio ? b.w : b.h / ratio, nh = have > ratio ? b.w * ratio : b.h;
                Object.assign(b, { x: b.x + (b.w - nw) / 2, y: b.y + (b.h - nh) / 2, w: nw, h: nh });
            }
            return this.frame({ 'draw:style-name': this.look({ line: o.line }, { more: { 'fo:clip': clip } }), 'draw:layer': 'layout', ...this.box(b) }, m, o.alt);
        }
        item(o) {
            if (typeof o === 'string') return this.textBox(o, { x: 0.7, y: 0.7, w: this.w - 1.4, h: 1 }, { text: { size: 18 } });
            if (!o || typeof o !== 'object') throw new TypeError('slides: an item is an object');
            if (o.table) return this.table(o);
            if (o.chart) {
                const b = this.at(o, this.w - 1.4, this.h - 2.3);
                return Odf.chartFrame(this, { 'draw:layer': 'layout', ...this.box({ ...b, rotate: undefined }) }, Odf.chartXml(Odf.chartOf(o.chart), b.w * 72, b.h * 72, () => null, o), o.alt);
            }
            if (o.image !== undefined) return this.image(o);
            if ((o.shape && o.shape !== 'line') && !(o.shape in SHAPES)) throw new TypeError("slides: there is no shape '" + o.shape + "'; there are " + Object.keys(office.slides.SHAPES).join(', '));
            if (o.shape && o.shape !== 'line') {
                const [type, path] = SHAPES[o.shape], none = o.fill === null || o.fill === false, base = { size: 18, align: 'center', color: none ? '#000000' : '#FFFFFF' };
                return el('draw:custom-shape', { 'draw:style-name': this.look({ ...o, fill: none ? null : o.fill || '#4472C4' }, { valign: 'middle' }), 'draw:layer': 'layout', ...this.box(this.at(o, 2, 2)) }, [
                    o.text !== undefined ? this.paragraphs(o.text, { ...base, ...pick(o) }) : '', el('draw:enhanced-geometry', { 'svg:viewBox': '0 0 21600 21600', 'draw:type': type, 'draw:enhanced-path': path }),
                ]);
            }
            if (o.shape === 'line' || o.x2 !== undefined || o.y2 !== undefined) {
                const x = inches(o.x || 0, 'x'), y = inches(o.y || 0, 'y'), x2 = o.shape ? x + inches(o.w || 0, 'w') : o.x2 === undefined ? x : inches(o.x2, 'x2'), y2 = o.shape ? y + inches(o.h || 0, 'h') : o.y2 === undefined ? y : inches(o.y2, 'y2');
                const line = { color: o.color || (typeof o.line === 'string' ? o.line : '#404040'), width: o.width, dash: o.dash, start: o.start, end: o.end, ...(o.line && typeof o.line === 'object' ? o.line : {}) };
                return el('draw:line', { 'draw:style-name': this.look({ line }), 'draw:layer': 'layout', 'svg:x1': len(x), 'svg:y1': len(y), 'svg:x2': len(x2), 'svg:y2': len(y2) });
            }
            if (o.text !== undefined) return this.textBox(o, this.at(o, 4, 1), { text: { size: 18 } });
            throw new TypeError('slides: an item has text, an image, a shape, a table, or x2 and y2 (a line)');
        }
        page(s, i) {
            const m = Math.min(0.7, this.w / 12), own = (o, b) => ({ ...b, ...Object.fromEntries(['x', 'y', 'w', 'h'].filter((k) => o[k] !== undefined).map((k) => [k, inches(o[k], k)])), rotate: o.rotate }), color = s.color || this.options.color, tint = color ? { color } : {};
            const titleFont = this.options.titleFont ? { font: this.options.titleFont } : {}, opening = has(s.subtitle), w = this.w, h = this.h, out = [];
            if (opening && has(s.content)) throw new TypeError('slides: a slide has a subtitle or content, not both');
            if (has(s.title)) out.push(this.textBox(s.title, own(wrap(s.title), opening ? { x: w / 8, y: h * 0.25, w: w * 0.75, h: h * 0.27 } : { x: m, y: 0.4, w: w - 2 * m, h: 1.1 }), { valign: opening ? 'bottom' : 'middle', text: { size: opening ? 54 : 40, ...(opening ? { align: 'center' } : {}), ...titleFont, ...tint } }, 'title'));
            if (opening) out.push(this.textBox(s.subtitle, own(wrap(s.subtitle), { x: w / 8, y: h * 0.55, w: w * 0.75, h: h * 0.2 }), { text: { size: 24, align: 'center', ...tint } }, 'subtitle'));
            if (has(s.content)) {
                const o = wrap(s.content), list = listOf(o.text).map((p) => ({ bullet: true, before: p.level ? 5 : 10, size: [28, 24, 20, 18][p.level || 0] || 18, ...p }));
                out.push(this.textBox({ ...o, text: list }, own(o, { x: m, y: 1.7, w: w - 2 * m, h: h - 2.3 }), { text: tint }, 'outline'));
            }
            for (const o of s.items || []) out.push(this.item(o));
            let fill = {};
            if (has(s.background)) {
                if (typeof s.background === 'string' && office.color(s.background)) fill = { 'draw:fill': 'solid', 'draw:fill-color': rgb(s.background) };
                else {
                    const p = this.picture(s.background, 'slides'), name = 'Background' + (this.fills.length + 1);
                    this.fills.push(el('draw:fill-image', { 'draw:name': name, 'xlink:href': p.name, 'xlink:type': 'simple', 'xlink:show': 'embed', 'xlink:actuate': 'onLoad' }));
                    fill = { 'draw:fill': 'bitmap', 'draw:fill-image-name': name, 'style:repeat': 'stretch' };
                }
            }
            const style = this.auto('drawing-page', el('style:drawing-page-properties', { ...fill, 'draw:background-size': 'border', 'presentation:background-visible': 'true', 'presentation:background-objects-visible': 'true', 'presentation:visibility': s.hidden ? 'hidden' : undefined }));
            const notes = has(s.notes) && s.notes !== '' ? el('presentation:notes', {}, el('draw:page-thumbnail', { 'draw:layer': 'layout', 'draw:page-number': i + 1, 'presentation:class': 'page', 'svg:x': '1in', 'svg:y': '0.8in', 'svg:width': '5.5in', 'svg:height': len(5.5 * h / w) })
                + this.textBox(s.notes, { x: 0.75, y: 5, w: 6, h: 5 }, { text: { size: 12 } }, 'notes')) : '';
            return el('draw:page', { 'draw:name': 'page' + (i + 1), 'draw:style-name': style, 'draw:master-page-name': 'Default' }, out.join('') + notes);
        }
        write() {
            const pages = this.slides.map((s, i) => this.page(s, i));
            const layout = (name, w, h, m) => el('style:page-layout', { 'style:name': name }, el('style:page-layout-properties', { 'fo:page-width': len(w), 'fo:page-height': len(h), 'fo:margin': m, 'style:print-orientation': w > h ? 'landscape' : 'portrait' }));
            return this.finish('presentation', el('office:presentation', {}, pages), this.options.properties, {
                styles: ['<draw:marker draw:name="Arrow" svg:viewBox="0 0 20 30" svg:d="M10 0l-10 30h20z"/><draw:stroke-dash draw:name="Dashes" draw:style="rect" draw:dots1="1" draw:dots1-length="400%" draw:distance="300%"/><draw:stroke-dash draw:name="Dots" draw:style="rect" draw:dots1="1" draw:dots1-length="100%" draw:distance="100%"/>',
                    ...this.fills, el('style:default-style', { 'style:family': 'graphic' }, el('style:text-properties', textAttrs({ font: this.font, size: 18 })))],
                masterStyles: layout('PM1', this.w, this.h, '0in') + layout('PM0', 7.5, 11, '0in') + '<style:style style:name="Mdp1" style:family="drawing-page"><style:drawing-page-properties draw:background-size="border" draw:fill="none"/></style:style>',
                master: '<draw:layer-set><draw:layer draw:name="layout"/><draw:layer draw:name="background"/><draw:layer draw:name="backgroundobjects"/><draw:layer draw:name="controls"/><draw:layer draw:name="measurelines"/></draw:layer-set><style:master-page style:name="Default" style:page-layout-name="PM1" draw:style-name="Mdp1"/>',
            });
        }
    }

    // ---- reading -----------------------------------------------------------------------------

    class PageReader extends Odf.Reader {
        // A box's paragraphs. `plain`: an outline, whose bullets are its usual ones.
        paragraphs(node, plain) {
            const out = [];
            const walk = (n, depth, style) => {
                for (const c of kids(n)) {
                    if (c.name === 'text:p' || c.name === 'text:h') {
                        const own = this.chain('paragraph', c.attrs['text:style-name']).filter((s) => s.auto), runs = [], p = { runs };
                        this.inline(c, clean(readText(this.properties(own, 'text'))), runs);
                        p.runs = this.finished(runs);
                        const look = clean(readPara(this.properties(own, 'paragraph')));
                        for (const k of ['align', 'line', 'before', 'after']) if (look[k] !== undefined) p[k] = look[k];
                        if (depth > 1) p.level = Math.min(8, depth - 1);
                        const level = depth && kids(style).find((x) => x.attrs['text:level'] === String(depth));
                        if (level && level.name === 'text:list-level-style-number' && level.attrs['style:num-format']) p.bullet = 'number';
                        else if (level && level.name === 'text:list-level-style-bullet' && !plain) p.bullet = level.attrs['text:bullet-char'] || true;
                        out.push(p);
                    } else if (c.name === 'text:list') {
                        walk(c, depth + 1, this.lists.get(this.scope + c.attrs['text:style-name']) || this.lists.get(c.attrs['text:style-name']) || style);
                    } else if (c.name === 'text:list-item' || c.name === 'text:list-header') {
                        walk(c, depth, style);
                    }
                }
            };
            walk(node, 0, null);
            return out;
        }
        spot(a) {
            const w = place(a['svg:width']), h = place(a['svg:height']), t = a['draw:transform'] || '', move = /translate\s*\(\s*([-\d.]+\w*)[\s,]+([-\d.]+\w*)\s*\)/.exec(t), turn = /rotate\s*\(\s*(-?[\d.e-]+)\s*\)/.exec(t), out = {};
            let x = place(a['svg:x']) || 0, y = place(a['svg:y']) || 0;
            if (move) {
                [x, y] = [place(move[1]) || 0, place(move[2]) || 0];
                const r = turn ? -Number(turn[1]) : 0;
                if (Math.abs(r) > 1e-4) {
                    x += (w || 0) / 2 * Math.cos(r) - (h || 0) / 2 * Math.sin(r) - (w || 0) / 2;
                    y += (w || 0) / 2 * Math.sin(r) + (h || 0) / 2 * Math.cos(r) - (h || 0) / 2;
                    out.rotate = Math.round(r * 18000 / Math.PI) / 100;
                }
            }
            const near = (v) => Math.round(v * 1000) / 1000;
            return { x: near(x), y: near(y), ...(w === undefined ? {} : { w }), ...(h === undefined ? {} : { h }), ...out };
        }
        look(n) {
            const chain = n.attrs['draw:style-name'] !== undefined ? this.chain('graphic', n.attrs['draw:style-name']) : this.chain('presentation', n.attrs['presentation:style-name']), g = this.properties(chain, 'graphic'), out = {};
            if (g['draw:fill'] === 'solid' && fromRgb(g['draw:fill-color'])) out.fill = fromRgb(g['draw:fill-color']);
            if (g['draw:stroke'] && g['draw:stroke'] !== 'none') out.line = { color: fromRgb(g['svg:stroke-color']) || '#000000', width: Math.round((pts(g['svg:stroke-width']) || 1) * 100) / 100, ...(g['draw:stroke'] === 'dash' ? { dash: /dot/i.test(g['draw:stroke-dash'] || '') ? 'dot' : 'dash' } : {}) };
            if (g['draw:marker-start']) out.start = true;
            if (g['draw:marker-end']) out.end = true;
            if (/^(middle|bottom)$/.test(g['draw:textarea-vertical-align'] || '')) out.valign = g['draw:textarea-vertical-align'];
            return out;
        }
        slide(node) {
            const s = { items: [] }, plain = (list) => list.map((p) => p.runs.map((r) => r.text || '').join('')).join('\n');
            const page = this.properties(this.chain('drawing-page', node.attrs['draw:style-name']), 'drawing-page');
            if (page['presentation:visibility'] === 'hidden') s.hidden = true;
            if (page['draw:fill'] === 'solid' && fromRgb(page['draw:fill-color'])) s.background = fromRgb(page['draw:fill-color']);
            else if (page['draw:fill'] === 'bitmap') {
                const at = kids(kid(this.styles, 'office:styles'), 'draw:fill-image').find((n) => n.attrs['draw:name'] === page['draw:fill-image-name']), name = at && at.attrs['xlink:href'];
                if (name && this.archive.has(name)) s.background = this.archive.read(name);
            }
            const walk = (n) => {
                for (const c of kids(n)) {
                    const a = c.attrs, kind = a['presentation:class'];
                    if (c.name === 'draw:g' || c.name === 'draw:a') walk(c);
                    else if (c.name === 'presentation:notes') {
                        const text = kids(c, 'draw:frame').filter((f) => f.attrs['presentation:class'] === 'notes' && f.attrs['presentation:placeholder'] !== 'true').map((f) => plain(this.paragraphs(kid(f, 'draw:text-box')))).join('\n');
                        if (text) s.notes = text;
                    } else if (c.name === 'draw:frame') {
                        const box = kid(c, 'draw:text-box'), table = kid(c, 'table:table');
                        if (a['presentation:placeholder'] === 'true' || /^(header|footer|date-time|page-number)$/.test(kind || '')) continue;
                        if (table) s.items.push(this.table(c, table));
                        else if (box) {
                            const outline = kind === 'outline' && s.content === undefined, list = this.paragraphs(box, outline), text = plain(list);
                            if (!text) continue;
                            if (kind === 'title' && s.title === undefined) s.title = text;
                            else if (kind === 'subtitle' && s.subtitle === undefined && s.content === undefined) s.subtitle = text;
                            else if (outline && s.subtitle === undefined) s.content = list;
                            else s.items.push({ ...this.spot(a), ...this.look(c), text: list });
                        } else {
                            const object = Odf.objectOf(this.archive, c), read = object && Odf.readChart(object), chart = read && Odf.valuesOf(read), bytes = chart ? null : this.image(c), alt = textOf(kid(c, 'svg:desc')) || textOf(kid(c, 'svg:title'));
                            if (chart) s.items.push({ chart, ...this.spot(a), ...(alt ? { alt } : {}) });
                            else if (bytes) s.items.push({ image: bytes, ...this.spot(a), ...(alt ? { alt } : {}) });
                        }
                    } else if (/^draw:(custom-shape|rect|ellipse|circle)$/.test(c.name)) {
                        const type = (kid(c, 'draw:enhanced-geometry') || { attrs: {} }).attrs['draw:type'] || '', list = this.paragraphs(c), item = { ...this.spot(a), ...this.look(c) };
                        if (!item.fill) item.fill = null;
                        item.shape = c.name === 'draw:custom-shape' ? KINDS[type.replace(/^(ooxml|mso-spt\d*)-?/, '')] || (office.slides.SHAPES[type.slice(6)] ? type.slice(6) : 'rect') : c.name === 'draw:rect' ? 'rect' : 'ellipse';
                        if (plain(list)) item.text = list;
                        s.items.push(item);
                    } else if (c.name === 'draw:line' || c.name === 'draw:connector') {
                        const { line = {}, start, end } = this.look(c), item = { x: place(a['svg:x1']) || 0, y: place(a['svg:y1']) || 0, x2: place(a['svg:x2']) || 0, y2: place(a['svg:y2']) || 0, ...line };
                        s.items.push({ ...item, ...(start ? { start } : {}), ...(end ? { end } : {}) });
                    }
                }
            };
            walk(node);
            return s;
        }
        table(frame, node) {
            const widths = [], rows = [];
            for (const c of kids(node, 'table:table-column')) for (let i = 0; i < Math.min(1000, Number(c.attrs['table:number-columns-repeated'] || 1)); i++) widths.push(place(this.properties(this.chain('table-column', c.attrs['table:style-name']), 'table-column')['style:column-width']));
            const walk = (n) => {
                for (const r of kids(n)) {
                    if (r.name === 'table:table-header-rows' || r.name === 'table:table-rows') walk(r);
                    if (r.name !== 'table:table-row') continue;
                    rows.push(kids(r, 'table:table-cell').map((d) => {
                        const chain = this.chain('table-cell', d.attrs['table:style-name']), g = { ...this.properties(chain, 'graphic'), ...Object.assign({}, ...chain.map((s) => (kid(s.node, 'loext:graphic-properties') || { attrs: {} }).attrs)) }, p = this.properties(chain, 'table-cell');
                        const cell = { text: this.paragraphs(d).map((x) => x.runs.map((t) => t.text || '').join('')).join('\n') }, fill = fromRgb(p['fo:background-color']) || (g['draw:fill'] !== 'none' && fromRgb(g['draw:fill-color']));
                        for (const [k, to] of [['columns', 'colspan'], ['rows', 'rowspan']]) if (Number(d.attrs['table:number-' + k + '-spanned']) > 1) cell[to] = Number(d.attrs['table:number-' + k + '-spanned']);
                        if (fill) cell.fill = fill;
                        return cell;
                    }));
                }
            };
            walk(node);
            return { ...this.spot(frame.attrs), header: node.attrs['table:use-first-row-styles'] === 'true', ...(widths.every((w) => w > 0) ? { widths } : {}), table: rows };
        }
        read() {
            const body = this.body('presentation');
            if (!body) throw new Error('bro.slides.read: the file has no slides');
            const pages = kids(body, 'draw:page'), master = kids(kid(this.styles, 'office:master-styles'), 'style:master-page').find((m) => !pages[0] || m.attrs['style:name'] === pages[0].attrs['draw:master-page-name']);
            const layout = master && kids(kid(this.styles, 'office:automatic-styles'), 'style:page-layout').find((l) => l.attrs['style:name'] === master.attrs['style:page-layout-name']), p = (kid(layout, 'style:page-layout-properties') || { attrs: {} }).attrs;
            return office.deckOf(pages.map((n) => this.slide(n)), { size: [place(p['fo:page-width']) || 10, place(p['fo:page-height']) || 7.5], properties: this.meta() });
        }
    }
    // What `read` answers for a format that is only slides.
    office.deckOf = (slides, more = {}) => {
        const plain = (v) => typeof v === 'string' ? v : listOf(wrap(v).text).map((p) => runsOf(p).map((r) => r.text || '').join('')).join('\n');
        const deck = { size: [10, 7.5], properties: {}, ...more, slides };
        deck.text = () => slides.map((s) => [s.title && plain(s.title), s.subtitle && plain(s.subtitle), s.content && plain({ text: s.content }), ...(s.items || []).map((i) => i.table ? i.table.map((r) => r.map((c) => c.text).join('\t')).join('\n') : i.chart ? i.chart.title || '' : i.text ? plain({ text: i.text }) : '')].filter((t) => t).join('\n')).join('\n\n');
        return deck;
    };

    office.addFormat('slides', {
        ext: ['odp', 'otp'], is: (p) => /opendocument\.presentation/.test(p.mime), read: (p) => new PageReader(p.archive).read(),
        write(content, options) {
            const list = Array.isArray(content) ? content : content && content.slides;
            if (!Array.isArray(list)) throw new TypeError('bro.slides: a list of slides is needed');
            return new PageWriter(list, { ...(Array.isArray(content) ? {} : { size: content.size, properties: content.properties }), ...options }).write();
        },
    });
})();
