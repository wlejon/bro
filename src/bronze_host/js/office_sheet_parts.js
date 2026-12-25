// The parts of a workbook beside its cells, for js/office_sheet.js: references,
// styles.xml, tables, and the drawings charts and pictures are in.

(function () {
    const office = globalThis.__bro_office;
    const { NS, HEAD, esc, el, textEl, xmlns, kids, kid, path, textOf, flag, serialize, color, needColor } = office;

    // ---- references ----------------------------------------------------------------

    const colName = (c) => {
        let out = '';
        for (let n = c + 1; n > 0; n = Math.floor((n - 1) / 26)) out = String.fromCharCode(65 + (n - 1) % 26) + out;
        return out;
    };
    const colNumber = (s) => {
        let n = 0;
        for (const ch of s.toUpperCase()) n = n * 26 + ch.charCodeAt(0) - 64;
        return n - 1;
    };
    const MAX_ROW = 1048576, MAX_COL = 16384;
    const refName = (r, c) => colName(c) + (r + 1);
    const areaName = (a) => a.r0 === a.r1 && a.c0 === a.c1 ? refName(a.r0, a.c0) : refName(a.r0, a.c0) + ':' + refName(a.r1, a.c1);
    const absolute = (a) => {
        const one = (r, c) => '$' + colName(c) + '$' + (r + 1);
        return a.r0 === a.r1 && a.c0 === a.c1 ? one(a.r0, a.c0) : one(a.r0, a.c0) + ':' + one(a.r1, a.c1);
    };
    // 'B2', 'B2:D9', 'B:D' or '2:9' as { r0, c0, r1, c1 }; null when it is none.
    const parseRef = (ref) => {
        const m = /^\$?([A-Za-z]{1,3})?\$?(\d{1,7})?(?::\$?([A-Za-z]{1,3})?\$?(\d{1,7})?)?$/.exec(String(ref).trim());
        if (!m || (!m[1] && !m[2])) return null;
        const two = String(ref).includes(':');
        if (!two && (!m[1] || !m[2])) return null;
        if (two && (!!m[1] !== !!m[3] || !!m[2] !== !!m[4])) return null;
        const c0 = m[1] ? colNumber(m[1]) : 0, r0 = m[2] ? Number(m[2]) - 1 : 0;
        const c1 = two ? (m[3] ? colNumber(m[3]) : MAX_COL - 1) : c0, r1 = two ? (m[4] ? Number(m[4]) - 1 : MAX_ROW - 1) : r0;
        const a = { r0: Math.min(r0, r1), c0: Math.min(c0, c1), r1: Math.max(r0, r1), c1: Math.max(c0, c1) };
        return a.r0 < 0 || a.r1 >= MAX_ROW || a.c1 >= MAX_COL ? null : a;
    };
    const needRef = (ref) => {
        const a = parseRef(ref);
        if (!a) throw new TypeError("'" + ref + "' is not a cell or range (like 'B2' or 'B2:D9')");
        return a;
    };
    const quoteSheet = (name) => /^[A-Za-z_][A-Za-z0-9_]*$/.test(name) && !/^[A-Za-z]{1,3}\d+$/.test(name) && !/^(r|c|rc|true|false)$/i.test(name)
        ? name : "'" + name.replace(/'/g, "''") + "'";

    // ---- styles.xml ------------------------------------------------------------------

    const BUILTIN = {
        0: '', 1: '0', 2: '0.00', 3: '#,##0', 4: '#,##0.00', 9: '0%', 10: '0.00%', 11: '0.00E+00', 12: '# ?/?', 13: '# ??/??',
        14: 'm/d/yyyy', 15: 'd-mmm-yy', 16: 'd-mmm', 17: 'mmm-yy', 18: 'h:mm AM/PM', 19: 'h:mm:ss AM/PM', 20: 'h:mm', 21: 'h:mm:ss',
        22: 'm/d/yyyy h:mm', 37: '#,##0 ;(#,##0)', 38: '#,##0 ;[Red](#,##0)', 39: '#,##0.00;(#,##0.00)', 40: '#,##0.00;[Red](#,##0.00)',
        45: 'mm:ss', 46: '[h]:mm:ss', 47: 'mmss.0', 48: '##0.0E+0', 49: '@',
    };
    const NAMED_FORMATS = {
        general: '', number: '#,##0.00', integer: '#,##0', percent: '0.00%', currency: '$#,##0.00', date: 'yyyy-mm-dd',
        time: 'hh:mm:ss', datetime: 'yyyy-mm-dd hh:mm', text: '@', scientific: '0.00E+00',
    };
    const BORDERS = ['thin', 'medium', 'thick', 'dashed', 'dotted', 'double', 'hair', 'mediumDashed', 'dashDot', 'mediumDashDot', 'dashDotDot', 'mediumDashDotDot', 'slantDashDot'];
    const SIDES = ['left', 'right', 'top', 'bottom'];
    const KEYS = ['font', 'size', 'bold', 'italic', 'underline', 'strike', 'color', 'script', 'fill', 'border', 'align', 'valign', 'wrap', 'rotate', 'indent', 'shrink', 'format', 'locked', 'hidden'];

    // A colour: '#RRGGBB', or the theme's or palette's own as { theme, tint } or { indexed }.
    const readColor = (node) => {
        if (!node) return undefined;
        const a = node.attrs;
        if (a.rgb) return '#' + a.rgb.slice(-6).toUpperCase();
        if (a.theme !== undefined) return a.tint !== undefined ? { theme: Number(a.theme), tint: Number(a.tint) } : { theme: Number(a.theme) };
        if (a.indexed !== undefined) return { indexed: Number(a.indexed) };
        return undefined;
    };
    const writeColor = (name, v) => {
        if (v === undefined || v === null) return '';
        if (typeof v === 'object') return el(name, { theme: v.theme, tint: v.tint, indexed: v.indexed });
        return el(name, { rgb: 'FF' + needColor(v, 'style') });
    };

    const readFont = (n) => {
        const f = {};
        const name = kid(n, 'name') || kid(n, 'rFont'), size = kid(n, 'sz'), u = kid(n, 'u'), script = kid(n, 'vertAlign');
        if (name) f.font = name.attrs.val;
        if (size) f.size = Number(size.attrs.val);
        if (flag(kid(n, 'b'), 'val')) f.bold = true;
        if (flag(kid(n, 'i'), 'val')) f.italic = true;
        if (flag(kid(n, 'strike'), 'val')) f.strike = true;
        if (flag(u, 'val')) f.underline = u.attrs.val && u.attrs.val !== 'single' ? u.attrs.val : true;
        if (script && script.attrs.val !== 'baseline') f.script = script.attrs.val === 'superscript' ? 'super' : 'sub';
        const c = readColor(kid(n, 'color'));
        if (c !== undefined) f.color = c;
        return f;
    };
    // `more`: what a font of the file has besides, as XML.
    const writeFont = (f, more) => el('font', {}, [
        f.bold && '<b/>', f.italic && '<i/>', f.strike && '<strike/>',
        f.underline && (f.underline === true ? '<u/>' : el('u', { val: f.underline })),
        f.script && el('vertAlign', { val: f.script === 'super' ? 'superscript' : 'subscript' }),
        el('sz', { val: f.size }), writeColor('color', f.color), el('name', { val: f.font }), more,
    ]);
    const FONT = ['font', 'size', 'bold', 'italic', 'underline', 'strike', 'color', 'script'], PLACED = ['align', 'valign', 'wrap', 'rotate', 'indent', 'shrink'];
    const writeAlignment = (s) => s.align || s.valign || s.wrap || s.rotate || s.indent || s.shrink ? el('alignment', {
        horizontal: s.align, vertical: s.valign === 'middle' ? 'center' : s.valign, textRotation: s.rotate ? (s.rotate < 0 ? 90 - s.rotate : s.rotate) : undefined,
        wrapText: s.wrap, indent: s.indent, shrinkToFit: s.shrink,
    }) : '';
    const writeGuard = (s) => s.locked === false || s.hidden ? el('protection', { locked: s.locked === false ? '0' : undefined, hidden: s.hidden }) : '';
    // Formats that are shown by the reader's own country, not as they are spelled.
    const LOCAL = [14, 22, 37, 38, 39, 40];
    const readFill = (n) => {
        const p = kid(n, 'patternFill');
        if (!p || !p.attrs.patternType || p.attrs.patternType === 'none') return kid(n, 'gradientFill') ? { xml: serialize(n) } : undefined;
        if (p.attrs.patternType !== 'solid') return { xml: serialize(n) };
        return readColor(kid(p, 'fgColor'));
    };
    const writeFill = (v) => {
        if (v === undefined) return '<fill><patternFill patternType="none"/></fill>';
        if (typeof v === 'object' && v.xml) return v.xml;
        return el('fill', {}, el('patternFill', { patternType: 'solid' }, writeColor('fgColor', v) + '<bgColor indexed="64"/>'));
    };
    const readBorder = (n) => {
        const out = {};
        for (const side of SIDES) {
            const s = kid(n, side) || (side === 'left' ? kid(n, 'start') : side === 'right' ? kid(n, 'end') : null);
            if (!s || !s.attrs.style || s.attrs.style === 'none') continue;
            out[side] = { style: s.attrs.style, color: readColor(kid(s, 'color')) };
        }
        return Object.keys(out).length ? out : undefined;
    };
    const writeBorder = (b) => el('border', {}, SIDES.map((side) => {
        const s = b && b[side];
        return s ? el(side, { style: s.style }, s.color === undefined ? '<color auto="1"/>' : writeColor('color', s.color)) : '<' + side + '/>';
    }).join('') + '<diagonal/>');

    // `border` as people give it: true, 'thin', { style, color }, or by side.
    const wholeBorder = (v) => {
        if (v === null || v === false || v === 'none') return undefined;
        const one = (s) => {
            const o = s === true ? { style: 'thin' } : typeof s === 'string' ? { style: s } : { style: s.style || 'thin', color: s.color };
            if (!BORDERS.includes(o.style)) throw new TypeError("style: a border is " + BORDERS.slice(0, 7).join(', ') + "; not '" + o.style + "'");
            return o;
        };
        const sides = {};
        const bySide = typeof v === 'object' && SIDES.some((s) => s in v);
        for (const s of SIDES) {
            const x = bySide ? v[s] : v;
            if (x) sides[s] = one(x);
        }
        return Object.keys(sides).length ? sides : undefined;
    };
    const ALIGN = { left: 'left', center: 'center', right: 'right', justify: 'justify', fill: 'fill', general: 'general', centerContinuous: 'centerContinuous', distributed: 'distributed' };

    const checkStyle = (s) => {
        if (!s || typeof s !== 'object') throw new TypeError('a style is an object');
        for (const k in s) if (!KEYS.includes(k)) throw new TypeError("a style has no '" + k + "'; it has " + KEYS.join(', '));
        const out = { ...s };
        if ('border' in s) out.border = wholeBorder(s.border);
        if (typeof s.format === 'string' && s.format.toLowerCase() in NAMED_FORMATS) out.format = NAMED_FORMATS[s.format.toLowerCase()];
        if (s.fill === null || s.fill === false || s.fill === 'none') out.fill = undefined;
        if (s.color === null) out.color = undefined;
        for (const k of ['color', 'fill']) if (typeof out[k] === 'string') out[k] = '#' + needColor(out[k], 'style');
        if (s.align && !(s.align in ALIGN)) throw new TypeError("style: align is left, center, right or justify, not '" + s.align + "'");
        if (s.valign && !['top', 'middle', 'center', 'bottom', 'justify', 'distributed'].includes(s.valign)) throw new TypeError("style: valign is top, middle or bottom, not '" + s.valign + "'");
        return out;
    };

    class Styles {
        constructor() {
            this.fonts = [];
            this.fills = [];
            this.borders = [];
            this.formats = new Map();  // custom number formats by id
            this.xfs = [];             // what the cells' format numbers mean, as styles
            this.keys = new Map();     // a style's JSON to its number
            this.dxfs = [];
            this.kept = {};
            this.source = null;        // the file's part, which is added to
            this.had = this.hadDxfs = 0;
            this.likes = new Map();    // a new style's number to the one it was made from
            this.base = { font: 'Calibri', size: 11 };
            this.dirty = true;
        }
        static fresh() {
            const s = new Styles();
            s.add({});
            return s;
        }
        static read(bytes) {
            const s = new Styles(), source = new Source(bytes), { root } = source;
            const list = (group, name) => kids(kid(root, group), name);
            for (const f of list('numFmts', 'numFmt')) s.formats.set(Number(f.attrs.numFmtId), f.attrs.formatCode);
            const fonts = list('fonts', 'font').map(readFont), fills = list('fills', 'fill').map(readFill), borders = list('borders', 'border').map(readBorder);
            if (fonts[0]) s.base = { font: fonts[0].font || 'Calibri', size: fonts[0].size || 11, color: fonts[0].color };
            for (const x of list('cellXfs', 'xf')) {
                const a = x.attrs, style = { ...(fonts[Number(a.fontId || 0)] || {}) };
                if (style.font === s.base.font) delete style.font;
                if (style.size === s.base.size) delete style.size;
                if (JSON.stringify(style.color) === JSON.stringify(s.base.color)) delete style.color;
                const fill = fills[Number(a.fillId || 0)], border = borders[Number(a.borderId || 0)], id = Number(a.numFmtId || 0);
                if (fill !== undefined) style.fill = fill;
                if (border) style.border = border;
                const code = s.formats.has(id) ? s.formats.get(id) : BUILTIN[id];
                if (code) style.format = code;
                const al = kid(x, 'alignment');
                if (al) {
                    const v = al.attrs;
                    if (v.horizontal && v.horizontal !== 'general') style.align = v.horizontal;
                    if (v.vertical) style.valign = v.vertical === 'center' ? 'middle' : v.vertical;
                    if (flag({ attrs: v }, 'wrapText') && v.wrapText !== undefined) style.wrap = true;
                    if (v.shrinkToFit === '1' || v.shrinkToFit === 'true') style.shrink = true;
                    if (v.textRotation && v.textRotation !== '0') style.rotate = Number(v.textRotation);
                    if (v.indent && v.indent !== '0') style.indent = Number(v.indent);
                }
                const p = kid(x, 'protection');
                if (p && (p.attrs.locked === '0' || p.attrs.locked === 'false')) style.locked = false;
                if (p && (p.attrs.hidden === '1' || p.attrs.hidden === 'true')) style.hidden = true;
                s.push(style);
            }
            if (!s.xfs.length) s.push({});
            // Not one in the strict format, whose namespace is another.
            else if (source.plain && source.cut(root.from, kids(root)[0].from).includes('"' + NS.s + '"')) s.source = source;
            s.dxfs = list('dxfs', 'dxf').map(serialize);
            s.had = s.xfs.length;
            s.hadDxfs = s.dxfs.length;
            for (const name of ['tableStyles', 'colors']) if (kid(root, name)) s.kept[name] = serialize(kid(root, name));
            return s;
        }
        push(style) {
            const key = JSON.stringify(KEYS.map((k) => style[k] === undefined ? 0 : style[k]));
            const id = this.xfs.length;
            this.xfs.push(style);
            if (!this.keys.has(key)) this.keys.set(key, id);
            this.dirty = true;
            return id;
        }
        // The number of a style, made when it is new; from that numbered `like`, if from any.
        add(style, like) {
            const s = {};
            for (const k of KEYS) if (style[k] !== undefined && style[k] !== false || (k === 'locked' && style[k] === false)) s[k] = style[k];
            if (s.format === '') delete s.format;
            const key = JSON.stringify(KEYS.map((k) => s[k] === undefined ? 0 : s[k]));
            const have = this.keys.get(key);
            if (have !== undefined) return have;
            const id = this.push(s);
            if (like !== undefined) this.likes.set(id, like);
            return id;
        }
        get(id) { return this.xfs[id] || this.xfs[0]; }
        // Style `id` with `patch` over it.
        over(id, patch) {
            const old = this.get(id), s = { ...old, ...patch };
            if (old.border && patch.border && typeof patch.border === 'object') s.border = { ...old.border, ...patch.border };
            return this.add(s, id < this.xfs.length ? id : 0);
        }
        // By format number: 1 a date's, 2 a time's.
        dateKinds() {
            return Uint8Array.from(this.xfs, (s) => s.format ? office.dateKind(s.format) : 0);
        }
        dxf(style) {
            const s = checkStyle(style);
            const font = s.bold || s.italic || s.color !== undefined || s.underline || s.strike
                ? el('font', {}, [s.bold && '<b/>', s.italic && '<i/>', s.strike && '<strike/>', s.underline && '<u/>', writeColor('color', s.color)]) : '';
            const fill = s.fill !== undefined ? el('fill', {}, el('patternFill', {}, writeColor('bgColor', s.fill))) : '';
            this.dxfs.push(el('dxf', {}, font + fill));
            return this.dxfs.length - 1;
        }
        // The file's part with the new styles after its own: the styles by name, the
        // theme's fonts and all else a style has beside what is read stay.
        amended() {
            const { source } = this, { root } = source, count = (group) => kids(kid(root, group)).length;
            const added = { numFmts: [], fonts: [], fills: [], borders: [], cellXfs: [], dxfs: this.dxfs.slice(this.hadDxfs) };
            const at = (group, xml) => {
                const i = added[group].indexOf(xml);
                return count(group) + (i >= 0 ? i : added[group].push(xml) - 1);
            };
            const formats = new Map([...this.formats].map(([id, code]) => [code, id]));
            for (const id in BUILTIN) if (BUILTIN[id] && !this.formats.has(Number(id)) && !formats.has(BUILTIN[id]) && !LOCAL.includes(Number(id))) formats.set(BUILTIN[id], Number(id));
            let last = Math.max(163, ...this.formats.keys());
            const formatId = (code) => {
                if (!code) return 0;
                if (!formats.has(code)) {
                    formats.set(code, ++last);
                    added.numFmts.push(el('numFmt', { numFmtId: last, formatCode: code }));
                }
                return formats.get(code);
            };
            const fonts = kids(kid(root, 'fonts'), 'font');
            const xfs = kids(kid(root, 'cellXfs'), 'xf').map((x) => {
                const a = x.attrs, num = (k) => Number(a[k] || 0), font = fonts[num('fontId')];
                return {
                    font: num('fontId'), fill: num('fillId'), border: num('borderId'), format: num('numFmtId'), named: num('xfId'), quote: a.quotePrefix, placed: kid(x, 'alignment') ? serialize(kid(x, 'alignment')) : '',
                    more: kids(font).filter((n) => n.name === 'family' || n.name === 'charset').map(serialize).join(''), scheme: kid(font, 'scheme') ? serialize(kid(font, 'scheme')) : '',
                };
            });
            for (let i = this.had; i < this.xfs.length; i++) {
                const like = this.likes.get(i) || 0, s = this.xfs[i], was = this.xfs[like], x = { ...xfs[like] };
                const differs = (...names) => names.some((k) => JSON.stringify(s[k]) !== JSON.stringify(was[k]));
                if (differs('font')) x.more = x.scheme = '';
                if (differs(...FONT)) x.font = at('fonts', writeFont({ ...this.base, ...s }, x.more + x.scheme));
                if (differs('fill')) x.fill = s.fill === undefined ? 0 : at('fills', writeFill(s.fill));
                if (differs('border')) x.border = at('borders', writeBorder(s.border));
                if (differs('format')) x.format = formatId(s.format);
                if (differs(...PLACED)) x.placed = writeAlignment(s);
                xfs.push(x);
                const guard = writeGuard(s);
                added.cellXfs.push(el('xf', {
                    numFmtId: x.format, fontId: x.font, fillId: x.fill, borderId: x.border, xfId: x.named, quotePrefix: x.quote, applyNumberFormat: 1, applyFont: 1, applyFill: 1, applyBorder: 1,
                    applyAlignment: x.placed ? 1 : undefined, applyProtection: guard ? 1 : undefined,
                }, x.placed + guard));
            }
            let out = HEAD + source.cut(root.from, kids(root)[0].from);
            for (const group of ['numFmts', 'fonts', 'fills', 'borders', 'cellStyleXfs', 'cellXfs', 'cellStyles', 'dxfs', 'tableStyles', 'colors', 'extLst']) {
                const node = kid(root, group), more = added[group] || [], n = count(group), xml = node ? source.cut(node.from, node.to) : '', end = xml.lastIndexOf('</');
                if (!more.length) out += xml;
                else if (!n) out += el(group, { count: more.length }, more);
                else out += xml.slice(0, end).replace(/^(<[^>]*?\scount\s*=\s*)("[^"]*"|'[^']*')/, (m, a) => a + '"' + (n + more.length) + '"') + more.join('') + xml.slice(end);
            }
            return out + '</styleSheet>';
        }
        write() {
            if (this.source) return this.amended();
            const lists = { fonts: [], fills: ['<fill><patternFill patternType="none"/></fill>', '<fill><patternFill patternType="gray125"/></fill>'], borders: [writeBorder()] };
            const at = (list, xml) => {
                const i = lists[list].indexOf(xml);
                return i >= 0 ? i : lists[list].push(xml) - 1;
            };
            at('fonts', writeFont({ ...this.base }));
            const formats = new Map();
            for (const id in BUILTIN) if (BUILTIN[id] && !this.formats.has(Number(id))) formats.set(BUILTIN[id], Number(id));
            for (const id of LOCAL) formats.delete(BUILTIN[id]);
            const custom = [];
            const formatId = (code) => {
                if (!code) return 0;
                if (!formats.has(code)) {
                    formats.set(code, 164 + custom.length);
                    custom.push(el('numFmt', { numFmtId: 164 + custom.length, formatCode: code }));
                }
                return formats.get(code);
            };
            const xfs = this.xfs.map((s) => {
                const font = at('fonts', writeFont({ ...this.base, ...s })), fill = at('fills', writeFill(s.fill)), border = at('borders', writeBorder(s.border)), num = formatId(s.format);
                const align = writeAlignment(s), guard = writeGuard(s);
                return el('xf', {
                    numFmtId: num, fontId: font, fillId: fill, borderId: border, xfId: 0, applyNumberFormat: num ? 1 : undefined, applyFont: font ? 1 : undefined,
                    applyFill: fill ? 1 : undefined, applyBorder: border ? 1 : undefined, applyAlignment: align ? 1 : undefined, applyProtection: guard ? 1 : undefined,
                }, align + guard);
            });
            const group = (name, items) => items.length ? el(name, { count: items.length }, items) : '';
            return HEAD + el('styleSheet', { xmlns: NS.s }, [
                group('numFmts', custom), group('fonts', lists.fonts), group('fills', lists.fills), group('borders', lists.borders),
                '<cellStyleXfs count="1"><xf numFmtId="0" fontId="0" fillId="0" borderId="0"/></cellStyleXfs>',
                group('cellXfs', xfs), '<cellStyles count="1"><cellStyle name="Normal" xfId="0" builtinId="0"/></cellStyles>',
                el('dxfs', { count: this.dxfs.length }, this.dxfs),
                this.kept.tableStyles || '<tableStyles count="0" defaultTableStyle="TableStyleMedium2" defaultPivotStyle="PivotStyleLight16"/>',
                this.kept.colors,
            ]);
        }
    }

    // ---- tables ------------------------------------------------------------------------

    const TOTALS = { sum: 109, average: 101, count: 103, countNums: 102, max: 104, min: 105, stdDev: 107, var: 110 };

    // The attributes of an element but those in `names` and those of other namespaces.
    const others = (node, ...names) => {
        const out = {};
        if (node) for (const k in node.attrs) if (!k.includes(':') && !names.includes(k)) out[k] = node.attrs[k];
        return out;
    };
    // Null for one that does not say where it is.
    const readTable = (reader, part) => {
        const source = new Source(reader.bytes(part)), { root } = source;
        if (!root.attrs.ref || !parseRef(root.attrs.ref)) return null;
        const a = root.attrs, info = kid(root, 'tableStyleInfo'), sort = kid(root, 'sortState'), columns = kids(kid(root, 'tableColumns'), 'tableColumn');
        return {
            // What there are no names for: attributes, what is filtered and sorted by, extensions.
            part, more: others(root, 'id', 'name', 'displayName', 'ref', 'headerRowCount', 'totalsRowCount', 'totalsRowShown'), look: info ? others(info, 'name', 'showRowStripes') : null,
            conditions: kids(kid(root, 'autoFilter'), 'filterColumn').map((c) => ({ column: Number((columns[Number(c.attrs.colId)] || { attrs: {} }).attrs.id), xml: source.take(c) })),
            sorted: sort ? { ref: a.ref, xml: source.take(sort) } : null, ext: source.extensions(),
            // A table's slicers know it and its columns by these numbers.
            id: Number(a.id) || undefined, name: a.displayName || a.name, area: needRef(a.ref), header: a.headerRowCount !== '0', totals: Number(a.totalsRowCount || 0) > 0,
            filter: !!kid(root, 'autoFilter'), style: info ? info.attrs.name || null : null,
            banded: !!info && info.attrs.showRowStripes === '1',
            columns: columns.map((c) => ({
                id: Number(c.attrs.id) || undefined, more: others(c, 'id', 'name', 'totalsRowFunction', 'totalsRowLabel'), mapped: kid(c, 'xmlColumnPr') ? source.take(kid(c, 'xmlColumnPr')) : '',
                arrays: others(kid(c, 'calculatedColumnFormula')),
                // A line end in a header is written _x000a_.
                name: (c.attrs.name || '').replace(/_x([0-9a-fA-F]{4})_/g, (m, h) => String.fromCharCode(parseInt(h, 16))), total: c.attrs.totalsRowFunction && c.attrs.totalsRowFunction !== 'custom' ? c.attrs.totalsRowFunction : undefined,
                label: c.attrs.totalsRowLabel,
                totalFormula: kid(c, 'totalsRowFormula') ? office.formulaFromFile(textOf(kid(c, 'totalsRowFormula'))) : undefined,
                formula: kid(c, 'calculatedColumnFormula') ? office.formulaFromFile(textOf(kid(c, 'calculatedColumnFormula'))) : undefined,
            })),
        };
    };
    const writeTable = (t, id) => {
        const data = { ...t.area, r1: t.area.r1 - (t.totals ? 1 : 0) };
        let last = Math.max(0, ...t.columns.map((c) => c.id || 0));
        const conditions = (t.conditions || []).map((c) => ({ xml: c.xml, i: t.columns.findIndex((x) => x.id === c.column) })).filter((c) => c.i >= 0).map((c) => c.xml.replace(/^(<[^>]*?\scolId=")\d+/, (m, a) => a + c.i));
        return HEAD + el('table', {
            xmlns: NS.s, ...t.more, id, name: t.name, displayName: t.name, ref: areaName(t.area), headerRowCount: t.header ? undefined : '0',
            totalsRowCount: t.totals ? 1 : undefined, totalsRowShown: t.totals ? undefined : '0',
        }, [
            t.header && t.filter && el('autoFilter', { ref: areaName(data) }, conditions),
            t.sorted && t.sorted.ref === areaName(t.area) && t.sorted.xml,
            el('tableColumns', { count: t.columns.length }, t.columns.map((c) => el('tableColumn', {
                ...c.more, id: c.id || ++last, name: c.name.replace(/\r?\n/g, '_x000a_'), totalsRowFunction: t.totals ? (c.totalFormula ? 'custom' : c.total) : undefined, totalsRowLabel: t.totals ? c.label : undefined,
            }, [
                c.formula && el('calculatedColumnFormula', c.arrays, esc(office.formulaToFile(c.formula))),
                t.totals && c.totalFormula && el('totalsRowFormula', {}, esc(office.formulaToFile(c.totalFormula))), c.mapped,
            ]))),
            (t.style || t.look) && el('tableStyleInfo', { name: t.style || undefined, showFirstColumn: '0', showLastColumn: '0', showColumnStripes: '0', ...t.look, showRowStripes: t.banded ? '1' : '0' }),
            t.ext && t.ext.length && el('extLst', {}, t.ext),
        ]);
    };

    // ---- XML kept as it was --------------------------------------------------------------

    const utf8 = new globalThis.TextDecoder('utf-8', { ignoreBOM: true });

    // A worksheet's or workbook's XML, to take elements out of as they were.
    class Source {
        constructor(xml) {
            this.root = office.parseXml(xml, true);
            const first = kids(this.root)[0], head = this.cut(this.root.from, first ? first.from : this.root.to), ignored = /\s([\w.-]+):Ignorable\s*=\s*(?:"[^"]*"|'[^']*')/.exec(head);
            this.names = new Map([...head.matchAll(/\sxmlns:([\w.-]+)\s*=\s*("[^"]*"|'[^']*')/g)].map((m) => [m[1], m[2]]));
            const r = this.names.get('r');
            // Its elements can stand beside those written here.
            this.plain = head.startsWith('<' + this.root.name) && (!r || r.slice(1, -1) === NS.r);
            this.names.delete('r');
            // What its root declares, for a root that holds what was taken.
            this.declared = !this.plain ? '' : [...this.names].map(([n, uri]) => ' xmlns:' + n + '=' + uri).join('') + (ignored && this.names.has(ignored[1]) ? ignored[0] : '');
        }
        cut(from, to) { return utf8.decode(this.root.bytes.subarray(from, to)); }
        // An element that stands alone, with what it needs of the root's declarations.
        take(node) {
            // Attributes are looked for in double quotes, as nearly all have them.
            return !this.plain || /<(?:[^>"]|"[^"]*")*?=\s*'/.test(this.cut(node.from, node.to)) ? serialize(node) : this.raw(node);
        }
        raw(node) {
            const xml = this.cut(node.from, node.to);
            const first = (node.ns || '') + /^<[^>]*/.exec(xml)[0], needed = [...this.names].filter(([n]) => new RegExp('[<\\s]' + n + ':').test(xml) && !first.includes('xmlns:' + n + '='));
            return xml.replace(/^<[^\s\/>]+/, (m) => m + (node.ns || '') + needed.map(([n, uri]) => ' xmlns:' + n + '=' + uri).join(''));
        }
        // The extensions of the root, each as XML.
        extensions() { return this.plain ? kids(kid(this.root, 'extLst'), 'ext').map((e) => this.raw(e)) : []; }
    }
    // The parts an extension names by relationship are all among `ids`.
    const extLinked = (xml, ids) => [...xml.matchAll(/\s[\w.-]+:id="([^"]*)"/g)].every((m) => ids.has(m[1]));
    // An extension with its elements of some kinds ('dataValidation|sparkline') put
    // through `f`; '' when nothing is left in it.
    const extRules = (xml, kinds, f) => {
        const now = xml.replace(new RegExp('<((?:[\\w.-]+:)?(?:' + kinds + '))(?:\\s[^>]*)?>[\\s\\S]*?</\\1>', 'g'), (m) => f(m));
        if (now === xml) return xml;
        const count = (now.match(/<(?:[\w.-]+:)?dataValidation[\s>]/g) || []).length;
        const out = now
            .replace(/<((?:[\w.-]+:)?sparklineGroup)(?:\s[^>]*)?>[\s\S]*?<\/\1>/g, (m) => /<\/(?:[\w.-]+:)?sparkline>/.test(m) ? m : '')
            .replace(/<((?:[\w.-]+:)?(?:conditionalFormattings|dataValidations|sparklineGroups|ignoredErrors|protectedRanges))(?:\s[^>]*)?>\s*<\/\1>/g, '')
            .replace(/(<(?:[\w.-]+:)?dataValidations\s[^>]*?count=")\d+/, (m, a) => a + count);
        return /^<[^>]*>\s*<\/[^>]*>$/.test(out) ? '' : out;
    };

    // The cell metadata (from 1) that marks a formula which spills; 0 for none.
    const spillMetadata = (root) => {
        const type = kids(kid(root, 'metadataTypes'), 'metadataType').findIndex((t) => t.attrs.name === 'XLDAPR') + 1;
        return type ? kids(kid(root, 'cellMetadata'), 'bk').findIndex((b) => kids(b, 'rc').some((c) => Number(c.attrs.t) === type)) + 1 : 0;
    };
    const SPILLS = HEAD + '<metadata xmlns="' + NS.s + '" xmlns:xda="http://schemas.microsoft.com/office/spreadsheetml/2017/dynamicarray"><metadataTypes count="1"><metadataType name="XLDAPR" minSupportedVersion="120000" copy="1" pasteAll="1" pasteValues="1" merge="1" splitFirst="1" rowColShift="1" clearFormats="1" clearComments="1" assign="1" coerce="1" cellMeta="1"/></metadataTypes>'
        + '<futureMetadata name="XLDAPR" count="1"><bk><extLst><ext uri="{bdbb8cdc-fa1e-496e-a857-3c3f30c029c3}"><xda:dynamicArrayProperties fDynamic="1" fCollapsed="0"/></ext></extLst></bk></futureMetadata><cellMetadata count="1"><bk><rc t="1" v="0"/></bk></cellMetadata></metadata>';

    // ---- drawings ------------------------------------------------------------------------

    const PALETTE = ['4472C4', 'ED7D31', 'A5A5A5', 'FFC000', '5B9BD5', '70AD47', '264478', '9E480E', '636363', '997300'];
    const CHARTS = ['column', 'bar', 'line', 'area', 'pie', 'doughnut', 'scatter'];

    const solid = (rgb) => el('a:solidFill', {}, el('a:srgbClr', { val: rgb }));
    const richText = (text, size, bold) => el('c:tx', {}, el('c:rich', {}, '<a:bodyPr/><a:lstStyle/>' + el('a:p', {}, [
        el('a:pPr', {}, el('a:defRPr', { sz: size * 100, b: bold ? '1' : '0' })), el('a:r', {}, el('a:rPr', { lang: 'en-US', sz: size * 100, b: bold ? '1' : '0' }) + el('a:t', {}, esc(text)))])));
    const title = (text, size) => el('c:title', {}, richText(text, size, true) + '<c:overlay val="0"/>');

    // `series`: [{ name | nameRef, values: { ref, cells, format }, categories: same, color }], `ref` with
    // its sheet, `cells` what is in them now, so the chart shows before Excel reads the sheet.
    const chartPart = (o, series) => {
        const type = o.type, round = type === 'pie' || type === 'doughnut', points = type === 'scatter';
        const stacked = o.stacked && (type === 'column' || type === 'bar' || type === 'area' || type === 'line');
        const numbers = (x) => el('c:numRef', {}, el('c:f', {}, esc(x.ref)) + el('c:numCache', {}, [
            el('c:formatCode', {}, esc(x.format || 'General')), el('c:ptCount', { val: x.cells.length }),
            ...x.cells.map((v, i) => typeof v === 'number' ? el('c:pt', { idx: i }, el('c:v', {}, String(v))) : ''),
        ]));
        const texts = (x) => el('c:strRef', {}, el('c:f', {}, esc(x.ref)) + el('c:strCache', {}, [
            el('c:ptCount', { val: x.cells.length }), ...x.cells.map((v, i) => v === null || v === '' ? '' : el('c:pt', { idx: i }, el('c:v', {}, esc(v)))),
        ]));
        const either = (x) => x.cells.every((v) => v === null || typeof v === 'number') && x.cells.some((v) => v !== null) ? numbers(x) : texts(x);
        const ser = series.map((s, i) => {
            const rgb = s.color ? needColor(s.color, 'chart') : PALETTE[i % PALETTE.length];
            const line = el('a:ln', { w: 28575, cap: 'rnd' }, solid(rgb) + '<a:round/>');
            return el('c:ser', {}, [
                el('c:idx', { val: i }), el('c:order', { val: i }),
                s.nameRef ? el('c:tx', {}, texts(s.nameRef)) : s.name ? el('c:tx', {}, el('c:v', {}, esc(s.name))) : '',
                !round && el('c:spPr', {}, type === 'line' ? line : points ? (o.lines ? line : '<a:ln w="19050"><a:noFill/></a:ln>') : solid(rgb)),
                (type === 'column' || type === 'bar') && '<c:invertIfNegative val="0"/>',
                type === 'line' && !o.markers && '<c:marker><c:symbol val="none"/></c:marker>',
                points && el('c:marker', {}, '<c:symbol val="circle"/><c:size val="6"/>' + el('c:spPr', {}, solid(rgb))),
                ...(round ? s.values.cells.map((v, k) => el('c:dPt', {}, el('c:idx', { val: k }) + '<c:bubble3D val="0"/>' + el('c:spPr', {}, solid(PALETTE[k % PALETTE.length])))) : []),
                o.labels && el('c:dLbls', {}, [
                    '<c:spPr><a:noFill/><a:ln><a:noFill/></a:ln></c:spPr><c:showLegendKey val="0"/>', el('c:showVal', { val: o.labels === 'percent' && round ? '0' : '1' }),
                    '<c:showCatName val="0"/><c:showSerName val="0"/>', el('c:showPercent', { val: o.labels === 'percent' && round ? '1' : '0' }), '<c:showBubbleSize val="0"/>']),
                points ? s.categories && el('c:xVal', {}, either(s.categories)) : s.categories && el('c:cat', {}, either(s.categories)),
                el(points ? 'c:yVal' : 'c:val', {}, numbers(s.values)),
                (type === 'line' || points) && el('c:smooth', { val: o.smooth ? '1' : '0' }),
            ]);
        });
        const grouping = (plain) => el('c:grouping', { val: stacked ? (o.stacked === 'percent' ? 'percentStacked' : 'stacked') : plain });
        const ids = '<c:axId val="111111111"/><c:axId val="222222222"/>';
        const plot = type === 'column' || type === 'bar'
            ? el('c:barChart', {}, [el('c:barDir', { val: type === 'bar' ? 'bar' : 'col' }), grouping('clustered'), '<c:varyColors val="0"/>', ...ser, '<c:gapWidth val="100"/>', stacked && '<c:overlap val="100"/>', ids])
            : type === 'line' ? el('c:lineChart', {}, [grouping('standard'), '<c:varyColors val="0"/>', ...ser, '<c:marker val="1"/>', ids])
            : type === 'area' ? el('c:areaChart', {}, [grouping('standard'), '<c:varyColors val="0"/>', ...ser, ids])
            : points ? el('c:scatterChart', {}, [el('c:scatterStyle', { val: 'lineMarker' }), '<c:varyColors val="0"/>', ...ser, ids])
            : type === 'pie' ? el('c:pieChart', {}, ['<c:varyColors val="1"/>', ...ser, '<c:firstSliceAng val="0"/>'])
            : el('c:doughnutChart', {}, ['<c:varyColors val="1"/>', ...ser, '<c:firstSliceAng val="0"/><c:holeSize val="55"/>']);
        const axis = (kind, id, cross, pos, a, grid) => el('c:' + kind, {}, [
            el('c:axId', { val: id }), el('c:scaling', {}, ['<c:orientation val="minMax"/>', a.max !== undefined && el('c:max', { val: a.max }), a.min !== undefined && el('c:min', { val: a.min })]),
            '<c:delete val="0"/>', el('c:axPos', { val: pos }),
            grid && '<c:majorGridlines><c:spPr><a:ln w="9525"><a:solidFill><a:srgbClr val="D9D9D9"/></a:solidFill></a:ln></c:spPr></c:majorGridlines>',
            a.title && title(a.title, 10), el('c:numFmt', { formatCode: a.format || 'General', sourceLinked: a.format ? '0' : '1' }),
            '<c:majorTickMark val="none"/><c:minorTickMark val="none"/><c:tickLblPos val="nextTo"/>',
            el('c:crossAx', { val: cross }), '<c:crosses val="autoZero"/>',
            kind === 'catAx' ? '<c:auto val="1"/><c:lblAlgn val="ctr"/><c:lblOffset val="100"/><c:noMultiLvlLbl val="0"/>' : '<c:crossBetween val="' + (points || type === 'area' ? 'midCat' : 'between') + '"/>',
        ]);
        const flat = type === 'bar', x = typeof o.x === 'string' ? { title: o.x } : o.x || {}, y = typeof o.y === 'string' ? { title: o.y } : o.y || {};
        const axes = round ? '' : axis(points ? 'valAx' : 'catAx', 111111111, 222222222, flat ? 'l' : 'b', x, false) + axis('valAx', 222222222, 111111111, flat ? 'b' : 'l', y, true);
        const legend = o.legend === undefined ? (series.length > 1 || round ? 'right' : false) : o.legend === true ? 'right' : o.legend;
        return HEAD + el('c:chartSpace', xmlns('c', 'a', 'r'), [
            '<c:roundedCorners val="0"/>',
            el('c:chart', {}, [
                o.title ? title(o.title, 14) : '', el('c:autoTitleDeleted', { val: o.title ? '0' : '1' }),
                el('c:plotArea', {}, '<c:layout/>' + plot + axes),
                legend && el('c:legend', {}, el('c:legendPos', { val: { right: 'r', left: 'l', top: 't', bottom: 'b' }[legend] || 'r' }) + '<c:overlay val="0"/>'),
                '<c:plotVisOnly val="1"/><c:dispBlanksAs val="gap"/>',
            ]),
        ]);
    };

    // Where a drawing is: from a cell, or `dx` and `dy` inside it, `width` by
    // `height`, all in pixels.
    const anchor = (at, width, height, inner, dx = 0, dy = 0) => el('xdr:oneCellAnchor', {}, [
        el('xdr:from', {}, [textEl('xdr:col', at.c0), textEl('xdr:colOff', Math.round(dx * 9525)), textEl('xdr:row', at.r0), textEl('xdr:rowOff', Math.round(dy * 9525))]),
        el('xdr:ext', { cx: Math.round(width * 9525), cy: Math.round(height * 9525) }), inner, '<xdr:clientData/>',
    ]);
    const chartFrame = (id, name, rel) => el('xdr:graphicFrame', { macro: '' }, [
        el('xdr:nvGraphicFramePr', {}, el('xdr:cNvPr', { id, name }) + '<xdr:cNvGraphicFramePr/>'),
        '<xdr:xfrm><a:off x="0" y="0"/><a:ext cx="0" cy="0"/></xdr:xfrm>',
        el('a:graphic', {}, el('a:graphicData', { uri: NS.c }, el('c:chart', { 'xmlns:c': NS.c, 'r:id': rel }))),
    ]);
    const pictureFrame = (id, name, alt, rel, width, height) => el('xdr:pic', {}, [
        el('xdr:nvPicPr', {}, el('xdr:cNvPr', { id, name, descr: alt }) + '<xdr:cNvPicPr><a:picLocks noChangeAspect="1"/></xdr:cNvPicPr>'),
        el('xdr:blipFill', {}, el('a:blip', { 'r:embed': rel }) + '<a:stretch><a:fillRect/></a:stretch>'),
        el('xdr:spPr', {}, el('a:xfrm', {}, '<a:off x="0" y="0"/>' + el('a:ext', { cx: Math.round(width * 9525), cy: Math.round(height * 9525) })) + '<a:prstGeom prst="rect"><a:avLst/></a:prstGeom>'),
    ]);

    // The pictures already in a drawing: [{ at, part }].
    const drawnPictures = (reader, part) => {
        const out = [], rels = new Map(reader.rels(part).map((r) => [r.id, r]));
        for (const a of kids(reader.xml(part))) {
            const from = kid(a, 'xdr:from');
            const at = from ? refName(Number(textOf(kid(from, 'xdr:row'))), Number(textOf(kid(from, 'xdr:col')))) : 'A1';
            const blip = path(a, 'xdr:pic', 'xdr:blipFill', 'a:blip'), rel = blip && rels.get(blip.attrs['r:embed']);
            if (rel && !rel.external && reader.has(rel.target)) out.push({ at, part: rel.target });
        }
        return out;
    };

    office.sheetParts = {
        colName, colNumber, refName, areaName, absolute, parseRef, needRef, quoteSheet, MAX_ROW, MAX_COL, BUILTIN, Styles, checkStyle, TOTALS, readTable, writeTable,
        others, Source, extLinked, extRules, spillMetadata, SPILLS,
        CHARTS, chartPart, anchor, chartFrame, pictureFrame, drawnPictures, color,
    };
})();
