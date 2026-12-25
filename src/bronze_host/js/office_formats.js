// The formats beside Office's own. Each of the modules after this one adds what it
// reads and writes; `office.openFormats` then puts them behind a namespace's read
// and write, which find a file's format by its bytes and a new one's by its name.

(function () {
    const office = globalThis.__bro_office;
    const zip = globalThis.bro.zip;

    const view = (source) => source instanceof Uint8Array ? source : ArrayBuffer.isView(source) ? new Uint8Array(source.buffer, source.byteOffset, source.byteLength) : new Uint8Array(source);
    // Bytes as characters 0 to 255.
    const latin = (bytes, from = 0, to = bytes.length) => {
        let out = '';
        for (let i = from; i < to; i += 8192) out += String.fromCharCode.apply(null, bytes.subarray(i, Math.min(to, i + 8192)));
        return out;
    };
    const fromLatin = (s) => {
        const out = new Uint8Array(s.length);
        for (let i = 0; i < s.length; i++) out[i] = s.charCodeAt(i);
        return out;
    };
    // Windows' code page 1252, where it is not Latin-1.
    const CP1252 = '\u20ac\u0081\u201a\u0192\u201e\u2026\u2020\u2021\u02c6\u2030\u0160\u2039\u0152\u008d\u017d\u008f\u0090\u2018\u2019\u201c\u201d\u2022\u2013\u2014\u02dc\u2122\u0161\u203a\u0153\u009d\u017e\u0178';
    const windows = (s) => s.replace(/[\u0080-\u009f]/g, (c) => CP1252[c.charCodeAt(0) - 128]);
    // Characters 0 to 255 that are bytes of a code page.
    const PAGES = { 874: 'windows-874', 932: 'shift_jis', 936: 'gbk', 949: 'euc-kr', 950: 'big5', 10000: 'macintosh', 20127: 'windows-1252', 28591: 'windows-1252', 65001: 'utf-8' };
    const fromCodePage = (s, page) => {
        if (!/[\u0080-\u00ff]/.test(s)) return s;
        const label = PAGES[page] || (page >= 1250 && page <= 1258 && page !== 1252 ? 'windows-' + page : '');
        if (!label) return windows(s);
        try {
            return new globalThis.TextDecoder(label).decode(fromLatin(s));
        } catch {
            return windows(s);  // a code page there is no decoder for
        }
    };
    const textOfBytes = (bytes) => {
        if (bytes[0] === 0xFF && bytes[1] === 0xFE) return new globalThis.TextDecoder('utf-16le').decode(bytes.subarray(2));
        if (bytes[0] === 0xFE && bytes[1] === 0xFF) return new globalThis.TextDecoder('utf-16be').decode(bytes.subarray(2));
        try {
            return new globalThis.TextDecoder('utf-8', { fatal: true }).decode(bytes);
        } catch {
            return windows(latin(bytes));
        }
    };
    const extension = (name) => typeof name === 'string' && /\.([A-Za-z0-9]+)$/.test(name) ? /\.([A-Za-z0-9]+)$/.exec(name)[1].toLowerCase() : '';

    // What a file is told by.
    class Probe {
        constructor(bytes, ext) {
            this.bytes = bytes;
            this.ext = ext;
            this.start = latin(bytes, 0, Math.min(bytes.length, 1024)).replace(/^\u00ef\u00bb\u00bf/, '');
            this.compound = null;
            this.archive = null;
            this.mime = '';
            if (bytes[0] === 0xD0 && bytes[1] === 0xCF && bytes[2] === 0x11 && bytes[3] === 0xE0) {
                this.compound = new office.Compound(bytes);
                if (this.compound.has('EncryptedPackage')) throw new Error('the file is encrypted with a password');
            } else if (this.start.startsWith('PK')) {
                this.archive = zip.open(bytes);
                if (this.archive.has('mimetype')) this.mime = this.archive.text('mimetype').trim();
            }
        }
    }

    const formats = { sheet: [], doc: [], slides: [] };
    // { ext: [endings], is(probe), read(probe, options), write(content, options) }, some without one or the other.
    office.addFormat = (kind, format) => { formats[kind].push(format); };
    office.writeAs = (kind, ext) => formats[kind].find((f) => f.write && f.ext.includes(ext));
    const readAs = (kind, source, options) => {
        const bytes = view(typeof source === 'string' ? office.readFile(source) : source), ext = (options.format || extension(source)).toLowerCase();
        let probe;
        try {
            probe = new Probe(bytes, ext);
        } catch (e) {
            throw new Error('bro.' + kind + ': ' + (e && e.message ? e.message : e));
        }
        const f = formats[kind].find((x) => x.read && x.is(probe));
        if (!f) return { bytes };
        return { value: f.read(probe, options) };
    };

    // `own`: the extensions the module itself writes.
    office.openFormats = (kind, own) => {
        const api = globalThis.bro[kind];
        if (kind === 'sheet') {
            const { open, Workbook } = api, { save, toBytes } = Workbook.prototype;
            api.open = (source, options = {}) => {
                if (typeof source === 'string' && ['csv', 'tsv', 'txt'].includes(extension(source))) return open(source, options);
                const r = readAs(kind, source, options);
                return r.value || open(r.bytes, options);
            };
            api.read = (source, options = {}) => {
                const s = api.open(source, options).sheet(options.sheet === undefined ? 0 : options.sheet);
                return options.header === false ? s.rows(options.range) : s.objects(options.range);
            };
            Workbook.prototype.save = function (path) {
                const f = office.writeAs(kind, extension(path));
                return f ? office.deliver(f.write(this, {}), path) : save.call(this, path);
            };
            Workbook.prototype.toBytes = function (options = {}) {
                const f = options.format && office.writeAs(kind, options.format);
                if (options.format && !f && !own.includes(options.format)) throw new TypeError("toBytes: '" + options.format + "' is not written");
                return f ? f.write(this, options) : toBytes.call(this, options);
            };
            return;
        }
        const { read, write, toBytes } = api;
        api.read = (source, options = {}) => {
            const r = readAs(kind, source, options);
            return r.value || read(r.bytes, options);
        };
        api.write = (path, content, options = {}) => {
            const f = office.writeAs(kind, extension(path));
            return f ? office.deliver(f.write(content, options), path) : write(path, content, options);
        };
        api.toBytes = (content, options = {}) => {
            const { format, ...rest } = options, f = format && office.writeAs(kind, format);
            if (format && !f && !own.includes(format)) throw new TypeError('bro.' + kind + ".toBytes: '" + format + "' is not written");
            return f ? f.write(content, rest) : toBytes(content, rest);
        };
    };

    const imageBytes = (data) => {
        if (typeof data !== 'string') return view(data);
        const m = /^data:[^,]*?(;base64)?,([^]*)$/.exec(data);
        return m ? fromLatin(m[1] ? globalThis.atob(m[2].replace(/\s/g, '')) : decodeURIComponent(m[2])) : view(office.readFile(data));
    };
    const utf16 = (bytes, from = 0, to = bytes.length) => new globalThis.TextDecoder('utf-16le').decode(bytes.slice(from, from + ((to - from) & ~1)));

    // ---- tables of any of the three -------------------------------------------------------

    const isCell = (c) => c && typeof c === 'object' && !Array.isArray(c) && !c.type;
    const tableRows = (t) => {
        const rows = (t.rows || []).map((r) => Array.isArray(r) ? { cells: r } : r);
        return t.header ? [{ header: true, cells: t.header }, ...rows] : rows;
    };
    // Lists of cells as a grid whose places are { cell, across, down }, or
    // { cover, first } where another cell spreads over them, `first` in its own column.
    const gridOf = (rows) => {
        const grid = rows.map(() => []);
        rows.forEach((row, r) => {
            let c = 0;
            for (const cell of row) {
                while (grid[r][c]) c++;
                const o = isCell(cell) ? cell : {}, down = Math.min(rows.length - r, Math.max(1, Math.floor(o.rowspan || 1)));
                let across = Math.max(1, Math.min(1000, Math.floor(o.colspan || 1)));
                for (let k = 1; k < across; k++) if (grid[r][c + k]) across = k;
                const place = { cell, across, down };
                for (let i = 0; i < down; i++) for (let k = 0; k < across; k++) grid[r + i][c + k] = i || k ? { cover: place, first: k === 0 } : place;
                c += across;
            }
        });
        const wide = Math.max(0, ...grid.map((g) => g.length));
        for (const g of grid) for (let c = 0; c < wide; c++) if (!g[c]) g[c] = { cell: null, across: 1, down: 1 };
        return grid;
    };
    // The widths of `count` columns in points, for those not given an equal share.
    const widthsOf = (given, count, width) => {
        const list = Array.from({ length: count }, (_, i) => given && given[i] !== undefined ? office.points(given[i], 'pt') : undefined);
        const known = list.reduce((s, w) => s + (w || 0), 0), missing = list.filter((w) => !w).length, share = missing ? Math.max(18, (width - known) / missing) : 0;
        const all = list.map((w) => w || share), total = all.reduce((s, w) => s + w, 0);
        return total > width + 1 ? all.map((w) => w * width / total) : all;
    };
    // What bro.doc's blocks hold: a cell's or an item's blocks; `{page}` and
    // `{pages}` in a header's text as fields.
    const cellBlocks = (c) => office.doc.blocksOf(isCell(c) ? c.blocks || (c.runs !== undefined ? c.runs : c.text) : c);
    const itemBlocks = (i) => office.doc.listItem(i);
    const withFields = (blocks) => blocks.map((b) => b.runs === undefined && b.text === undefined ? b : {
        ...b, runs: office.doc.runsOf(b.runs !== undefined ? b.runs : b.text).flatMap((r) => r.text === undefined ? [r]
            : String(r.text).split(/(\{pages?\})/).filter((t) => t).map((t) => t === '{page}' || t === '{pages}' ? { ...r, text: undefined, field: t.slice(1, -1) } : { ...r, text: t })),
    });
    // Runs with those that look the same put together.
    const lookOf = (r) => JSON.stringify(Object.keys(r).filter((k) => k !== 'text').sort().map((k) => [k, r[k]]));
    const joined = (runs) => {
        const out = [], alone = (r) => ['math', 'check', 'ref'].some((k) => r[k] !== undefined);
        for (const r of runs) {
            const last = out[out.length - 1];
            if (last && last.text !== undefined && r.text !== undefined && !alone(last) && !alone(r) && lookOf(last) === lookOf(r)) last.text += r.text;
            else if (r.text !== '') out.push(r);
        }
        return out;
    };
    Object.assign(office, { bytesView: view, latin, fromLatin, windows, fromCodePage, textOfBytes, utf16, extension, imageBytes, tableRows, gridOf, widthsOf, cellBlocks, itemBlocks, withFields, joined });
})();
