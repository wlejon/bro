// Writes a document that was read into its own file again, for js/office_doc.js.
// The file's parts are all taken over; what changed is written new, and the rest,
// down to the properties of a paragraph whose text alone is new, goes back as the
// XML it was. So what the blocks do not say (bookmarks, borders, the theme, changes
// that were read as accepted) stays.

(function () {
    const office = globalThis.__bro_office;
    const { el, textEl, kids, kid, tied, sig } = office;
    const { styleKey, twips, filled, paragraphProperties, runProperties, TABLES, TYPE, AFTER, BOX, INSIDE, CONTROL, HELD, lookOf, listLook, DocWriter, holds, inBox, numberingOf, NO_NUMBER, changesOf } = office.doc;

    const NAMES = ['w', 'r', 'a', 'pic', 'wp'];
    const MACRO = 'application/vnd.ms-word.';
    const MAIN = {
        docx: TYPE + 'document.main+xml', dotx: TYPE + 'template.main+xml',
        docm: MACRO + 'document.macroEnabled.main+xml', dotm: MACRO + 'template.macroEnabledTemplate.main+xml',
    };
    const SECTION = ['w:footnotePr', 'w:endnotePr', 'w:type', 'w:pgSz', 'w:pgMar', 'w:paperSrc', 'w:pgBorders', 'w:lnNumType', 'w:pgNumType', 'w:cols', 'w:formProt', 'w:vAlign', 'w:noEndnote', 'w:titlePg',
        'w:textDirection', 'w:bidi', 'w:rtlGutter', 'w:docGrid', 'w:printerSettings', 'w:sectPrChange'];
    const RUN_LOOK = ['font', 'size', 'bold', 'italic', 'underline', 'strike', 'color', 'background', 'caps', 'smallCaps', 'script'];
    // Of what, in the options, and `read`'s answer, a header or footer is.
    const EDGES = [['header', 'header', 'default'], ['footer', 'footer', 'default'], ['firstHeader', 'header', 'first'], ['firstFooter', 'footer', 'first']];

    const highest = (nodes, name) => nodes.reduce((m, n) => Math.max(m, Number(n.attrs[name]) || 0), 0);

    // Markers come in pairs, whose halves can be in different paragraphs: without
    // the one, the other goes too.
    const balance = (xml) => {
        const seen = new Map();
        const marker = /<w:(bookmark|commentRange|perm)(Start|End)\b[^<>]*?(?:\/>|><\/w:\1\2>)/g;
        const idOf = (m, kind) => kind + ' ' + (/\bw:id="([^"]*)"/.exec(m) || [])[1];
        xml.replace(marker, (m, kind, half) => {
            const id = idOf(m, kind);
            seen.set(id, (seen.get(id) || 0) | (half === 'Start' ? 1 : 2));
            return m;
        });
        const out = xml.replace(marker, (m, kind) => seen.get(idOf(m, kind)) === 3 ? m : '');
        const field = /<w:fldChar\b[^<>]*?(?:\/>|>[\s\S]*?<\/w:fldChar>)/g;
        const typeOf = (m) => (/\bw:fldCharType="(\w+)"/.exec(m) || [])[1];
        const open = [], stray = new Set();
        let n = 0;
        out.replace(field, (m) => {
            const type = typeOf(m), i = n++;
            if (type === 'begin') open.push([i]);
            else if (!open.length) stray.add(i);
            else if (type === 'end') open.pop();
            else open[open.length - 1].push(i);
            return m;
        });
        for (const f of open) for (const i of f) stray.add(i);
        if (!stray.size) return out;
        n = 0;
        return out.replace(field, (m) => stray.has(n++) ? '' : m);
    };

    // Where comments are, which is written anew with the runs they are on.
    const NOTED = /<w:r\b[^<>]*>(?:<w:rPr>(?:(?!<\/w:rPr>)[\s\S])*<\/w:rPr>)?<w:commentReference\b[^<>]*\/><\/w:r>|<w:commentRange(?:Start|End)\b[^<>]*\/>/g;
    const BINDING = /<([\w.-]+):dataBinding\b[^<>]*?(?:\/>|><\/\1:dataBinding>)/g;
    const shown = (text) => "'" + (text.length > 40 ? text.slice(0, 40) + '...' : text) + "'";
    const wordsIn = (b) => b.runs ? b.runs.map((r) => r.text || '').join('') : b.text || (b.rows || []).flatMap((r) => (r.cells || []).flatMap((c) => (c.blocks || []).map(wordsIn))).join(' ');

    // A style's w:pPr with other numbers, or without any.
    const renumber = (xml, numbers) => {
        const bare = xml.replace(/<w:numPr\b(?:[^<>]*\/>|[\s\S]*?<\/w:numPr>)/, '');
        if (!numbers) return bare;
        if (!bare || /^<w:pPr\b[^<>]*\/>$/.test(bare)) return '<w:pPr>' + numbers + '</w:pPr>';
        return bare.replace(/^<w:pPr\b[^<>]*>(?:\s*<w:(?:pStyle|keepNext|keepLines|pageBreakBefore|framePr|widowControl)\b[^<>]*\/>)*/, (m) => m + numbers);
    };

    // ---- properties of which some are new ----

    const orderOf = (names) => names.split(' ').map((n) => 'w:' + n);
    const ORDER = {
        'w:rPr': orderOf('rStyle rFonts b bCs i iCs caps smallCaps strike dstrike outline shadow emboss imprint noProof snapToGrid vanish webHidden color spacing w kern position sz szCs highlight u effect bdr shd fitText vertAlign rtl cs em lang eastAsianLayout specVanish oMath'),
        'w:pPr': orderOf('pStyle keepNext keepLines pageBreakBefore framePr widowControl numPr suppressLineNumbers pBdr shd tabs suppressAutoHyphens kinsoku wordWrap overflowPunct topLinePunct autoSpaceDE autoSpaceDN bidi adjustRightInd snapToGrid spacing ind '
            + 'contextualSpacing mirrorIndents suppressOverlap jc textDirection textAlignment textboxTightWrap outlineLvl divId cnfStyle rPr sectPr pPrChange'),
        'w:tcPr': orderOf('cnfStyle tcW gridSpan hMerge vMerge tcBorders shd noWrap tcMar textDirection tcFitText vAlign hideMark headers cellIns cellDel cellMerge tcPrChange'),
        'w:trPr': orderOf('cnfStyle divId gridBefore gridAfter wBefore wAfter cantSplit trHeight tblHeader tblCellSpacing jc hidden ins del trPrChange'),
        'w:tblPr': orderOf('tblStyle tblpPr tblOverlap bidiVisual tblStyleRowBandSize tblStyleColBandSize tblW jc tblCellSpacing tblInd tblBorders shd tblLayout tblCellMar tblLook tblCaption tblDescription tblPrChange'),
    };
    // Attributes that say the same another way, and would win over a new one.
    const ALIKE = {
        'w:before': ['w:beforeLines', 'w:beforeAutospacing'], 'w:after': ['w:afterLines', 'w:afterAutospacing'], 'w:left': ['w:start', 'w:leftChars', 'w:startChars'],
        'w:firstLine': ['w:hanging', 'w:firstLineChars', 'w:hangingChars'], 'w:hanging': ['w:firstLine', 'w:firstLineChars', 'w:hangingChars'],
    };
    // The elements in properties just written, by name, the first of each.
    const partsOf = (xml) => {
        const out = new Map();
        for (const m of String(xml).replace(/^<w:\w+>/, '').matchAll(/<(w:\w+)\b(?:[^<>]*\/>|[^<>]*>[\s\S]*?<\/\1>)/g)) if (!out.has(m[1])) out.set(m[1], m[0]);
        return out;
    };
    const attributesIn = (xml) => Object.fromEntries([...(xml || '').matchAll(/ (w:\w+)="([^"]*)"/g)].map((m) => [m[1], m[2]]));
    // An element with those attributes new that `was` and `now` have different.
    const joined = (node, was, now) => {
        const attrs = { ...node.attrs }, a = attributesIn(was), b = attributesIn(now), names = Object.keys({ ...a, ...b }).filter((k) => a[k] !== b[k]);
        for (const k of names) for (const other of [k, ...(ALIKE[k] || [])]) delete attrs[other];
        for (const k of names) if (b[k] !== undefined) attrs[k] = b[k];
        return Object.keys(attrs).length ? el(node.name, attrs) : '';
    };
    const kindOf = (r) => r.style || (r.code ? 'Code' : r.link ? 'Hyperlink' : '');
    const formatOf = (x) => sig(changesOf(x).filter((c) => c.kind === 'format'));

    class Keeper extends DocWriter {
        constructor(options, file, trees, extension) {
            super(options);
            this.file = file;
            this.trees = trees;
            this.used = new Set();
            this.boxed = new Set();
            this.needed = new Map();  // styles the file does not have, by type and key
            this.tables = new Set();
            this.main = this.part = file.tree.part;
            this.ids = 1000000;
            this.intact = true;  // the sections are the file's own
            if (trees.comments) this.commentBase = highest(kids(trees.comments.root, 'w:comment'), 'w:id') + 1;
            this.pkg.copy(file.reader, this.part, /^do[ct]m$/.test(extension) ? undefined : (r) => /vbaProject$/i.test(r.type));
            this.pkg.parts.get(this.part).type = MAIN[extension] || MAIN.docx;
            if (trees.numbering) {
                this.numBase = highest(kids(trees.numbering.root, 'w:num'), 'w:numId');
                this.abstractBase = highest(kids(trees.numbering.root, 'w:abstractNum'), 'w:abstractNumId') + 1;
            }
            if (trees.footnotes) this.noteBase = highest(kids(trees.footnotes.root), 'w:id');
            this.names = new Map();
            for (const s of file.names) {
                const key = s.type + ' ' + styleKey(s.name);
                if (!this.names.has(key)) this.names.set(key, s.id);
            }
        }

        // ---- what came from where ----

        from(x) {
            const o = tied(x);
            return o && o.tree.part === this.part && o.tree.reader === this.file.reader ? o : null;
        }
        // The same, for what is put back once only.
        once(x, key) {
            const o = tied(x, key);
            return o && o.tree.part === this.part && o.tree.reader === this.file.reader && !this.used.has(o) ? o : null;
        }
        controlOf(run) {
            const c = tied(run, CONTROL);
            return c && c.tree.part === this.part && c.tree.reader === this.file.reader && !this.used.has(c) ? c : null;
        }
        // Text that a control has from data of the file is refused: Word would put the data's back.
        unbound(xml, text) {
            if (this.options.unbind || !xml.match(BINDING)) return;
            throw new Error('doc: ' + shown(text || '') + " is bound to data in the file's customXml, which Word would show again; write with { unbind: true } to have the text stand by itself");
        }
        // A control's properties, for new content in it.
        controlProperties(tree, pr) {
            const xml = tree.raw(pr).replace(/<w:showingPlcHdr\b[^<>]*?(?:\/>|><\/w:showingPlcHdr>)/g, '');
            return this.options.unbind ? xml.replace(BINDING, '') : xml;
        }
        // The runs of a control or a field as it was, or with what is new inside it.
        controlled(c, runs, base, width) {
            const { tree, nodes, props } = c;
            this.used.add(c);
            if (office.doc.runSig(runs) === c.sig) {
                const xml = tree.raws(nodes).replace(NOTED, '');
                return this.commented(runs[0], this.linked(props.link, this.changed({ changes: props.changes }, xml)));
            }
            this.loses(c.mute, { type: 'text', runs });
            const field = !c.pr && c.end === undefined, same = field && runs.every((r) => r.instr === c.instr);
            const side = (list) => list.map((x) => this.piece({ ...x, tree })).join('');
            const inner = side(c.starts) + this.runs(runs.map((r) => {
                const out = { ...r };
                delete out[CONTROL];
                if (same) delete out.instr;
                return out;
            }), base, width) + side(c.ends);
            if (c.wrap) return this.linked(props.link, this.wrapped(tree, nodes[0], inner));
            if (field) return !same ? inner : c.until === undefined ? tree.raws(nodes) + inner : tree.raws(nodes.slice(0, c.until + 1)) + inner + tree.raw(nodes[nodes.length - 1]);
            this.unbound(tree.raw(nodes[0]), wordsIn({ runs }));
            return el('w:sdt', {}, [this.controlProperties(tree, c.pr), tree.raw(c.end), el('w:sdtContent', {}, inner)]);
        }
        // The control of a box to tick with the other sign in it, or '' when it is not that simple.
        ticked(o, r) {
            const { tree, node } = o, was = JSON.parse(o.sig)[0], now = JSON.parse(office.doc.runSig([r]))[0];
            if (typeof r.check !== 'boolean' || sig({ ...was, check: 0, text: 0 }) !== sig({ ...now, check: 0, text: 0 })) return '';
            const box = kids(kid(node, 'w:sdtPr')).find((n) => /:checkbox$/.test(n.name)), named = (name) => kids(box).find((n) => n.name.endsWith(':' + name)), state = named('checked');
            const sign = named(r.check ? 'checkedState' : 'uncheckedState'), code = sign && Object.entries(sign.attrs).find(([k]) => k.endsWith(':val')), key = state && Object.keys(state.attrs).find((k) => k.endsWith(':val'));
            const places = kids(kid(node, 'w:sdtContent')).flatMap((run) => kids(run).filter((n) => n.name === 'w:t' || n.name === 'w:sym'));
            if (!key || places.length !== 1) return '';
            const xml = tree.raw(node, [tree.attribute(state, key, r.check ? '1' : '0'), { from: places[0].from, to: places[0].to, xml: textEl('w:t', String.fromCharCode(parseInt(code ? code[1] : r.check ? '2612' : '2610', 16))) }]);
            return this.options.unbind ? xml.replace(BINDING, '') : xml;
        }
        // Markers between rows or cells, once.
        beside(o, key) {
            const nodes = o[key];
            if (!nodes || !nodes.length || this.used.has(nodes)) return '';
            this.used.add(nodes);
            return o.tree.raws(nodes);
        }
        // Properties as they were, but for what differs between `was` and `now`, both as
        // this writer says them, and for what `set` has by name; `tail` ends them.
        relook(name, { tree, props }, was, now, set = {}, tail = '') {
            const order = ORDER[name], items = kids(props).map((n) => [n.name, tree.raw(n), n]), a = partsOf(was), b = partsOf(now);
            const place = (n) => order.includes(n) ? order.indexOf(n) : n === 'w:rPrChange' ? order.length + 1 : order.length;
            const put = (n, xml) => {
                const i = items.findIndex((x) => x[0] === n);
                if (i >= 0) items[i][1] = xml;
                else if (xml) {
                    const j = items.findIndex((x) => place(x[0]) > place(n));
                    items.splice(j < 0 ? items.length : j, 0, [n, xml]);
                }
            };
            for (const n of new Set([...a.keys(), ...b.keys()])) {
                if (a.get(n) === b.get(n) || n in set) continue;
                const had = items.find((x) => x[0] === n && x[2]);
                put(n, had && (n === 'w:spacing' || n === 'w:ind') ? joined(had[2], a.get(n), b.get(n)) : b.get(n) || '');
            }
            for (const n in set) put(n, set[n]);
            const xml = items.map((x) => x[1]).join('') + tail;
            return xml ? el(name, {}, xml) : '';
        }
        relookRun(o, r) {
            const old = JSON.parse(o.look), styled = kindOf(old) !== kindOf(r), style = styled && kindOf(r) ? this.styleId(kindOf(r), 'character') : undefined, set = {};
            const noted = changesOf(r).some((c) => c.kind === 'format'), anew = noted && formatOf(old) !== formatOf(r);
            if (old.background !== r.background) set['w:highlight'] = '';  // which wins over a shade
            if (!noted) set['w:rPrChange'] = '';
            return this.relook('w:rPr', o, runProperties(old, styled && kindOf(old) ? 'was' : undefined), anew ? this.looks(r, style) : runProperties(r, style), set);
        }
        // `here`: it is still where it was, in a list or out of it; `fresh` writes all anew.
        relookPara(o, b, p, here, fresh) {
            const old = JSON.parse(o.look), set = {};
            if (old.type === 'rule' || b.type === 'rule') return fresh();
            if (!here || ['type', 'level', 'style', 'numbered'].some((k) => old[k] !== b[k])) {
                const all = partsOf(fresh());
                for (const n of ['w:pStyle', 'w:numPr', 'w:outlineLvl']) set[n] = all.get(n) || '';
                if (!here) set['w:ind'] = all.get('w:ind') || '';
            }
            for (const n of ['w:rPr', 'w:sectPr', 'w:pPrChange']) set[n] = '';
            return this.relook('w:pPr', o, paragraphProperties(old), paragraphProperties(p), set, this.paraTail(b, o));
        }
        relookRow(o, row) {
            const old = JSON.parse(o.look), set = {};
            if (old[0] !== !!row.header) set['w:tblHeader'] = row.header ? '<w:tblHeader/>' : '';
            if (sig(old[1]) !== sig(row.changes || null)) {
                const now = partsOf('<w:trPr>' + this.rowChanges(row));
                for (const n of ['w:ins', 'w:del']) set[n] = now.get(n) || '';
            }
            return this.relook('w:trPr', o, '', '', set);
        }
        relookTable(o, t) {
            const old = JSON.parse(o.look), set = {};
            if ((old[0] || '') !== (t.align || '')) set['w:jc'] = t.align ? el('w:jc', { 'w:val': t.align }) : '';
            if ((old[1] === false) !== (t.border === false)) {
                set['w:tblStyle'] = el('w:tblStyle', { 'w:val': this.tableStyle(t.border === false ? 'TablePlain' : 'TableGrid') });
                set['w:tblBorders'] = '';
            }
            return this.relook('w:tblPr', o, '', '', set);
        }
        // An element around `inner`, which takes the place of all in it but its properties.
        wrapped(tree, node, inner) {
            const all = kids(node).filter((n) => !/Pr$/.test(n.name));
            return all.length ? tree.raw(node, [{ from: all[0].from, to: all[all.length - 1].to, xml: inner }]) : inner;
        }
        // Rows or cells side by side that were in one control are in it again.
        around(items, xmls, depth = 0) {
            const holder = (x) => (tied(x, HELD) || [])[depth];
            let out = '';
            for (let i = 0; i < items.length;) {
                const h = holder(items[i]), from = i++;
                if (!h || h.tree.part !== this.part || h.tree.reader !== this.file.reader || this.used.has(h)) {
                    out += xmls[from];
                    continue;
                }
                while (i < items.length && holder(items[i]) === h) i++;
                this.used.add(h);
                const own = items.slice(from, i), pr = kid(h.node, 'w:sdtPr'), same = sig(own) === h.sig;
                const inner = this.around(own, xmls.slice(from, i), depth + 1) + this.beside(h, 'tail');
                out += this.beside(h, 'lead');
                if (h.node.name === 'w:customXml') {
                    out += this.wrapped(h.tree, h.node, inner);
                    continue;
                }
                if (pr && !same) this.unbound(h.tree.raw(pr), own.flatMap((x) => x.cells || [x]).flatMap((c) => (c.blocks || []).map(wordsIn)).join(' '));
                out += el('w:sdt', {}, [pr && (same ? h.tree.raw(pr) : this.controlProperties(h.tree, pr)), h.tree.raw(kid(h.node, 'w:sdtEndPr')), el('w:sdtContent', {}, inner)]);
            }
            return out;
        }
        // A link's tip and frame, which its address alone does not say, as in the file.
        linked(link, run) {
            const xml = super.linked(link, run);
            if (!link) return xml;
            this.tips = this.tips || new Map();
            if (!this.tips.has(this.part)) {
                const tips = new Map(), { reader } = this.file, rels = new Map((reader.has(this.part) ? reader.rels(this.part) : []).map((r) => [r.id, r.target]));
                const text = reader.has(this.part) ? new globalThis.TextDecoder().decode(reader.bytes(this.part)) : '';
                for (const m of text.matchAll(/<w:hyperlink\b[^<>]*>/g)) {
                    const say = (name) => (new RegExp('\\s' + name + '="([^"]*)"').exec(m[0]) || [])[1], anchor = say('w:anchor'), to = (rels.get(say('r:id')) || '') + (anchor ? '#' + anchor : '');
                    const more = (m[0].match(/\sw:(?:tooltip|tgtFrame|docLocation)="[^"]*"/g) || []).join('');
                    if (more && !tips.has(to)) tips.set(to, more);
                }
                this.tips.set(this.part, tips);
            }
            const more = this.tips.get(this.part).get(link);
            return more ? xml.replace(/^<w:hyperlink/, (m) => m + more) : xml;
        }
        listFrom(list) {
            const o = tied(list);
            if (!o || o.tree.reader !== this.file.reader || this.used.has(o) || o.look !== listLook(list)) return null;
            this.used.add(o);
            return o;
        }
        commentFrom(c) {
            const o = tied(c);
            return o && o.tree.reader === this.file.reader ? o : null;
        }
        // A move of the file's keeps its number, so that its halves stay together.
        moveId(kind, name) {
            if (!this.moves) {
                this.moves = new Map();
                for (const m of this.file.tree.cut(0, this.file.tree.bytes.length).matchAll(/<w:(moveFrom|moveTo)RangeStart\b[^<>]*>/g)) {
                    const id = /\bw:id="([^"]*)"/.exec(m[0]), named = /\bw:name="([^"]*)"/.exec(m[0]);
                    if (id && named) this.moves.set(m[1] + ' ' + named[1], id[1]);
                }
            }
            return super.moveId(kind, name);
        }
        // list[i] and those after it that came from the same element.
        keep(list, i, at) {
            const k = { count: 1 }, b = list[i];
            // The outermost control around it that is not written yet.
            const group = (tied(b, INSIDE) || []).find((g) => g.tree.part === this.part && g.tree.reader === this.file.reader && !this.used.has(g));
            if (this.boxed.has(b)) return { count: 1, xml: '' };
            if (group) {
                this.used.add(group);
                k.lead = group.tree.raws(group.before);
                const inside = list.slice(i, i + group.count);
                if (sig(inside) === group.sig) {
                    for (const x of inside) if (tied(x)) this.used.add(tied(x));
                    return this.after(list, i, { ...k, xml: group.tree.raw(group.nodes[0]), count: group.count });
                }
                if (!group.split) {  // what is new goes inside the same control
                    const { tree, nodes: [node] } = group, pr = kid(node, 'w:sdtPr');
                    let last = i;
                    for (let j = i + 1; j < list.length; j++) {
                        if ((tied(list[j], INSIDE) || []).includes(group)) last = j;
                        else if (tied(list[j])) break;
                    }
                    const own = list.slice(i, last + 1);
                    if (pr) this.unbound(tree.raw(pr), own.map(wordsIn).join(' '));
                    k.xml = node.name === 'w:customXml' ? this.wrapped(tree, node, this.blocks(own, at)) : el('w:sdt', {}, [pr && this.controlProperties(tree, pr), tree.raw(kid(node, 'w:sdtEndPr')), el('w:sdtContent', {}, this.blocks(own, at))]);
                    return this.after(list, i, { ...k, count: own.length });
                }
                this.loses(new Set(['a content control around it and the end of a section']), b);
            }
            const o = this.once(b);
            if (!o || !o.nodes) return this.after(list, i, k);
            this.used.add(o);
            k.lead = (k.lead || '') + o.tree.raws(o.before);
            if (b.type === 'table') {
                if (sig([b]) === o.sig) k.xml = o.tree.raw(o.nodes[0]);
                else {
                    this.said(o.unsaid, b);
                    k.origin = o;
                }
                return this.after(list, i, k);
            }
            // A heading that a table of contents lists gets a bookmark for it.
            // One that says itself what it is numbered by is written anew when the numbers are others.
            const here = (at.where || 'body') === o.where && !(this.renumbered && b.type === 'heading' && kid(o.props, 'w:numPr')), same = here && !this.contents.has(b) && !this.listed.has(b) && sig(list.slice(i, i + o.count)) === o.sig;
            const edits = this.boxes(list, i, o);
            if (same) {
                k.count = o.count;
                k.xml = o.nodes.map((n) => o.tree.raw(n, edits.filter((e) => e.from >= n.from && e.to <= n.to))).join('');
            } else {
                k.origin = o;
                k.edits = edits;
                k.here = here;
                k.sameLook = here && lookOf(b) === o.look;
                this.said(o.unsaid || (o.unsaidLook && !k.sameLook), b);
                this.loses(o.mute, b);
            }
            return this.after(list, i, k);
        }
        // Tracked changes nobody was told of do not go without a word.
        said(unsaid, b) {
            if (unsaid) throw new Error('doc: the ' + b.type + ' ' + shown(wordsIn(b)) + ' has tracked changes, which a new one would lose; read the file with { changes: true } to have them in its blocks, or with { changes: false } to accept them');
        }
        // Nor does what blocks have no words for.
        loses(mute, b) {
            if (mute && mute.size && !this.options.drop) throw new Error('doc: the ' + b.type + ' ' + shown(wordsIn(b)) + ' has ' + [...mute].join(' and ') + ', which a new one would lose; change another block, or write with { drop: true } to let that go');
        }
        after(list, i, k) {
            k.tail = '';
            for (let j = i; j < i + k.count && j < list.length; j++) {
                const a = this.once(list[j], AFTER);
                if (!a) continue;
                this.used.add(a);
                k.tail += a.tree.raws(a.nodes);
            }
            return k;
        }
        // The edits that make the text boxes of list[i] hold what now stands after it
        // for them. That is written inside it, so not again after it.
        boxes(list, i, o) {
            const edits = [];
            if (!o.boxes.length) return edits;
            const held = new Map(o.boxes.map((b) => [b, []]));
            let first = -1, last = -1, at = null;
            for (let j = i + 1; j < list.length; j++) {
                if (!held.has(tied(list[j], BOX))) continue;
                if (first < 0) first = j;
                last = j;
            }
            for (let j = first; j >= 0 && j <= last; j++) {
                const box = tied(list[j], BOX);
                if (held.has(box)) at = box;
                held.get(at).push(list[j]);
            }
            const gone = new Set();
            for (const [box, blocks] of held) {
                const now = blocks.length === 1 && blocks[0].type === 'textbox' ? inBox(blocks[0]) : blocks;
                if (sig(now) === box.sig) continue;
                edits.push({ from: box.node.from, to: box.node.to, xml: el('w:txbxContent', {}, filled(this.blocks(now, { width: 300, para: {}, run: {}, boxed: true }))) });
                const old = box.fallback;  // says the same another way, and would now be wrong
                if (old && !gone.has(old)) edits.push({ from: old.from, to: old.to, xml: '' });
                gone.add(old);
            }
            for (const now of held.values()) for (const b of now) this.boxed.add(b);
            return edits;
        }

        // ---- the numbers of headings ----

        planNumbers() {
            const { levels } = this.file.numbering;
            this.renumbered = sig(numberingOf(this.options.numbering)) !== sig(numberingOf(levels));
            if (this.renumbered) super.planNumbers();
            else this.levels = numberingOf(levels);
        }
        // Of the file's own: { num, depth, direct }, `direct` when each heading says it, not the style.
        styleNumbers(level) {
            const own = this.file.numbering.heads[level - 1];
            if (this.renumbered) return super.styleNumbers(level);
            return own && !own.direct ? this.numPr(own) : '';
        }
        headNumbers(b, level) {
            const own = this.file.numbering.heads[level - 1];
            if (this.renumbered || !own) return super.headNumbers(b, level);
            return b.numbered === false ? (own.direct ? '' : NO_NUMBER) : own.direct ? this.numPr(own) : '';
        }
        numPr({ num, depth }) { return el('w:numPr', {}, el('w:ilvl', { 'w:val': String(depth) }) + el('w:numId', { 'w:val': num })); }

        // ---- styles ----

        styleId(name, type = 'paragraph') {
            const key = styleKey(name), have = this.names.get(type + ' ' + key);
            if (have !== undefined) return have;
            const own = this.styles.get(key);
            if (!own) throw new TypeError("doc: there is no style '" + name + "'; give it in options.styles");
            const taken = new Set(this.file.names.map((s) => s.id)), other = this.file.names.some((s) => styleKey(s.name) === key);
            let id = own.id;
            for (let i = 2; taken.has(id); i++) id = own.id + i;
            this.names.set(type + ' ' + key, id);
            this.needed.set(type + ' ' + key, { ...own, id, name: other ? own.name + ' 2' : own.name });
            return id;
        }
        tableStyle(id) {
            if (!this.file.names.some((s) => s.id === id)) this.tables.add(id);
            return id;
        }
        // The styles that were changed get their new looks and keep the rest.
        writeStyles() {
            const tree = this.trees.styles, edits = [], given = this.options.styles || {};
            if (!tree) {
                this.relate('styles', this.pkg.add(this.pkg.free('word/styles', '.xml'), this.stylesPart(), TYPE + 'styles+xml'));
                return;
            }
            const all = kids(tree.root, 'w:style'), lang = this.options.language !== this.file.language ? this.languageXml() : '';
            const normal = lang ? all.find((s) => s.attrs['w:type'] === 'paragraph' && s.attrs['w:default'] !== undefined && kid(kid(s, 'w:rPr'), 'w:lang')) : null;
            if (lang) edits.push(...this.languageEdits(tree, lang, normal));
            for (const name in given) {
                const look = given[name], was = this.file.styles[name], level = this.renumbered ? /^heading ?([1-6])$/i.exec(name) : null;
                const type = look.character ? 'character' : 'paragraph', key = type + ' ' + styleKey(name);
                const node = this.names.has(key) && all.find((s) => s.attrs['w:styleId'] === this.names.get(key)), spoken = !!node && node === normal;
                if (was && sig(look) === sig(was) && !level && !spoken) continue;
                if (!node) {
                    this.styleId(name, type);
                    continue;
                }
                const differs = (k) => !was || sig(look[k]) !== sig(was[k]);
                const pPr = kid(node, 'w:pPr'), rPr = kid(node, 'w:rPr'), at = kids(node).find((n) => /^w:(pPr|rPr|tblPr|trPr|tcPr|tblStylePr)$/.test(n.name));
                const place = at ? at.from : kids(node)[kids(node).length - 1].to;
                let xml = '';
                if (type === 'paragraph') {
                    const outline = kid(pPr, 'w:outlineLvl');
                    xml = [...Object.keys(look), ...Object.keys(was || {})].some((k) => !RUN_LOOK.includes(k) && differs(k))
                        ? paragraphProperties(look, { numbers: tree.raw(kid(pPr, 'w:numPr')), outline: outline ? outline.attrs['w:val'] : undefined }) : tree.raw(pPr);
                    if (level) xml = renumber(xml, this.styleNumbers(Number(level[1])));
                }
                const tongue = kid(rPr, 'w:lang');
                if (RUN_LOOK.some(differs)) xml += this.spoken(runProperties(look), spoken ? lang : tree.raw(tongue));
                else xml += tree.raw(rPr, spoken ? [{ from: tongue.from, to: tongue.to, xml: lang }] : []);
                edits.push({ from: place, to: place, xml });
                for (const n of [pPr, rPr]) if (n) edits.push({ from: n.from, to: n.to, xml: '' });
            }
            let more = '';
            for (const s of this.needed.values()) more += this.styleXml(s);
            const plain = this.file.names.some((s) => s.id === 'TableNormal');
            for (const id of this.tables) more += plain ? TABLES[id] : TABLES[id].replace('<w:basedOn w:val="TableNormal"/>', '');
            if (more) {
                const last = kids(tree.root)[kids(tree.root).length - 1].to;
                edits.push({ from: last, to: last, xml: more });
            }
            if (edits.length) this.pkg.parts.get(tree.part).data = tree.whole(['w'], edits);
        }

        // Where the defaults of the styles say the language, unless only `normal`, the usual style, does.
        languageEdits(tree, lang, normal) {
            const defaults = kid(tree.root, 'w:docDefaults'), holder = kid(defaults, 'w:rPrDefault'), rPr = kid(holder, 'w:rPr'), old = kid(rPr, 'w:lang'), new_ = el('w:rPrDefault', {}, '<w:rPr>' + lang + '</w:rPr>');
            const put = (node, xml) => [{ from: node.from, to: node.to, xml }];
            if (old) return put(old, lang);
            if (normal) return [];
            if (kids(rPr).length) {
                const { to } = kids(rPr)[kids(rPr).length - 1];
                return [{ from: to, to, xml: lang }];
            }
            if (holder) return put(holder, new_);
            if (defaults) return put(defaults, el('w:docDefaults', {}, new_ + tree.raws(kids(defaults))));
            const { from } = kids(tree.root)[0];
            return [{ from, to: from, xml: el('w:docDefaults', {}, new_) }];
        }

        // ---- the other parts ----

        writeNumbering() {
            const tree = this.trees.numbering;
            if (!this.nums.length) return;
            if (!tree) {
                this.relate('numbering', this.pkg.add(this.pkg.free('word/numbering', '.xml'), this.numberingPart(), TYPE + 'numbering+xml'));
                return;
            }
            const all = kids(tree.root), last = all[all.length - 1].to, { abstracts, nums } = this.numbering();
            const num = all.find((n) => n.name === 'w:num'), clean = all.find((n) => n.name === 'w:numIdMacAtCleanup');
            const end = clean ? clean.from : last, first = num ? num.from : end;
            this.pkg.parts.get(tree.part).data = tree.whole(['w'], first === end ? [{ from: end, to: end, xml: abstracts + nums }] : [{ from: first, to: first, xml: abstracts }, { from: end, to: end, xml: nums }]);
        }
        writeNotes() {
            const tree = this.trees.footnotes;
            if (!this.notes.length) return;
            if (!tree) {
                this.addNotes();
                return;
            }
            const all = kids(tree.root), last = all[all.length - 1].to;
            const xml = this.noteList(tree.part);
            this.pkg.parts.get(tree.part).data = tree.whole([...NAMES, ...this.roots(xml)], [{ from: last, to: last, xml }]);
        }

        // ---- sections ----

        body(blocks) {
            const { file, options: o } = this, marks = [];
            let from = 0;
            blocks.forEach((b, i) => {
                if (b.type !== 'section') return;
                marks.push({ b, before: blocks.slice(from, i) });
                from = i + 1;
            });
            const has = (v) => v !== undefined && v !== null, single = !file.sections.length && !marks.length;
            this.intact = single || (marks.length === file.sections.length && sig([o.page, o.columns]) === file.page && EDGES.every(([key]) => has(o[key]) === !!file.edges[key]) && marks.every(({ b, before }, i) => {
                const s = tied(b);
                return s === file.sections[i] && s.sig === sig(b) && (s.own || (s.carrier && holds(before, s.carrier)));
            }));
            return super.body(blocks);
        }
        // Without the ends of sections in it, when they are written anew.
        seal(xml) { return this.intact ? xml : xml.replace(/<w:sectPrChange\b[\s\S]*?<\/w:sectPrChange>/g, '').replace(/<w:sectPr\b(?:[^<>]*\/>|[\s\S]*?<\/w:sectPr>)/g, ''); }
        sectionEnd(i) {
            if (!this.intact) return super.sectionEnd(i);
            const { own } = this.file.sections[i];
            return own ? own.tree.raws(own.before) + own.tree.raws(own.nodes) : '';
        }
        sectionXml(i) {
            const s = this.sections[i], { file } = this;
            if (i === 0) {
                const xml = this.section(s, s.page.w - s.page.left - s.page.right);
                return this.sections.length > 1 && this.intact ? this.sectionXml(this.sections.length - 1) : xml;
            }
            const was = tied(s.block), mine = was && was.at && was.tree && was.tree.reader === file.reader;
            if (mine && was.sig === sig(s.block)) return file.tree.raw(was.at);
            const parts = this.sectionParts(s);
            if (!mine) return el('w:sectPr', {}, [parts['w:type'], parts['w:pgSz'], parts['w:pgMar'], parts['w:cols']]);
            return this.merged(kids(was.at).map((n) => [n.name, file.tree.raw(n)]), was.at, parts);
        }
        // A section's own parts, [name, xml], with new ones for what they say.
        merged(list, was, parts) {
            const old = kid(was, 'w:pgMar');
            for (const name in parts) {
                const i = list.findIndex((p) => p[0] === name);
                let xml = parts[name];
                if (name === 'w:pgMar' && old) xml = xml.replace(/ w:(header|footer|gutter)="[^"]*"/g, (m, side) => old.attrs['w:' + side] === undefined ? m : ' w:' + side + '="' + old.attrs['w:' + side] + '"');
                if (i >= 0) list[i][1] = xml;
                else if (xml) list.push([name, xml]);
            }
            const place = (name) => name === '' || name.endsWith('Reference') ? -1 : SECTION.includes(name) ? SECTION.indexOf(name) : SECTION.length;
            return el('w:sectPr', {}, list.sort((a, b) => place(a[0]) - place(b[0])).map((p) => p[1]));
        }
        // The first section, or the only one, whose headers and footers the options have.
        section(s, width) {
            const { file, options: o } = this, was = file.section, tree = file.tree;
            const has = (v) => v !== undefined && v !== null, turned = !was || sig([o.page, o.columns]) !== file.page;
            const gone = new Set(), refs = [];
            for (const [key, kind, type] of EDGES) {
                const edge = file.edges[key], content = o[key];
                if (edge && has(content)) {
                    if (sig(content) === edge.sig) continue;
                    if (edge.tree.fits(NAMES) && kids(edge.tree.root).length) {
                        const all = kids(edge.tree.root), xml = balance(this.edgeBody(edge.tree.part, kind, content, width));
                        this.pkg.parts.get(edge.tree.part).data = edge.tree.whole([...NAMES, ...this.roots(xml)], [{ from: all[0].from, to: all[all.length - 1].to, xml }]);
                        continue;
                    }
                }
                if (!edge && !has(content)) continue;
                for (const n of kids(was, 'w:' + kind + 'Reference')) if ((n.attrs['w:type'] || 'default') === type) gone.add(n);
                if (has(content)) refs.push(el('w:' + kind + 'Reference', { 'w:type': type, 'r:id': this.edge(kind, content, width) }));
            }
            if (!turned && !gone.size && !refs.length) return tree.raw(was);
            const first = has(o.firstHeader) || has(o.firstFooter) ? '<w:titlePg/>' : file.edges.firstHeader || file.edges.firstFooter ? '' : undefined;
            const { 'w:type': type, ...parts } = turned ? this.sectionParts(s) : {};
            return this.merged([...refs.map((xml) => ['', xml]), ...kids(was).filter((n) => !gone.has(n)).map((n) => [n.name, tree.raw(n)])], was, { ...parts, ...(first !== undefined ? { 'w:titlePg': first } : {}) });
        }
        mark(name, inner) {
            // A bookmark of the file's own may have the name already.
            if (!this.bookmarks) this.bookmarks = new Set((this.file.tree.cut(0, this.file.tree.bytes.length).match(/<w:bookmarkStart\b[^<>]*/g) || []).map((m) => ((/\bw:name="([^"]*)"/.exec(m) || [])[1] || '').toLowerCase()));
            return this.bookmarks.has(name.toLowerCase()) ? inner : super.mark(name, inner);
        }
        write(blocks) {
            const { pkg, options: o, file } = this;
            pkg.relate('', 'officeDocument', this.part);
            const body = balance(this.body(blocks));
            // With several sections as they were, the first is looked at for its headers.
            const section = this.sections.length > 1 && this.intact ? this.sectionXml(0) : this.sectionXml(this.sections.length - 1);
            pkg.parts.get(this.part).data = file.tree.whole([...NAMES, ...this.roots(body)], [{ from: file.body.from, to: file.body.to, xml: el('w:body', {}, body + section) }]);
            this.writeNotes();
            if (sig(o.comments || []) !== file.comments.sig) this.writeComments(this.trees.comments || null, file.comments.extended);
            this.writeNumbering();
            this.writeStyles();
            pkg.properties(o.properties, 'Microsoft Office Word', file.reader);
            return pkg.bytes();
        }
    }

    // The writer for a document from `file`, or null when there is no file, or its
    // XML is not of the kind new XML can be put into; then all is written new.
    office.doc.keeper = (options, file, extension) => {
        if (!file || !file.tree.fits([...NAMES, 'm', 'mc', 'w14', 'wps'])) return null;
        const trees = {};
        for (const [type, names] of [['styles', ['w']], ['numbering', ['w']], ['footnotes', NAMES], ['comments', NAMES]]) {
            const part = file.reader.related(file.tree.part, type), tree = part && file.reader.tree(part);
            if (!tree) continue;
            if (!kids(tree.root).length) continue;
            if (!tree.fits(names)) return null;
            trees[type] = tree;
        }
        return new Keeper(options, file, trees, extension);
    };
})();
