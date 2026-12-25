// The documents of Word 97 to 2003 (.doc) for bro.doc.read.
//
// The text is one string, characters by number (cp). Pieces say where in the file
// each stretch of it is (fc), and looks are kept for stretches of the file: a list of
// changes (sprms) to those of a style.

(function () {
    const office = globalThis.__bro_office;
    const { art } = office;

    const COLORS = [undefined, '#000000', '#0000FF', '#00FFFF', '#00FF00', '#FF00FF', '#FF0000', '#FFFF00', '#FFFFFF', '#000080', '#008080', '#008000', '#800080', '#800000', '#808000', '#808080', '#C0C0C0'];
    const TOGGLES = { 0x0835: 'bold', 0x0836: 'italic', 0x0837: 'strike', 0x2A53: 'strike', 0x083A: 'smallCaps', 0x083B: 'caps', 0x083C: 'hidden', 0x0800: 'deleted' };
    const RUN = ['bold', 'italic', 'underline', 'strike', 'caps', 'smallCaps', 'script', 'size', 'color', 'background', 'font'];
    const PARA = ['align', 'before', 'after', 'indent', 'firstIndent', 'line', 'keepNext', 'pageBreakBefore', 'fill'];
    // The places in the table of tables.
    const T = { styles: 1, noteRefs: 2, noteTexts: 3, sections: 6, headers: 11, runs: 12, paras: 13, fonts: 15, bookmarks: 21, bookmarkStarts: 22, pieces: 33, shapes: 40, endRefs: 46, endTexts: 47, drawings: 50, boxes: 56, lists: 73, listUses: 74 };

    // The changes in a stretch of bytes: [number, place, size].
    const changes = function* (b, from, to) {
        const u16 = (at) => b[at] | b[at + 1] << 8;
        for (let at = from; at + 2 < to + 1;) {
            const op = u16(at);
            at += 2;
            let size = [1, 1, 2, 4, 2, 2, 0, 3][op >> 13];
            if (op >> 13 === 6) {
                if (op === 0xD608) {
                    size = u16(at) - 1;
                    at += 2;
                } else if (op === 0xC615 && b[at] === 255) {
                    const deleted = b[at + 1] * 4, added = b[at + 2 + deleted] * 3;
                    at++;
                    size = 2 + deleted + added;
                } else size = b[at++];
            }
            if (!(size >= 0) || at + size > to) return;
            yield [op, at, size];
            at += size;
        }
    };
    const colorRef = (b, at) => b[at + 3] === 0xFF ? undefined : '#' + [0, 1, 2].map((i) => b[at + i].toString(16).padStart(2, '0')).join('').toUpperCase();
    const shade = (b, at, size) => size < 10 ? undefined : (b[at + 8] | b[at + 9] << 8) === 1 ? colorRef(b, at) : colorRef(b, at + 4);
    const oldShade = (n) => n === 0xFFFF ? undefined : n >> 10 === 1 ? COLORS[n & 31] : COLORS[n >> 5 & 31];

    class DocFile {
        constructor(file) {
            this.file = file;
            const b = this.b = file.read('WordDocument'), v = this.v = art.viewOf(b);
            if (b.length < 0x400 || v.getUint16(0, true) !== 0xA5EC) throw new Error('bro.doc.read: the file is damaged');
            if (v.getUint16(2, true) < 0xC1) throw new Error('bro.doc.read: this is a document of Word 95 or before, which is not read');
            const flags = v.getUint16(10, true);
            if (flags & 0x100) throw new Error('bro.doc.read: the file is encrypted with a password');
            this.t = file.read(flags & 0x200 ? '1Table' : '0Table') || new Uint8Array(0);
            this.tv = art.viewOf(this.t);
            this.data = file.read('Data') || new Uint8Array(0);
            const long = (at) => v.getInt32(at, true);
            // The text, then the notes, headers, macros, comments, end notes and boxes.
            const parts = [long(0x4C), long(0x50), long(0x54), long(0x58), long(0x5C), long(0x60), long(0x64)], starts = [0];
            for (const n of parts) starts.push(starts[starts.length - 1] + Math.max(0, n));
            [, this.notesAt, this.headersAt, , , this.endsAt, this.boxesAt] = starts;
            this.length = starts[1];
            this.readPieces();
            this.runSpans = this.readPages(T.runs, false);
            this.paraSpans = this.readPages(T.paras, true);
            this.readFonts();
            this.readStyles();
            this.readLists();
            this.readDrawings();
            this.readMarks();
        }
        place(i) {
            const at = this.v.getUint32(0x9A + i * 8, true), size = this.v.getUint32(0x9E + i * 8, true);
            return at + size <= this.t.length ? [at, size] : [0, 0];
        }
        // A table of places, with something of `size` bytes for each: { at: [cps], data: place }.
        plc(i, size) {
            const [at, length] = this.place(i), n = length < 4 ? 0 : Math.floor((length - 4) / (4 + size));
            return { at: n ? Array.from({ length: n + 1 }, (_, k) => this.tv.getUint32(at + k * 4, true)) : [], data: at + (n + 1) * 4, count: n };
        }

        // ---- where things are ----------------------------------------------------------------

        readPieces() {
            const [from, size] = this.place(T.pieces), end = Math.min(from + size, this.t.length - 5);
            this.pieces = [];
            let at = from, text = '';
            while (at < end && this.t[at] === 1) at += 3 + this.tv.getUint16(at + 1, true);
            if (at < end && this.t[at] === 2) {
                const n = Math.floor((this.tv.getUint32(at + 1, true) - 4) / 12), cps = at + 5, data = cps + (n + 1) * 4;
                if (data + n * 8 > this.t.length) throw new Error('bro.doc.read: the file is damaged');
                for (let i = 0; i < n; i++) {
                    const cp = this.tv.getUint32(cps + i * 4, true), to = this.tv.getUint32(cps + i * 4 + 4, true), raw = this.tv.getUint32(data + i * 8 + 2, true), wide = !(raw & 0x40000000), fc = wide ? raw : (raw & 0x3FFFFFFF) / 2, bytes = (to - cp) * (wide ? 2 : 1);
                    if (to < cp || fc + bytes > this.b.length) throw new Error('bro.doc.read: the file is damaged');
                    this.pieces.push({ cp, to, fc, width: wide ? 2 : 1 });
                    text += wide ? this.wide(this.b, fc, to - cp) : office.windows(office.latin(this.b, fc, fc + bytes));
                }
            }
            this.text = text;
        }
        wide(b, at, count) {
            const v = art.viewOf(b), list = [];
            let out = '';
            for (let i = 0; i < count && at + i * 2 + 2 <= b.length; i++) {
                list.push(v.getUint16(at + i * 2, true));
                if (list.length === 4096) out += String.fromCharCode.apply(null, list.splice(0));
            }
            return out + String.fromCharCode.apply(null, list);
        }
        pieceOf(cp) {
            let lo = 0, hi = this.pieces.length - 1;
            while (lo < hi) {
                const mid = (lo + hi + 1) >> 1;
                if (this.pieces[mid].cp <= cp) lo = mid;
                else hi = mid - 1;
            }
            return this.pieces[lo];
        }
        // The pages that list the looks of runs or paragraphs: [{ from, to, at, end, style }].
        readPages(which, paras) {
            const pages = this.plc(which, 4), out = [], { b, v } = this;
            for (let i = 0; i < pages.count; i++) {
                const page = (this.tv.getUint32(pages.data + i * 4, true) & 0x3FFFFF) * 512;
                if (page + 512 > b.length) continue;
                const n = b[page + 511];
                for (let k = 0; k < n; k++) {
                    const span = { from: v.getUint32(page + k * 4, true), to: v.getUint32(page + k * 4 + 4, true), at: 0, end: 0, style: 0 }, offset = b[page + (n + 1) * 4 + k * (paras ? 13 : 1)] * 2;
                    if (offset && !paras) Object.assign(span, { at: page + offset + 1, end: Math.min(page + 512, page + offset + 1 + b[page + offset]) });
                    if (offset && paras) {
                        const near = b[page + offset], at = page + offset + (near ? 1 : 2), size = near ? near * 2 - 1 : b[page + offset + 1] * 2;
                        if (size >= 2) Object.assign(span, { style: v.getUint16(at, true), at: at + 2, end: Math.min(page + 512, at + size) });
                    }
                    out.push(span);
                }
            }
            return out.sort((x, y) => x.from - y.from);
        }
        spanAt(spans, fc) {
            let lo = 0, hi = spans.length;
            while (lo < hi) {
                const mid = (lo + hi) >> 1;
                if (spans[mid].to <= fc) lo = mid + 1;
                else hi = mid;
            }
            return spans[lo] || null;
        }

        // ---- fonts, styles and lists ------------------------------------------------------------

        readFonts() {
            const [from, size] = this.place(T.fonts), end = from + size;
            this.fonts = [];
            for (let at = from + 4; at < end; at += this.t[at] + 1) this.fonts.push(this.wide(this.t, at + 40, Math.max(0, (this.t[at] - 39) >> 1)).replace(/\0[^]*$/, ''));
        }
        readStyles() {
            const [from, size] = this.place(T.styles), { t, tv } = this, end = from + size, raw = [];
            this.styles = [];
            if (!size) return;
            const head = tv.getUint16(from, true), count = tv.getUint16(from + 2, true), base = tv.getUint16(from + 4, true), font = head >= 14 ? tv.getUint16(from + 14, true) : 0;
            for (let i = 0, at = from + 2 + head; i < count && at + 2 <= end; i++) {
                const length = tv.getUint16(at, true), s = at + 2;
                at = s + length + (length & 1);
                if (!length || at > end + 1) {
                    raw.push(null);
                    continue;
                }
                const letters = tv.getUint16(s + base, true), style = { number: tv.getUint16(s, true) & 0xFFF, kind: t[s + 2] & 15, base: tv.getUint16(s + 2, true) >> 4, name: this.wide(t, s + base + 2, letters), parts: [] };
                for (let k = 0, p = s + base + 2 + letters * 2 + 2, n = t[s + 4] & 15; k < n && p + 2 <= s + length; k++) {
                    const bytes = tv.getUint16(p, true);
                    style.parts.push([p + 2, Math.min(s + length, p + 2 + bytes)]);
                    p += 2 + bytes + (bytes & 1);
                }
                raw.push(style);
            }
            const first = { size: 10, ...(this.fonts[font] ? { font: this.fonts[font] } : {}) }, done = [];
            const make = (i, depth) => {
                const s = raw[i];
                if (!s) return null;
                if (done[i]) return done[i];
                const base = s.base !== 0xFFF && s.base !== i && depth < 20 ? make(s.base, depth + 1) : null, out = { number: s.number, kind: s.kind, name: s.name, run: base ? { ...base.run } : s.kind === 1 ? { ...first } : {}, para: base ? { ...base.para } : {} };
                const run = s.kind === 1 ? s.parts[1] : s.kind === 2 ? s.parts[0] : null;
                if (s.kind === 1 && s.parts[0]) this.changePara(out.para, t, s.parts[0][0] + 2, s.parts[0][1]);
                if (run) this.changeRun(out.run, t, run[0], run[1], base ? base.run : {});
                return done[i] = out;
            };
            this.styles = raw.map((_, i) => make(i, 0));
        }
        styleAt(i) { return this.styles[i] || this.styles[0] || { number: 0, name: 'Normal', run: { size: 10 }, para: {} }; }
        readLists() {
            const [from, size] = this.place(T.lists), [uses, usesSize] = this.place(T.listUses), { t, tv } = this;
            this.lists = [];
            if (!size || !usesSize) return;
            const count = tv.getUint16(from, true), lists = new Map(), order = [];
            for (let i = 0; i < count && from + 2 + (i + 1) * 28 <= t.length; i++) {
                const at = from + 2 + i * 28;
                order.push({ id: tv.getInt32(at, true), levels: t[at + 26] & 1 ? 1 : 9 });
            }
            let at = from + size;  // the levels come right after the table
            for (const l of order) {
                const levels = [];
                for (let k = 0; k < l.levels && at + 30 <= t.length; k++) {
                    levels.push({ start: tv.getInt32(at, true), kind: t[at + 4] });
                    at += 28 + t[at + 24] + t[at + 25];
                    at += 2 + tv.getUint16(at, true) * 2;
                }
                lists.set(l.id, levels);
            }
            for (let i = 0, n = tv.getUint32(uses, true); i < n && uses + 4 + (i + 1) * 16 <= t.length; i++) this.lists.push(lists.get(tv.getInt32(uses + 4 + i * 16, true)) || null);
        }

        // ---- looks ---------------------------------------------------------------------------------

        // Makes the changes to `look`, whose style has the look `base`.
        changeRun(look, b, from, to, base) {
            const u16 = (at) => b[at] | b[at + 1] << 8;
            for (const [op, at, size] of changes(b, from, to)) {
                const toggle = TOGGLES[op];
                if (toggle) {
                    look[toggle] = b[at] === 0x80 ? !!base[toggle] : b[at] === 0x81 ? !base[toggle] : b[at] !== 0;
                    continue;
                }
                switch (op) {
                    case 0x2A3E: look.underline = b[at] !== 0; break;
                    case 0x4A43: look.size = u16(at) / 2; break;
                    case 0x2A42: look.color = COLORS[b[at]]; break;
                    case 0x6870: look.color = colorRef(b, at); break;
                    case 0x2A48: look.script = [undefined, 'super', 'sub'][b[at]]; break;
                    case 0x4A4F: look.font = this.fonts[u16(at)] || look.font; break;
                    case 0x2A0C: look.background = COLORS[b[at]]; break;
                    case 0xCA71: look.background = shade(b, at, size) || look.background; break;
                    case 0x4866: look.background = oldShade(u16(at)) || look.background; break;
                    case 0x0855: look.special = b[at] !== 0; break;
                    case 0x6A03: look.picture = (u16(at) | u16(at + 2) << 16) >>> 0; break;
                    case 0x6A09: look.symbol = { font: this.fonts[u16(at)], text: String.fromCharCode(u16(at + 2)) }; break;
                    case 0x4A30: {
                        const s = this.styles && this.styles[u16(at)];
                        if (s && s.kind === 2) Object.assign(look, s.run);
                        break;
                    }
                }
            }
        }
        changePara(p, b, from, to) {
            const v = art.viewOf(b), i16 = (at) => v.getInt16(at, true);
            for (const [op, at, size] of changes(b, from, to)) {
                switch (op) {
                    case 0x2403: case 0x2461: p.align = [undefined, 'center', 'right', 'justify', 'justify'][b[at]]; break;
                    case 0x2406: p.keepNext = b[at] !== 0; break;
                    case 0x2407: p.pageBreakBefore = b[at] !== 0; break;
                    case 0x260A: p.level = b[at]; break;
                    case 0x460B: p.list = v.getUint16(at, true); break;
                    case 0x840F: case 0x845E: p.indent = i16(at) / 20; break;
                    case 0x8411: case 0x8460: p.firstIndent = i16(at) / 20; break;
                    case 0xA413: p.before = v.getUint16(at, true) / 20; break;
                    case 0xA414: p.after = v.getUint16(at, true) / 20; break;
                    case 0x6412: p.line = i16(at + 2) === 1 && i16(at) > 0 ? Math.round(i16(at) / 2.4) / 100 : undefined; break;
                    case 0x442D: p.fill = oldShade(v.getUint16(at, true)); break;
                    case 0xC64D: p.fill = shade(b, at, size); break;
                    case 0x6426: p.rule = b[at + 1] !== 0 && b[at + 1] !== 255; break;
                    case 0xC650: p.rule = size >= 6 && b[at + 5] !== 0; break;
                    case 0x2416: p.inTable = b[at] !== 0; break;
                    case 0x2417: p.rowEnd = b[at] !== 0; break;
                    case 0x3404: p.header = b[at] !== 0; break;
                    case 0xD608: p.cells = [at, size, b]; break;
                    case 0xD612: p.fills = Array.from({ length: Math.floor(size / 10) }, (_, i) => shade(b, at + i * 10, 10)); break;
                    case 0xD609: if (!p.fills) p.fills = Array.from({ length: size >> 1 }, (_, i) => oldShade(v.getUint16(at + i * 2, true))); break;
                    case 0xD605: p.lined = p.lined || Array.from({ length: size >> 2 }, (_, i) => b[at + i * 4 + 1]).some((k) => k && k !== 255); break;
                    case 0xD613: p.lined = p.lined || Array.from({ length: size >> 3 }, (_, i) => b[at + i * 8 + 5]).some((k) => k && k !== 255); break;
                    case 0x6646: {  // too many to stand here
                        const far = v.getUint32(at, true), d = this.data;
                        if (far + 2 <= d.length && b !== d) this.changePara(p, d, far + 2, Math.min(d.length, far + 2 + (d[far] | d[far + 1] << 8)));
                        break;
                    }
                }
            }
        }
        // The cells of a row, from the look of its end.
        rowOf(p, cells) {
            const out = { header: !!p.header, cells: [] };
            if (!p.cells) {
                out.cells = cells.map((blocks, i) => ({ from: i * 1440, to: (i + 1) * 1440, blocks, lined: true }));
                return out;
            }
            const [at, size, b] = p.cells, v = art.viewOf(b), n = b[at], edge = (i) => v.getInt16(at + 1 + i * 2, true);
            for (let i = 0; i < Math.min(n, cells.length); i++) {
                const tc = at + 1 + (n + 1) * 2 + i * 20, known = tc + 20 <= at + size, flags = known ? v.getUint16(tc, true) : 0, cell = { from: edge(i), to: edge(i + 1), blocks: cells[i] };
                if (flags & 2 && !(flags & 1) && out.cells.length) {
                    out.cells[out.cells.length - 1].to = cell.to;
                    continue;
                }
                if (flags & 0x40) cell.first = true;
                else if (flags & 0x20) cell.more = true;
                if (flags >> 7 & 3) cell.valign = (flags >> 7 & 3) === 1 ? 'middle' : 'bottom';
                if (p.fills && p.fills[i]) cell.fill = p.fills[i];
                cell.lined = !!p.lined || (known && [5, 9, 13, 17].some((k) => b[tc + k] && b[tc + k] !== 255));
                out.cells.push(cell);
            }
            return out;
        }

        // ---- notes, bookmarks and pictures ------------------------------------------------------------

        readMarks() {
            this.notes = new Map();
            for (const [refs, texts, base] of [[T.noteRefs, T.noteTexts, this.notesAt], [T.endRefs, T.endTexts, this.endsAt]]) {
                const from = this.plc(refs, 2), to = this.plc(texts, 0);
                for (let i = 0; i < from.count && i + 1 < to.at.length; i++) this.notes.set(from.at[i], [base + to.at[i], base + to.at[i + 1]]);
            }
            this.marks = [];
            const [at, size] = this.place(T.bookmarks), starts = this.plc(T.bookmarkStarts, 4);
            if (!size) return;
            for (let i = 0, p = at + 6, n = this.tv.getUint16(at + 2, true); i < n && p + 2 <= at + size; i++) {
                const letters = this.tv.getUint16(p, true), name = this.wide(this.t, p + 2, letters);
                p += 2 + letters * 2;
                if (i < starts.count && name !== '_GoBack') this.marks.push([starts.at[i], name]);
            }
            this.marks.sort((a, b) => a[0] - b[0]);
        }
        readDrawings() {
            const [at, size] = this.place(T.drawings), boxes = this.plc(T.boxes, 22), anchors = this.plc(T.shapes, 26), end = at + size;
            this.floats = new Map();
            if (!size) return;
            const { t, tv } = this, lists = [art.records(t, at, Math.min(end, at + 8 + tv.getUint32(at + 4, true)))];
            for (let p = at + 8 + tv.getUint32(at + 4, true); p + 9 <= end;) {  // a byte, and the drawings of the text or the headers
                const next = p + 9 + tv.getUint32(p + 5, true);
                lists.push(art.records(t, p + 1, Math.min(end, next)));
                p = next;
            }
            const pictures = art.pictures(t, lists[0], this.b), shapes = new Map();
            for (const l of lists.slice(1)) for (const s of art.within(l, 0xF004)) {
                const id = (s.kids || []).find((k) => k.type === 0xF00A);
                if (id) shapes.set(tv.getUint32(id.from, true), art.shapeProperties(t, s));
            }
            for (let i = 0; i < anchors.count; i++) {
                const p = anchors.data + i * 26, shape = shapes.get(tv.getUint32(p, true)), side = (k) => tv.getInt32(p + 4 + k * 4, true);
                if (!shape) continue;
                const picture = pictures[(shape.get(260) || 0) - 1], box = (shape.get(128) || 0) >>> 16;
                this.floats.set(anchors.at[i], {
                    picture: picture && office.imageInfo(picture) ? { image: picture, width: Math.round((side(2) - side(0)) / 15), height: Math.round((side(3) - side(1)) / 15) } : null,
                    box: box && box < boxes.at.length ? [this.boxesAt + boxes.at[box - 1], this.boxesAt + boxes.at[box]] : null,
                });
            }
        }
        pictureAt(at) {
            const d = this.data, v = art.viewOf(d);
            if (at + 68 > d.length) return null;
            const to = Math.min(d.length, at + v.getUint32(at, true));
            let from = at + v.getUint16(at + 4, true);
            if (v.getUint16(at + 6, true) === 0x66) from += 1 + d[from];
            const list = art.records(d, from, to), blip = art.pictures(d, list, null).find((p) => p) || list.map((r) => art.picture(d, r)).find((p) => p), info = blip && office.imageInfo(blip);
            if (!info) return null;
            const px = (goal, scale, own) => Math.round((goal ? goal / 15 : own) * (scale || 1000) / 100) / 10;
            return { image: blip, width: px(v.getUint16(at + 28, true), v.getUint16(at + 32, true), info.width), height: px(v.getUint16(at + 30, true), v.getUint16(at + 34, true), info.height) };
        }

        // ---- the text ---------------------------------------------------------------------------------

        // The runs of a stretch, whose paragraph has `style`. `fields`: those open.
        runsOf(from, to, style, fields, boxes) {
            const out = [];
            const emit = (run, look) => {
                const open = fields[fields.length - 1];
                if (open && !open.result) {
                    open.text += run.text || '';
                    return;
                }
                if (look.hidden || look.deleted || fields.some((f) => f.field)) return;
                const r = { ...run }, link = fields.map((f) => f.link).filter((l) => l).pop();
                if (r.text !== undefined || r.field) for (const k of RUN) if (look[k] !== style.run[k] && (look[k] || style.run[k]) && look[k] !== undefined && r[k] === undefined) r[k] = look[k];
                if (link) {
                    r.link = link;
                    delete r.color;  // a link's own look
                    delete r.underline;
                }
                out.push(r);
            };
            for (let cp = from; cp < to;) {
                const piece = this.pieceOf(cp), fc = piece.fc + (cp - piece.cp) * piece.width, span = this.spanAt(this.runSpans, fc), known = span && span.from <= fc;
                const stop = Math.max(cp + 1, Math.min(to, piece.to, span ? cp + Math.ceil(((known ? span.to : span.from) - fc) / piece.width) : to)), look = { ...style.run };
                if (known && span.end > span.at) this.changeRun(look, this.b, span.at, span.end, style.run);
                let at = cp;
                for (const part of this.text.slice(cp, stop).split(/([\u0000-\u0008\u000b-\u001f])/)) {
                    const code = part.length === 1 ? part.charCodeAt(0) : 99;
                    if (part && code >= 32) emit(look.symbol && look.special ? { font: look.symbol.font, text: look.symbol.text.repeat(part.length) } : { text: part }, look);
                    else if (code === 9) emit({ text: '\t' }, look);
                    else if (code === 11) emit({ text: '\n' }, look);
                    else if (code === 30) emit({ text: '\u2011' }, look);
                    else if (code === 0x13) fields.push({ text: '', result: false });
                    else if (code === 0x14 && fields.length) {
                        const f = fields.pop(), { field, link } = office.fieldOf(f.text);
                        if (field) emit({ field }, look);  // in place of its result, which is passed over
                        fields.push({ text: f.text, result: true, field, link });
                    } else if (code === 0x15) {
                        const f = fields.pop(), { field } = f && !f.result ? office.fieldOf(f.text) : {};
                        if (field) emit({ field }, look);
                    } else if (code === 2 && look.special && this.notes.has(at)) {
                        const [a, z] = this.notes.get(at), blocks = this.story(a, z);
                        this.notes.delete(at);
                        const note = blocks.flatMap((x, i) => [...(i ? [{ text: '\n' }] : []), ...(x.runs || [])]);
                        if (note.length && note[0].text) note[0].text = note[0].text.replace(/^\s+/, '');
                        emit({ note }, {});
                    } else if (code === 1 && look.special && look.picture !== undefined) {
                        const picture = this.pictureAt(look.picture);
                        if (picture) emit(picture, look);
                    } else if (code === 8 && look.special && this.floats.has(at)) {
                        const f = this.floats.get(at);
                        if (f.picture) emit(f.picture, look);
                        if (f.box) boxes.push(f.box);
                    }
                    at += part.length;
                }
                cp = stop;
            }
            return office.joined(out.filter((r) => r.text !== ''));
        }
        // The blocks of a stretch of the text.
        story(from, to) {
            const blocks = [], rows = [], fields = [], end = /[\r\u0007\u000c]/g;
            let cells = [], cell = [], broke = false;
            to = Math.min(to, this.text.length);  // whatever the file says of its lengths
            const endTable = () => {
                if (cells.length) rows.push(this.rowOf({}, cells.splice(0)));
                if (rows.length) blocks.push(office.tableOf(rows.splice(0)));
            };
            for (let cp = from; cp < to;) {
                end.lastIndex = cp;
                const m = end.exec(this.text), stop = m && m.index < to ? m.index : to, mark = stop < to ? this.text.charCodeAt(stop) : 13, last = Math.min(stop, this.text.length - 1);
                const piece = this.pieceOf(last);
                if (!piece) throw new Error('bro.doc.read: the file is damaged');
                const fc = piece.fc + (last - piece.cp) * piece.width, span = this.spanAt(this.paraSpans, fc), known = span && span.from <= fc, style = this.styleAt(known ? span.style : 0), p = { ...style.para }, boxes = [];
                if (known) this.changePara(p, this.b, span.at, span.end);
                if (mark === 7 && p.rowEnd) {
                    if (cells.length) rows.push(this.rowOf(p, cells.splice(0)));
                    cell = [];
                    cp = stop + 1;
                    continue;
                }
                const heading = style.number >= 1 && style.number <= 9 ? style.number : 0, b = { type: heading ? 'heading' : 'paragraph', runs: this.runsOf(cp, stop, style, fields, boxes) };
                if (heading) b.level = Math.min(6, heading);
                else if (style.number && !/^(normal|list ?paragraph|header|footer|footnote text|endnote text|body text|toc \d)$/i.test(style.name)) b.style = style.name;
                for (const k of PARA) if (p[k] !== style.para[k] && p[k] !== undefined) b[k] = p[k];
                const use = p.list && p.list < 2047 ? this.lists[p.list - 1] : null, level = use && (use[p.level || 0] || use[0]);
                if (level && level.kind !== 255 && !heading) b.item = { key: p.list, level: p.level || 0, ordered: level.kind !== 23, format: office.numberFormats[level.kind] || '1', start: level.start };
                const named = this.marks.find(([at]) => at >= cp && at <= stop);
                if (named) b.id = named[1];
                cp = stop + 1;
                const extra = boxes.flatMap(([a, z]) => this.story(a, z));
                if (p.inTable || mark === 7) {
                    if (b.runs.length || !cell.length) cell.push(b);
                    cell.push(...extra);
                    if (mark === 7) cells.push(cell.splice(0));
                    continue;
                }
                endTable();
                if (mark === 12) {
                    if (b.runs.length) blocks.push(b);
                    blocks.push(...extra);
                    if (!this.flows(cp)) blocks.push({ type: 'pageBreak' });
                    broke = true;
                    continue;
                }
                if (p.rule && !b.runs.length) blocks.push({ type: 'rule' });
                else if (b.runs.length || !broke) blocks.push(b);
                blocks.push(...extra);
                broke = false;
            }
            endTable();
            return office.nestAll(blocks);
        }

        // ---- sections -----------------------------------------------------------------------------------

        readSections() {
            const plc = this.plc(T.sections, 12);
            this.sections = [];
            for (let i = 0; i < plc.count; i++) {
                const s = { from: plc.at[i], w: 12240, h: 15840, left: 1800, right: 1800, top: 1440, bottom: 1440, kind: 2 }, at = this.tv.getInt32(plc.data + i * 12 + 2, true), { b, v } = this;
                if (at >= 0 && at + 2 <= b.length) for (const [op, p] of changes(b, at + 2, Math.min(b.length, at + 2 + v.getUint16(at, true)))) {
                    const name = { 0xB01F: 'w', 0xB020: 'h', 0xB021: 'left', 0xB022: 'right', 0x9023: 'top', 0x9024: 'bottom' }[op];
                    if (name) s[name] = Math.abs(v.getInt16(p, true));
                    if (op === 0x3009) s.kind = b[p];
                    if (op === 0x300A) s.titled = b[p] !== 0;
                }
                this.sections.push(s);
            }
        }
        // Whether the text from `cp` goes on, on the same page.
        flows(cp) {
            const s = this.sections.find((x) => x.from === cp);
            return !!s && s.kind === 0;
        }
        read() {
            this.readSections();
            const blocks = this.story(0, this.length), first = this.sections[0] || { w: 12240, h: 15840, left: 1800, right: 1800, top: 1440, bottom: 1440 }, more = {}, heads = this.plc(T.headers, 0).at;
            while (blocks.length > 1 && blocks[blocks.length - 1].type === 'pageBreak') blocks.pop();
            const story = (name, i) => {
                if (i + 1 >= heads.length || heads[i + 1] - heads[i] < 2) return;
                const got = this.story(this.headersAt + heads[i], this.headersAt + heads[i + 1] - 1);
                if (got.some((b) => b.type !== 'paragraph' || b.runs.length)) more[name] = got;
            };
            story('header', 7);
            story('footer', 9);
            if (first.titled) {
                story('firstHeader', 10);
                story('firstFooter', 11);
            }
            const styles = {}, used = new Set();
            office.mapBlocks(blocks, (b) => {
                if (b.style) used.add(b.style);
                return b;
            });
            for (const s of this.styles) {
                if (!s || s.kind !== 1 || !(s.number <= 6 || used.has(s.name))) continue;
                const look = {};
                for (const k of RUN) if (s.run[k]) look[k] = s.run[k];
                for (const k of PARA) if (s.para[k]) look[k] = s.para[k];
                styles[s.number === 0 ? 'Normal' : s.number <= 6 ? 'heading ' + s.number : s.name] = look;
            }
            return office.documentOf(blocks, {
                properties: this.file.properties(), styles, ...more,
                page: { size: [first.w / 20, first.h / 20], margin: { top: first.top / 20, right: first.right / 20, bottom: first.bottom / 20, left: first.left / 20 }, landscape: first.w > first.h },
            });
        }
    }

    office.addFormat('doc', { ext: ['doc', 'dot'], is: (p) => !!p.compound && p.compound.has('WordDocument'), read: (p) => office.readingOld('bro.doc.read', () => new DocFile(p.compound).read()) });
})();
