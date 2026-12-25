// Compound files: the file system in one file that Office's formats were kept in
// before OOXML, and Outlook's messages still are.

(function () {
    const office = globalThis.__bro_office;
    const FREE = 0xFFFFFFFC;  // and above: not a sector to go on with

    // What a reader of these files answers; what lies outside of the file, or of
    // what a document can be, is damage.
    office.readingOld = (what, read) => {
        try {
            return read();
        } catch (e) {
            throw e instanceof RangeError ? new Error(what + ': the file is damaged (' + e.message + ')') : e;
        }
    };

    class Compound {
        constructor(bytes) {
            this.bytes = bytes;
            this.view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
            const v = this.view;
            if (bytes.length < 512) throw new Error('the file is cut short');
            this.size = 1 << v.getUint16(30, true);
            this.small = 1 << v.getUint16(32, true);
            if ((this.size !== 512 && this.size !== 4096) || this.small !== 64) throw new Error('the file is damaged');
            this.sectors = Math.ceil((bytes.length - this.size) / this.size);
            this.least = v.getUint32(56, true);  // smaller streams are in the small sectors
            // The sectors the table of sectors is in: 109 here, the rest in a chain.
            const tables = [];
            const take = (at, n) => { for (let i = 0; i < n; i++) { const s = v.getUint32(at + i * 4, true); if (s < this.sectors) tables.push(s); } };
            take(76, 109);
            for (let s = v.getUint32(68, true), n = 0; s < this.sectors && n < this.sectors; n++) {
                const at = (s + 1) * this.size;
                if (at + this.size > bytes.length) break;
                take(at, this.size / 4 - 1);
                s = v.getUint32(at + this.size - 4, true);
            }
            this.next = new Uint32Array(tables.length * this.size / 4).fill(FREE);
            tables.forEach((s, i) => {
                const at = (s + 1) * this.size;
                for (let k = 0; k < this.size / 4 && at + k * 4 + 4 <= bytes.length; k++) this.next[i * this.size / 4 + k] = v.getUint32(at + k * 4, true);
            });
            this.readEntries(this.chain(v.getUint32(48, true)));
            const smalls = this.chain(v.getUint32(60, true)), sv = new DataView(smalls.buffer, smalls.byteOffset, smalls.byteLength);
            this.nextSmall = new Uint32Array(smalls.length >> 2);
            for (let i = 0; i < this.nextSmall.length; i++) this.nextSmall[i] = sv.getUint32(i * 4, true);
            this.pool = this.root ? this.chain(this.root.start) : new Uint8Array(0);
        }
        chain(start) {
            const list = [];
            for (let s = start; s < this.sectors && list.length <= this.sectors; s = s < this.next.length ? this.next[s] : FREE) list.push(s);
            const out = new Uint8Array(list.length * this.size);
            list.forEach((s, i) => out.set(this.bytes.subarray((s + 1) * this.size, Math.min(this.bytes.length, (s + 2) * this.size)), i * this.size));
            return out;
        }
        readEntries(data) {
            const v = new DataView(data.buffer, data.byteOffset, data.byteLength), all = [];
            for (let at = 0; at + 128 <= data.length; at += 128) {
                const n = Math.min(64, v.getUint16(at + 64, true));
                let name = '';
                for (let i = 0; i + 2 < n; i += 2) name += String.fromCharCode(v.getUint16(at + i, true));
                all.push({ name, type: data[at + 66], left: v.getUint32(at + 68, true), right: v.getUint32(at + 72, true), child: v.getUint32(at + 76, true), start: v.getUint32(at + 116, true), size: v.getUint32(at + 120, true) });
            }
            this.root = all.find((e) => e.type === 5);
            this.streams = new Map();  // by path in lower case
            const seen = new Set();
            const walk = (i, path) => {
                const open = [i];
                while (open.length) {
                    const k = open.pop(), e = all[k];
                    if (!e || seen.has(k)) continue;
                    seen.add(k);
                    open.push(e.left, e.right);
                    if (e.type === 2) this.streams.set((path + e.name).toLowerCase(), { ...e, path: path + e.name });
                    if (e.type === 1) walk(e.child, path + e.name + '/');
                }
            };
            if (this.root) walk(this.root.child, '');
        }
        has(name) { return this.streams.has(name.toLowerCase()); }
        names() { return [...this.streams.values()].map((s) => s.path); }
        // A stream's bytes, null when there is none.
        read(name) {
            const e = this.streams.get(name.toLowerCase());
            if (!e) return null;
            if (e.size >= this.least) return this.chain(e.start).subarray(0, e.size);
            const out = new Uint8Array(Math.min(e.size, this.pool.length));
            for (let s = e.start, at = 0; at < out.length && s < this.nextSmall.length; s = this.nextSmall[s], at += this.small)
                out.set(this.pool.subarray(s * this.small, Math.min((s + 1) * this.small, s * this.small + out.length - at)), at);
            return out;
        }
        // The document's properties, from its summary.
        properties() {
            const b = this.read('\u0005SummaryInformation'), out = {};
            if (!b || b.length < 48) return out;
            const v = new DataView(b.buffer, b.byteOffset, b.byteLength), base = v.getUint32(44, true);
            if (base + 8 > b.length) return out;
            const names = { 2: 'title', 3: 'subject', 4: 'creator', 5: 'keywords', 6: 'description', 12: 'created', 13: 'modified' };
            for (let i = 0, n = v.getUint32(base + 4, true); i < n && base + 16 + i * 8 <= b.length; i++) {
                const name = names[v.getUint32(base + 8 + i * 8, true)], at = base + v.getUint32(base + 12 + i * 8, true);
                if (!name || at + 8 > b.length) continue;
                const type = v.getUint16(at, true), size = v.getUint32(at + 4, true);
                if (type === 30) {
                    const text = office.textOfBytes(b.subarray(at + 8, Math.min(b.length, at + 8 + size))).replace(/\0[^]*$/, '');
                    if (text) out[name] = text;
                } else if (type === 64 && at + 12 <= b.length) {
                    const date = office.fileTime(v, at + 4);
                    if (date) out[name] = date;
                }
            }
            return out;
        }
    }
    // Windows' time: tenths of microseconds since 1601.
    office.fileTime = (v, at) => {
        const ms = (v.getUint32(at + 4, true) * 4294967296 + v.getUint32(at, true)) / 10000 - 11644473600000;
        return ms > -2208988800000 && ms < 253402300800000 ? new Date(ms) : null;
    };
    office.Compound = Compound;

    // ---- the drawings in them --------------------------------------------------------------
    //
    // Records in records: { type, inst, from, to }, and `kids` of those that hold others.

    const viewOf = (b) => new DataView(b.buffer, b.byteOffset, b.byteLength);
    const records = (b, from, to, depth = 0) => {
        const v = viewOf(b), out = [];
        for (let at = from; at + 8 <= to;) {
            const head = v.getUint16(at, true), end = at + 8 + v.getUint32(at + 4, true), r = { type: v.getUint16(at + 2, true), inst: head >> 4, from: at + 8, to: Math.min(end, to) };
            if ((head & 15) === 15 && depth < 32) r.kids = records(b, r.from, r.to, depth + 1);
            out.push(r);
            at = end;
        }
        return out;
    };
    // Every record of a type, however deep.
    const within = (list, type, out = []) => {
        for (const r of list) {
            if (r.type === type) out.push(r);
            if (r.kids) within(r.kids, type, out);
        }
        return out;
    };
    // A shape's numbers by their numbers.
    const shapeProperties = (b, shape) => {
        const v = viewOf(b), out = new Map();
        for (const r of (shape.kids || []).filter((k) => k.type === 0xF00B || k.type === 0xF122 || k.type === 0xF121))
            for (let i = 0, at = r.from; i < r.inst && at + 6 <= r.to; i++, at += 6) out.set(v.getUint16(at, true) & 0x3FFF, v.getUint32(at + 2, true));
        return out;
    };
    // The picture in a record, as a file's bytes; null for the kinds that are drawings.
    const picture = (b, r) => {
        const size = { 0xF01D: 1, 0xF02A: 1, 0xF01E: 1, 0xF01F: 1, 0xF029: 1 }[r.type];
        if (!size) return null;
        const data = b.slice(r.from + 16 * (r.inst & 1 ? 2 : 1) + 1, r.to);
        if (r.type !== 0xF01F || data.length < 40) return data;
        const v = viewOf(data), bits = v.getUint16(14, true), colors = v.getUint32(32, true) || (bits <= 8 ? 1 << bits : 0), out = new Uint8Array(data.length + 14), o = viewOf(out);
        out.set([0x42, 0x4D]);
        o.setUint32(2, out.length, true);
        o.setUint32(10, 14 + v.getUint32(0, true) + colors * 4 + (v.getUint32(16, true) === 3 ? 12 : 0), true);
        out.set(data, 14);
        return out;
    };
    // A file's pictures in order, from the records of its drawings; `far` is the
    // stream those are in that are not beside their entries.
    const pictures = (b, list, far) => within(list, 0xF007).map((r) => {
        if (r.to - r.from < 36) return null;
        const near = r.from + 36 + b[r.from + 33], at = viewOf(b).getUint32(r.from + 28, true), one = near + 8 <= r.to ? [b, records(b, near, r.to)[0]] : far && at + 8 <= far.length ? [far, records(far, at, Math.min(far.length, at + 8 + viewOf(far).getUint32(at + 4, true)))[0]] : null;
        return one && one[1] ? picture(one[0], one[1]) : null;
    });
    office.art = { viewOf, records, within, shapeProperties, picture, pictures };
})();
