// EPUB books for bro.doc: EPUB 3 written, with the older list of contents beside
// the new one, and EPUB 2 and 3 read.

(function () {
    const office = globalThis.__bro_office;
    const doc = globalThis.bro.doc;
    const zip = globalThis.bro.zip;
    const { esc, el, kids, textOf } = office;
    const { runsOf, blocksOf } = office.doc;
    const HEAD = '<?xml version="1.0" encoding="UTF-8"?>\n';

    // A copy of blocks, with `change` made to each object in them.
    const mapped = (v, change) => {
        if (Array.isArray(v)) return v.map((x) => mapped(x, change));
        if (!v || typeof v !== 'object' || ArrayBuffer.isView(v) || v instanceof ArrayBuffer || v instanceof Date) return v;
        const o = change({ ...v });
        for (const k of ['runs', 'items', 'rows', 'cells', 'blocks', 'header', 'text']) if (o[k] && typeof o[k] === 'object') o[k] = mapped(o[k], change);
        return o;
    };
    office.mapBlocks = mapped;
    const plain = (b) => runsOf(b.runs !== undefined ? b.runs : b.text).map((r) => r.text || '').join('').replace(/\s+/g, ' ').trim();

    // ---- writing ---------------------------------------------------------------------------------

    const CSS = 'body{line-height:1.4}h1,h2,h3,h4,h5,h6{line-height:1.2;page-break-after:avoid;break-after:avoid}table{border-collapse:collapse;margin:1em 0}td,th{border:1px solid #999;padding:0.2em 0.5em;text-align:left;vertical-align:top}'
        + 'td p,th p{margin:0}img{max-width:100%}pre{white-space:pre-wrap}blockquote{margin:1em 2em;font-style:italic}nav ol{list-style:none}.notes{border-top:1px solid #999;margin-top:2em;font-size:0.9em}.cover{text-align:center;margin:0}.cover img{max-height:100%}\n';
    const TYPES = { png: 'image/png', jpeg: 'image/jpeg', gif: 'image/gif' };
    // What toHTML makes, with its empty elements closed.
    const xhtml = (html) => html.replace(/<(br|hr|img|col|input)\b((?:"[^"]*"|[^">])*?)\s*\/?>/g, '<$1$2/>').replace(/ (width|height|colspan|rowspan|start)=""/g, '');
    const page = (title, body, language) => HEAD + '<!DOCTYPE html>\n<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops" lang="' + esc(language) + '" xml:lang="' + esc(language) + '"><head><title>' + esc(title) + '</title><link rel="stylesheet" type="text/css" href="style.css"/></head>\n<body>\n' + body + '\n</body></html>\n';
    const uuid = () => {
        const b = globalThis.crypto.getRandomValues(new Uint8Array(16));
        b[6] = (b[6] & 15) | 64;
        b[8] = (b[8] & 63) | 128;
        return Array.from(b, (x, i) => ([4, 6, 8, 10].includes(i) ? '-' : '') + x.toString(16).padStart(2, '0')).join('');
    };

    const write = (content, options) => {
        const given = office.settled(content, options, ['math', 'check']), o = { ...given, ...options }, p = o.properties || {}, split = o.split === undefined ? 1 : o.split;
        const language = o.language || 'en', title = p.title || 'Untitled', images = new Map(), files = [];
        const picture = (data) => {
            const bytes = office.imageBytes(data), info = bytes && bytes.length ? office.imageInfo(bytes) : null;
            if (!info || !TYPES[info.type]) throw new TypeError('doc: a picture in an EPUB is a PNG, a JPEG or a GIF');
            for (const [name, f] of images) if (f.bytes === bytes || (f.bytes.length === bytes.length && f.bytes.every((b, i) => b === bytes[i]))) return name;
            const name = 'images/image' + (images.size + 1) + '.' + (info.type === 'jpeg' ? 'jpg' : info.type);
            images.set(name, { bytes, type: TYPES[info.type] });
            return name;
        };

        const chapters = [[]];
        for (const b of blocksOf(given.blocks)) {
            const last = chapters[chapters.length - 1];
            if (b.type === 'heading' && (b.level || 1) <= split && last.length) {
                while (last.length && last[last.length - 1].type === 'pageBreak') last.pop();
                if (last.length) chapters.push([]);
            }
            if (b.type !== 'pageBreak' || chapters[chapters.length - 1].length) chapters[chapters.length - 1].push(b);
        }
        // Where each id is, and each heading.
        const where = new Map(), heads = [], used = new Set(), fileOf = (n) => 'chapter' + (n + 1) + '.xhtml';
        const idFor = (id) => {
            const clean = String(id).replace(/[^\w.-]/g, '_').replace(/^(?![A-Za-z_])/, '_');
            let out = clean;
            for (let i = 2; used.has(out); i++) out = clean + '-' + i;
            used.add(out);
            return out;
        };
        const named = chapters.map((blocks, n) => blocks.map((top) => mapped(top, (b) => {
            if (b.type && b.id !== undefined) {
                const id = idFor(b.id);
                if (!where.has(String(b.id))) where.set(String(b.id), fileOf(n) + '#' + id);
                b.id = id;
            }
            return b;
        })).map((b) => {
            if (b.type !== 'heading') return b;
            const id = b.id || idFor('section');
            if (plain(b)) heads.push({ level: b.level || 1, text: plain(b), href: fileOf(n) + '#' + id });
            return { ...b, id };
        }));
        const deep = Math.min(6, o.levels || 3);
        named.forEach((blocks, n) => {
            const notes = [];
            const change = (b) => {
                if (b.type === 'image' && b.image === undefined) b.image = b.data;
                if (b.image !== undefined) {
                    if (typeof b.image === 'string' && /^https?:/i.test(b.image)) return { text: b.alt || b.image, link: b.link || b.image, ...(b.type ? { type: 'paragraph', runs: [{ text: b.alt || b.image, link: b.link || b.image }] } : {}) };
                    b.image = picture(b.image);
                }
                if (b.note !== undefined) return { text: String(notes.push(b.note)), script: 'super', link: '#note' + notes.length };
                if (b.field !== undefined && !b.type) return { ...b, field: undefined, text: b.field === 'date' ? new Date().toLocaleDateString() : '' };
                if (typeof b.link === 'string' && b.link.startsWith('#')) b.link = where.get(b.link.slice(1)) || b.link;
                return b;
            };
            const flat = blocks.flatMap((b) => b.type !== 'toc' ? [b] : [...(b.title ? [{ type: 'paragraph', runs: [{ text: b.title, bold: true }] }] : []),
                ...heads.filter((h) => h.level <= (b.levels || 3)).map((h) => ({ type: 'paragraph', indent: (h.level - 1) * 11, after: 4, runs: [{ text: h.text, link: h.href }] }))]);
            // A page's break needs no text of its own here.
            const body = doc.toHTML(mapped(flat, change)).replace(/<br style="page-break-before:always">/g, '<div style="page-break-before:always"></div>');
            const marks = body.replace(/<a href="#note(\d+)">/g, '<a epub:type="noteref" id="ref$1" href="#note$1">');
            const list = notes.map((note, i) => '<aside epub:type="footnote" id="note' + (i + 1) + '">' + doc.toHTML([{ type: 'paragraph', runs: mapped(runsOf(note).filter((r) => r.note === undefined), change) }]).replace(/^<p>/, '<p><a href="#ref' + (i + 1) + '">' + (i + 1) + '</a>&#160;') + '</aside>').join('\n');
            files.push({ name: fileOf(n), id: 'chapter' + (n + 1), text: page(plain(blocks.find((b) => b.type === 'heading') || {}) || title, xhtml(marks) + (list ? '\n<section class="notes">\n' + xhtml(list) + '\n</section>' : ''), language) });
        });
        if (o.cover !== undefined) files.unshift({ name: 'cover.xhtml', id: 'cover', text: page(title, '<p class="cover"><img src="' + picture(o.cover) + '" alt="' + esc(title) + '"/></p>', language) });

        // The headings as a tree, for both lists of contents.
        const root = { level: 0, children: [] }, open = [root];
        for (const h of heads.filter((x) => x.level <= deep)) {
            while (open[open.length - 1].level >= h.level) open.pop();
            const node = { ...h, children: [] };
            open[open.length - 1].children.push(node);
            open.push(node);
        }
        if (!root.children.length) root.children.push({ level: 1, text: title, href: fileOf(0), children: [] });
        const ol = (nodes) => '<ol>' + nodes.map((n) => '<li><a href="' + n.href + '">' + esc(n.text) + '</a>' + (n.children.length ? ol(n.children) : '') + '</li>').join('') + '</ol>';
        let order = 0;
        const point = (n) => {
            const at = ++order;
            return '<navPoint id="point' + at + '" playOrder="' + at + '"><navLabel><text>' + esc(n.text) + '</text></navLabel><content src="' + n.href + '"/>' + n.children.map(point).join('') + '</navPoint>';
        };
        const id = o.identifier ? String(o.identifier) : 'urn:uuid:' + uuid(), stamp = new Date().toISOString().replace(/\.\d+Z$/, 'Z'), cover = o.cover !== undefined ? picture(o.cover) : null;
        const pictures = [...images].map(([name, f], i) => el('item', { id: 'image' + (i + 1), href: name, 'media-type': f.type, properties: name === cover ? 'cover-image' : undefined }));
        const opf = HEAD + el('package', { xmlns: 'http://www.idpf.org/2007/opf', version: '3.0', 'unique-identifier': 'id' }, [
            el('metadata', { 'xmlns:dc': 'http://purl.org/dc/elements/1.1/' }, [
                el('dc:identifier', { id: 'id' }, esc(id)), el('dc:title', {}, esc(title)), el('dc:language', {}, esc(language)), p.creator && el('dc:creator', {}, esc(p.creator)), p.description && el('dc:description', {}, esc(p.description)),
                ...[p.subject, ...String(p.keywords || '').split(/[,;]/)].filter((s) => s && s.trim()).map((s) => el('dc:subject', {}, esc(s.trim()))),
                p.created instanceof Date && !Number.isNaN(p.created.getTime()) && el('dc:date', {}, p.created.toISOString().slice(0, 10)),
                '<meta property="dcterms:modified">' + stamp + '</meta>', cover && el('meta', { name: 'cover', content: 'image' + ([...images.keys()].indexOf(cover) + 1) }),
            ]),
            el('manifest', {}, ['<item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/><item id="ncx" href="toc.ncx" media-type="application/x-dtbncx+xml"/><item id="css" href="style.css" media-type="text/css"/>',
                ...files.map((f) => el('item', { id: f.id, href: f.name, 'media-type': 'application/xhtml+xml' })), ...pictures]),
            el('spine', { toc: 'ncx' }, files.map((f) => el('itemref', { idref: f.id }))),
        ]);
        const out = zip.create();
        out.add('mimetype', 'application/epub+zip', { store: true });  // first and as it is, so the file is known by it
        out.add('META-INF/container.xml', HEAD + '<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container"><rootfiles><rootfile full-path="OEBPS/content.opf" media-type="application/oebps-package+xml"/></rootfiles></container>');
        out.add('OEBPS/content.opf', opf);
        out.add('OEBPS/nav.xhtml', page(title, '<nav epub:type="toc" id="toc"><h1>' + esc(title) + '</h1>' + ol(root.children) + '</nav>', language));
        out.add('OEBPS/toc.ncx', HEAD + '<ncx xmlns="http://www.daisy.org/z3986/2005/ncx/" version="2005-1"><head><meta name="dtb:uid" content="' + esc(id) + '"/><meta name="dtb:depth" content="' + deep + '"/><meta name="dtb:totalPageCount" content="0"/><meta name="dtb:maxPageNumber" content="0"/></head><docTitle><text>' + esc(title) + '</text></docTitle><navMap>' + root.children.map(point).join('') + '</navMap></ncx>');
        out.add('OEBPS/style.css', CSS + (o.css || ''));
        for (const f of files) out.add('OEBPS/' + f.name, f.text);
        for (const [name, f] of images) out.add('OEBPS/' + name, f.bytes, { store: true });
        return out.finish();
    };

    // ---- reading ---------------------------------------------------------------------------------

    const local = (n) => n.name.slice(n.name.indexOf(':') + 1);
    const all = (n, name, out = []) => {
        for (const c of kids(n)) {
            if (local(c) === name) out.push(c);
            all(c, name, out);
        }
        return out;
    };
    const resolve = (from, to) => {
        const out = from.split('/').slice(0, -1);
        for (const step of to.split('/')) {
            if (step === '..') out.pop();
            else if (step && step !== '.') out.push(step);
        }
        return out.join('/');
    };
    const decoded = (s) => {
        try {
            return decodeURIComponent(s);
        } catch {
            return s;  // a stray percent sign
        }
    };
    const VOID = /^(area|base|br|col|embed|hr|img|input|link|meta|source|track|wbr)$/i;
    const WANTED = /^(font-weight|font-style|text-align|text-decoration|vertical-align|text-indent|margin-left|color|background-color|display|page-break-before|break-before|white-space)$/;
    // The rules of a stylesheet that name one element or class: [{ tag, cls, css }].
    const rulesOf = (css) => {
        const out = [];
        for (const m of css.replace(/\/\*[^]*?\*\//g, '').matchAll(/([^{}]+)\{([^{}]*)\}/g)) {
            const looks = m[2].split(';').map((d) => d.trim()).filter((d) => WANTED.test(d.split(':')[0].trim().toLowerCase())).join(';');
            if (looks) for (const s of m[1].split(',')) {
                const one = /^\s*([a-z][a-z0-9]*)?(?:\.([\w-]+))?\s*$/i.exec(s);
                if (one && (one[1] || one[2])) out.push({ tag: one[1] && one[1].toLowerCase(), cls: one[2], css: looks });
            }
        }
        return out;
    };
    const styled = (html, rules) => html.replace(/<([a-z][a-z0-9]*)((?:\s(?:"[^"]*"|'[^']*'|[^"'<>])*)?)>/gi, (whole, tag, attrs) => {
        const names = ((/\sclass\s*=\s*(?:"([^"]*)"|'([^']*)')/i.exec(attrs) || []).slice(1).find((x) => x) || '').split(/\s+/), css = rules.filter((r) => (!r.tag || r.tag === tag.toLowerCase()) && (!r.cls || names.includes(r.cls))).map((r) => r.css.replace(/"/g, "'"));
        if (!css.length || /^(html|body)$/i.test(tag)) return whole;
        const own = /\sstyle\s*=\s*(?:"([^"]*)"|'([^']*)')/i.exec(attrs);
        if (own) css.push((own[1] || own[2] || '').replace(/"/g, "'"));
        return '<' + tag + (own ? attrs.replace(own[0], '') : attrs).replace(/\s*\/$/, '') + ' style="' + css.join(';') + '">';
    });

    const read = (probe) => {
        const archive = probe.archive, names = new Map(archive.names().map((n) => [n.toLowerCase(), n]));
        const bytes = (name) => names.has(name.toLowerCase()) ? archive.read(names.get(name.toLowerCase())) : null;
        const xml = (name) => {
            const b = bytes(name);
            if (!b) throw new Error("bro.doc.read: the book has no '" + name + "'");
            return office.parseXml(office.textOfBytes(b).replace(/^\ufeff/, '').replace(/<!DOCTYPE[^>[]*(\[[^\]]*\])?[^>]*>/i, ''));
        };
        if (bytes('META-INF/rights.xml') || /AdobeADEPT|EncryptedKey/.test(office.latin(bytes('META-INF/encryption.xml') || new Uint8Array(0)))) throw new Error('bro.doc.read: the book is locked to its reader');
        const root = all(xml('META-INF/container.xml'), 'rootfile')[0], at = root && decoded(root.attrs['full-path']);
        if (!at) throw new Error('bro.doc.read: the book names no contents');
        const opf = xml(at), items = new Map(all(opf, 'item').map((i) => [i.attrs.id, { file: resolve(at, decoded(i.attrs.href || '')), type: i.attrs['media-type'] || '', nav: /\bnav\b/.test(i.attrs.properties || '') }]));
        const properties = {}, subjects = [];
        for (const n of kids(all(opf, 'metadata')[0])) for (const m of /metadata$/.test(n.name) ? kids(n) : [n]) {
            const text = textOf(m).trim(), name = local(m);
            if (!text || !m.name.includes(':')) continue;
            if (name === 'subject') subjects.push(text);
            else if (name === 'date' && !properties.created && !Number.isNaN(new Date(text).getTime())) properties.created = new Date(text);
            else if (name === 'title' || name === 'description') properties[name] = properties[name] || (name === 'description' ? textOf(office.parseHtml(text)).trim() : text);
            else if (name === 'creator') properties.creator = properties.creator ? properties.creator + ', ' + text : text;
        }
        if (subjects.length) properties.keywords = subjects.join(', ');

        const sheets = new Map(), ids = new Map(), chapters = [], used = new Set();
        for (const ref of all(opf, 'itemref')) {
            const item = items.get(ref.attrs.idref), data = item && !item.nav && /html/.test(item.type) ? bytes(item.file) : null;
            if (!data) continue;
            const { file } = item;
            let html = office.textOfBytes(data).replace(/^\ufeff/, '').replace(/<([\w:-]+)((?:\s(?:"[^"]*"|'[^']*'|[^"'<>/]|\/(?!>))*)?)\/>/g, (m, tag, attrs) => VOID.test(tag) ? m : '<' + tag + attrs + '></' + tag + '>');
            // A note is where it is referred to; where it stood goes.
            const notes = new Map();
            html = html.replace(/<(aside|li|div|p)\b([^>]*\bepub:type\s*=\s*["'](?:foot|end|rear)note["'][^>]*)>([^]*?)<\/\1>/gi, (m, tag, attrs, inner) => {
                const id = /\sid\s*=\s*["']([^"']+)/i.exec(attrs);
                if (!id) return m;
                notes.set(id[1], textOf(office.parseHtml(inner)).replace(/\s+/g, ' ').trim().replace(/^\[?\d+[\].]?\s+/, ''));
                return '';
            });
            html = html.replace(/<a\b([^>]*\bepub:type\s*=\s*["']noteref["'][^>]*)>[^]*?<\/a>/gi, (m, attrs) => {
                const to = /\shref\s*=\s*["'][^"'#]*#([^"']+)/i.exec(attrs);
                return to && notes.has(to[1]) ? '<sup data-note="' + esc(notes.get(to[1])) + '">*</sup>' : m;
            });
            const rules = [];
            for (const m of html.matchAll(/<link\b[^>]*\shref\s*=\s*["']([^"']+\.css)["'][^>]*>/gi)) {
                const css = resolve(file, decoded(m[1]));
                if (!sheets.has(css)) sheets.set(css, rulesOf(office.textOfBytes(bytes(css) || new Uint8Array(0))));
                rules.push(...sheets.get(css));
            }
            for (const m of html.matchAll(/<style\b[^>]*>([^]*?)<\/style>/gi)) rules.push(...rulesOf(m[1]));
            const blocks = mapped(doc.fromHTML(styled(html, rules)), (b) => {
                if (b.type && b.id !== undefined) {
                    const id = used.has(b.id) ? 'c' + chapters.length + '-' + b.id : b.id;
                    used.add(id);
                    ids.set(file + '#' + b.id, id);
                    b.id = id;
                }
                if (typeof b.image === 'string' && !/^(data|https?):/i.test(b.image)) {
                    const picture = bytes(resolve(file, b.image));
                    if (picture && office.imageInfo(picture)) b.image = picture;
                    else return { text: b.alt || '' };
                }
                return b;
            });
            if (blocks.length) chapters.push({ file, blocks });
        }
        // Links go to an id, or to the first block of a chapter.
        const target = (from, link) => {
            if (/^[a-z][a-z0-9+.-]*:/i.test(link)) return link;
            const [path, id] = link.split('#'), file = path ? resolve(from, decoded(path)) : from;
            if (id && ids.has(file + '#' + id)) return '#' + ids.get(file + '#' + id);
            const chapter = chapters.find((c) => c.file === file), first = chapter && chapter.blocks.find((b) => b.type === 'heading' || b.type === 'paragraph');
            if (!first) return link;
            if (!first.id) first.id = 'chapter-' + (chapters.indexOf(chapter) + 1);
            return '#' + first.id;
        };
        const linked = chapters.map((c) => () => mapped(c.blocks, (b) => typeof b.link === 'string' ? { ...b, link: target(c.file, b.link) } : b));
        linked.forEach((f) => f());  // names the blocks linked to, before the copies are made
        return office.documentOf(linked.flatMap((f, i) => [...(i ? [{ type: 'pageBreak' }] : []), ...f()]), { properties });
    };

    office.addFormat('doc', { ext: ['epub'], is: (p) => p.mime === 'application/epub+zip' || (!!p.archive && p.archive.has('META-INF/container.xml') && p.ext === 'epub'), read, write });
})();
