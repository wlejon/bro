// Writes a presentation that was read into its own file again, for
// js/office_slides.js. Its parts are all taken over; in a slide that changed, only
// the shapes that did are written, and of those only what is new about them. So
// masters, themes, charts, animations, comments and the looks of text stay.

(function () {
    const office = globalThis.__bro_office;
    const { esc, el, kids, kid, path, tied, sig } = office;
    const { Slides, SHAPES, EMU, TYPE, solid, box, inches, listOf, runsOf, wrap, has, cellsOf, readCell, notesBodies, layoutsOf } = office.slides;

    const NAMES = ['a', 'r', 'p'];
    const MACRO = 'application/vnd.ms-powerpoint.';
    const MAIN = {
        pptx: TYPE + 'presentation.main+xml', ppsx: TYPE + 'slideshow.main+xml', potx: TYPE + 'template.main+xml', pptm: MACRO + 'presentation.macroEnabled.main+xml',
        ppsm: MACRO + 'slideshow.macroEnabled.main+xml', potm: MACRO + 'template.macroEnabled.main+xml',
    };
    const PLACE = ['x', 'y', 'w', 'h', 'rotate'];
    const RUN = ['size', 'bold', 'italic', 'underline', 'strike', 'color', 'font', 'script', 'link'], PARAGRAPH = ['align', 'bullet', 'before', 'after', 'level'];
    // What of an item can change without its shape being written new, besides its name and alt.
    const CAN = {
        'p:sp': [...PLACE, 'text', 'fill', 'line', 'shape', ...RUN, ...PARAGRAPH], 'p:cxnSp': ['x', 'y', 'x2', 'y2', 'color', 'width', 'start', 'end', 'dash'],
        'p:pic': [...PLACE, 'image'], 'p:graphicFrame': [...PLACE, 'table', 'widths'],
    };
    // What a copy of a slide has in common with the slide.
    const SHARED = /^(slideLayout|slideMaster|notesMaster|theme|image|media|video|audio|slide|hyperlink|font)$/;

    // An element's children by their places in the schema, with some set new.
    const rebuilt = (tree, node, ranks, set) => {
        const rank = (n) => {
            const i = ranks.findIndex((r) => r.includes(n.name));
            return i < 0 ? ranks.length : i;
        };
        const parts = kids(node).map((n) => [rank(n), tree.raw(n)]).filter(([r]) => set[r] === undefined);
        for (const r in set) if (set[r] !== undefined) parts.push([Number(r), set[r]]);
        return parts.sort((a, b) => a[0] - b[0]).map((p) => p[1]).join('');
    };
    const FILLS = ['a:noFill', 'a:solidFill', 'a:gradFill', 'a:blipFill', 'a:pattFill', 'a:grpFill'];
    const SHAPE = [['a:xfrm'], ['a:custGeom', 'a:prstGeom'], FILLS, ['a:ln']];
    const LINE = [FILLS, ['a:prstDash', 'a:custDash'], ['a:round', 'a:bevel', 'a:miter'], ['a:headEnd'], ['a:tailEnd']];
    const CELL = [['a:lnL'], ['a:lnR'], ['a:lnT'], ['a:lnB'], ['a:lnTlToBr'], ['a:lnBlToTr'], ['a:cell3D'], FILLS];

    class Keeper extends Slides {
        constructor(options, file, list, extension) {
            super(options);
            this.file = file;
            this.main = file.tree.part;
            this.used = new Set();
            const { reader } = file, pkg = this.pkg, wanted = new Set(list.map((s) => tied(s)).filter((o) => o && o.reader === reader).map((o) => o.part));
            this.gone = new Set(file.slides.map((o) => o.part).filter((p) => !wanted.has(p)));
            const removed = (r) => r.type === 'slide' && !r.external && this.gone.has(r.target), macros = /^(pptm|ppsm|potm)$/.test(extension);
            pkg.copy(reader, this.main, (r) => removed(r) || (!macros && /vbaProject$/i.test(r.type)));
            pkg.parts.get(this.main).type = MAIN[extension] || MAIN.pptx;
            // A link to a slide that is no more goes to its own.
            for (const part of [...pkg.parts.keys()])
                if (part !== this.main) for (const r of reader.rels(part)) if (removed(r)) pkg.relate(part, r.fullType, part, { id: r.id });
            this.layouts = layoutsOf(reader, this.main);
            this.layout = null;
        }

        // ---- new slides, on the deck's own layouts ----

        layoutPart(kind, s) {
            const all = this.layouts, holds = (l, ...types) => l.places.some((p) => types.includes(p.type || 'obj'));
            const title = (l) => holds(l, 'title', 'ctrTitle'), text = (l) => holds(l, 'obj', 'body');
            const l = (has(s.layout) && all.find((x) => x.name === s.layout)) || all.find((x) => x.type === ['title', 'obj', 'titleOnly', 'blank'][kind - 1])
                || all.find([(x) => title(x) && holds(x, 'subTitle'), (x) => title(x) && text(x), (x) => title(x) && !text(x), (x) => !title(x) && !text(x)][kind - 1]) || all[0];
            if (!l) throw new Error('slides: the presentation has no layouts for a new slide');
            this.layout = l;
            return l.part;
        }
        placeholder(id, type, index, o, base) {
            const find = (...types) => this.layout.places.find((p) => types.includes(p.type || 'obj'));
            const title = type === 'title' || type === 'ctrTitle';
            const own = title ? find('title', 'ctrTitle') : type === 'subTitle' ? find('subTitle') || find('body', 'obj') : find('obj', 'body');
            if (own) return super.placeholder(id, own.type, own.idx, o, base);
            return super.placeholder(id, type, index, { x: 0.7, y: title ? 0.4 : 1.7, w: this.w - 1.4, h: title ? 1.1 : this.h - 2.3, ...o }, base);
        }
        notesMaster() {
            const have = this.file.reader.related(this.main, 'notesMaster');
            if (have) return have;
            this.newNotesMaster = super.notesMaster();
            return this.newNotesMaster;
        }

        // ---- slides that were read ----

        slide(s) {
            const o = tied(s);
            if (!o || o.reader !== this.file.reader) return super.slide(s);
            let part = o.part, notes = o.notesPart;
            if (this.used.has(part)) {
                const made = new Map();
                part = this.clone(part, made);
                notes = made.get(notes) || null;
            }
            this.used.add(o.part);
            if (sig(s) !== o.sig) this.change(s, o, part, notes);
            return part;
        }
        // A copy of a part and of what is its own. `made`: the copies so far.
        clone(part, made) {
            if (made.has(part)) return made.get(part);
            const { reader } = this.file, pkg = this.pkg, m = /^(.*?)\d*(\.[^.\/]*)$/.exec(part), name = pkg.free(m[1], m[2]);
            made.set(part, name);
            pkg.add(name, reader.bytes(part), reader.type(part));
            for (const r of reader.rels(part)) {
                if (/comments?$/i.test(r.type) || (!r.external && !reader.has(r.target))) continue;
                const same = r.external || (SHARED.test(r.type) && !made.has(r.target));
                const target = !same ? this.clone(r.target, made) : !r.external && r.type === 'slide' && this.gone.has(r.target) ? name : r.target;
                pkg.relate(name, r.fullType, target, { id: r.id, external: r.external });
            }
            return name;
        }
        change(s, o, part, notes) {
            const tree = o.tree, page = kid(tree.root, 'p:cSld'), shapes = kid(page, 'p:spTree'), edits = [];
            const differs = (k) => sig(s[k]) !== o.was[k];
            this.part = part;
            this.from = tree;
            const layout = this.file.reader.related(o.part, 'slideLayout');
            this.layout = this.layouts.find((l) => l.part === layout) || { places: [] };
            this.ids = (tree.cut(tree.root.from, tree.root.to).match(/<p:cNvPr\b[^<>]*/g) || []).reduce((m, t) => Math.max(m, Number((/\bid="(\d+)"/.exec(t) || [])[1]) || 0), 1);
            if (!!s.hidden !== (o.was.hidden === 'true')) edits.push(tree.attribute(tree.root, 'show', s.hidden ? '0' : undefined));
            if (differs('background')) {
                const old = kid(page, 'p:bg');
                edits.push({ from: (old || shapes).from, to: old ? old.to : shapes.from, xml: this.background(s.background) });
            }
            const all = kids(shapes), ids = { items: [], groups: new Map() }, xml = this.shapes(s, o, ids);
            edits.push({ from: all[0].from, to: all[all.length - 1].to, xml });
            const { motion } = office.slides, root = tree.root, turn = motion.readTransition(root), timing = kid(root, 'p:timing'), before = (turn && turn.node) || kid(root, 'p:clrMapOvr') || page;
            const put = (node, next) => edits.push({ from: node ? node.from : before.to, to: node ? node.to : before.to, xml: next });
            const come = differs('transition') ? motion.transitionXml(s.transition) : null, built = differs('builds') ? motion.timingXml(s.builds, this.about(s, ids), { tree, node: timing }) : null;
            // What is put in goes before what is replaced: both may be at one place.
            const fresh = (turn ? '' : come || '') + (timing ? '' : built || '');
            if (fresh) put(null, fresh);
            if (come !== null && turn) put(turn.node, come);
            if (built !== null && timing) put(timing, built);
            if (built === null && timing) {
                const left = new Set([...xml.matchAll(/<p:cNvPr\b(?:[^<>"']|"[^"]*"|'[^']*')*?\sid=["'](\d+)["']/g)].map((m) => m[1]));
                edits.push(...motion.prunedTiming(timing, (id) => !left.has(id)));
            }
            this.pkg.parts.get(part).data = tree.whole(NAMES, edits);
            if (differs('notes')) this.changeNotes(s.notes, part, o.notesPart, notes);
        }
        // The slide's shapes from the back to the front: those there were, in the
        // order their items now have, and each new one in front of the one before it.
        // Fills in `ids`, as motion() takes them.
        shapes(s, o, ids) {
            const idOf = (node) => (kid(kids(node)[0], 'p:cNvPr') || { attrs: {} }).attrs.id;
            const kept = new Map(), order = [], fresh = new Map(), seen = new Set(), color = s.color || this.options.color;
            let last = null;
            for (const [i, item] of (s.items || []).entries()) {
                const t = tied(item);
                if (t && t.tree === this.from && t.map && !seen.has(t)) {
                    seen.add(t);
                    last = t.top;
                    if (!kept.has(last)) {
                        kept.set(last, new Map());
                        order.push(last);
                    }
                    kept.get(last).set(t, item);
                    ids.items[i] = idOf(t.node);
                    if (t.group) ids.groups.set(ids.items[i], t.group);
                } else {
                    fresh.set(last, [...(fresh.get(last) || []), i]);
                }
            }
            const added = (key) => (fresh.get(key) || []).map((i) => this.item(ids.items[i] = ++this.ids, s.items[i])).join('');
            let out = '', tail = '', next = 0;
            for (const top of o.tops) {
                const place = top.place && o.places[top.place];
                if (top.node.name === 'p:extLst') {
                    tail = this.from.raw(top.node);
                } else if (place && place.top === top) {
                    const xml = this.holder(s[top.place], place);
                    if (xml) ids[top.place] = idOf(place.node);
                    out += xml;
                } else if (kept.has(top)) {
                    const now = order[next++];
                    if (next === 1) out += added(null);
                    out += this.group(now, kept.get(now)) + added(now);
                } else if (top.more || !top.items.length) {
                    out += this.group(top, new Map());
                } else {
                    for (const t of top.items) this.releaseChart(t.node);
                }
            }
            for (const [key, type, index] of [['title', 'title'], ['subtitle', 'subTitle', 1], ['content', 'body', 1]])
                if (!o.places[key] && has(s[key])) out += this.placeholder(ids[key] = ++this.ids, type, index, wrap(s[key]), { color });
            return out + (order.length ? '' : added(null)) + tail;
        }
        // The title's or the text's shape.
        holder(value, { node, sig: was }) {
            if (sig(value) === was) return this.from.raw(node);
            if (!has(value) || value === '') return was === undefined ? this.from.raw(node) : '';
            const o = wrap(value), edits = [this.setText(node, o.runs ? { runs: o.runs } : o.text, o)], props = kid(node, 'p:spPr');
            const spot = PLACE.filter((k) => has(o[k]));
            if (spot.length) edits.push(this.setProps(props, { 0: this.spot('a:xfrm', kid(props, 'a:xfrm'), o, spot) }));
            return this.from.raw(node, edits);
        }
        // One child of the tree with the items it now has.
        group(top, now) {
            const edits = [];
            for (const t of top.items) {
                if (now.has(t)) {
                    edits.push(...this.itemEdits(now.get(t), t));
                    continue;
                }
                edits.push({ from: t.node.from, to: t.node.to, xml: '' });
                this.releaseChart(t.node);
            }
            return this.from.raw(top.node, edits);
        }
        // Lets go of the chart of a shape that is not written again.
        releaseChart(node) {
            const chart = path(node, 'a:graphic', 'a:graphicData', 'c:chart');
            if (chart) this.release(this.part, chart.attrs['r:id']);
        }
        // Takes a relationship away, and what nothing else names any more with it.
        release(part, id) {
            const { relations, parts } = this.pkg, r = (relations.get(part) || []).find((x) => x.id === id);
            if (!r) return;
            relations.set(part, relations.get(part).filter((x) => x !== r));
            if (r.external || SHARED.test(r.type.slice(r.type.lastIndexOf('/') + 1)) || [...relations.values()].some((list) => list.some((x) => !x.external && x.target === r.target))) return;
            for (const x of relations.get(r.target) || []) this.release(r.target, x.id);
            relations.delete(r.target);
            parts.delete(r.target);
        }
        itemEdits(item, t) {
            if (sig(item) === t.sig) return [];
            const node = t.node, changed = [...new Set([...Object.keys(t.was), ...Object.keys(item)])].filter((k) => sig(item[k]) !== t.was[k]);
            const local = this.local(item, t.map), about = kid(kids(node)[0], 'p:cNvPr'), rest = changed.filter((k) => k !== 'name' && k !== 'alt');
            if (about && rest.every((k) => CAN[node.name].includes(k))) {
                const edits = !rest.length ? [] : node.name === 'p:sp' ? this.shapeEdits(local, node, rest) : node.name === 'p:cxnSp' ? this.lineEdits(local, node, rest)
                    : node.name === 'p:pic' ? this.imageEdits(local, node, rest) : this.tableEdits(local, node, rest);
                if (edits) return rest.length < changed.length ? [...edits, this.named(about, item, changed)] : edits;
            }
            const xml = this.item(about ? about.attrs.id : ++this.ids, local);
            this.releaseChart(node);
            return [{ from: node.from, to: node.to, xml }];
        }
        named(about, item, changed) {
            const edit = this.from.attribute(about, 'descr', item.alt || undefined);
            if (changed.includes('name')) edit.xml = edit.xml.replace(/\sname\s*=\s*("[^"]*"|'[^']*')/, () => ' name="' + esc(item.name || 'Shape ' + about.attrs.id) + '"');
            return edit;
        }
        // An item with its place as the group it is in measures it.
        local(item, map) {
            const out = { ...item }, sx = map.sx || 1, sy = map.sy || 1;
            for (const k of ['x', 'x2']) if (has(item[k])) out[k] = (inches(item[k], k) - map.x / EMU) / sx + map.cx / EMU;
            for (const k of ['y', 'y2']) if (has(item[k])) out[k] = (inches(item[k], k) - map.y / EMU) / sy + map.cy / EMU;
            if (has(item.w)) out.w = inches(item.w, 'w') / sx;
            if (has(item.h)) out.h = inches(item.h, 'h') / sy;
            return out;
        }

        // ---- edits to one shape ----

        // A place: as it was, but for what `changed` names.
        spot(tag, old, o, changed) {
            const off = kid(old, 'a:off'), ext = kid(old, 'a:ext'), was = (n, name, or) => n ? Number(n.attrs[name]) / EMU : or;
            const b = { x: was(off, 'x', 0), y: was(off, 'y', 0), w: was(ext, 'cx', 4), h: was(ext, 'cy', 1), rotate: old && old.attrs.rot ? Number(old.attrs.rot) / 60000 : 0 };
            for (const k of ['x', 'y', 'w', 'h']) if (changed.includes(k) && has(o[k])) b[k] = inches(o[k], k);
            if (changed.includes('rotate')) b.rotate = o.rotate || 0;
            const flip = (name) => !!old && (old.attrs[name] === '1' || old.attrs[name] === 'true');
            return box(tag, { ...b, flipX: flip('flipH'), flipY: flip('flipV') });
        }
        setProps(props, set) { return { from: props.from, to: props.to, xml: el('p:spPr', props.attrs, rebuilt(this.from, props, SHAPE, set)) }; }
        // A line with some of { color, width, dash, start, end } new.
        ln(old, o, changed) {
            const arrow = (name, on) => el('a:' + name, { type: on ? 'triangle' : 'none' }), set = {};
            if (changed.includes('color')) set[0] = solid(o.color || '#404040');
            if (changed.includes('dash')) {
                if (o.dash && !/^(solid|dash|dot|lgDash|dashDot|sysDash|sysDot)$/.test(o.dash)) throw new TypeError("slides: a line's dash is dash, dot, lgDash or dashDot, not '" + o.dash + "'");
                set[1] = el('a:prstDash', { val: o.dash || 'solid' });
            }
            if (changed.includes('start')) set[3] = arrow('headEnd', o.start);
            if (changed.includes('end')) set[4] = arrow('tailEnd', o.end);
            const width = changed.includes('width') ? { w: Math.round((o.width === undefined ? 1 : o.width) * 12700) } : {};
            return el('a:ln', { ...(old ? old.attrs : {}), ...width }, rebuilt(this.from, old, LINE, set));
        }
        shapeEdits(o, node, changed) {
            const props = kid(node, 'p:spPr'), set = {}, edits = [], old = kid(props, 'a:ln');
            if (changed.some((k) => PLACE.includes(k))) set[0] = this.spot('a:xfrm', kid(props, 'a:xfrm'), o, changed);
            if (changed.includes('shape')) {
                if (!Object.prototype.hasOwnProperty.call(SHAPES, o.shape) || o.shape === 'line') return null;
                set[1] = el('a:prstGeom', { prst: SHAPES[o.shape] }, '<a:avLst/>');
            }
            if (changed.includes('fill')) set[2] = o.fill ? solid(o.fill) : '<a:noFill/>';
            if (changed.includes('line')) {
                const l = typeof o.line === 'string' ? { color: o.line } : o.line;
                set[3] = l ? this.ln(old, l, old ? Object.keys(l) : ['color', ...Object.keys(l)]) : '<a:ln><a:noFill/></a:ln>';
            }
            if (Object.keys(set).length) edits.push(this.setProps(props, set));
            if (changed.some((k) => k === 'text' || RUN.includes(k) || PARAGRAPH.includes(k))) edits.push(this.setText(node, o.text, o));
            return edits;
        }
        lineEdits(o, node, changed) {
            const props = kid(node, 'p:spPr'), set = {}, at = (k, or) => has(o[k]) ? o[k] : or;
            if (changed.some((k) => /^[xy]2?$/.test(k))) {
                const x = at('x', 0), y = at('y', 0), x2 = at('x2', x), y2 = at('y2', y);
                set[0] = box('a:xfrm', { x: Math.min(x, x2), y: Math.min(y, y2), w: Math.abs(x2 - x), h: Math.abs(y2 - y), flipX: x2 < x, flipY: y2 < y });
            }
            if (changed.some((k) => !/^[xy]2?$/.test(k))) set[3] = this.ln(kid(props, 'a:ln'), o, changed);
            return [this.setProps(props, set)];
        }
        imageEdits(o, node, changed) {
            const props = kid(node, 'p:spPr'), edits = [], fill = kid(node, 'p:blipFill');
            if (changed.some((k) => PLACE.includes(k))) edits.push(this.setProps(props, { 0: this.spot('a:xfrm', kid(props, 'a:xfrm'), o, changed) }));
            if (changed.includes('image')) {
                if (!has(o.image)) return null;
                const id = this.relate('image', this.pkg.image('ppt/', o.image, 'slides').part);
                edits.push({ from: fill.from, to: fill.to, xml: el('p:blipFill', {}, el('a:blip', { 'r:embed': id }) + '<a:stretch><a:fillRect/></a:stretch>') });
            }
            return edits;
        }
        // Null when the table has to be written new: its columns or merged cells changed.
        tableEdits(o, node, changed) {
            const tree = this.from, table = path(node, 'a:graphic', 'a:graphicData', 'a:tbl'), rows = kids(table, 'a:tr'), edits = [];
            if (changed.some((k) => PLACE.includes(k))) {
                const old = kid(node, 'p:xfrm');
                edits.push({ from: old.from, to: old.to, xml: this.spot('p:xfrm', old, o, changed) });
            }
            if (changed.includes('widths')) {
                const columns = kids(kid(table, 'a:tblGrid'), 'a:gridCol');
                if (!Array.isArray(o.widths) || o.widths.length !== columns.length) return null;
                columns.forEach((c, i) => edits.push(tree.attribute(c, 'w', String(Math.round(inches(o.widths[i], 'a width') * EMU)))));
            }
            if (!changed.includes('table')) return edits;
            if (!Array.isArray(o.table) || !o.table.length || !rows.length) return null;
            const merged = (tr) => kids(tr, 'a:tc').some((c) => Number(c.attrs.rowSpan) > 1 || /^(1|true)$/.test(c.attrs.vMerge || ''));  // with other rows
            const own = o.table.map((row) => {
                const t = tied(row);
                return t && t.tree === tree ? t.node : null;
            });
            if (rows.some(merged) && (own.length !== rows.length || own.some((n, i) => n !== rows[i]))) return null;
            let xml = '', last = null;
            for (let i = 0; i < own.length; i++) {
                const cells = Array.isArray(o.table[i]) ? o.table[i] : o.table[i].cells || [];
                // A new row looks as the one above it.
                const tr = own[i] || [last, ...rows.slice().reverse()].find((r) => r && cellsOf(r).length === cells.length);
                if (!tr) return null;
                const old = cellsOf(tr), cuts = [];
                if (old.length !== cells.length) return null;
                for (let k = 0; k < old.length; k++) {
                    const cut = this.cellEdits(wrap(cells[k]), old[k]);
                    if (!cut) return null;
                    cuts.push(...cut);
                }
                xml += tree.raw(tr, cuts);
                last = tr;
            }
            edits.push({ from: rows[0].from, to: rows[rows.length - 1].to, xml });
            return edits;
        }
        cellEdits(v, tc) {
            const was = readCell(tc), edits = [], body = kid(tc, 'a:txBody'), look = [...RUN, ...PARAGRAPH].some((k) => has(v[k]));
            if ((v.colspan || 1) !== (was.colspan || 1) || (v.rowspan || 1) !== (was.rowspan || 1) || has(v.valign) || !body) return null;
            const text = typeof v.text === 'number' ? String(v.text) : v.text;
            if (v.runs || look || (has(text) && typeof text === 'object') || (has(text) ? text : '') !== was.text) edits.push(this.setBody(body, v.runs ? { runs: v.runs } : text, v));
            if (sig(v.fill || undefined) !== sig(was.fill)) {
                const old = kid(tc, 'a:tcPr'), xml = el('a:tcPr', old ? old.attrs : {}, rebuilt(this.from, old, CELL, { 7: v.fill ? solid(v.fill) : '<a:noFill/>' }));
                edits.push({ from: old ? old.from : body.to, to: old ? old.to : body.to, xml });
            }
            return edits;
        }

        // ---- text ----

        setText(node, content, look) {
            const body = kid(node, 'p:txBody');
            if (body) return this.setBody(body, content, look);
            const after = kid(node, 'p:style') || kid(node, 'p:spPr');
            return { from: after.to, to: after.to, xml: this.body('p:txBody', { ...look, text: content }, { size: 18, align: 'center', valign: 'middle' }) };
        }
        setBody(body, content, look) {
            const old = kids(body, 'a:p'), all = kids(body), xml = this.rewritten(old, content, look);
            if (old.length) return { from: old[0].from, to: old[old.length - 1].to, xml };
            return { from: all[all.length - 1].to, to: all[all.length - 1].to, xml };
        }
        // Paragraphs in place of the `old` ones. Those that were read look as they
        // did, and a new one that says nothing of its looks as the old one there.
        rewritten(old, content, look) {
            const tree = this.from, base = {}, says = (keys) => keys.some((k) => has(base[k]));
            for (const k of [...RUN, ...PARAGRAPH]) if (has(look[k])) base[k] = look[k];
            const mine = (x) => tied(x) && tied(x).tree === tree ? tied(x) : null;
            return listOf(content).map((p, i) => {
                const own = mine(p), q = { ...base, ...p };
                if (own && sig(p) === own.sig && !says(RUN) && !says(PARAGRAPH)) return tree.raw(own.node);
                const like = own ? own.node : old[Math.min(i, old.length - 1)], bare = own ? own.look === sig({ ...p, runs: undefined }) : Object.keys(p).every((k) => k === 'text' || k === 'runs');
                const props = like && bare && !says(PARAGRAPH) ? tree.raw(kid(like, 'a:pPr')) : this.paragraphProperties(q);
                const first = kids(like).map((c) => kid(c, 'a:rPr')).find((n) => n), end = kid(like, 'a:endParaRPr');
                const body = runsOf(p).map((r) => {
                    const from = mine(r), same = from ? from.look === sig({ ...r, text: undefined }) : first && bare && Object.keys(r).every((k) => k === 'text');
                    return this.spans(r.text, same && !says(RUN) ? tree.raw(from ? from.props : first) : this.runProperties('a:rPr', { ...q, ...r, text: undefined }));
                }).join('');
                return el('a:p', {}, props + body + (end ? tree.raw(end) : body ? '' : this.runProperties('a:endParaRPr', q)));
            }).join('');
        }
        // `was`: the notes' part in the file; `part`: where they are now, for a copied slide.
        changeNotes(text, slide, was, part) {
            if (!part) {
                if (has(text) && text !== '') this.addNotes(slide, text);
                return;
            }
            const tree = this.file.reader.tree(was), bodies = notesBodies(tree.root);
            this.part = part;
            this.from = tree;
            this.pkg.parts.get(part).data = !bodies.length || !tree.fits(NAMES) ? this.notesXml(text)
                : tree.whole(NAMES, bodies.map((b, i) => this.setText(b, i || !has(text) ? '' : text, {})));
        }

        // ---- the presentation ----

        write(slides) {
            const { pkg, main, file } = this, { tree, reader } = file, root = tree.root, edits = [], before = (...names) => kids(root).find((n) => names.includes(n.name));
            pkg.relate('', 'officeDocument', main);
            const old = kid(root, 'p:sldIdLst');
            let id = kids(old).reduce((m, n) => Math.max(m, Number(n.attrs.id) || 0), 255);
            const list = slides.map((s) => {
                const o = tied(s), part = this.slide(s);
                return o && o.reader === reader && o.part === part ? tree.raw(o.entry) : el('p:sldId', { id: ++id, 'r:id': pkg.relate(main, 'slide', part) });
            });
            if (this.newNotesMaster) {
                const masters = kid(root, 'p:sldMasterIdLst');
                edits.push({ from: masters.to, to: masters.to, xml: el('p:notesMasterIdLst', {}, el('p:notesMasterId', { 'r:id': pkg.relate(main, 'notesMaster', this.newNotesMaster) })) });
            }
            if (slides.length !== file.slides.length || slides.some((s, i) => tied(s) !== file.slides[i])) {
                const at = old || before('p:sldSz', 'p:notesSz');
                edits.push({ from: at.from, to: old ? old.to : at.from, xml: list.length ? el('p:sldIdLst', {}, list) : '' });
                // Sections and custom shows name slides that may be gone.
                const shows = kid(root, 'p:custShowLst');
                if (shows) edits.push({ from: shows.from, to: shows.to, xml: '' });
                for (const e of kids(kid(root, 'p:extLst'), 'p:ext')) if (kids(e).some((n) => /(^|:)sectionLst$/.test(n.name))) edits.push({ from: e.from, to: e.to, xml: '' });
            }
            if (has(this.options.size) && sig(this.options.size) !== file.size) {
                const size = kid(root, 'p:sldSz'), at = size || kid(root, 'p:notesSz');
                edits.push({ from: at.from, to: size ? size.to : at.from, xml: el('p:sldSz', { cx: Math.round(this.w * EMU), cy: Math.round(this.h * EMU) }) });
            }
            if (edits.length) pkg.parts.get(main).data = tree.whole(NAMES, edits);
            pkg.properties(this.options.properties, 'Microsoft Office PowerPoint', reader);
            return pkg.bytes();
        }
    }

    // The writer for a presentation from `file`, or null when there is no file, or
    // its XML is not of the kind new XML can be put into; then all is written new.
    office.slides.keeper = (options, file, list, extension) =>
        file && file.tree.fits(NAMES) && file.slides.every((o) => o.tree.fits(NAMES)) ? new Keeper(options, file, list, extension) : null;
})();
