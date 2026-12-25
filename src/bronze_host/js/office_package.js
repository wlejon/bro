// What bro.sheet, bro.doc and bro.slides share: Office's packages (a zip of parts,
// their content types and the relationships between them), and the small pieces
// of XML, colour and length all three are written with. It puts them on
// `__bro_office` (native_office.cpp).

(function () {
    const office = globalThis.__bro_office;
    const zip = globalThis.bro.zip;

    const REL = 'http://schemas.openxmlformats.org/officeDocument/2006/relationships/';
    const PACKAGE_REL = 'http://schemas.openxmlformats.org/package/2006/relationships/metadata/';
    const NS = {
        s: 'http://schemas.openxmlformats.org/spreadsheetml/2006/main',
        r: 'http://schemas.openxmlformats.org/officeDocument/2006/relationships',
        w: 'http://schemas.openxmlformats.org/wordprocessingml/2006/main',
        p: 'http://schemas.openxmlformats.org/presentationml/2006/main',
        a: 'http://schemas.openxmlformats.org/drawingml/2006/main',
        c: 'http://schemas.openxmlformats.org/drawingml/2006/chart',
        pic: 'http://schemas.openxmlformats.org/drawingml/2006/picture',
        wp: 'http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing',
        xdr: 'http://schemas.openxmlformats.org/drawingml/2006/spreadsheetDrawing',
    };
    // Those only some parts of a document are written with, which declare them.
    const WPS = 'http://schemas.microsoft.com/office/word/2010/wordprocessingShape';
    const MORE = {
        m: 'http://schemas.openxmlformats.org/officeDocument/2006/math',
        mc: 'http://schemas.openxmlformats.org/markup-compatibility/2006',
        w14: 'http://schemas.microsoft.com/office/word/2010/wordml',
        w15: 'http://schemas.microsoft.com/office/word/2012/wordml',
        wps: WPS,
    };
    const HEAD = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n';

    // ---- XML out ---------------------------------------------------------------

    const esc = (s) => {
        const t = String(s);
        return /[&<>"\u0000-\u001f\ufffe\uffff]/.test(t) ? office.escape(t) : t;
    };
    const attrsOf = (attrs) => {
        let out = '';
        for (const k in attrs) {
            const v = attrs[k];
            if (v === undefined || v === null || v === false) continue;
            out += ' ' + k + '="' + (v === true ? '1' : esc(v)) + '"';
        }
        return out;
    };
    // An element. `inner` is XML already: a string, or a list with gaps in it.
    const el = (name, attrs, inner) => {
        const body = Array.isArray(inner) ? inner.filter((x) => x).join('') : (inner || '');
        return '<' + name + attrsOf(attrs) + (body ? '>' + body + '</' + name + '>' : '/>');
    };
    const textEl = (name, text) => {
        const t = String(text);
        return '<' + name + (/^\s|\s$/.test(t) ? ' xml:space="preserve"' : '') + '>' + esc(t) + '</' + name + '>';
    };
    const xmlns = (...names) => {
        const out = {};
        for (const n of names) out['xmlns:' + n] = NS[n] || MORE[n];
        return out;
    };

    // ---- XML in (parseXml's trees) ----------------------------------------------

    const kids = (node, name) => node ? node.children.filter((c) => typeof c !== 'string' && (!name || c.name === name)) : [];
    const kid = (node, name) => {
        if (node) for (const c of node.children) if (typeof c !== 'string' && c.name === name) return c;
        return null;
    };
    const path = (node, ...names) => {
        for (const n of names) node = kid(node, n);
        return node;
    };
    const textOf = (node) => {
        let out = '';
        if (node) for (const c of node.children) out += typeof c === 'string' ? c : textOf(c);
        return out;
    };
    const flag = (node, attr) => {  // <b/>, <b val="0"/>
        if (!node) return false;
        const v = node.attrs[attr];
        return v === undefined || (v !== '0' && v !== 'false' && v !== 'off' && v !== 'none');
    };
    // A tree as XML again. What is in a namespace the package's parts are not
    // written with is left out, with everything in it.
    const known = (name) => {
        const i = name.indexOf(':');
        return i < 0 || name.slice(0, i) in NS || name.startsWith('xml:');
    };
    const serialize = (node) => {
        if (typeof node === 'string') return esc(node);
        if (!known(node.name) || node.name === 'extLst') return '';
        const attrs = {};
        for (const k in node.attrs) if (known(k)) attrs[k] = node.attrs[k];
        return el(node.name, attrs, node.children.map(serialize));
    };

    // ---- lengths and colours ------------------------------------------------------

    const POINTS = { pt: 1, px: 0.75, in: 72, cm: 72 / 2.54, mm: 72 / 25.4, pc: 12, em: 12, rem: 12 };
    // A CSS length in points; a bare number is in `unit`. Undefined when it is none.
    const points = (v, unit = 'px') => {
        if (typeof v === 'number') return Number.isFinite(v) ? v * POINTS[unit] : undefined;
        const m = /^\s*(-?\d*\.?\d+)\s*([a-z]*)\s*$/i.exec(String(v));
        if (!m) return undefined;
        const per = POINTS[(m[2] || unit).toLowerCase()];
        return per === undefined ? undefined : Number(m[1]) * per;
    };
    const emu = (v, unit) => {
        const p = points(v, unit);
        return p === undefined ? undefined : Math.round(p * 12700);
    };

    const COLORS = {
        black: '000000', white: 'FFFFFF', red: 'FF0000', green: '008000', blue: '0000FF', yellow: 'FFFF00',
        orange: 'FFA500', purple: '800080', gray: '808080', grey: '808080', silver: 'C0C0C0', maroon: '800000',
        navy: '000080', teal: '008080', olive: '808000', lime: '00FF00', aqua: '00FFFF', cyan: '00FFFF',
        magenta: 'FF00FF', fuchsia: 'FF00FF', pink: 'FFC0CB', brown: 'A52A2A', gold: 'FFD700', lightgray: 'D3D3D3',
        lightgrey: 'D3D3D3', darkgray: 'A9A9A9', darkgrey: 'A9A9A9', crimson: 'DC143C', tomato: 'FF6347',
        steelblue: '4682B4', royalblue: '4169E1', darkblue: '00008B', darkgreen: '006400', darkred: '8B0000',
        indigo: '4B0082', violet: 'EE82EE', coral: 'FF7F50', salmon: 'FA8072', khaki: 'F0E68C', beige: 'F5F5DC',
        lightblue: 'ADD8E6', lightgreen: '90EE90', lightyellow: 'FFFFE0', whitesmoke: 'F5F5F5',
    };
    const hex2 = (n) => Math.max(0, Math.min(255, Math.round(Number(n)))).toString(16).padStart(2, '0').toUpperCase();
    // A CSS colour as RRGGBB, or undefined.
    const color = (v) => {
        const s = String(v).trim().toLowerCase();
        let m = /^#?([0-9a-f]{6})([0-9a-f]{2})?$/.exec(s);
        if (m) return m[1].toUpperCase();
        m = /^#([0-9a-f])([0-9a-f])([0-9a-f])$/.exec(s);
        if (m) return (m[1] + m[1] + m[2] + m[2] + m[3] + m[3]).toUpperCase();
        m = /^rgba?\(\s*([\d.]+)[\s,]+([\d.]+)[\s,]+([\d.]+)(?:[\s,/]+([\d.]+)%?)?\s*\)$/.exec(s);
        if (m) return m[4] !== undefined && Number(m[4]) === 0 ? undefined : hex2(m[1]) + hex2(m[2]) + hex2(m[3]);
        return Object.prototype.hasOwnProperty.call(COLORS, s) ? COLORS[s] : undefined;
    };
    const needColor = (v, where) => {
        const c = color(v);
        if (!c) throw new TypeError(where + ": '" + v + "' is not a colour");
        return c;
    };

    // ---- what was read, for writing it again ------------------------------------------
    //
    // What a reader makes keeps, under symbols that a copy with `{ ...x }` takes
    // along, where in the file it came from. A writer puts that XML back where
    // nothing changed. Each is behind a function, so printing it stays short.

    const FILE = Symbol('file');
    const tie = (object, data, key = FILE) => {
        object[key] = () => data;
        return object;
    };
    const tied = (object, key = FILE) => object && typeof object === 'object' && typeof object[key] === 'function' ? object[key]() : null;
    const byteIds = new WeakMap();
    let lastId = 0;
    // Equal for equal values; bytes count as equal when they are the same array.
    const sig = (value) => JSON.stringify(value, (k, x) => {
        if (!ArrayBuffer.isView(x)) return x;
        if (!byteIds.has(x)) byteIds.set(x, ++lastId);
        return 'bytes ' + byteIds.get(x);
    });
    const utf8 = new globalThis.TextDecoder('utf-8', { ignoreBOM: true });

    // A part's XML with the places of its elements.
    class Tree {
        constructor(reader, part) {
            this.reader = reader;
            this.part = part;
            this.root = office.parseXml(reader.bytes(part), true);
            this.bytes = this.root.bytes;
        }
        cut(from, to) { return utf8.decode(this.bytes.subarray(from, to)); }
        // An element as it was, with `edits` [{ from, to, xml }] made in it.
        raw(node, edits) {
            if (!node) return '';
            let out = '', at = node.from;
            for (const e of (edits || []).slice().sort((a, b) => a.from - b.from)) {
                out += this.cut(at, e.from) + e.xml;
                at = e.to;
            }
            out += this.cut(at, node.to);
            return node.ns ? out.replace(/^<[^\s\/>]+/, (m) => m + node.ns) : out;
        }
        // The edit that gives an element an attribute, or takes it away.
        attribute(node, name, value) {
            let to = node.from, quote = 0;
            for (; quote || this.bytes[to] !== 0x3E; to++) {
                const b = this.bytes[to];
                if (quote ? b === quote : b === 0x22 || b === 0x27) quote = quote ? 0 : b;
            }
            const tag = this.cut(node.from, to).replace(new RegExp('\\s' + name + '\\s*=\\s*("[^"]*"|\'[^\']*\')'), '');
            return { from: node.from, to, xml: value === undefined ? tag : tag.replace(/^<[^\s\/>]+/, (m) => m + attrsOf({ [name]: value })) };
        }
        // Several of its elements, one after the other.
        raws(nodes) { return nodes.map((n) => this.raw(n)).join(''); }
        // The part again, with `edits` made and the prefixes in `names` declared.
        whole(names, edits) {
            const head = this.head(), missing = names.filter((n) => !head.includes('xmlns:' + n + '='));
            return HEAD + this.raw(this.root, edits).replace(/^<[^\s\/>]+/, (m) => m + attrsOf(xmlns(...missing)));
        }
        head() {
            const first = kids(this.root)[0];
            return this.cut(this.root.from, first ? first.from : this.root.to);
        }
        // Whether new XML can stand beside the old: the usual prefixes are not
        // bound to something else (the strict format binds them so).
        fits(names) {
            const head = this.head();
            return names.every((n) => {
                const m = new RegExp('xmlns:' + n + '\\s*=\\s*["\']([^"\']*)').exec(head);
                return !m || m[1] === (NS[n] || MORE[n]);
            }) && head.startsWith('<' + this.root.name);
        }
    }

    // ---- packages -------------------------------------------------------------------

    const folderOf = (part) => part.slice(0, part.lastIndexOf('/') + 1);
    const relsOf = (part) => folderOf(part) + '_rels/' + part.slice(part.lastIndexOf('/') + 1) + '.rels';
    const resolve = (from, target) => {
        const out = [];
        for (const step of (target.startsWith('/') ? target : folderOf(from) + target).split('/')) {
            if (step === '..') out.pop();
            else if (step && step !== '.') out.push(step);
        }
        return out.join('/');
    };
    const relative = (from, to) => {
        const a = folderOf(from).split('/').filter((x) => x), b = to.split('/');
        let i = 0;
        while (i < a.length && i < b.length - 1 && a[i] === b[i]) i++;
        return '../'.repeat(a.length - i) + b.slice(i).join('/');
    };

    const IMAGE_TYPES = { png: 'image/png', jpeg: 'image/jpeg', jpg: 'image/jpeg', gif: 'image/gif', bmp: 'image/bmp', tiff: 'image/tiff', emf: 'image/x-emf', wmf: 'image/x-wmf', svg: 'image/svg+xml' };

    // A package read from a file.
    class Reader {
        constructor(source, what) {
            let archive;
            try {
                // Read whole, so the file can be written over while this is in use.
                archive = zip.open(typeof source === 'string' ? office.readFile(source) : source);
            } catch (e) {
                if (e && e.code === 'EACCES') throw e;
                const bytes = typeof source === 'string' ? null : source;
                const head = bytes ? new Uint8Array(bytes.buffer || bytes, bytes.byteOffset || 0, Math.min(8, bytes.byteLength)) : null;
                if (head && head[0] === 0xD0 && head[1] === 0xCF)
                    throw new Error(what + ': this is an old binary Office file or an encrypted one; neither is read');
                throw new Error(what + ': ' + (e && e.message ? e.message.replace(/^bro\.zip\.open: /, '') : e));
            }
            this.archive = archive;
            this.names = new Map();
            for (const n of archive.names()) this.names.set(n.replace(/^\//, '').toLowerCase(), n);
            if (!this.names.has('[content_types].xml')) throw new Error(what + ': this is a ' + archive.format + ' archive, not an Office file');
            this.defaults = new Map();
            this.overrides = new Map();
            for (const c of kids(this.xml('[Content_Types].xml'))) {
                if (c.name === 'Default' && c.attrs.Extension) this.defaults.set(c.attrs.Extension.toLowerCase(), c.attrs.ContentType);
                if (c.name === 'Override' && c.attrs.PartName) this.overrides.set(c.attrs.PartName.replace(/^\//, '').toLowerCase(), c.attrs.ContentType);
            }
        }
        has(part) { return this.names.has(part.toLowerCase()); }
        bytes(part) {
            const n = this.names.get(part.toLowerCase());
            if (n === undefined) throw new Error("the file has no part '" + part + "'");
            return this.archive.read(n);
        }
        xml(part) { return office.parseXml(this.bytes(part)); }
        tree(part) { return new Tree(this, part); }
        type(part) {
            const p = part.toLowerCase();
            return this.overrides.get(p) || this.defaults.get(p.slice(p.lastIndexOf('.') + 1)) || 'application/octet-stream';
        }
        // The relationships of a part ('' for the package's): [{ id, type, target, external }],
        // `type` by its last word. One that does not say all three is none.
        rels(part) {
            const name = part ? relsOf(part) : '_rels/.rels';
            if (!this.has(name)) return [];
            return kids(this.xml(name), 'Relationship').filter((r) => r.attrs.Id && r.attrs.Type && r.attrs.Target !== undefined).map((r) => ({
                id: r.attrs.Id,
                type: r.attrs.Type.slice(r.attrs.Type.lastIndexOf('/') + 1),
                fullType: r.attrs.Type,
                external: r.attrs.TargetMode === 'External', raw: r.attrs.Target,
                target: r.attrs.TargetMode === 'External' ? r.attrs.Target : resolve(part, r.attrs.Target.split('#')[0]),
            }));
        }
        related(part, type) {
            const r = this.rels(part).find((x) => x.type === type && !x.external && this.has(x.target));
            return r ? r.target : null;
        }
        main(what) {
            const m = this.related('', 'officeDocument');
            if (!m) throw new Error(what + ': the file names no main part');
            return m;
        }
        close() { this.archive.close(); }
    }

    // What the properties say that the API has no names for, with their prefixes. Counts
    // of pages and words, and the titles of parts, are left to Office.
    const CORE = { category: 'cp:', contentStatus: 'cp:', contentType: 'cp:', lastModifiedBy: 'cp:', lastPrinted: 'cp:', revision: 'cp:', version: 'cp:', identifier: 'dc:', language: 'dc:' };
    const ABOUT = { Template: '', Manager: '', Company: '', HyperlinkBase: '', PresentationFormat: '', DocSecurity: '', AppVersion: '' };

    // A package to be written.
    class Writer {
        constructor() {
            this.parts = new Map();
            this.relations = new Map();
            this.defaults = new Map([['rels', 'application/vnd.openxmlformats-package.relationships+xml'], ['xml', 'application/xml']]);
            this.media = new Map();
        }
        has(part) { return this.parts.has(part); }
        // `prefix1suffix`, `prefix2suffix`, ...: the first that is free. Names in the
        // file `taken`, if there is one, are its own parts', which may yet be copied.
        free(prefix, suffix) {
            for (let i = 1; ; i++) {
                const name = prefix + i + suffix;
                if (!this.parts.has(name) && !(this.taken && this.taken.has(name))) return name;
            }
        }
        add(part, data, type) {
            this.parts.set(part, { data, type });
            return part;
        }
        // Relates `from` ('' for the package) to a part or an address. Answers the id.
        relate(from, type, target, options = {}) {
            let list = this.relations.get(from);
            if (!list) this.relations.set(from, list = []);
            const full = type.includes(':') ? type : REL + type;
            if (!options.id) {
                const same = list.find((r) => r.type === full && r.target === target && !!r.external === !!options.external);
                if (same) return same.id;
            }
            let id = options.id;
            for (let i = list.length + 1; !id; i++) if (!list.some((r) => r.id === 'rId' + i)) id = 'rId' + i;
            list.push({ id, type: full, target, external: !!options.external, raw: !!options.raw });
            return id;
        }
        // Takes a part of `reader` over, with all it is related to. `skip` answers
        // true for relationships that are not followed.
        copy(reader, part, skip) {
            if (this.parts.has(part) || !reader.has(part)) return;
            const type = reader.type(part), data = reader.bytes(part);
            this.add(part, data, type);
            const info = type.startsWith('image/') ? office.imageInfo(data) : null;
            if (info) this.media.set(part, { bytes: data, width: info.width, height: info.height });
            for (const r of reader.rels(part)) {
                if (skip && skip(r)) continue;
                this.follow(reader, part, r, skip);
            }
        }
        // Relates `part` as in the file, and takes over what it is related to. One that
        // leads to no part (a place in the document, a picture that was never there) is
        // named in the XML all the same, and stays as it was.
        follow(reader, part, r, skip) {
            const there = r.external || reader.has(r.target);
            if (!r.external && there) this.copy(reader, r.target, skip);
            this.relate(part, r.fullType, there ? r.target : r.raw, { id: r.id, external: r.external, raw: !there });
        }
        // A picture, once however often it is used: { part, width, height } in pixels.
        // `data` is bytes, a path, or a data: URL.
        image(folder, data, where) {
            let bytes = data;
            if (typeof data === 'string') {
                const m = /^data:[^,]*?(;base64)?,(.*)$/s.exec(data);
                if (m) {
                    const raw = m[1] ? globalThis.atob(m[2].replace(/\s/g, '')) : decodeURIComponent(m[2]);
                    bytes = new Uint8Array(raw.length);
                    for (let i = 0; i < raw.length; i++) bytes[i] = raw.charCodeAt(i);
                } else {
                    bytes = office.readFile(data);
                }
            }
            const info = bytes && bytes.byteLength ? office.imageInfo(bytes) : null;
            if (!info) throw new TypeError(where + ': a picture is a PNG, JPEG, GIF, BMP or TIFF, as bytes, a path or a data: URL');
            const view = new Uint8Array(bytes.buffer || bytes, bytes.byteOffset || 0, bytes.byteLength);
            for (const [part, m] of this.media)
                if (m.bytes.length === view.length && m.bytes.every((b, i) => b === view[i])) return { part, width: m.width, height: m.height };
            const part = this.free(folder + 'media/image', '.' + info.type);
            this.media.set(part, { bytes: view.slice(), width: info.width, height: info.height });
            this.defaults.set(info.type, IMAGE_TYPES[info.type]);
            this.add(part, bytes, IMAGE_TYPES[info.type]);
            return { part, width: info.width, height: info.height };
        }
        // The document's properties. Those of `reader`'s file that the API has no
        // names for are taken over, and so is what else the file itself is related to
        // (its label, a ribbon of its own, a thumbnail), but not a signature: what it
        // signed is another file now.
        properties(props, app, reader) {
            const p = props || {}, core = [], about = [];
            for (const r of reader ? reader.rels('') : []) {
                const there = !r.external && reader.has(r.target), list = r.type === 'core-properties' ? core : r.type === 'extended-properties' ? about : null;
                if (list) {
                    const names = list === core ? CORE : ABOUT;
                    for (const c of there ? kids(reader.xml(r.target)) : []) {
                        const name = c.name.slice(c.name.indexOf(':') + 1), text = textOf(c);
                        if (text && Object.prototype.hasOwnProperty.call(names, name)) list.push(el(names[name] + name, {}, esc(text)));
                    }
                    continue;
                }
                if (r.type === 'officeDocument' || r.fullType.includes('/digital-signature/')) continue;
                if (there) this.copy(reader, r.target);
                if (there || r.external) this.relate('', r.fullType, r.target, { external: r.external });
            }
            const last = core.some((x) => x.startsWith('<cp:lastModifiedBy>'));
            const now = new Date().toISOString().replace(/\.\d+Z$/, 'Z');
            const stamp = (v) => v instanceof Date && !Number.isNaN(v.getTime()) ? v.toISOString().replace(/\.\d+Z$/, 'Z') : now;
            this.add('docProps/core.xml', HEAD + el('cp:coreProperties', {
                'xmlns:cp': 'http://schemas.openxmlformats.org/package/2006/metadata/core-properties',
                'xmlns:dc': 'http://purl.org/dc/elements/1.1/',
                'xmlns:dcterms': 'http://purl.org/dc/terms/',
                'xmlns:xsi': 'http://www.w3.org/2001/XMLSchema-instance',
            }, [
                p.title && el('dc:title', {}, esc(p.title)),
                p.subject && el('dc:subject', {}, esc(p.subject)),
                p.creator && el('dc:creator', {}, esc(p.creator)),
                p.keywords && el('cp:keywords', {}, esc(p.keywords)),
                p.description && el('dc:description', {}, esc(p.description)),
                p.creator && !last && el('cp:lastModifiedBy', {}, esc(p.creator)), ...core,
                el('dcterms:created', { 'xsi:type': 'dcterms:W3CDTF' }, stamp(p.created)),
                el('dcterms:modified', { 'xsi:type': 'dcterms:W3CDTF' }, now),
            ]), 'application/vnd.openxmlformats-package.core-properties+xml');
            this.relate('', PACKAGE_REL + 'core-properties', 'docProps/core.xml');
            this.add('docProps/app.xml', HEAD + el('Properties', { xmlns: 'http://schemas.openxmlformats.org/officeDocument/2006/extended-properties' },
                [el('Application', {}, app), ...about]), 'application/vnd.openxmlformats-officedocument.extended-properties+xml');
            this.relate('', 'extended-properties', 'docProps/app.xml');
        }
        bytes() {
            const types = [];
            for (const [ext, type] of this.defaults) types.push(el('Default', { Extension: ext, ContentType: type }));
            for (const [part, p] of this.parts) {
                const ext = part.slice(part.lastIndexOf('.') + 1).toLowerCase();
                if (this.defaults.get(ext) !== p.type) types.push(el('Override', { PartName: '/' + part, ContentType: p.type }));
            }
            const out = zip.create();
            // Readers that look at the first bytes expect this part there.
            out.add('[Content_Types].xml', HEAD + el('Types', { xmlns: 'http://schemas.openxmlformats.org/package/2006/content-types' }, types));
            const relations = (from) => {
                const list = this.relations.get(from);
                if (!list || !list.length) return;
                out.add(from ? relsOf(from) : '_rels/.rels', HEAD + el('Relationships', { xmlns: 'http://schemas.openxmlformats.org/package/2006/relationships' },
                    list.map((r) => el('Relationship', { Id: r.id, Type: r.type, Target: r.external || r.raw ? r.target : relative(from, r.target), TargetMode: r.external ? 'External' : undefined }))));
            };
            relations('');
            for (const [part, p] of this.parts) {
                out.add(part, p.data, { store: /\.(png|jpe?g|gif)$/i.test(part) });
                relations(part);
            }
            return out.finish();
        }
    }

    const readProperties = (reader) => {
        const out = {};
        const part = reader.related('', 'core-properties');
        if (!part) return out;
        for (const c of kids(reader.xml(part))) {
            const name = c.name.slice(c.name.indexOf(':') + 1), text = textOf(c);
            if (!text) continue;
            if (name === 'created' || name === 'modified') {
                const d = new Date(text);
                if (!Number.isNaN(d.getTime())) out[name] = d;
            } else if (name === 'title' || name === 'subject' || name === 'creator' || name === 'keywords' || name === 'description') {
                out[name] = text;
            }
        }
        return out;
    };

    // Bytes to a file, or back to the caller.
    const deliver = (bytes, file) => file === undefined ? bytes : (office.writeFile(file, bytes), undefined);

    // The theme all three name colours and fonts by.
    const theme = (fonts) => {
        const rgb = (name, v) => el('a:' + name, {}, el('a:srgbClr', { val: v }));
        const line = (w) => el('a:ln', { w }, el('a:solidFill', {}, el('a:schemeClr', { val: 'phClr' })));
        const solid = '<a:solidFill><a:schemeClr val="phClr"/></a:solidFill>';
        const effect = '<a:effectStyle><a:effectLst/></a:effectStyle>';
        const font = (name, face) => el('a:' + name, {}, el('a:latin', { typeface: face }) + '<a:ea typeface=""/><a:cs typeface=""/>');
        return HEAD + el('a:theme', { ...xmlns('a'), name: 'Office' }, [
            el('a:themeElements', {}, [
                el('a:clrScheme', { name: 'Office' }, [
                    '<a:dk1><a:sysClr val="windowText" lastClr="000000"/></a:dk1><a:lt1><a:sysClr val="window" lastClr="FFFFFF"/></a:lt1>',
                    rgb('dk2', '44546A'), rgb('lt2', 'E7E6E6'), rgb('accent1', '4472C4'), rgb('accent2', 'ED7D31'), rgb('accent3', 'A5A5A5'),
                    rgb('accent4', 'FFC000'), rgb('accent5', '5B9BD5'), rgb('accent6', '70AD47'), rgb('hlink', '0563C1'), rgb('folHlink', '954F72'),
                ]),
                el('a:fontScheme', { name: 'Office' }, font('majorFont', fonts.major) + font('minorFont', fonts.minor)),
                el('a:fmtScheme', { name: 'Office' }, [
                    el('a:fillStyleLst', {}, solid + solid + solid),
                    el('a:lnStyleLst', {}, line(6350) + line(12700) + line(19050)),
                    el('a:effectStyleLst', {}, effect + effect + effect),
                    el('a:bgFillStyleLst', {}, solid + solid + solid),
                ]),
            ]),
            '<a:objectDefaults/><a:extraClrSchemeLst/>',
        ]);
    };

    Object.assign(office, {
        Package: { Reader, Writer }, NS, WPS, HEAD, esc, el, textEl, xmlns, kids, kid, path, textOf, flag, serialize,
        points, emu, color, needColor, readProperties, deliver, theme, tie, tied, sig, FILE,
    });
})();
