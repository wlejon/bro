// Mail for bro.doc.read: .eml, and Outlook's .msg. The body is the document's
// blocks, and `mail` says who wrote to whom and holds the attached files.

(function () {
    const office = globalThis.__bro_office;
    const doc = globalThis.bro.doc;

    // A body as blocks. `picture` answers the bytes a cid: names.
    const htmlBody = (html, picture) => office.mapBlocks(doc.fromHTML(html), (b) => {
        if (typeof b.image !== 'string') return b;
        const id = /^cid:(.*)$/i.exec(b.image), bytes = id ? picture(id[1]) : /^data:/i.test(b.image) ? office.imageBytes(b.image) : null;
        if (bytes && office.imageInfo(bytes)) return { ...b, image: bytes };
        return { text: b.alt || '' };  // one that is only on a server
    });
    const document = (blocks, mail) => {
        const properties = {};
        if (mail.subject) properties.title = mail.subject;
        if (mail.from) properties.creator = mail.from.name || mail.from.address;
        if (mail.date) properties.created = mail.date;
        return office.documentOf(blocks, { properties, mail });
    };
    const textBlocks = (text) => office.doc.blocksOf(text.replace(/\r\n?/g, '\n').replace(/\n+$/, ''));

    const readEml = (probe) => {
        const m = globalThis.require('mail').parse(probe.bytes), people = (list) => list.flatMap((a) => a.group || [a]).map((a) => ({ name: a.name || '', address: a.address || '' }));
        const cid = (id) => {
            const part = [...m.inline, ...m.attachments].find((p) => p.contentId && (p.contentId === id || encodeURIComponent(p.contentId) === id));
            return part ? part.content : null;
        };
        const html = m.html;
        return document(html ? htmlBody(html, cid) : textBlocks(m.text || ''), {
            subject: m.subject || '', from: m.from ? people([m.from])[0] || null : null, to: people(m.to), cc: people(m.cc), date: m.date || null,
            attachments: m.attachments.map((a) => ({ name: a.filename || '', type: a.type, data: a.content })),
        });
    };

    // ---- .msg ----------------------------------------------------------------------------------------

    // The text the packed RTF of a message begins with, so that it can point back to it.
    const DICTIONARY = '{\\rtf1\\ansi\\mac\\deff0\\deftab720{\\fonttbl;}{\\f0\\fnil \\froman \\fswiss \\fmodern \\fscript \\fdecor MS Sans SerifSymbolArialTimes New RomanCourier{\\colortbl\\red0\\green0\\blue0\r\n\\par \\pard\\plain\\f0\\fs20\\b\\i\\u\\tab\\tx';
    const unpackRtf = (b) => {
        if (b.length < 16) return '';
        const v = new DataView(b.buffer, b.byteOffset, b.byteLength), size = v.getUint32(4, true), end = Math.min(b.length, v.getUint32(0, true) + 4);
        if (v.getUint32(8, true) === 0x414C454D) return office.latin(b, 16, Math.min(b.length, 16 + size));
        const ring = new Uint8Array(4096).fill(32), parts = [];
        for (let i = 0; i < DICTIONARY.length; i++) ring[i] = DICTIONARY.charCodeAt(i);
        let at = DICTIONARY.length, count = 0, out = '';
        const put = (c) => {
            ring[at] = c;
            at = (at + 1) & 4095;
            out += String.fromCharCode(c);
            if (++count % 8192 === 0) {
                parts.push(out);
                out = '';
            }
        };
        for (let i = 16; i < end && count < size;) {
            const flags = b[i++];
            for (let bit = 0; bit < 8 && i < end && count < size; bit++) {
                if (!(flags >> bit & 1)) {
                    put(b[i++]);
                    continue;
                }
                if (i + 1 >= end) return parts.join('') + out;
                const pair = b[i] << 8 | b[i + 1], from = pair >> 4;
                i += 2;
                if (from === at) return parts.join('') + out;
                for (let k = 0; k < (pair & 15) + 2; k++) put(ring[(from + k) & 4095]);
            }
        }
        return parts.join('') + out;
    };

    // One object of the file, a message, a person or an attachment: its properties
    // by number.
    class Properties {
        constructor(file, path, head, codePage) {
            this.file = file;
            this.path = path;
            this.fixed = new Map();
            const b = file.read(path + '__properties_version1.0') || new Uint8Array(0), v = this.view = new DataView(b.buffer, b.byteOffset, b.byteLength);
            for (let at = head; at + 16 <= b.length; at += 16) this.fixed.set(v.getUint16(at + 2, true), at + 8);
            this.codePage = this.number(0x3FFD) || codePage || 1252;
        }
        number(id) { return this.fixed.has(id) ? this.view.getUint32(this.fixed.get(id), true) : undefined; }
        date(id) { return this.fixed.has(id) ? office.fileTime(this.view, this.fixed.get(id)) : null; }
        bytes(id, type = '0102') { return this.file.read(this.path + '__substg1.0_' + id.toString(16).padStart(4, '0') + type); }
        text(id) {
            const wide = this.bytes(id, '001f'), narrow = wide ? null : this.bytes(id, '001e');
            return (wide ? office.utf16(wide) : narrow ? office.fromCodePage(office.latin(narrow), this.codePage) : '').replace(/\0+$/, '');
        }
    }
    const readMessage = (file, path, depth) => {
        const p = new Properties(file, path, path ? 24 : 32), inside = (word) => [...new Set(file.names().filter((n) => n.toLowerCase().startsWith((path + word).toLowerCase())).map((n) => n.slice(path.length).split('/')[0]))].sort();
        const address = (o, ...ids) => ids.map((id) => o.text(id)).find((a) => a.includes('@')) || '';
        const people = inside('__recip_version1.0_#').map((n) => {
            const r = new Properties(file, path + n + '/', 8, p.codePage);
            return { kind: r.number(0x0C15), who: { name: r.text(0x3001), address: address(r, 0x39FE, 0x3003) } };
        });
        const files = depth > 8 ? [] : inside('__attach_version1.0_#').map((n) => {
            const a = new Properties(file, path + n + '/', 8, p.codePage), name = a.text(0x3707) || a.text(0x3704) || a.text(0x3001), message = path + n + '/__substg1.0_3701000D/';
            if (file.has(message + '__properties_version1.0')) return { name, type: 'message/rfc822', message: readMessage(file, message, depth + 1) };
            return { name, type: a.text(0x370E) || 'application/octet-stream', data: a.bytes(0x3701) || new Uint8Array(0), id: a.text(0x3712).replace(/^<|>$/g, '') };
        });
        const raw = p.bytes(0x1013), html = raw ? office.fromCodePage(office.latin(raw), p.number(0x3FDE) || p.codePage) : p.text(0x1013), packed = p.bytes(0x1009), text = p.text(0x1000), used = new Set();
        let blocks = null;
        if (html.trim()) {
            blocks = htmlBody(html.replace(/\0+$/, ''), (id) => {
                const f = files.find((x) => x.id && (x.id === id || encodeURIComponent(x.id) === id));
                if (f) used.add(f);
                return f ? f.data : null;
            });
        } else if (packed) {
            const rtf = unpackRtf(packed);
            if (rtf.startsWith('{\\rtf')) blocks = office.readRtf(rtf).blocks;
        }
        const from = { name: p.text(0x0C1A) || p.text(0x0042), address: address(p, 0x5D01, 0x5D02, 0x0C1F, 0x0065) }, of = (kind) => people.filter((x) => x.kind === kind).map((x) => x.who);
        return document(blocks || textBlocks(text), {
            subject: p.text(0x0037), from: from.name || from.address ? from : null, to: of(1), cc: of(2), date: p.date(0x0039) || p.date(0x0E06),
            attachments: files.filter((f) => !used.has(f)).map(({ id, ...f }) => f),
        });
    };

    office.addFormat('doc', { ext: ['msg'], is: (p) => !!p.compound && p.compound.has('__properties_version1.0'), read: (p) => readMessage(p.compound, '', 0) });
    office.addFormat('doc', { ext: ['eml'], is: (p) => p.ext === 'eml' || (!p.ext && /^(?:Return-Path|Received|Delivered-To|MIME-Version|Message-ID|From|To|Subject|Date):[^\n]*\r?\n(?:[\w-]+:|[ \t])/i.test(p.start)), read: readEml });
    office.openFormats('doc', ['docx', 'docm']);  // this is the last of them
})();
