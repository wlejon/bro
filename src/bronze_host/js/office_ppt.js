// The presentations of PowerPoint 97 to 2003 (.ppt) for bro.slides.read.

(function () {
    const office = globalThis.__bro_office;
    const { art } = office;

    // Record types.
    const R = {
        document: 1000, documentAtom: 1001, slideAtom: 1007, environment: 1010, slidePersist: 1011, slideInfo: 1017, pictures: 1035, drawing: 1036, colors: 2032,
        textHeader: 3999, chars: 4000, looks: 4001, bytes: 4008, font: 4023, string: 4026, link: 4055, linkAtom: 4051, linkUse: 4083, linkSpan: 4063, list: 4080, edit: 4085, persist: 6002,
    };
    const SHAPES = {
        1: 'rect', 2: 'roundRect', 3: 'ellipse', 4: 'diamond', 5: 'triangle', 6: 'rightTriangle', 7: 'parallelogram', 8: 'trapezoid', 9: 'hexagon', 10: 'octagon', 11: 'plus', 12: 'star', 13: 'arrow', 15: 'process', 20: 'line', 22: 'cylinder', 23: 'donut',
        32: 'line', 55: 'chevron', 56: 'pentagon', 61: 'callout', 62: 'callout', 63: 'callout', 66: 'leftArrow', 67: 'downArrow', 68: 'upArrow', 69: 'doubleArrow', 74: 'heart', 106: 'cloud',
    };
    const kid = (r, type) => r && r.kids ? r.kids.find((k) => k.type === type) || null : null;
    const near = (v) => Math.round(v * 1000) / 1000;

    class PptReader {
        constructor(file) {
            this.file = file;
            const b = this.b = file.read('PowerPoint Document'), v = this.v = art.viewOf(b), user = file.read('Current User');
            if (file.has('EncryptedSummary')) throw new Error('bro.slides.read: the file is encrypted with a password');
            // Each save adds a list of where the parts it wrote are; the newest is asked first.
            this.where = new Map();
            let at = user && user.length >= 20 ? art.viewOf(user).getUint32(16, true) : 0, main = 0;
            for (let n = 0; at + 28 <= b.length && v.getUint16(at + 2, true) === R.edit && n < 10000; n++) {
                const from = at + 8, list = v.getUint32(from + 12, true);
                if (!main) main = v.getUint32(from + 16, true);
                if (v.getUint32(at + 4, true) >= 32) throw new Error('bro.slides.read: the file is encrypted with a password');
                if (list + 8 <= b.length && v.getUint16(list + 2, true) === R.persist) {
                    const end = Math.min(b.length, list + 8 + v.getUint32(list + 4, true));
                    for (let p = list + 8; p + 4 <= end;) {
                        const head = v.getUint32(p, true);
                        p += 4;
                        for (let i = 0; i < head >>> 20 && p + 4 <= end; i++, p += 4) if (!this.where.has((head & 0xFFFFF) + i)) this.where.set((head & 0xFFFFF) + i, v.getUint32(p, true));
                    }
                }
                at = v.getUint32(from + 8, true);
                if (!at) break;
            }
            this.doc = this.part(main);
            if (!this.doc || this.doc.type !== R.document || !this.doc.kids) throw new Error('bro.slides.read: the file is damaged');
            this.pictures = art.pictures(b, this.doc.kids.filter((k) => k.type === R.pictures), file.read('Pictures'));
            this.fonts = [];
            for (const f of art.within(this.doc.kids.filter((k) => k.type === R.environment), R.font)) this.fonts.push(this.wide(f.from, Math.min(f.to, f.from + 64)).replace(/\0[^]*$/, ''));
            this.links = new Map();
            for (const l of art.within(this.doc.kids, R.link)) {
                const id = kid(l, R.linkAtom), to = (l.kids || []).filter((k) => k.type === R.string);
                const url = to.find((k) => k.inst === 1), place = to.find((k) => k.inst === 3);
                if (id && (url || place)) this.links.set(v.getUint32(id.from, true), (url ? this.wide(url.from, url.to) : '') + (url && place ? '#' + this.wide(place.from, place.to) : ''));
            }
        }
        // A part by its number, or null.
        part(id) {
            const at = this.where.get(id);
            return at === undefined || at + 8 > this.b.length ? null : art.records(this.b, at, Math.min(this.b.length, at + 8 + this.v.getUint32(at + 4, true)))[0] || null;
        }
        wide(from, to) {
            let out = '';
            for (let at = from; at + 2 <= to; at += 2) out += String.fromCharCode(this.v.getUint16(at, true));
            return out;
        }
        // A colour by number: a slide's own by its place, or red, green and blue. Text
        // (`word`) and shapes tell the two apart differently.
        color(n, scheme, word) {
            const hex = (v) => '#' + [v & 255, v >> 8 & 255, v >> 16 & 255].map((x) => x.toString(16).padStart(2, '0')).join('').toUpperCase();
            const kind = n >>> 24;
            if (word ? kind === 0xFE : !(kind & 0x18)) return hex(n);
            const i = word ? kind : kind & 8 ? n & 255 : 8;
            return i < 8 && scheme ? hex(scheme[i]) : undefined;
        }
        schemeOf(part) {
            const c = part && part.kids ? part.kids.find((k) => k.type === R.colors && k.inst === 1) : null;
            return c && c.to - c.from >= 32 ? Array.from({ length: 8 }, (_, i) => this.v.getUint32(c.from + i * 4, true)) : null;
        }

        // ---- text ---------------------------------------------------------------------------------

        // The looks of paragraphs and characters: [{ to, ... }] for each, `to` where it ends.
        looks(r, length, scheme) {
            const { v } = this, paras = [], runs = [];
            let at = r.from;
            const u16 = () => {
                at += 2;
                return at <= r.to ? v.getUint16(at - 2, true) : 0;
            };
            const u32 = () => {
                at += 4;
                return at <= r.to ? v.getUint32(at - 4, true) : 0;
            };
            for (let done = 0; done <= length && at < r.to;) {
                const count = u32(), p = { to: done += count, level: u16() }, mask = u32();
                if (mask & 0xF) {
                    const flags = u16();
                    if (mask & 1) p.bullet = !!(flags & 1);
                }
                if (mask & 0x80) p.char = String.fromCharCode(u16());
                if (mask & 0x10) u16();
                if (mask & 0x40) u16();
                if (mask & 0x20) u32();
                if (mask & 0x800) p.align = [undefined, 'center', 'right', 'justify', 'justify', 'justify', 'justify'][u16()];
                for (const [bit, name] of [[0x1000, 'line'], [0x2000, 'before'], [0x4000, 'after']]) if (mask & bit) {
                    const n = u16() << 16 >> 16;
                    // A share of a line, or eighths of a point when below nothing.
                    if (name === 'line' ? n > 0 && n !== 100 : n < 0) p[name] = name === 'line' ? n / 100 : -n / 8;
                }
                for (const bit of [0x100, 0x400, 0x8000]) if (mask & bit) u16();
                if (mask & 0x100000) for (let tabs = u16(); tabs > 0 && at < r.to; tabs--) u32();
                if (mask & 0x10000) u16();
                if (mask & 0xE0000) u16();
                if (mask & 0x200000) u16();
                paras.push(p);
                if (!count) break;
            }
            for (let done = 0; done <= length && at < r.to;) {
                const count = u32(), c = { to: done += count }, mask = u32();
                if (mask & 0xFFFF) {
                    const flags = u16();
                    if (mask & 1 && flags & 1) c.bold = true;
                    if (mask & 2 && flags & 2) c.italic = true;
                    if (mask & 4 && flags & 4) c.underline = true;
                }
                if (mask & 0x10000) c.font = this.fonts[u16()];
                for (const bit of [0x200000, 0x400000, 0x800000]) if (mask & bit) u16();
                if (mask & 0x20000) c.size = u16();
                if (mask & 0x40000) c.color = this.color(u32(), scheme, true);
                if (mask & 0x80000) {
                    const n = u16() << 16 >> 16;
                    if (n) c.script = n > 0 ? 'super' : 'sub';
                }
                runs.push(c);
                if (!count) break;
            }
            return { paras, runs };
        }
        // The paragraphs a list of records says, from `i` where a text begins: its
        // characters, looks and links.
        textOf(list, i, scheme) {
            let text = '', looks = { paras: [], runs: [] }, kind = -1, use = 0;
            const links = [];
            for (let k = i; k < list.length && (k === i || list[k].type !== R.textHeader); k++) {
                const r = list[k];
                if (r.type === R.textHeader) kind = this.v.getUint32(r.from, true);
                else if (r.type === R.chars) text = this.wide(r.from, r.to);
                else if (r.type === R.bytes) text = office.latin(this.b, r.from, r.to);
                else if (r.type === R.looks) looks = this.looks(r, text.length, scheme);
                else if (r.type === 4082 && kid(r, R.linkUse)) use = this.v.getUint32(kid(r, R.linkUse).from + 4, true);
                else if (r.type === R.linkSpan && use) {
                    links.push({ from: this.v.getUint32(r.from, true), to: this.v.getUint32(r.from + 4, true), link: this.links.get(use) });
                    use = 0;
                } else if (r.type === R.slidePersist) break;
            }
            const paras = [], cuts = new Set([...looks.runs.map((c) => c.to), ...links.flatMap((l) => [l.from, l.to])]);
            let at = 0;
            for (const line of text.split('\r')) {
                const look = looks.paras.find((p) => p.to > at) || {}, p = { runs: [] }, end = at + line.length;
                if (look.level) p.level = look.level;
                if (look.bullet) p.bullet = look.char && look.char !== '\u2022' && look.char.charCodeAt(0) < 0xF000 ? look.char : '\u2022';
                else if (look.bullet === false) p.bullet = false;
                for (const n of ['align', 'line', 'before', 'after']) if (look[n] !== undefined) p[n] = look[n];
                for (let from = at; from < end;) {
                    let to = from + 1;
                    while (to < end && !cuts.has(to)) to++;
                    const c = looks.runs.find((x) => x.to > from) || {}, link = links.find((l) => l.from <= from && l.to > from), run = { text: text.slice(from, to).replace(/\u000b/g, '\n') };
                    for (const n of ['bold', 'italic', 'underline', 'font', 'size', 'color', 'script']) if (c[n]) run[n] = c[n];
                    if (link && link.link) run.link = link.link;
                    p.runs.push(run);
                    from = to;
                }
                p.runs = office.joined(p.runs);
                paras.push(p);
                at = end + 1;
            }
            return { kind, paras };
        }

        // ---- slides ---------------------------------------------------------------------------------

        // `outer`: the titles and texts the document keeps for a slide, which its
        // shapes name by number.
        slide(part, outer, notes) {
            const s = { items: [] }, atom = kid(part, R.slideAtom), info = kid(part, R.slideInfo), { v, b } = this;
            const master = atom ? this.masters.get(v.getUint32(atom.from + 12, true)) : null, scheme = (atom && v.getUint16(atom.from + 20, true) & 2 && this.schemeOf(master)) || this.schemeOf(part) || this.schemeOf(master);
            if (info && v.getUint16(info.from + 10, true) & 4) s.hidden = true;
            const plain = (list) => list.map((p) => p.runs.map((r) => r.text).join('')).join('\n');
            const drawing = kid(kid(part, R.drawing), 0xF002);
            const walk = (group, map) => {
                for (const r of group.kids || []) {
                    if (r.type === 0xF003) {
                        // A group's first shape says the coordinates of those in it.
                        const head = kid(r, 0xF004), own = kid(head, 0xF009), at = head && this.anchor(head, map);
                        if (own && at) {
                            const [x0, y0, x1, y1] = [0, 4, 8, 12].map((o) => v.getInt32(own.from + o, true)), sx = x1 === x0 ? 1 : (at.x1 - at.x0) / (x1 - x0), sy = y1 === y0 ? 1 : (at.y1 - at.y0) / (y1 - y0);
                            const inner = (x, y) => [at.x0 + (x - x0) * sx, at.y0 + (y - y0) * sy], before = s.items.length;
                            if ((art.shapeProperties(b, head).get(0x39F) || 0) & 1) this.table(r, inner, scheme, s);
                            if (s.items.length === before) walk({ kids: r.kids.filter((k) => k !== head) }, inner);
                        } else walk({ kids: (r.kids || []).filter((k) => k !== head) }, map);
                    } else if (r.type === 0xF004) this.shape(r, map, scheme, outer, s, plain);
                }
            };
            if (drawing) walk({ kids: ((kid(drawing, 0xF003) || {}).kids || []).slice(1) }, (x, y) => [x, y]);  // the first is the slide itself
            const ground = drawing && kid(drawing, 0xF004);
            if (ground && !(atom && v.getUint16(atom.from + 20, true) & 4)) {
                const look = art.shapeProperties(b, ground), kind = look.get(0x180) || 0, picture = this.pictures[(look.get(0x186) || 0) - 1];
                if (kind === 0 && look.has(0x181)) s.background = this.color(look.get(0x181), scheme) || undefined;
                else if (kind === 3 && picture && office.imageInfo(picture)) s.background = picture;
            }
            if (s.background === undefined) delete s.background;
            if (notes) {
                const text = [];
                const visit = (r) => {
                    for (const k of r.kids || []) {
                        if (k.type === 0xF00D) {
                            const list = art.records(b, k.from, k.to), i = list.findIndex((x) => x.type === R.textHeader);
                            if (i >= 0) {
                                const t = this.textOf(list, i, null);
                                if (t.kind === 2) text.push(plain(t.paras));
                            }
                        } else visit(k);
                    }
                };
                visit(kid(notes, R.drawing) || {});
                if (text.join('').trim()) s.notes = text.join('\n');
            }
            return s;
        }
        anchor(shape, map) {
            const { v } = this, own = kid(shape, 0xF010), inner = kid(shape, 0xF00F);
            if (own) {
                const wide = own.to - own.from >= 16, at = [0, 1, 2, 3].map((i) => wide ? v.getInt32(own.from + i * 4, true) : v.getInt16(own.from + i * 2, true));
                return { x0: at[1], y0: at[0], x1: at[2], y1: at[3] };
            }
            if (!inner || inner.to - inner.from < 16) return null;
            const [x0, y0, x1, y1] = [0, 4, 8, 12].map((o) => v.getInt32(inner.from + o, true)), p = map(x0, y0), q = map(x1, y1);
            return { x0: p[0], y0: p[1], x1: q[0], y1: q[1] };
        }
        // The text a shape has, in it or in the document's list.
        words(shape, scheme, outer) {
            const box = kid(shape, 0xF00D);
            if (!box) return null;
            const list = art.records(this.b, box.from, box.to), i = list.findIndex((r) => r.type === R.textHeader), by = list.find((r) => r.type === 3998);
            if (i >= 0) return this.textOf(list, i, scheme);
            const n = by ? outer.starts[this.v.getUint32(by.from, true)] : undefined;
            return n === undefined ? null : this.textOf(outer.list, n, scheme);
        }
        box(shape, map) {
            const at = this.anchor(shape, map);
            if (!at) return null;
            const inch = (n) => near(n / 576), turn = (art.shapeProperties(this.b, shape).get(4) | 0) / 65536;
            let { x0, y0, x1, y1 } = at;
            const angle = ((turn % 360) + 360) % 360;
            if ((angle >= 45 && angle < 135) || (angle >= 225 && angle < 315)) {  // told as it lies turned
                const cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, w = (x1 - x0) / 2, h = (y1 - y0) / 2;
                [x0, x1, y0, y1] = [cx - h, cx + h, cy - w, cy + w];
            }
            return { x: inch(x0), y: inch(y0), w: inch(x1 - x0), h: inch(y1 - y0), ...(angle ? { rotate: near(angle) } : {}) };
        }
        lineOf(look, scheme) {
            const flags = look.get(0x1FF);
            if (flags !== undefined && flags & 0x80000 && !(flags & 8)) return null;
            return { color: this.color(look.has(0x1C0) ? look.get(0x1C0) : 0, scheme) || '#000000', width: near((look.get(0x1CB) || 9525) / 12700), ...(look.get(0x1CE) ? { dash: [2, 5, 10].includes(look.get(0x1CE)) ? 'dot' : 'dash' } : {}) };
        }
        shape(shape, map, scheme, outer, s, plain) {
            const { b, v } = this, own = kid(shape, 0xF00A), look = art.shapeProperties(b, shape), box = this.box(shape, map), kind = own ? own.inst : 0, flags = own ? v.getUint32(own.from + 4, true) : 0;
            if (!box || flags & 8) return;  // one that is deleted
            const words = this.words(shape, scheme, outer), text = words ? plain(words.paras) : '', user = kid(shape, 0xF011) || null, holder = user ? art.records(b, user.from, user.to).find((r) => r.type === 3011) : null;
            if (holder) {
                const type = b[holder.from + 4];
                if ([7, 8, 9].includes(type)) return;  // date, number, footer
                if (!text && !look.get(260)) return;
            }
            if (holder && words) {
                if ((words.kind === 0 || words.kind === 6) && s.title === undefined) {
                    s.title = text.replace(/\n/g, ' ');
                    return;
                }
                if (words.kind === 5 && s.subtitle === undefined && s.content === undefined) {
                    s.subtitle = text;
                    return;
                }
                if ([1, 7, 8].includes(words.kind) && s.content === undefined && s.subtitle === undefined) {
                    s.content = words.paras;
                    return;
                }
            }
            const picture = this.pictures[(look.get(260) || 0) - 1], fill = look.get(0x1BF), line = this.lineOf(look, scheme);
            if (look.get(260)) {
                if (picture && office.imageInfo(picture)) s.items.push({ image: picture, ...box });
                return;
            }
            if (kind === 20 || kind === 32) {
                const fx = flags & 0x40, fy = flags & 0x80, l = line || { color: '#000000', width: 0.75 };
                s.items.push({ x: fx ? near(box.x + box.w) : box.x, y: fy ? near(box.y + box.h) : box.y, x2: fx ? box.x : near(box.x + box.w), y2: fy ? box.y : near(box.y + box.h), ...l, ...(look.get(0x1D0) ? { start: true } : {}), ...(look.get(0x1D1) ? { end: true } : {}) });
                return;
            }
            const filled = kind !== 202 ? !(fill !== undefined && fill & 0x100000 && !(fill & 0x10)) : fill !== undefined && fill & 0x100000 && fill & 0x10, item = { ...box }, paint = filled ? this.color(look.has(0x181) ? look.get(0x181) : kind === 202 ? 0xFFFFFF : 0x08000004, scheme) : undefined;
            if (kind !== 202 && kind !== 0) item.shape = SHAPES[kind] || 'rect';
            if (paint) item.fill = paint;
            else if (item.shape) item.fill = null;
            if (line && (kind !== 202 || look.has(0x1C0))) item.line = line;
            if (text) item.text = words.paras;
            if (item.shape ? text || item.fill || item.line : item.text) s.items.push(item);
        }
        // A group that is a table: its cells are boxes on a grid.
        table(group, map, scheme, s) {
            const cells = [];
            for (const r of group.kids.filter((k) => k.type === 0xF004).slice(1)) {
                const own = kid(r, 0xF00A), at = this.anchor(r, map);
                if (!own || !at || own.inst === 20) continue;
                const words = this.words(r, scheme, { list: [], starts: [] }), look = art.shapeProperties(this.b, r), flags = look.get(0x1BF), fill = look.has(0x181) && !(flags !== undefined && flags & 0x100000 && !(flags & 0x10)) ? this.color(look.get(0x181), scheme) : undefined;
                cells.push({ ...at, text: words ? words.paras.map((p) => p.runs.map((x) => x.text).join('')).join('\n') : '', ...(fill ? { fill } : {}) });
            }
            const edges = (a, z) => cells.flatMap((c) => [c[a], c[z]]).sort((p, q) => p - q).filter((x, i, l) => !i || x - l[i - 1] > 4);
            const xs = edges('x0', 'x1'), ys = edges('y0', 'y1'), place = (l, x) => l.reduce((best, e, i) => Math.abs(e - x) < Math.abs(l[best] - x) ? i : best, 0);
            if (!cells.length || xs.length < 2 || ys.length < 2) return;
            const rows = ys.slice(1).map(() => []);
            for (const c of cells.sort((p, q) => p.x0 - q.x0)) {
                const r = place(ys, c.y0), across = place(xs, c.x1) - place(xs, c.x0), down = place(ys, c.y1) - r, cell = { text: c.text };
                if (c.fill) cell.fill = c.fill;
                if (across > 1) cell.colspan = across;
                if (down > 1) cell.rowspan = down;
                if (rows[r]) rows[r].push(cell);
            }
            const inch = (n) => near(n / 576);
            s.items.push({ x: inch(xs[0]), y: inch(ys[0]), w: inch(xs[xs.length - 1] - xs[0]), h: inch(ys[ys.length - 1] - ys[0]), header: false, widths: xs.slice(1).map((x, i) => inch(x - xs[i])), table: rows });
        }
        read() {
            const { v } = this, size = kid(this.doc, R.documentAtom), lists = this.doc.kids.filter((k) => k.type === R.list), of = (inst) => (lists.find((l) => l.inst === inst) || { kids: [] }).kids || [];
            this.masters = new Map();
            for (const r of of(1)) if (r.type === R.slidePersist) this.masters.set(v.getUint32(r.from + 12, true), this.part(v.getUint32(r.from, true)));
            const notes = new Map(), slides = [], list = of(0);
            for (const r of of(2)) if (r.type === R.slidePersist) {
                const n = this.part(v.getUint32(r.from, true)), atom = kid(n, 1009);
                if (atom) notes.set(v.getUint32(atom.from, true), n);
            }
            list.forEach((r, i) => {
                if (r.type !== R.slidePersist) return;
                let end = i + 1;
                while (end < list.length && list[end].type !== R.slidePersist) end++;
                const own = list.slice(i + 1, end), starts = own.flatMap((x, k) => x.type === R.textHeader ? [k] : []), part = this.part(v.getUint32(r.from, true));
                if (part) slides.push(this.slide(part, { list: own, starts }, notes.get(v.getUint32(r.from + 12, true))));
            });
            return office.deckOf(slides, { size: size ? [near(v.getInt32(size.from, true) / 576), near(v.getInt32(size.from + 4, true) / 576)] : [10, 7.5], properties: this.file.properties() });
        }
    }

    office.addFormat('slides', { ext: ['ppt', 'pps', 'pot'], is: (p) => !!p.compound && p.compound.has('PowerPoint Document'), read: (p) => office.readingOld('bro.slides.read', () => new PptReader(p.compound).read()) });
    office.openFormats('slides', ['pptx', 'pptm']);  // this is the last of them
})();
