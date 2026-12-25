// OpenDocument's container, its styles and its text, which .odt, .ods and .odp
// share: `office.Odf` has a Reader and a Writer that the three are made with.

(function () {
    const office = globalThis.__bro_office;
    const { esc, el, kids, kid, textOf, color, points } = office;

    const URN = 'urn:oasis:names:tc:opendocument:xmlns:';
    const NS = {
        office: URN + 'office:1.0', style: URN + 'style:1.0', text: URN + 'text:1.0', table: URN + 'table:1.0', draw: URN + 'drawing:1.0', fo: URN + 'xsl-fo-compatible:1.0', svg: URN + 'svg-compatible:1.0',
        number: URN + 'datastyle:1.0', meta: URN + 'meta:1.0', presentation: URN + 'presentation:1.0', config: URN + 'config:1.0', of: URN + 'of:1.2', xlink: 'http://www.w3.org/1999/xlink', dc: 'http://purl.org/dc/elements/1.1/',
        loext: 'urn:org:documentfoundation:names:experimental:office:xmlns:loext:1.0',
    };
    const DECLARED = Object.fromEntries(Object.entries(NS).map(([k, v]) => ['xmlns:' + k, v]));
    const HEAD = '<?xml version="1.0" encoding="UTF-8"?>\n';
    const pt = (v) => v === undefined ? undefined : Math.round(v * 1000) / 1000 + 'pt';
    const pts = (v) => v === undefined ? undefined : points(v, 'pt');
    const rgb = (v) => '#' + office.needColor(v, 'colour').toLowerCase();
    const fromRgb = (v) => {
        const c = v && v !== 'transparent' ? color(v) : undefined;
        return c ? '#' + c : undefined;
    };
    // An OpenDocument name: what a name may not have is written _20_.
    const encode = (name) => String(name).replace(/[^A-Za-z0-9\u00c0-\ufffd]/g, (c) => '_' + c.charCodeAt(0).toString(16) + '_').replace(/^(?=\d)/, '_');
    const decode = (name) => (name || '').replace(/_([0-9a-f]{2,4})_/g, (m, h) => String.fromCharCode(parseInt(h, 16)));

    // ---- looks as properties -------------------------------------------------------------

    const textAttrs = (r) => ({
        'fo:font-weight': r.bold === undefined ? undefined : r.bold ? 'bold' : 'normal', 'fo:font-style': r.italic === undefined ? undefined : r.italic ? 'italic' : 'normal',
        'style:text-underline-style': r.underline === undefined ? undefined : r.underline ? 'solid' : 'none', 'style:text-underline-width': r.underline ? 'auto' : undefined, 'style:text-underline-color': r.underline ? 'font-color' : undefined,
        'style:text-line-through-style': r.strike === undefined ? undefined : r.strike ? 'solid' : 'none', 'fo:color': r.color ? rgb(r.color) : undefined, 'fo:background-color': r.background ? rgb(r.background) : undefined,
        'fo:font-family': r.font ? (/^[\w-]+$/.test(r.font) ? r.font : "'" + r.font.replace(/'/g, '') + "'") : undefined, 'fo:font-size': r.size ? pt(r.size) : undefined,
        'style:text-position': r.script ? (r.script === 'sub' ? 'sub 58%' : 'super 58%') : undefined, 'fo:text-transform': r.caps ? 'uppercase' : undefined, 'fo:font-variant': r.smallCaps ? 'small-caps' : undefined,
    });
    const paraAttrs = (p) => ({
        'fo:margin-left': pt(p.indent), 'fo:text-indent': pt(p.firstIndent), 'fo:margin-top': pt(p.before), 'fo:margin-bottom': pt(p.after), 'fo:line-height': p.line ? Math.round(p.line * 100) + '%' : undefined,
        'fo:text-align': p.align ? { left: 'start', right: 'end' }[p.align] || p.align : undefined, 'fo:background-color': p.fill ? rgb(p.fill) : undefined, 'fo:keep-with-next': p.keepNext ? 'always' : undefined,
    });
    const any = (attrs) => Object.values(attrs).some((v) => v !== undefined);
    const readText = (a, out = {}) => {
        const has = (k) => a[k] !== undefined;
        if (has('fo:font-weight')) out.bold = a['fo:font-weight'] === 'bold' || Number(a['fo:font-weight']) >= 600;
        if (has('fo:font-style')) out.italic = a['fo:font-style'] !== 'normal';
        if (has('style:text-underline-style')) out.underline = a['style:text-underline-style'] !== 'none';
        if (has('style:text-line-through-style')) out.strike = a['style:text-line-through-style'] !== 'none';
        if (has('fo:color')) out.color = fromRgb(a['fo:color']);
        if (has('fo:background-color')) out.background = fromRgb(a['fo:background-color']);
        const font = a['fo:font-family'] || a['style:font-name'];
        if (font) out.font = font.replace(/^['"]|['"]$/g, '');
        if (pts(a['fo:font-size'])) out.size = Math.round(pts(a['fo:font-size']) * 100) / 100;
        const place = /^(super|sub|-?[\d.]+%)/.exec(a['style:text-position'] || '');
        if (place) out.script = place[1] === 'sub' || place[1][0] === '-' ? 'sub' : /^0/.test(place[1]) ? undefined : 'super';
        if (a['fo:text-transform'] === 'uppercase') out.caps = true;
        if (a['fo:font-variant'] === 'small-caps') out.smallCaps = true;
        return out;
    };
    const readPara = (a, out = {}) => {
        const length = (k, to) => {
            const v = pts(a[k]);
            if (v !== undefined) out[to] = Math.round(v * 100) / 100;
        };
        length('fo:margin', 'before');
        length('fo:margin', 'after');
        length('fo:margin', 'indent');
        length('fo:margin-left', 'indent');
        length('fo:text-indent', 'firstIndent');
        length('fo:margin-top', 'before');
        length('fo:margin-bottom', 'after');
        const align = a['fo:text-align'], line = /^([\d.]+)%$/.exec(a['fo:line-height'] || '');
        if (align) out.align = { start: 'left', end: 'right' }[align] || align;
        if (line) out.line = Number(line[1]) / 100;
        if (a['fo:background-color']) out.fill = fromRgb(a['fo:background-color']);
        if (a['fo:keep-with-next']) out.keepNext = a['fo:keep-with-next'] === 'always';
        return out;
    };
    // Without what says nothing.
    const clean = (o) => {
        for (const k in o) if (o[k] === undefined || o[k] === false || ((k === 'indent' || k === 'firstIndent') && !o[k]) || (k === 'align' && o[k] === 'left')) delete o[k];
        return o;
    };

    // ---- writing -----------------------------------------------------------------------------

    const IMAGES = { png: 'image/png', jpeg: 'image/jpeg', gif: 'image/gif', bmp: 'image/bmp', tiff: 'image/tiff' };
    const spaces = (text) => String(text).split(/(\r?\n|\t| {2,}|^ | $)/).map((t) => !t ? '' : t === '\t' ? '<text:tab/>' : /^\r?\n$/.test(t) ? '<text:line-break/>' : /^ +$/.test(t) ? el('text:s', { 'text:c': t.length }) : esc(t)).join('');

    class Writer {
        constructor() {
            this.list = [];      // automatic styles: the content's, or while in `apart` the styles part's
            this.names = new Map();
            this.prefix = '';
            this.pictures = new Map();
            this.objects = new Map();  // by name { xml, mime }: files within the file
            this.count = 0;
            this.notes = 0;
            this.codeStyle = null;
            this.noteStyle = 'Footnote';
        }
        // The name of an automatic style, one for all that are the same.
        auto(family, inner, attrs = {}) {
            const key = this.prefix + family + JSON.stringify(attrs) + inner;
            if (this.names.has(key)) return this.names.get(key);
            const name = this.prefix + { paragraph: 'P', text: 'T', table: 'Ta', 'table-column': 'co', 'table-row': 'ro', 'table-cell': 'ce', graphic: 'gr', presentation: 'pr', 'drawing-page': 'dp', section: 'Sect' }[family] + ++this.count;
            this.list.push(el('style:style', { 'style:name': name, 'style:family': family, ...attrs }, inner));
            this.names.set(key, name);
            return name;
        }
        // Runs `make` with its styles kept for the styles part: [what it made, styles].
        apart(make) {
            const { list, prefix } = this;
            this.list = [];
            this.prefix = 'M';
            const out = make(), styles = this.list;
            Object.assign(this, { list, prefix });
            return [out, styles];
        }
        picture(data, where) {
            const bytes = office.imageBytes(data), info = office.imageInfo(bytes);
            if (!info) throw new TypeError(where + ': a picture is a PNG, JPEG, GIF, BMP or TIFF, as bytes, a path or a data: URL');
            for (const [name, p] of this.pictures) if (p.bytes.length === bytes.length && p.bytes.every((b, i) => b === bytes[i])) return { name, ...p.info };
            const name = 'Pictures/image' + (this.pictures.size + 1) + '.' + info.type;
            this.pictures.set(name, { bytes, info });
            return { name, ...info };
        }
        // Puts a chart's or formula's content into the file, and answers its name there.
        object(xml, mime) {
            const name = 'Object ' + (this.objects.size + 1);
            this.objects.set(name, { xml, mime });
            return name;
        }
        frame(attrs, m, alt) {
            return el('draw:frame', { 'draw:name': 'Picture ' + ++this.count, ...attrs }, el('draw:image', { 'xlink:href': m.name, 'xlink:type': 'simple', 'xlink:show': 'embed', 'xlink:actuate': 'onLoad' }) + (alt ? '<svg:desc>' + esc(alt) + '</svg:desc>' : ''));
        }
        // bro.doc's runs, or a slide's, as what a paragraph holds. `width`: room for a picture, points.
        runs(list, base = {}, width = 1000) {
            return list.map((given) => {
                const r = { ...base, ...given };
                let inner;
                if (r.note !== undefined) {
                    const id = ++this.notes;
                    return el('text:note', { 'text:id': 'ftn' + id, 'text:note-class': 'footnote' }, '<text:note-citation>' + id + '</text:note-citation><text:note-body>' + el('text:p', { 'text:style-name': this.noteStyle }, this.runs(office.doc.runsOf(r.note).filter((x) => x.note === undefined))) + '</text:note-body>');
                }
                if (r.image !== undefined) {
                    const m = this.picture(r.image, 'doc'), ratio = m.height / m.width, px = (v) => v === undefined ? undefined : points(v);
                    let w = px(r.width) || (px(r.height) ? px(r.height) / ratio : m.width * 0.75), h = px(r.height) || w * ratio;
                    if (w > width) [w, h] = [width, h * width / w];
                    inner = this.frame({ 'text:anchor-type': 'as-char', 'svg:width': pt(w), 'svg:height': pt(h) }, m, r.alt);
                } else if (r.field) {
                    const now = new Date();
                    inner = { page: '<text:page-number text:select-page="current">1</text:page-number>', pages: '<text:page-count>1</text:page-count>', date: el('text:date', { 'text:date-value': now.toISOString().slice(0, 10) }, esc(now.toLocaleDateString())) }[r.field];
                    if (!inner) throw new TypeError("doc: a field is page, pages or date, not '" + r.field + "'");
                } else {
                    inner = spaces(r.text === undefined ? '' : r.text);
                }
                const attrs = textAttrs(r), code = r.code && this.codeStyle;
                if (r.image === undefined && (any(attrs) || code)) inner = el('text:span', { 'text:style-name': any(attrs) ? this.auto('text', el('style:text-properties', attrs), code ? { 'style:parent-style-name': code } : {}) : code }, inner || ' ');
                return r.link ? el('text:a', { 'xlink:type': 'simple', 'xlink:href': r.link.startsWith('#') ? '#' + encode(r.link.slice(1)) : r.link }, inner) : inner;
            }).join('');
        }
        // `more`: { styles, master, masterStyles, settings } beside the body; `body` is office:body's one child.
        finish(type, body, props, more) {
            const mime = 'application/vnd.oasis.opendocument.' + type, out = globalThis.bro.zip.create(), files = [];
            const add = (name, data, media) => {
                out.add(name, data, { store: /^image\//.test(media) });
                files.push(el('manifest:file-entry', { 'manifest:full-path': name, 'manifest:media-type': media }));
            };
            const root = (name, inner) => HEAD + el('office:' + name, { ...DECLARED, 'office:version': '1.3' }, inner), p = props || {}, stamp = (d) => (d instanceof Date && !Number.isNaN(d.getTime()) ? d : new Date()).toISOString().slice(0, 19);
            out.add('mimetype', mime, { store: true });
            add('content.xml', root('document-content', [el('office:automatic-styles', {}, this.list), el('office:body', {}, body)]), 'text/xml');
            add('styles.xml', root('document-styles', [el('office:styles', {}, more.styles), el('office:automatic-styles', {}, more.masterStyles), el('office:master-styles', {}, more.master)]), 'text/xml');
            add('meta.xml', root('document-meta', el('office:meta', {}, [
                '<meta:generator>bro</meta:generator>', p.title && el('dc:title', {}, esc(p.title)), p.description && el('dc:description', {}, esc(p.description)), p.subject && el('dc:subject', {}, esc(p.subject)),
                ...(p.keywords ? String(p.keywords).split(',').map((k) => el('meta:keyword', {}, esc(k.trim()))) : []), p.creator && el('meta:initial-creator', {}, esc(p.creator)) + el('dc:creator', {}, esc(p.creator)),
                el('meta:creation-date', {}, stamp(p.created)), el('dc:date', {}, stamp()),
            ])), 'text/xml');
            if (more.settings) add('settings.xml', root('document-settings', el('office:settings', {}, more.settings)), 'text/xml');
            for (const [name, m] of this.pictures) add(name, m.bytes, IMAGES[m.info.type]);
            for (const [name, o] of this.objects) {
                add(name + '/content.xml', o.xml, 'text/xml');
                files.push(el('manifest:file-entry', { 'manifest:full-path': name + '/', 'manifest:version': '1.3', 'manifest:media-type': o.mime }));
            }
            out.add('META-INF/manifest.xml', HEAD + el('manifest:manifest', { 'xmlns:manifest': URN + 'manifest:1.0', 'manifest:version': '1.3' }, [el('manifest:file-entry', { 'manifest:full-path': '/', 'manifest:version': '1.3', 'manifest:media-type': mime }), ...files]));
            return out.finish();
        }
    }

    // ---- reading -----------------------------------------------------------------------------

    class Reader {
        constructor(archive) {
            this.archive = archive;
            if (/manifest:algorithm-name/.test(archive.has('META-INF/manifest.xml') ? archive.text('META-INF/manifest.xml') : '')) throw new Error('the file is encrypted with a password');
            this.content = office.parseXml(archive.read('content.xml'));
            this.styles = archive.has('styles.xml') ? office.parseXml(archive.read('styles.xml')) : { name: '', attrs: {}, children: [] };
            this.known = new Map();  // family/name to { node, auto, parent, family, name, title }
            this.defaults = new Map();
            this.lists = new Map();
            this.formats = new Map();
            const take = (root, auto, scope) => {
                for (const n of kids(root)) {
                    const name = n.attrs['style:name'], family = n.attrs['style:family'];
                    if (n.name === 'style:style') this.known.set(scope + family + '/' + name, { node: n, auto, parent: n.attrs['style:parent-style-name'], family, name, title: n.attrs['style:display-name'] || decode(name) });
                    else if (n.name === 'style:default-style') this.defaults.set(family, n);
                    else if (n.name === 'text:list-style') this.lists.set(scope + name, n);
                    else if (n.name.startsWith('number:')) this.formats.set(name, n);
                }
            };
            take(kid(this.styles, 'office:styles'), false, '');
            take(kid(this.styles, 'office:automatic-styles'), true, 'M:');
            take(kid(this.content, 'office:automatic-styles'), true, '');
            this.scope = '';  // 'M:' while in what the styles part holds
            this.boxes = [];
        }
        body(kind) { return kid(kid(this.content, 'office:body'), 'office:' + kind); }
        style(family, name) { return name === undefined ? undefined : this.known.get(this.scope + family + '/' + name) || this.known.get(family + '/' + name); }
        // A style and those it is based on, the furthest first.
        chain(family, name) {
            const out = [];
            for (let s = this.style(family, name); s && !out.includes(s) && out.length < 50; s = this.style(family, s.parent)) out.unshift(s);
            return out;
        }
        // The properties of one kind ('text', 'paragraph', 'graphic', ...) of a chain, together.
        properties(chain, kind) { return Object.assign({}, ...chain.map((s) => (kid(s.node, 'style:' + kind + '-properties') || { attrs: {} }).attrs)); }
        meta() {
            const out = {}, words = [];
            if (!this.archive.has('meta.xml')) return out;
            for (const n of kids(kid(office.parseXml(this.archive.read('meta.xml')), 'office:meta'))) {
                const t = textOf(n), key = { 'dc:title': 'title', 'dc:subject': 'subject', 'dc:description': 'description', 'meta:initial-creator': 'creator' }[n.name];
                if (key && t) out[key] = t;
                if (n.name === 'dc:creator' && t && !out.creator) out.creator = t;
                if (n.name === 'meta:keyword' && t) words.push(t);
                const date = n.name === 'meta:creation-date' ? 'created' : n.name === 'dc:date' ? 'modified' : null, d = date && new Date(/Z$|[+-]\d\d:\d\d$/.test(t) ? t : t + 'Z');
                if (d && !Number.isNaN(d.getTime())) out[date] = d;
            }
            if (words.length) out.keywords = words.join(', ');
            return out;
        }
        image(frame) {
            for (const n of kids(frame, 'draw:image')) {
                const name = (n.attrs['xlink:href'] || '').replace(/^\.\//, '');
                if (name && this.archive.has(name)) return this.archive.read(name);
                const inside = kid(n, 'office:binary-data');
                if (inside) return office.fromLatin(globalThis.atob(textOf(inside).replace(/\s/g, '')));
            }
            return null;
        }
        // Takes what only one kind of document has in its paragraphs, and answers whether it did.
        special() { return false; }
        // What a paragraph holds, as runs. Boxes go to `this.boxes`; the first bookmark to `mark.id`.
        inline(node, props, out, mark = {}) {
            const text = (t) => out.push({ ...props, text: t });
            for (const c of node.children) {
                if (typeof c === 'string') {
                    let t = c.replace(/[ \t\r\n]+/g, ' ');
                    const last = out[out.length - 1];
                    if (t[0] === ' ' && (!last || (last.flow && /[ \n]$/.test(last.text)))) t = t.slice(1);
                    if (t) out.push({ ...props, text: t, flow: true });
                    continue;
                }
                if (this.special(c, props, out)) continue;
                const a = c.attrs;
                switch (c.name) {
                    case 'text:s': text(' '.repeat(Math.min(10000, Math.max(0, Number(a['text:c'] || 1) || 0)))); break;
                    case 'text:tab': text('\t'); break;
                    case 'text:line-break': text('\n'); break;
                    case 'text:span': {
                        const chain = this.chain('text', a['text:style-name']), p = { ...props };
                        for (const s of chain) {
                            if (/^(source ?text|code|teletype)$/i.test(s.title)) p.code = true;
                            else if (!/^(internet link|visited internet link|footnote (symbol|anchor|characters)|numbering symbols|bullet symbols)$/i.test(s.title)) readText(this.properties([s], 'text'), p);
                        }
                        this.inline(c, clean(p), out, mark);
                        break;
                    }
                    case 'text:a': this.inline(c, a['xlink:href'] ? { ...props, link: a['xlink:href'] } : props, out, mark); break;
                    case 'text:note': {
                        const note = [], body = kid(c, 'text:note-body');
                        for (const p of kids(body)) {
                            if (note.length) note.push({ text: '\n' });
                            this.inline(p, {}, note);
                        }
                        out.push({ note: this.finished(note) });
                        break;
                    }
                    case 'text:page-number': out.push({ ...props, field: 'page' }); break;
                    case 'text:page-count': out.push({ ...props, field: 'pages' }); break;
                    case 'text:bookmark': case 'text:bookmark-start': if (!mark.id && !/^_/.test(a['text:name'] || '_')) mark.id = decode(a['text:name']); break;
                    case 'draw:frame': case 'draw:custom-shape': case 'draw:g': case 'draw:a': this.drawing(c, props, out); break;
                    case 'office:annotation': case 'text:soft-page-break': case 'text:ruby-text': case 'text:tracked-changes': case 'office:event-listeners': break;
                    default: this.inline(c, props, out, mark);
                }
            }
            return mark;
        }
        drawing(node, props, out) {
            if (node.name !== 'draw:frame') {
                if (node.name === 'draw:custom-shape') this.boxes.push(node);
                else for (const c of kids(node)) if (c.name.startsWith('draw:')) this.drawing(c, props, out);
                return;
            }
            const box = kid(node, 'draw:text-box'), bytes = box ? null : this.image(node), a = node.attrs;
            if (box) {
                box.frame = node;
                this.boxes.push(box);
            }
            if (!bytes || !office.imageInfo(bytes)) return;
            const run = { image: bytes }, w = pts(a['svg:width']), h = pts(a['svg:height']), alt = textOf(kid(node, 'svg:desc')) || textOf(kid(node, 'svg:title'));
            if (w) run.width = Math.round(w / 0.75);
            if (h) run.height = Math.round(h / 0.75);
            if (alt) run.alt = alt;
            if (props.link) run.link = props.link;
            out.push(run);
        }
        finished(runs) {
            const last = runs[runs.length - 1];
            if (last && last.flow) last.text = last.text.replace(/ $/, '');
            for (const r of runs) delete r.flow;
            return office.joined(runs);
        }
    }

    office.Odf = { Reader, Writer, NS, pt, pts, rgb, fromRgb, encode, decode, textAttrs, paraAttrs, readText, readPara, clean, any, spaces };
})();
