// bro.slides (docs/slides-api.js): presentations, from and to pptx. Places and
// sizes are inches on the slide, text sizes points.

(function () {
    const office = globalThis.__bro_office;
    const { HEAD, esc, el, xmlns, kids, kid, path, textOf, points, needColor, tie, tied, sig, Package } = office;

    const TYPE = 'application/vnd.openxmlformats-officedocument.presentationml.';
    const EMU = 914400;
    const inches = (v, where) => {
        const n = typeof v === 'number' ? v : points(v, 'in') / 72;
        if (!Number.isFinite(n)) throw new TypeError('slides: ' + where + " '" + v + "' is not a length");
        return n;
    };
    const emu = (v) => String(Math.round(v * EMU));
    const SHAPES = {
        rect: 'rect', roundRect: 'roundRect', ellipse: 'ellipse', circle: 'ellipse', triangle: 'triangle', rightTriangle: 'rtTriangle', diamond: 'diamond', pentagon: 'pentagon', hexagon: 'hexagon',
        octagon: 'octagon', star: 'star5', arrow: 'rightArrow', leftArrow: 'leftArrow', upArrow: 'upArrow', downArrow: 'downArrow', doubleArrow: 'leftRightArrow', chevron: 'chevron', process: 'homePlate',
        cloud: 'cloud', heart: 'heart', callout: 'wedgeRoundRectCallout', cylinder: 'can', plus: 'mathPlus', parallelogram: 'parallelogram', trapezoid: 'trapezoid', donut: 'donut', line: 'line',
    };

    // ---- writing --------------------------------------------------------------------

    const solid = (c) => el('a:solidFill', {}, el('a:srgbClr', { val: needColor(c, 'slides') }));
    const box = (tag, b) => el(tag, { rot: b.rotate ? Math.round(((b.rotate % 360) + 360) % 360 * 60000) : undefined, flipH: b.flipX, flipV: b.flipY },
        el('a:off', { x: emu(b.x), y: emu(b.y) }) + el('a:ext', { cx: emu(b.w), cy: emu(b.h) }));
    const outline = (tag, l, plain) => {
        if (!l) return plain || '';
        const o = typeof l === 'string' ? { color: l } : l;
        if (o.dash && !['solid', 'dash', 'dot', 'lgDash', 'dashDot', 'sysDash', 'sysDot'].includes(o.dash)) throw new TypeError("slides: a line's dash is dash, dot, lgDash or dashDot, not '" + o.dash + "'");
        return el(tag, { w: Math.round((o.width === undefined ? 1 : o.width) * 12700) }, [
            solid(o.color || '#000000'), o.dash && el('a:prstDash', { val: o.dash }), o.start && el('a:headEnd', { type: 'triangle' }), o.end && el('a:tailEnd', { type: 'triangle' }),
        ]);
    };

    // Text as a list of paragraphs, and a paragraph's text as a list of runs.
    const listOf = (content) => {
        const list = content === undefined || content === null ? [''] : Array.isArray(content) ? content : typeof content === 'object' ? [content] : String(content).split('\n');
        return (list.length ? list : ['']).map((p) => Array.isArray(p) ? { runs: p } : p && typeof p === 'object' ? p : { text: p === null || p === undefined ? '' : String(p) });
    };
    const runsOf = (p) => (p.runs || [{ text: p.text }]).map((r) => typeof r === 'string' ? { text: r } : r);
    const wrap = (v) => v && typeof v === 'object' && !Array.isArray(v) ? v : { text: v };
    const has = (v) => v !== undefined && v !== null;

    class Slides {
        constructor(options) {
            this.options = options;
            this.pkg = new Package.Writer();
            const size = options.size || '16:9';
            const known = { '16:9': [13.333, 7.5], '4:3': [10, 7.5], '16:10': [12, 7.5] }[size];
            if (!known && !Array.isArray(size)) throw new TypeError("slides: size is '16:9', '4:3', '16:10' or [width, height] in inches");
            [this.w, this.h] = known || size.map((v) => inches(v, 'the size'));
            if (!(this.w >= 1 && this.w <= 56 && this.h >= 1 && this.h <= 56)) throw new RangeError('slides: a slide is 1 to 56 inches wide and high');
            this.font = options.font || 'Calibri';
            this.part = '';
        }
        relate(type, target, options) { return this.pkg.relate(this.part, type, target, options); }

        runProperties(tag, r) {
            const link = tag === 'a:rPr' && r.link ? this.relate('hyperlink', r.link, { external: true }) : null;
            return el(tag, {
                lang: 'en-US', sz: r.size ? Math.round(r.size * 100) : undefined, b: r.bold === undefined ? undefined : r.bold ? '1' : '0', i: r.italic === undefined ? undefined : r.italic ? '1' : '0',
                u: r.underline ? 'sng' : undefined, strike: r.strike ? 'sngStrike' : undefined, baseline: r.script === 'super' ? '30000' : r.script === 'sub' ? '-25000' : undefined, dirty: '0',
            }, [
                r.color && solid(r.color), r.font && el('a:latin', { typeface: r.font }) + el('a:cs', { typeface: r.font }), link && el('a:hlinkClick', { 'r:id': link }),
            ]);
        }
        // Paragraphs from text (a line each), or a list of strings, runs lists and
        // { text | runs, level, bullet, align, before, after, ...run }.
        paragraphs(content, base) { return listOf(content).map((p) => this.paragraph(p, base)).join(''); }
        paragraph(p, base) {
            const q = { ...base, ...p }, body = runsOf(p).map((r) => this.spans(r.text, this.runProperties('a:rPr', { ...q, ...r, text: undefined }))).join('');
            return el('a:p', {}, this.paragraphProperties(q) + body + (body ? '' : this.runProperties('a:endParaRPr', q)));
        }
        paragraphProperties(q) {
            const level = Math.max(0, Math.min(8, q.level || 0)), align = { left: 'l', center: 'ctr', right: 'r', justify: 'just' }[q.align];
            if (q.align && !align) throw new TypeError("slides: align is left, center, right or justify, not '" + q.align + "'");
            const step = 0.3 * (level + 1), bullet = q.bullet;
            return el('a:pPr', { marL: bullet ? emu(step) : undefined, indent: bullet ? emu(-0.3) : undefined, lvl: level || undefined, algn: align }, [
                q.line && el('a:lnSpc', {}, el('a:spcPct', { val: Math.round(q.line * 100000) })), q.before !== undefined && el('a:spcBef', {}, el('a:spcPts', { val: String(Math.round(q.before * 100)) })),
                q.after !== undefined && el('a:spcAft', {}, el('a:spcPts', { val: String(Math.round(q.after * 100)) })),
                bullet === 'number' ? '<a:buFont typeface="+mj-lt"/><a:buAutoNum type="arabicPeriod"/>' : bullet ? '<a:buFont typeface="Arial"/>' + el('a:buChar', { char: typeof bullet === 'string' ? bullet : '\u2022' }) : bullet === false ? '<a:buNone/>' : '',
            ]);
        }
        // Text with the properties `look`, which are XML; a line end is a break.
        spans(text, look) {
            return String(text === undefined || text === null ? '' : text).split(/\r?\n/).map((t, i) => (i ? el('a:br', {}, look) : '') + (t ? el('a:r', {}, look + '<a:t>' + esc(t) + '</a:t>') : '')).join('');
        }
        // Where a text stands in its box; what is not said is the layout's.
        stands(o, valign) {
            const at = o.valign || valign, anchor = at && { top: 't', middle: 'ctr', bottom: 'b' }[at];
            if (at && !anchor) throw new TypeError("slides: valign is top, middle or bottom, not '" + at + "'");
            const pad = o.padding === undefined ? undefined : emu(inches(o.padding, 'padding'));
            return { lIns: pad, tIns: pad, rIns: pad, bIns: pad, anchor };
        }
        body(tag, o, base) {
            const look = {};
            for (const k of ['size', 'bold', 'italic', 'underline', 'strike', 'color', 'font', 'align', 'bullet', 'line', 'before', 'after']) look[k] = o[k] !== undefined ? o[k] : base[k];
            return el(tag, {}, el('a:bodyPr', { wrap: 'square', ...this.stands(o, base.valign || 'top') }, o.fit === false ? '<a:noAutofit/>' : '<a:normAutofit/>') + '<a:lstStyle/>' + this.paragraphs(o.text, look));
        }
        place(o, w, h) {
            const width = o.w === undefined ? w : inches(o.w, 'w'), height = o.h === undefined ? h : inches(o.h, 'h');
            return { x: inches(o.x === undefined ? 0 : o.x, 'x'), y: inches(o.y === undefined ? 0 : o.y, 'y'), w: Math.max(0, width), h: Math.max(0, height), rotate: o.rotate };
        }
        // A title or body of the layout's own.
        placeholder(id, type, index, o, base) {
            const own = o.x !== undefined || o.y !== undefined || o.w !== undefined || o.h !== undefined;
            const spot = own ? box('a:xfrm', this.place(o, this.w - 1.4, 1.2)) : '';
            return el('p:sp', {}, [
                el('p:nvSpPr', {}, el('p:cNvPr', { id, name: (/itle$/.test(type || '') ? 'Title ' : 'Content ') + id }) + '<p:cNvSpPr><a:spLocks noGrp="1"/></p:cNvSpPr>' + el('p:nvPr', {}, el('p:ph', { type, idx: index }))),
                el('p:spPr', {}, spot), el('p:txBody', {}, el('a:bodyPr', this.stands(o), '<a:normAutofit/>') + '<a:lstStyle/>' + this.paragraphs(o.text, { ...base, ...o, text: undefined, runs: undefined })),
            ]);
        }
        text(id, o) {
            const b = this.place(o, 4, 1);
            return el('p:sp', {}, [
                el('p:nvSpPr', {}, el('p:cNvPr', { id, name: o.name || 'Text ' + id, descr: o.alt }) + '<p:cNvSpPr txBox="1"/><p:nvPr/>'),
                el('p:spPr', {}, box('a:xfrm', b) + '<a:prstGeom prst="rect"><a:avLst/></a:prstGeom>' + (o.fill ? solid(o.fill) : '<a:noFill/>') + outline('a:ln', o.line)), this.body('p:txBody', o, { size: 18 }),
            ]);
        }
        shape(id, o) {
            const kind = Object.prototype.hasOwnProperty.call(SHAPES, o.shape) ? SHAPES[o.shape] : null;
            if (!kind) throw new TypeError("slides: there is no shape '" + o.shape + "'; there are " + Object.keys(SHAPES).join(', '));
            if (kind === 'line') return this.line(id, { ...o, x2: inches(o.x || 0, 'x') + inches(o.w || 0, 'w'), y2: inches(o.y || 0, 'y') + inches(o.h || 0, 'h') });
            const b = this.place(o, 2, 2);
            return el('p:sp', {}, [
                el('p:nvSpPr', {}, el('p:cNvPr', { id, name: o.name || 'Shape ' + id, descr: o.alt }) + '<p:cNvSpPr/><p:nvPr/>'),
                el('p:spPr', {}, box('a:xfrm', b) + el('a:prstGeom', { prst: kind }, '<a:avLst/>') + (o.fill === null || o.fill === false ? '<a:noFill/>' : solid(o.fill || '#4472C4')) + outline('a:ln', o.line, '<a:ln><a:noFill/></a:ln>')),
                this.body('p:txBody', o, { size: 18, align: 'center', valign: 'middle', color: o.fill === null || o.fill === false ? '#000000' : '#FFFFFF' }),
            ]);
        }
        line(id, o) {
            const x = inches(o.x || 0, 'x'), y = inches(o.y || 0, 'y'), x2 = inches(o.x2 === undefined ? x : o.x2, 'x2'), y2 = inches(o.y2 === undefined ? y : o.y2, 'y2');
            const look = { color: o.color || (typeof o.line === 'string' ? o.line : '#404040'), width: o.width, dash: o.dash, start: o.start, end: o.end, ...(o.line && typeof o.line === 'object' ? o.line : {}) };
            return el('p:cxnSp', {}, [
                el('p:nvCxnSpPr', {}, el('p:cNvPr', { id, name: o.name || 'Line ' + id, descr: o.alt }) + '<p:cNvCxnSpPr/><p:nvPr/>'),
                el('p:spPr', {}, box('a:xfrm', { x: Math.min(x, x2), y: Math.min(y, y2), w: Math.abs(x2 - x), h: Math.abs(y2 - y), flipX: x2 < x, flipY: y2 < y }) + '<a:prstGeom prst="line"><a:avLst/></a:prstGeom>' + outline('a:ln', look)),
            ]);
        }
        image(id, o) {
            const m = this.pkg.image('ppt/', o.image, 'slides'), ratio = m.height / m.width;
            const w = o.w !== undefined ? inches(o.w, 'w') : o.h !== undefined ? inches(o.h, 'h') / ratio : Math.min(m.width / 96, this.w), h = o.h !== undefined ? inches(o.h, 'h') : w * ratio;
            const b = this.place(o, w, h);
            // `cover` fills the box and crops, `contain` fits inside it.
            let crop = '';
            const have = b.h / b.w;
            if (o.fit === 'cover') {
                const cut = have > ratio ? (1 - ratio / have) / 2 : (1 - have / ratio) / 2, n = String(Math.round(cut * 100000));
                crop = el('a:srcRect', have > ratio ? { l: n, r: n } : { t: n, b: n });
            } else if (o.fit === 'contain') {
                const nw = have > ratio ? b.w : b.h / ratio, nh = have > ratio ? b.w * ratio : b.h;
                Object.assign(b, { x: b.x + (b.w - nw) / 2, y: b.y + (b.h - nh) / 2, w: nw, h: nh });
            }
            return el('p:pic', {}, [
                el('p:nvPicPr', {}, el('p:cNvPr', { id, name: o.name || 'Picture ' + id, descr: o.alt }) + '<p:cNvPicPr><a:picLocks noChangeAspect="1"/></p:cNvPicPr><p:nvPr/>'),
                el('p:blipFill', {}, el('a:blip', { 'r:embed': this.relate('image', m.part) }) + crop + '<a:stretch><a:fillRect/></a:stretch>'),
                el('p:spPr', {}, box('a:xfrm', b) + '<a:prstGeom prst="rect"><a:avLst/></a:prstGeom>' + outline('a:ln', o.line)),
            ]);
        }
        table(id, o) {
            const rows = o.table.map((r) => Array.isArray(r) ? r : r.cells), grid = rows.map(() => []);
            rows.forEach((row, r) => {
                let c = 0;
                for (const cell of row) {
                    while (grid[r][c]) c++;
                    const v = cell && typeof cell === 'object' && !Array.isArray(cell) ? cell : { text: cell };
                    const across = Math.max(1, v.colspan || 1), down = Math.min(rows.length - r, Math.max(1, v.rowspan || 1));
                    for (let i = 0; i < down; i++) for (let k = 0; k < across; k++) grid[r + i][c + k] = i || k ? { h: k > 0, v: i > 0 } : { cell: v, across, down };
                    c += across;
                }
            });
            const count = Math.max(0, ...grid.map((g) => g.length));
            if (!count) throw new TypeError('slides: a table needs rows with cells');
            const b = this.place(o, this.w - 1.4, 0.4 * rows.length), given = (o.widths || []).map((w) => inches(w, 'a width'));
            const known = given.slice(0, count).reduce((s, w) => s + w, 0), share = Math.max(0.2, (b.w - known) / Math.max(1, count - given.length));
            const widths = Array.from({ length: count }, (_, i) => given[i] || share), high = b.h / rows.length, header = o.header !== false;
            const edge = ['L', 'R', 'T', 'B'].map((s) => outline('a:ln' + s, { color: o.lineColor || '#BFBFBF', width: 0.75 })).join('');
            const xml = grid.map((g, r) => el('a:tr', { h: emu(high) }, Array.from({ length: count }, (_, c) => {
                const x = g[c] || { cell: { text: '' }, across: 1, down: 1 };
                const v = x.cell || {}, head = header && r === 0;
                const look = { size: o.size || 14, bold: head || undefined, color: head ? '#FFFFFF' : o.color || '#000000', align: o.align };
                const fill = v.fill || (head ? o.headerFill || '#4472C4' : o.banded && r % 2 === 0 ? '#F2F2F2' : null);
                const paint = {};
                for (const k of ['size', 'bold', 'italic', 'color', 'font', 'align']) paint[k] = v[k] !== undefined ? v[k] : look[k];
                return el('a:tc', { gridSpan: x.across > 1 ? x.across : undefined, rowSpan: x.down > 1 ? x.down : undefined, hMerge: x.h, vMerge: x.v },
                    el('a:txBody', {}, '<a:bodyPr/><a:lstStyle/>' + this.paragraphs(v.runs ? { runs: v.runs } : v.text === undefined ? '' : typeof v.text === 'number' ? String(v.text) : v.text, paint))
                    + el('a:tcPr', { anchor: { top: 't', middle: 'ctr', bottom: 'b' }[v.valign || 'middle'] }, edge + (fill ? solid(fill) : '<a:noFill/>')));
            })));
            return el('p:graphicFrame', {}, [
                el('p:nvGraphicFramePr', {}, el('p:cNvPr', { id, name: o.name || 'Table ' + id, descr: o.alt }) + '<p:cNvGraphicFramePr><a:graphicFrameLocks noGrp="1"/></p:cNvGraphicFramePr><p:nvPr/>'),
                box('p:xfrm', { ...b, w: widths.reduce((s, w) => s + w, 0) }),
                el('a:graphic', {}, el('a:graphicData', { uri: 'http://schemas.openxmlformats.org/drawingml/2006/table' },
                    el('a:tbl', {}, [el('a:tblPr', { firstRow: header, bandRow: o.banded }), el('a:tblGrid', {}, widths.map((w) => el('a:gridCol', { w: emu(w) }))), ...xml]))),
            ]);
        }
        item(id, o) {
            if (typeof o === 'string') return this.text(id, { text: o, x: 0.7, y: 0.7, w: this.w - 1.4 });
            if (!o || typeof o !== 'object') throw new TypeError('slides: an item is an object');
            if (o.table) return this.table(id, o);
            if (o.chart) return this.chart(id, o);
            if (o.image !== undefined) return this.image(id, o);
            if (o.shape) return this.shape(id, o);
            if (o.x2 !== undefined || o.y2 !== undefined) return this.line(id, o);
            if (o.text !== undefined) return this.text(id, o);
            throw new TypeError('slides: an item has text, an image, a shape, a table, a chart, or x2 and y2 (a line)');
        }

        // How a slide comes and what is built on it. `ids` are its shapes': { title,
        // subtitle, content, items: [...], groups }, `groups` those of items that only
        // come with others. `old`: { tree, node }, the p:timing it had.
        motion(s, ids, old) { return office.slides.motion.transitionXml(s.transition) + office.slides.motion.timingXml(s.builds, this.about(s, ids), old || null); }
        about(s, ids) {
            const items = s.items || [];
            return (item) => {
                const named = item === 'title' || item === 'subtitle' || item === 'content', i = typeof item === 'number' ? item : items.indexOf(item), id = named ? ids[item] : ids.items[i];
                if (id === undefined) throw new TypeError("slides: a build's item is 'title', 'subtitle', 'content', one of the slide's items or its place among them; not " + (item && typeof item === 'object' ? 'one that is not on the slide' : "'" + item + "'"));
                const spid = String(id), group = ids.groups && ids.groups.get(spid);
                if (group) return { spid: group, kind: 'other', fill: false, paragraphs: [] };
                const o = wrap(named ? s[item] : items[i]);
                return {
                    spid, kind: o.table || o.image !== undefined || o.shape === 'line' || (!o.shape && (o.x2 !== undefined || o.y2 !== undefined)) ? 'other' : o.chart ? 'chart' : 'text', fill: !named && !!(o.shape || o.fill || o.line),
                    paragraphs: listOf(o.runs ? { runs: o.runs } : o.text).map((p) => runsOf(p).some((r) => has(r.text) && String(r.text) !== '')),
                };
            };
        }

        tree(inner) {
            return el('p:spTree', {}, ['<p:nvGrpSpPr><p:cNvPr id="1" name=""/><p:cNvGrpSpPr/><p:nvPr/></p:nvGrpSpPr><p:grpSpPr><a:xfrm><a:off x="0" y="0"/><a:ext cx="0" cy="0"/><a:chOff x="0" y="0"/><a:chExt cx="0" cy="0"/></a:xfrm></p:grpSpPr>', inner]);
        }
        // An empty title or body on the master and layouts, which slides take their place from.
        frame(id, type, index, b, anchor, extra) {
            const name = type === 'body' ? 'Content' : type === 'ctrTitle' || type === 'title' ? 'Title' : 'Subtitle';
            return el('p:sp', {}, [
                el('p:nvSpPr', {}, el('p:cNvPr', { id, name }) + '<p:cNvSpPr><a:spLocks noGrp="1"/></p:cNvSpPr>' + el('p:nvPr', {}, el('p:ph', { type, idx: index }))),
                el('p:spPr', {}, box('a:xfrm', b) + '<a:prstGeom prst="rect"><a:avLst/></a:prstGeom>'),
                el('p:txBody', {}, el('a:bodyPr', { anchor }, '<a:normAutofit/>') + (extra ? el('a:lstStyle', {}, extra) : '<a:lstStyle/>') + '<a:p><a:r><a:rPr lang="en-US"/><a:t>' + name + '</a:t></a:r></a:p>'),
            ]);
        }
        master() {
            const pkg = this.pkg, w = this.w, h = this.h, m = Math.min(0.7, w / 12), master = 'ppt/slideMasters/slideMaster1.xml';
            const title = { x: m, y: 0.4, w: w - 2 * m, h: 1.1 }, body = { x: m, y: 1.7, w: w - 2 * m, h: h - 2.3 };
            const LAYOUTS = [
                ['title', 'Title Slide', this.frame(2, 'ctrTitle', undefined, { x: w / 8, y: h * 0.25, w: w * 0.75, h: h * 0.27 }, 'b', '<a:lvl1pPr algn="ctr"><a:defRPr sz="5400"/></a:lvl1pPr>')
                    + this.frame(3, 'subTitle', 1, { x: w / 8, y: h * 0.55, w: w * 0.75, h: h * 0.2 }, 't', '<a:lvl1pPr marL="0" indent="0" algn="ctr"><a:buNone/><a:defRPr sz="2400"/></a:lvl1pPr>')],
                ['obj', 'Title and Content', this.frame(2, 'title', undefined, title, 'ctr') + this.frame(3, 'body', 1, body, 't')],
                ['titleOnly', 'Title Only', this.frame(2, 'title', undefined, title, 'ctr')], ['blank', 'Blank', ''],
            ];
            pkg.add(master, '', TYPE + 'slideMaster+xml');
            const ids = LAYOUTS.map(([type, name, inner], i) => {
                const part = pkg.add('ppt/slideLayouts/slideLayout' + (i + 1) + '.xml', HEAD + el('p:sldLayout', { ...xmlns('a', 'r', 'p'), type, preserve: 1 },
                    el('p:cSld', { name }, this.tree(inner)) + '<p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr>'), TYPE + 'slideLayout+xml');
                pkg.relate(part, 'slideMaster', master);
                return el('p:sldLayoutId', { id: 2147483649 + i, 'r:id': pkg.relate(master, 'slideLayout', part) });
            });
            pkg.relate(master, 'theme', pkg.add('ppt/theme/theme1.xml', office.theme({ major: this.options.titleFont || this.font, minor: this.font }), 'application/vnd.openxmlformats-officedocument.theme+xml'));
            const fill = '<a:solidFill><a:schemeClr val="tx1"/></a:solidFill>', fonts = (f) => '<a:latin typeface="+' + f + '-lt"/><a:ea typeface="+' + f + '-ea"/><a:cs typeface="+' + f + '-cs"/>';
            const level = (i) => el('a:lvl' + (i + 1) + 'pPr', { marL: 228600 + 457200 * i, indent: '-228600', algn: 'l', defTabSz: 914400 },
                '<a:lnSpc><a:spcPct val="90000"/></a:lnSpc>' + el('a:spcBef', {}, el('a:spcPts', { val: i ? 500 : 1000 })) + '<a:buFont typeface="Arial"/><a:buChar char="\u2022"/>' + el('a:defRPr', { sz: [2800, 2400, 2000, 1800, 1800][i] || 1800 }, fill + fonts('mn')));
            const plain = (i) => el('a:lvl' + (i + 1) + 'pPr', { marL: String(457200 * i), algn: 'l', defTabSz: 914400 }, el('a:defRPr', { sz: 1800 }, fill + fonts('mn')));
            const nine = Array.from({ length: 9 }, (_, i) => i);
            pkg.parts.get(master).data = HEAD + el('p:sldMaster', xmlns('a', 'r', 'p'), [
                el('p:cSld', {}, '<p:bg><p:bgRef idx="1001"><a:schemeClr val="bg1"/></p:bgRef></p:bg>' + this.tree(this.frame(2, 'title', undefined, title, 'ctr') + this.frame(3, 'body', 1, body, 't'))),
                '<p:clrMap bg1="lt1" tx1="dk1" bg2="lt2" tx2="dk2" accent1="accent1" accent2="accent2" accent3="accent3" accent4="accent4" accent5="accent5" accent6="accent6" hlink="hlink" folHlink="folHlink"/>',
                el('p:sldLayoutIdLst', {}, ids),
                el('p:txStyles', {}, [
                    el('p:titleStyle', {}, '<a:lvl1pPr algn="l" defTabSz="914400"><a:lnSpc><a:spcPct val="90000"/></a:lnSpc><a:spcBef><a:spcPct val="0"/></a:spcBef><a:buNone/>' + el('a:defRPr', { sz: 4000 }, fill + fonts('mj')) + '</a:lvl1pPr>'),
                    el('p:bodyStyle', {}, nine.map(level)), el('p:otherStyle', {}, nine.map(plain)),
                ]),
            ]);
            return master;
        }
        notesMaster() {
            const part = 'ppt/notesMasters/notesMaster1.xml';
            if (this.pkg.has(part)) return part;
            this.pkg.add(part, HEAD + el('p:notesMaster', xmlns('a', 'r', 'p'), el('p:cSld', {}, '<p:bg><p:bgRef idx="1001"><a:schemeClr val="bg1"/></p:bgRef></p:bg>' + this.tree(this.notesShapes('')))
                + '<p:clrMap bg1="lt1" tx1="dk1" bg2="lt2" tx2="dk2" accent1="accent1" accent2="accent2" accent3="accent3" accent4="accent4" accent5="accent5" accent6="accent6" hlink="hlink" folHlink="folHlink"/>'), TYPE + 'notesMaster+xml');
            this.pkg.relate(part, 'theme', this.pkg.add(this.pkg.free('ppt/theme/theme', '.xml'),office.theme({ major: this.font, minor: this.font }), 'application/vnd.openxmlformats-officedocument.theme+xml'));
            return part;
        }
        notesShapes(text) {
            const w = 6.2, h = Math.min(3.5, w * this.h / this.w);
            return '<p:sp><p:nvSpPr><p:cNvPr id="2" name="Slide Image"/><p:cNvSpPr><a:spLocks noGrp="1" noRot="1" noChangeAspect="1"/></p:cNvSpPr><p:nvPr><p:ph type="sldImg" idx="2"/></p:nvPr></p:nvSpPr>'
                + el('p:spPr', {}, box('a:xfrm', { x: (7.5 - h * this.w / this.h) / 2, y: 1, w: h * this.w / this.h, h }) + '<a:prstGeom prst="rect"><a:avLst/></a:prstGeom><a:noFill/><a:ln w="12700"><a:solidFill><a:prstClr val="black"/></a:solidFill></a:ln>') + '</p:sp>'
                + '<p:sp><p:nvSpPr><p:cNvPr id="3" name="Notes"/><p:cNvSpPr><a:spLocks noGrp="1"/></p:cNvSpPr><p:nvPr><p:ph type="body" sz="quarter" idx="3"/></p:nvPr></p:nvSpPr>'
                + el('p:spPr', {}, box('a:xfrm', { x: 0.75, y: 4.8, w: 6, h: 4 }) + '<a:prstGeom prst="rect"><a:avLst/></a:prstGeom>') + el('p:txBody', {}, '<a:bodyPr/><a:lstStyle/>' + this.paragraphs(text, {})) + '</p:sp>';
        }
        background(b) {
            if (!has(b)) return '';
            const fill = typeof b === 'string' && office.color(b) ? solid(b)
                : el('a:blipFill', {}, el('a:blip', { 'r:embed': this.relate('image', this.pkg.image('ppt/', b, 'slides').part) }) + '<a:stretch><a:fillRect/></a:stretch>');
            return el('p:bg', {}, el('p:bgPr', {}, fill + '<a:effectLst/>'));
        }
        // The layout for a slide: `kind` is 1 to 4, as master() makes them.
        layoutPart(kind) { return 'ppt/slideLayouts/slideLayout' + kind + '.xml'; }
        notesXml(text) { return HEAD + el('p:notes', xmlns('a', 'r', 'p'), el('p:cSld', {}, this.tree(this.notesShapes(text))) + '<p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr>'); }
        addNotes(slide, text) {
            const pkg = this.pkg, part = pkg.free('ppt/notesSlides/notesSlide', '.xml'), was = this.part;
            this.part = part;
            pkg.add(part, '', TYPE + 'notesSlide+xml');
            pkg.parts.get(part).data = this.notesXml(text);
            pkg.relate(part, 'notesMaster', this.notesMaster());
            pkg.relate(part, 'slide', slide);
            pkg.relate(slide, 'notesSlide', part);
            this.part = was;
        }
        slide(s) {
            const pkg = this.pkg, part = this.part = pkg.free('ppt/slides/slide', '.xml');
            pkg.add(part, '', TYPE + 'slide+xml');
            const layout = has(s.subtitle) ? 1 : has(s.content) ? 2 : has(s.title) ? 3 : 4;
            if (layout === 1 && has(s.content)) throw new TypeError('slides: a slide has a subtitle or content, not both');
            pkg.relate(part, 'slideLayout', this.layoutPart(layout, s));
            let id = 1, inner = '';
            const back = this.background(s.background), ids = { items: [] };
            const color = s.color || this.options.color;
            const holder = (key, type, index) => { if (has(s[key])) inner += this.placeholder(ids[key] = ++id, type, index, wrap(s[key]), { color }); };
            holder('title', layout === 1 ? 'ctrTitle' : 'title');
            holder('subtitle', 'subTitle', 1);
            holder('content', 'body', 1);
            for (const o of s.items || []) {
                ids.items.push(++id);
                inner += this.item(id, o);
            }
            pkg.parts.get(part).data = HEAD + el('p:sld', { ...xmlns('a', 'r', 'p'), show: s.hidden ? '0' : undefined }, el('p:cSld', {}, back + this.tree(inner)) + '<p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr>' + this.motion(s, ids));
            if (has(s.notes) && s.notes !== '') this.addNotes(part, s.notes);
            return part;
        }
        write(slides) {
            const pkg = this.pkg, main = 'ppt/presentation.xml';
            pkg.relate('', 'officeDocument', main);
            pkg.add(main, '', TYPE + 'presentation.main+xml');
            const master = pkg.relate(main, 'slideMaster', this.master());
            const list = slides.map((s, i) => el('p:sldId', { id: 256 + i, 'r:id': pkg.relate(main, 'slide', this.slide(s)) }));
            const notes = pkg.has('ppt/notesMasters/notesMaster1.xml') ? el('p:notesMasterIdLst', {}, el('p:notesMasterId', { 'r:id': pkg.relate(main, 'notesMaster', 'ppt/notesMasters/notesMaster1.xml') })) : '';
            pkg.parts.get(main).data = HEAD + el('p:presentation', xmlns('a', 'r', 'p'), [
                el('p:sldMasterIdLst', {}, el('p:sldMasterId', { id: 2147483648, 'r:id': master })), notes, list.length && el('p:sldIdLst', {}, list),
                el('p:sldSz', { cx: emu(this.w), cy: emu(this.h) }), '<p:notesSz cx="6858000" cy="9144000"/>',
            ]);
            pkg.properties(this.options.properties, 'Microsoft Office PowerPoint');
            return pkg.bytes();
        }
    }

    // ---- reading ----------------------------------------------------------------------
    //
    // Slides, items, rows, cells, paragraphs and runs are tied to the elements they
    // came from, for office_slides_keep.js.

    const round = (v) => Math.round(Number(v) / EMU * 1000) / 1000;
    const rgb = (n) => {
        const c = path(n, 'a:solidFill', 'a:srgbClr');
        return c ? '#' + c.attrs.val.toUpperCase() : undefined;
    };
    const readRuns = (p, rels, tree) => {
        const out = [];
        const add = (r, node, props) => out.push(tie(r, { tree, node, props, was: { ...r }, look: sig({ ...r, text: undefined }) }));
        for (const c of kids(p)) {
            const n = kid(c, 'a:rPr');
            if (c.name === 'a:br') add({ text: '\n' }, c, n);
            if (c.name !== 'a:r' && c.name !== 'a:fld') continue;
            const a = n ? n.attrs : {}, r = { text: textOf(kid(c, 'a:t')) };
            if (a.b === '1' || a.b === 'true') r.bold = true;
            if (a.i === '1' || a.i === 'true') r.italic = true;
            if (a.u && a.u !== 'none') r.underline = true;
            if (a.strike && a.strike !== 'noStrike') r.strike = true;
            if (a.sz) r.size = Number(a.sz) / 100;
            if (Number(a.baseline)) r.script = Number(a.baseline) > 0 ? 'super' : 'sub';
            const color = rgb(n), font = kid(n, 'a:latin'), link = kid(n, 'a:hlinkClick');
            if (color) r.color = color;
            if (font && !font.attrs.typeface.startsWith('+')) r.font = font.attrs.typeface;
            const to = link && rels.get(link.attrs['r:id']);
            if (to && to.external) r.link = to.target;
            if (r.text) add(r, c, n);
        }
        return out;
    };
    const readParagraphs = (body, rels, tree) => kids(body, 'a:p').map((p) => {
        const n = kid(p, 'a:pPr'), out = { runs: readRuns(p, rels, tree) };
        const align = n && { ctr: 'center', r: 'right', just: 'justify' }[n.attrs.algn];
        if (n && Number(n.attrs.lvl)) out.level = Number(n.attrs.lvl);
        if (align) out.align = align;
        if (kid(n, 'a:buAutoNum')) out.bullet = 'number';
        else if (kid(n, 'a:buChar')) out.bullet = kid(n, 'a:buChar').attrs.char;
        return tie(out, { tree, node: p, sig: sig(out), was: { ...out }, look: sig({ ...out, runs: undefined }) });
    });
    const plain = (list) => list.map((p) => p.runs.map((r) => r.text).join('')).join('\n');
    // A row's cells, without those another one spreads over.
    const cellsOf = (tr) => kids(tr, 'a:tc').filter((tc) => !flagged(tc, 'hMerge') && !flagged(tc, 'vMerge'));
    const readCell = (tc) => {
        const list = readParagraphs(kid(tc, 'a:txBody'), new Map(), null), props = kid(tc, 'a:tcPr'), cell = { text: plain(list) }, fill = rgb(props);
        // The look all of its text has.
        const same = (of, k) => { if (of.length && of[0][k] !== undefined && of.every((x) => x[k] === of[0][k])) cell[k] = of[0][k]; };
        const runs = list.flatMap((p) => p.runs).filter((r) => r.text.trim()), anchor = props && { ctr: 'middle', b: 'bottom' }[props.attrs.anchor];
        for (const k of ['bold', 'italic', 'color', 'size', 'font']) same(runs, k);
        same(list, 'align');
        if (anchor) cell.valign = anchor;
        if (Number(tc.attrs.gridSpan) > 1) cell.colspan = Number(tc.attrs.gridSpan);
        if (Number(tc.attrs.rowSpan) > 1) cell.rowspan = Number(tc.attrs.rowSpan);
        if (fill) cell.fill = fill;
        return cell;
    };
    const notesBodies = (root) => kids(path(root, 'p:cSld', 'p:spTree'), 'p:sp').filter((s) => {
        const ph = path(s, 'p:nvSpPr', 'p:nvPr', 'p:ph');
        return ph && (ph.attrs.type || 'body') === 'body';
    });
    // `sig` of each member, to tell which were changed.
    const sigs = (object) => {
        const out = {};
        for (const k in object) out[k] = sig(object[k]);
        return out;
    };

    // The layouts of all masters: [{ part, type, name, places: the attributes of each p:ph }].
    const layoutsOf = (reader, main) => {
        const of = (part, type) => reader.rels(part).filter((r) => r.type === type && !r.external && reader.has(r.target));
        return of(main, 'slideMaster').flatMap((m) => of(m.target, 'slideLayout')).map((r) => {
            const root = reader.xml(r.target), slide = kid(root, 'p:cSld');
            return { part: r.target, type: root.attrs.type, name: (slide && slide.attrs.name) || '', places: kids(kid(slide, 'p:spTree'), 'p:sp').map((s) => path(s, 'p:nvSpPr', 'p:nvPr', 'p:ph')).filter((p) => p).map((p) => p.attrs) };
        });
    };

    const read = (source) => {
        const reader = new Package.Reader(source, 'bro.slides.read'), main = reader.main('bro.slides.read'), tree = reader.tree(main), root = tree.root;
        if (root.name !== 'p:presentation') throw new Error('bro.slides.read: this is not a presentation');
        const rels = new Map(reader.rels(main).map((r) => [r.id, r])), size = kid(root, 'p:sldSz');
        const out = {
            size: size ? [round(size.attrs.cx), round(size.attrs.cy)] : [10, 7.5], properties: office.readProperties(reader), slides: [],
            get layouts() { return layoutsOf(reader, main).map((l) => l.name); },
        };
        for (const s of kids(kid(root, 'p:sldIdLst'), 'p:sldId')) {
            const at = rels.get(s.attrs['r:id']);
            if (at && reader.has(at.target)) out.slides.push(readSlide(reader, at.target, s));
        }
        tie(out, { reader, tree, size: sig(out.size), slides: out.slides.map((s) => tied(s)) });
        out.text = () => out.slides.map((s) => [s.title && (typeof s.title === 'string' ? s.title : plain(s.title.text)), s.subtitle, s.content && plain(s.content),
            ...s.items.map((i) => i.table ? i.table.map((r) => r.map((c) => c.text).join('\t')).join('\n') : i.chart ? i.chart.title : i.text ? plain(i.text) : '')].filter((t) => t).join('\n')).join('\n\n');
        return out;
    };
    // `entry` is the slide's element in the list of them.
    const readSlide = (reader, part, entry) => {
        const tree = reader.tree(part), root = tree.root, rels = new Map(reader.rels(part).map((r) => [r.id, r])), out = { items: [] };
        // What each child of the slide's tree became: { node, items, more }, `more`
        // when it also holds what no item says; and the title's and the text's shapes.
        // `owners`: by the ids of shapes and groups, what the builds name them by.
        const tops = [], places = {}, frames = {}, owners = new Map();
        Object.defineProperty(out, 'frames', { value: frames });
        let top = null;
        const aboutOf = (node) => (kid(kids(node)[0], 'p:cNvPr') || { attrs: {} }).attrs;
        // Where a text stands in its box, if the file says so; at the top only where that is not the rule.
        const standing = (node, top) => {
            const at = { ctr: 'middle', b: 'bottom', ...(top ? { t: 'top' } : {}) }[(path(node, 'p:txBody', 'a:bodyPr') || { attrs: {} }).attrs.anchor];
            return at ? { valign: at } : {};
        };
        const saying = (paragraphs) => Array.isArray(paragraphs) ? paragraphs.map((p) => p.runs.length > 0) : undefined;
        const place = (key, node, value, body, map) => {
            if (places[key]) places[key].top.more = true;
            owners.set(aboutOf(node).id, { item: key, paragraphs: saying(body) });
            places[key] = { node, top, sig: sig(value) };
            top.place = key;
            if (value !== undefined) {
                out[key] = value;
                frames[key] = { text: body, ...spot(path(node, 'p:spPr', 'a:xfrm'), map), ...standing(node, true) };
            }
        };
        const layout = reader.related(part, 'slideLayout');
        if (root.attrs.show === '0' || root.attrs.show === 'false') out.hidden = true;
        const back = rgb(path(root, 'p:cSld', 'p:bg', 'p:bgPr'));
        if (back) out.background = back;
        const names = new Map(Object.entries(SHAPES).reverse().map(([k, v]) => [v, k]));

        // `map` turns a group's own coordinates into the slide's.
        const spot = (x, map) => {
            const off = kid(x, 'a:off'), ext = kid(x, 'a:ext');
            if (!off || !ext) return {};
            const o = { x: round(map.x + (Number(off.attrs.x) - map.cx) * map.sx), y: round(map.y + (Number(off.attrs.y) - map.cy) * map.sy), w: round(Number(ext.attrs.cx) * map.sx), h: round(Number(ext.attrs.cy) * map.sy) };
            if (Number(x.attrs.rot)) o.rotate = Number(x.attrs.rot) / 60000;
            return o;
        };
        const walk = (parent, map, outer) => {
            const add = (item, node) => {
                const about = aboutOf(node), i = out.items.length;
                // Names like 'Text 4' are nobody's.
                if (about.name && !/ \d+$/.test(about.name)) item.name = about.name;
                if (about.descr) item.alt = about.descr;
                owners.set(about.id, { item: i, paragraphs: saying(item.text) });
                if (top.group && !owners.has(top.group)) owners.set(top.group, { item: i });
                const from = { tree, node, top, map, group: top.group, sig: sig(item), was: sigs(item) };
                out.items.push(tie(item, from));
                top.items.push(from);
            };
            for (const c of kids(parent)) {
                if (outer) tops.push(top = { node: c, items: [], more: false });
                if (c.name === 'p:grpSp') {
                    if (!top.group) top.group = aboutOf(c).id;
                    const x = path(c, 'p:grpSpPr', 'a:xfrm'), off = kid(x, 'a:off'), ext = kid(x, 'a:ext'), from = kid(x, 'a:chOff'), size = kid(x, 'a:chExt');
                    if (!off || !ext || !from || !size) {
                        walk(c, map);
                        continue;
                    }
                    const sx = Number(size.attrs.cx) ? Number(ext.attrs.cx) / Number(size.attrs.cx) : 1, sy = Number(size.attrs.cy) ? Number(ext.attrs.cy) / Number(size.attrs.cy) : 1;
                    walk(c, { x: map.x + (Number(off.attrs.x) - map.cx) * map.sx, y: map.y + (Number(off.attrs.y) - map.cy) * map.sy, cx: Number(from.attrs.x), cy: Number(from.attrs.y), sx: map.sx * sx, sy: map.sy * sy });
                } else if (c.name === 'mc:AlternateContent') {
                    walk(kid(c, 'mc:Choice') || { children: [] }, map);
                } else if (c.name === 'p:sp') {
                    const ph = path(c, 'p:nvSpPr', 'p:nvPr', 'p:ph'), type = ph ? ph.attrs.type || 'body' : null, props = kid(c, 'p:spPr');
                    const body = readParagraphs(kid(c, 'p:txBody'), rels, tree), text = plain(body);
                    if (type === 'dt' || type === 'ftr' || type === 'sldNum') {
                        top.more = true;
                    } else if ((type === 'title' || type === 'ctrTitle') && out.title === undefined) {
                        place('title', c, text || undefined, body, map);
                    } else if (type === 'subTitle' && out.subtitle === undefined) {
                        place('subtitle', c, text || undefined, body, map);
                    } else if ((type === 'body' || type === 'obj') && out.content === undefined && out.subtitle === undefined) {
                        place('content', c, text ? body : undefined, body, map);
                    } else {
                        const kind = kid(props, 'a:prstGeom'), fill = rgb(props), item = spot(kid(props, 'a:xfrm'), map), edge = rgb(kid(props, 'a:ln'));
                        const box = flagged(path(c, 'p:nvSpPr', 'p:cNvSpPr'), 'txBox');
                        if (!box && !ph && kind && names.has(kind.attrs.prst)) item.shape = names.get(kind.attrs.prst);
                        if (fill) item.fill = fill;
                        if (edge) item.line = edge;
                        if (text) Object.assign(item, { text: body }, standing(c, !!item.shape));
                        if (item.shape || item.text) add(item, c);
                        else top.more = true;
                    }
                } else if (c.name === 'p:cxnSp') {
                    const props = kid(c, 'p:spPr'), x = kid(props, 'a:xfrm'), b = spot(x, map);
                    if (b.x === undefined) {
                        top.more = true;
                        continue;
                    }
                    const fx = x.attrs.flipH === '1', fy = x.attrs.flipV === '1', ln = kid(props, 'a:ln');
                    const item = { x: fx ? b.x + b.w : b.x, y: fy ? b.y + b.h : b.y, x2: fx ? b.x : b.x + b.w, y2: fy ? b.y : b.y + b.h };
                    if (rgb(ln)) item.color = rgb(ln);
                    if (ln && ln.attrs.w) item.width = Number(ln.attrs.w) / 12700;
                    if (kid(ln, 'a:headEnd') && kid(ln, 'a:headEnd').attrs.type !== 'none') item.start = true;
                    if (kid(ln, 'a:tailEnd') && kid(ln, 'a:tailEnd').attrs.type !== 'none') item.end = true;
                    add(item, c);
                } else if (c.name === 'p:pic') {
                    const blip = path(c, 'p:blipFill', 'a:blip'), r = blip && rels.get(blip.attrs['r:embed']);
                    if (!r || r.external || !reader.has(r.target)) {
                        top.more = true;
                        continue;
                    }
                    add({ image: reader.bytes(r.target), ...spot(path(c, 'p:spPr', 'a:xfrm'), map) }, c);
                } else if (c.name === 'p:graphicFrame') {
                    const t = path(c, 'a:graphic', 'a:graphicData', 'a:tbl');
                    if (!t) {
                        const g = path(c, 'a:graphic', 'a:graphicData', 'c:chart'), r = g && rels.get(g.attrs['r:id']), chart = r && !r.external && reader.has(r.target) ? office.slides.readChart(reader.xml(r.target)) : null;
                        if (chart) add({ ...spot(kid(c, 'p:xfrm'), map), chart }, c);
                        else top.more = true;
                        continue;
                    }
                    const props = kid(t, 'a:tblPr');
                    add({
                        ...spot(kid(c, 'p:xfrm'), map), header: flagged(props, 'firstRow'), widths: kids(kid(t, 'a:tblGrid'), 'a:gridCol').map((g) => round(g.attrs.w)),
                        table: kids(t, 'a:tr').map((tr) => tie(cellsOf(tr).map(readCell), { tree, node: tr })),
                    }, c);
                } else if (!/^p:(nvGrpSpPr|grpSpPr)$/.test(c.name) || outer) {
                    top.more = true;
                }
            }
        };
        walk(path(root, 'p:cSld', 'p:spTree'), { x: 0, y: 0, cx: 0, cy: 0, sx: 1, sy: 1 }, true);
        if (layout) out.layout = (kid(reader.xml(layout), 'p:cSld') || { attrs: {} }).attrs.name || '';
        const notes = reader.related(part, 'notesSlide');
        if (notes) {
            const body = notesBodies(reader.xml(notes)).map((s) => plain(readParagraphs(kid(s, 'p:txBody'), new Map(), null))).join('\n');
            if (body) out.notes = body;
        }
        const turn = office.slides.motion.readTransition(root), timing = kid(root, 'p:timing'), builds = timing ? office.slides.motion.readBuilds(tree, timing, (id) => owners.get(id) || null) : [];
        if (turn) out.transition = turn.value;
        if (builds.length) out.builds = builds;
        return tie(out, { reader, part, tree, entry, tops, places, notesPart: notes, sig: sig(out), was: sigs(out) });
    };
    const flagged = (n, name) => !!n && (n.attrs[name] === '1' || n.attrs[name] === 'true');

    // What `read` answered is put back into its file, as one named with `extension`.
    const bytesFor = (content, options, extension) => {
        const list = Array.isArray(content) ? content : content && content.slides;
        if (!Array.isArray(list)) throw new TypeError('bro.slides: a list of slides is needed');
        const { template, ...own } = options, all = { ...(Array.isArray(content) ? {} : { size: content.size, properties: content.properties }), ...own };
        if (!has(template)) return (office.slides.keeper(all, tied(content), list, extension) || new Slides(all)).write(list);
        const base = tied(template) ? template : read(template), on = office.slides.keeper({ ...all, size: own.size || base.size }, tied(base), list, extension);
        if (!on) throw new Error('bro.slides: slides cannot be put into the template; it is in the strict format');
        return on.write(list);
    };
    const toBytes = (content, options = {}) => bytesFor(content, options, 'pptx');
    office.slides = { Slides, SHAPES, EMU, TYPE, solid, box, outline, inches, listOf, runsOf, wrap, has, cellsOf, readCell, notesBodies, layoutsOf };
    globalThis.bro.slides = {
        read, toBytes,
        write: (file, content, options = {}) => {
            if (typeof file !== 'string') throw new TypeError('bro.slides.write: a path is needed');
            return office.deliver(bytesFor(content, options, file.slice(file.lastIndexOf('.') + 1).toLowerCase()), file);
        },
        shapes: Object.keys(SHAPES),
    };
})();
