// Writes a presentation that was read into its own file again, for
// js/office_slides.js. Its parts are all taken over; in a slide that changed, only
// the shapes that did are written, and of those only what is new about them. So
// masters, themes, charts, animations, comments and the looks of text stay.

(function () {
    const office = globalThis.__bro_office;
    const { esc, el, kids, kid, path, textOf, tied, sig } = office;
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
    const RUNS = [['a:ln'], FILLS, ['a:effectLst', 'a:effectDag'], ['a:highlight'], ['a:uLnTx', 'a:uLn'], ['a:uFillTx', 'a:uFill'], ['a:latin'], ['a:ea'], ['a:cs'], ['a:sym'], ['a:hlinkClick'], ['a:hlinkMouseOver'], ['a:rtl'], ['a:extLst']];
    const PARAGRAPHS = [['a:lnSpc'], ['a:spcBef'], ['a:spcAft'], ['a:buClrTx', 'a:buClr'], ['a:buSzTx', 'a:buSzPct', 'a:buSzPts'], ['a:buFontTx', 'a:buFont'], ['a:buNone', 'a:buAutoNum', 'a:buChar', 'a:buBlip'], ['a:tabLst'], ['a:defRPr'], ['a:extLst']];
    // What a paragraph is made of, with its text; `kept` is what the text does not say.
    const pieces = (p) => kids(p).filter((n) => n.name !== 'a:pPr' && n.name !== 'a:endParaRPr').map((node) => {
        const kept = !/^a:(r|br|fld)$/.test(node.name);
        return { node, kept, text: node.name === 'a:br' ? '\n' : kept ? '' : textOf(kid(node, 'a:t')) };
    });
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
                if (/comments?$/i.test(r.type)) continue;
                if (!r.external && !reader.has(r.target)) {
                    pkg.follow(reader, name, r);
                    continue;
                }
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
            this.moved = new Map();  // by the ids of shapes with new text, where their paragraphs went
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
            const come = differs('transition') ? motion.transitionXml(s.transition) : null, left = new Set([...xml.matchAll(/<p:cNvPr\b(?:[^<>"']|"[^"]*"|'[^']*')*?\sid=["'](\d+)["']/g)].map((m) => m[1]));
            const gone = (id) => !left.has(id), built = differs('builds') ? motion.timingXml(s.builds, this.about(s, ids), { tree, node: timing, moved: this.moved, gone }) : null;
            // What is put in goes before what is replaced: both may be at one place.
            const fresh = (turn ? '' : come || '') + (timing ? '' : built || '');
            if (fresh) put(null, fresh);
            if (come !== null && turn) put(turn.node, come);
            if (built !== null && timing) put(timing, built);
            if (built === null && timing) edits.push(...motion.prunedTiming(timing, gone, this.moved));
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
            const was = readCell(tc), edits = [], body = kid(tc, 'a:txBody'), look = [...RUN, ...PARAGRAPH].some((k) => has(v[k]) && v[k] !== was[k]);
            if ((v.colspan || 1) !== (was.colspan || 1) || (v.rowspan || 1) !== (was.rowspan || 1) || (has(v.valign) && v.valign !== (was.valign || 'top')) || !body) return null;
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
            const body = kid(node, 'p:txBody'), about = kid(kids(node)[0], 'p:cNvPr');
            if (body) {
                const to = [], edit = this.setBody(body, content, look, to);
                if (about && this.moved) this.moved.set(about.attrs.id, { count: kids(body, 'a:p').length, to });
                return edit;
            }
            const after = kid(node, 'p:style') || kid(node, 'p:spPr');
            return { from: after.to, to: after.to, xml: this.body('p:txBody', { ...look, text: content }, { size: 18, align: 'center', valign: 'middle' }) };
        }
        // Fills in `to`, for each paragraph there was, which one it is now.
        setBody(body, content, look, to = []) {
            const old = kids(body, 'a:p'), all = kids(body), xml = this.rewritten(old, content, look, to);
            if (old.length) return { from: old[0].from, to: old[old.length - 1].to, xml };
            return { from: all[all.length - 1].to, to: all[all.length - 1].to, xml };
        }
        // Paragraphs in place of the `old` ones. Those that were read look as they
        // did, and a new one that says nothing of its looks as the old one there. The
        // formulas and fields between the runs stay where they are. Text that is only a
        // string is put into the old where the two differ.
        rewritten(old, content, look, to) {
            const tree = this.from, base = {}, says = (keys) => keys.some((k) => has(base[k])), strings = Array.isArray(content) && content.length > 0 && content.every((p) => typeof p === 'string');
            for (const k of [...RUN, ...PARAGRAPH]) if (has(look[k])) base[k] = look[k];
            if (old.length && !says(RUN) && !says(PARAGRAPH) && (strings || !has(content) || typeof content !== 'object')) return this.patched(old, (strings ? content.join('\n') : has(content) ? String(content) : '').replace(/\r\n?/g, '\n'), to);
            const mine = (x) => tied(x) && tied(x).tree === tree ? tied(x) : null, list = listOf(content), known = list.some(mine);
            if (!known && old.some((p) => pieces(p).some((x) => x.kept))) this.refuse();
            return list.map((p, i) => {
                const own = mine(p), q = { ...base, ...p }, at = own ? old.indexOf(own.node) : known || i >= old.length ? -1 : i;
                if (at >= 0 && to[at] === undefined) to[at] = i;
                if (own && sig(p) === own.sig && !says(RUN) && !says(PARAGRAPH)) return tree.raw(own.node);
                const like = own ? own.node : old[Math.min(i, old.length - 1)], bare = own ? own.look === sig({ ...p, runs: undefined }) : Object.keys(p).every((k) => k === 'text' || k === 'runs');
                const props = like && bare && !says(PARAGRAPH) ? tree.raw(kid(like, 'a:pPr')) : own ? this.paragraphLook(kid(own.node, 'a:pPr'), own.was, q) : this.paragraphProperties(q);
                const first = kids(like).map((c) => kid(c, 'a:rPr')).find((n) => n), end = kid(like, 'a:endParaRPr'), parts = own ? pieces(own.node) : [];
                let body = '', next = 0;
                const hold = (until) => { for (; next < until; next++) if (parts[next].kept) body += tree.raw(parts[next].node); };
                for (const r of runsOf(p)) {
                    const from = mine(r), k = from ? parts.findIndex((x) => x.node === from.node) : -1;
                    if (k >= next) {
                        hold(k);
                        next = k + 1;
                    }
                    if (!from) {
                        body += this.spans(r.text, first && bare && !says(RUN) && Object.keys(r).every((x) => x === 'text') ? tree.raw(first) : this.runProperties('a:rPr', { ...q, ...r, text: undefined }));
                        continue;
                    }
                    const now = {}, unsaid = String(has(r.text) ? r.text : '') === from.was.text;
                    for (const x of RUN) now[x] = has(r[x]) ? r[x] : q[x];
                    const rPr = this.runLook(from.props, from.was, now);
                    if (unsaid && rPr === null) body += tree.raw(from.node);
                    else if (unsaid && from.node.name === 'a:fld') body += el('a:fld', from.node.attrs, [rPr, tree.raw(kid(from.node, 'a:pPr')), tree.raw(kid(from.node, 'a:t'))]);
                    else body += this.spans(r.text, rPr === null ? tree.raw(from.props) : rPr);
                }
                hold(parts.length);
                return el('a:p', {}, props + body + (end ? tree.raw(end) : body ? '' : this.runProperties('a:endParaRPr', q)));
            }).join('');
        }
        refuse() { throw new Error('slides: the text has a formula, which this new text would lose; change the text of its own paragraphs and runs, or put a new item in its place'); }
        // A run's properties with what is new about them, or null when nothing is.
        runLook(props, was, now) {
            const changed = new Set(RUN.filter((k) => sig(now[k]) !== sig(was[k]))), attrs = { ...(props ? props.attrs : { lang: 'en-US' }) }, set = {}, bit = (v) => v === undefined ? undefined : v ? '1' : '0';
            if (!changed.size) return null;
            if (changed.has('size')) attrs.sz = now.size ? Math.round(now.size * 100) : undefined;
            if (changed.has('bold')) attrs.b = bit(now.bold);
            if (changed.has('italic')) attrs.i = bit(now.italic);
            if (changed.has('underline')) attrs.u = now.underline ? 'sng' : now.underline === undefined ? undefined : 'none';
            if (changed.has('strike')) attrs.strike = now.strike ? 'sngStrike' : now.strike === undefined ? undefined : 'noStrike';
            if (changed.has('script')) attrs.baseline = now.script === 'super' ? '30000' : now.script === 'sub' ? '-25000' : undefined;
            if (changed.has('color')) set[1] = now.color ? solid(now.color) : '';
            if (changed.has('font')) {
                set[6] = now.font ? el('a:latin', { typeface: now.font }) : '';
                set[8] = now.font ? el('a:cs', { typeface: now.font }) : '';
            }
            if (changed.has('link')) set[10] = now.link ? el('a:hlinkClick', { 'r:id': this.relate('hyperlink', now.link, { external: true }) }) : '';
            return el('a:rPr', attrs, rebuilt(this.from, props, RUNS, set));
        }
        // A paragraph's properties with what is new about them.
        paragraphLook(props, was, now) {
            const whole = this.paragraphProperties(now), changed = new Set([...PARAGRAPH, 'line'].filter((k) => sig(now[k]) !== sig(was[k]))), attrs = { ...(props ? props.attrs : {}) }, set = {};
            const said = (name) => (new RegExp('^<a:pPr\\b[^>]*\\s' + name + '="([^"]*)"').exec(whole) || [])[1], part = (name) => (new RegExp('<a:' + name + '>.*?</a:' + name + '>').exec(whole) || [''])[0];
            if (changed.has('align')) attrs.algn = said('algn');
            if (changed.has('level')) attrs.lvl = said('lvl');
            if (changed.has('bullet') || (changed.has('level') && now.bullet)) {
                attrs.marL = said('marL');
                attrs.indent = said('indent');
            }
            if (changed.has('bullet')) {
                set[5] = (/<a:buFont\b[^>]*\/>/.exec(whole) || [''])[0];
                set[6] = (/<a:bu(?:None|AutoNum|Char)\b[^>]*\/>/.exec(whole) || [''])[0];
            }
            if (changed.has('line')) set[0] = part('lnSpc');
            if (changed.has('before')) set[1] = part('spcBef');
            if (changed.has('after')) set[2] = part('spcAft');
            return el('a:pPr', attrs, rebuilt(this.from, props, PARAGRAPHS, set));
        }
        // The `old` paragraphs with `text` in them. With as many lines as they had, each
        // line goes where it was, also those between breaks.
        patched(old, text, to) {
            const parts = old.map(pieces), lines = parts.map((list) => list.map((x) => x.text).join('')), rows = text.split('\n'), high = lines.map((l) => l.split('\n').length);
            if (rows.length !== high.reduce((a, b) => a + b, 0)) return this.mended(old, parts, lines, text, to, true);
            return old.map((p, i) => {
                to[i] = i;
                return this.mended([p], [parts[i]], [lines[i]], rows.splice(0, high[i]).join('\n'), [], false);
            }).join('');
        }
        // What the texts have in common at both ends stays as it is; what is between them
        // is put where it differs. `split`: a line end in it begins a paragraph.
        mended(old, parts, lines, text, to, split) {
            const tree = this.from, was = lines.join('\n'), most = Math.min(was.length, text.length);
            let s = 0, t = 0;
            while (s < most && was[s] === text[s]) s++;
            if (s && /[\ud800-\udbff]/.test(was[s - 1])) s--;
            while (t < most - s && was[was.length - 1 - t] === text[text.length - 1 - t]) t++;
            if (t && /[\udc00-\udfff]/.test(was[was.length - t])) t--;
            let e = was.length - t, fresh = text.slice(s, text.length - t);
            // A whole line comes or goes with the line end before it, not the one after.
            if (split && s && was[s - 1] === '\n' && ((e === s && fresh.endsWith('\n')) || (e > s && !fresh && was[e - 1] === '\n'))) {
                fresh = fresh ? '\n' + fresh.slice(0, -1) : '';
                s--;
                e--;
            }
            const all = [], spans = [];
            let pos = 0;
            parts.forEach((list, i) => {
                if (i) all.push({ end: pos + 1, i, start: pos++, line: true });
                const from = pos;
                for (const x of list) all.push({ ...x, i, start: pos, end: pos += x.text.length });
                spans.push([from, pos]);
            });
            const words = all.filter((x) => !x.line && !x.kept && x.text);
            const anchor = (e > s ? words.find((x) => x.start <= s && s < x.end) : words.find((x) => x.start < s && s <= x.end)) || words.find((x) => x.start <= s && s <= x.end);
            const out = [{ like: old[0], was: 0, xml: '', whole: true }], now = () => out[out.length - 1], firstLook = (p) => tree.raw(kids(p).map((c) => kid(c, 'a:rPr')).find((n) => n) || null);
            const put = (value, look) => {
                now().whole = false;
                (split ? value.split('\n') : [value]).forEach((row, k) => {
                    if (k) out.push({ like: e > s ? old[Math.min(out.length, old.length - 1)] : now().like, xml: '', whole: false });
                    now().xml += this.spans(row, k ? firstLook(now().like) : look);
                });
            };
            // In a paragraph without words, text looks as its end does.
            const alone = () => put(fresh, tree.raw(kid(now().like, 'a:endParaRPr')).replace(/^<a:endParaRPr/, '<a:rPr').replace(/<\/a:endParaRPr>$/, '</a:rPr>') || firstLook(now().like));
            let done = !fresh;
            for (const x of all) {
                if (!done && !anchor && x.start >= s) {
                    done = true;
                    alone();
                }
                const covered = e > s && x.start >= s && x.end <= e;
                if (x.line) {
                    if (!covered) out.push({ like: old[x.i], was: x.i, xml: '', whole: true });
                    else if (now().xml) now().whole = false;
                    else Object.assign(now(), { like: old[x.i], was: x.i, whole: true });
                } else if (x.kept) {
                    const [from, until] = spans[x.i], gone = from >= s && until <= e && e - s > until - from;  // its paragraph is taken away
                    if (gone && fresh) this.refuse();
                    if (gone) now().whole = false;
                    else now().xml += tree.raw(x.node);
                } else {
                    const at = (v) => Math.max(0, v - x.start), head = x.text.slice(0, at(s)), tail = x.text.slice(at(e)), look = tree.raw(kid(x.node, 'a:rPr'));
                    if (x === anchor && !done) {
                        done = true;
                        const keep = x.node.name !== 'a:r';  // a field or a break that is not in what changed
                        if (keep && head === x.text) now().xml += tree.raw(x.node);
                        put(keep && (head === x.text || tail === x.text) ? fresh : head + fresh + tail, look);
                        if (keep && head !== x.text && tail === x.text) now().xml += tree.raw(x.node);
                    } else if (x.end <= s || x.start >= e) now().xml += tree.raw(x.node);
                    else put(head + tail, look);
                }
            }
            if (!done) alone();
            return out.map((p, i) => {
                if (p.was !== undefined && to[p.was] === undefined) to[p.was] = i;
                if (p.whole) return tree.raw(p.like);
                const end = kid(p.like, 'a:endParaRPr');
                return el('a:p', {}, tree.raw(kid(p.like, 'a:pPr')) + p.xml + (end ? tree.raw(end) : p.xml ? '' : this.runProperties('a:endParaRPr', {})));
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

        // Custom shows without the slides that are gone.
        showEdits(shows) {
            const { reader } = this.file, cut = (n) => ({ from: n.from, to: n.to, xml: '' });
            const gone = new Set(reader.rels(this.main).filter((r) => !r.external && this.gone.has(r.target)).map((r) => r.id)), edits = [], empty = [];
            for (const show of kids(shows)) {
                const slides = kids(kid(show, 'p:sldLst')), out = slides.filter((n) => gone.has(n.attrs['r:id']));
                if (slides.length && out.length === slides.length) empty.push(show);
                else edits.push(...out.map(cut));
            }
            return empty.length && empty.length === kids(shows).length ? [cut(shows)] : [...edits, ...empty.map(cut)];
        }
        // The sections with the slides that are in them now, `list` as XML. A new slide is in
        // that of the one before it, and so is one that went behind those of a later section.
        sectionEdits(node, list) {
            const local = (n) => n.name.slice(n.name.indexOf(':') + 1), sections = kids(node).filter((n) => local(n) === 'section').map((n) => kids(n).find((c) => local(c) === 'sldIdLst')), where = new Map(), now = sections.map(() => []);
            if (!sections.length || sections.some((n) => !n)) return [];
            sections.forEach((n, i) => { for (const s of kids(n)) where.set(s.attrs.id, i); });
            let at = 0;
            for (const xml of list) {
                const id = /\sid\s*=\s*["'](\d+)["']/.exec(xml)[1];
                at = Math.max(at, where.has(id) ? where.get(id) : 0);
                now[at].push(id);
            }
            return sections.map((n, i) => ({ from: n.from, to: n.to, xml: el(n.name, {}, now[i].map((id) => el(n.name.replace(/sldIdLst$/, 'sldId'), { id }))) }));
        }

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
                edits.push(...this.showEdits(kid(root, 'p:custShowLst')));
                for (const e of kids(kid(root, 'p:extLst'), 'p:ext')) for (const n of kids(e)) if (/(^|:)sectionLst$/.test(n.name)) edits.push(...this.sectionEdits(n, list));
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
