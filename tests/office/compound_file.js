// Compound files, as Office kept its files in before 2007, made for the tests of
// what reads them: compound({ 'path/name': bytes }), and numbers as their bytes.
const u16 = (n) => [n & 255, n >> 8 & 255], u32 = (n) => [...u16(n & 0xFFFF), ...u16(n >>> 16)];
const f64 = (x) => [...new Uint8Array(new Float64Array([x]).buffer)];
const chars = (t) => Array.from({ length: t.length }, (_, i) => t.charCodeAt(i)), wide = (t) => chars(t).flatMap(u16);
const zeros = (n) => new Array(n).fill(0);
// Numbers and lists of them, however deep, as bytes.
const pack = (...parts) => Uint8Array.from(parts.flat(Infinity));

const END = 0xFFFFFFFE, NONE = 0xFFFFFFFF;
const compound = (files) => {
    const sectors = [], next = [], pool = [], nextSmall = [], entries = [{ name: 'Root Entry', type: 5, kids: [] }], folders = new Map([['', 0]]);
    const enter = (path, more) => {
        const cut = path.lastIndexOf('/'), up = cut < 0 ? '' : path.slice(0, cut);
        if (!folders.has(up)) folders.set(up, enter(up, { type: 1 }));
        entries.push({ name: path.slice(cut + 1), kids: [], ...more });
        entries[folders.get(up)].kids.push(entries.length - 1);
        return entries.length - 1;
    };
    for (const path in files) enter(path, { type: 2, data: files[path] });
    const words = (list) => {
        const out = new Uint8Array(Math.ceil(list.length / 128) * 512).fill(255), v = new DataView(out.buffer);
        list.forEach((w, i) => v.setUint32(i * 4, w, true));
        return out;
    };
    const chain = (bytes) => {
        const n = Math.ceil(bytes.length / 512), first = sectors.length;
        for (let i = 0; i < n; i++) {
            const one = new Uint8Array(512);
            one.set(bytes.subarray(i * 512, (i + 1) * 512));
            sectors.push(one);
            next.push(i < n - 1 ? sectors.length : END);
        }
        return n ? first : END;
    };
    // What is under 4096 bytes goes into the pool of small sectors.
    for (const e of entries) {
        if (!e.data) continue;
        e.size = e.data.length;
        if (e.size >= 4096) {
            e.start = chain(e.data);
            continue;
        }
        const n = Math.ceil(e.size / 64);
        e.start = n ? nextSmall.length : END;
        for (let i = 0; i < n; i++) {
            for (let k = 0; k < 64; k++) pool.push(e.data[i * 64 + k] || 0);
            nextSmall.push(i < n - 1 ? nextSmall.length + 1 : END);
        }
    }
    entries[0].start = chain(Uint8Array.from(pool));
    entries[0].size = pool.length;
    const small = chain(words(nextSmall)), after = new Map();
    for (const e of entries) e.kids.forEach((k, i) => after.set(k, i + 1 < e.kids.length ? e.kids[i + 1] : NONE));
    const directory = new Uint8Array(Math.ceil(entries.length / 4) * 512);
    entries.forEach((e, i) => directory.set(pack(wide(e.name), zeros(64 - e.name.length * 2), u16(e.name.length * 2 + 2), e.type, 1, u32(NONE), u32(after.has(i) ? after.get(i) : NONE), u32(e.kids.length ? e.kids[0] : NONE), zeros(36),
        u32(e.start === undefined ? 0 : e.start), u32(e.size || 0)), i * 128));
    const list = chain(directory);
    let tables = 1;
    while (sectors.length + tables > tables * 128) tables++;
    const own = Array.from({ length: tables }, (_, i) => sectors.length + i), table = words([...next, ...own.map(() => 0xFFFFFFFD)]);
    const head = pack(0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1, zeros(16), u16(0x3E), u16(3), u16(0xFFFE), u16(9), u16(6), zeros(10), u32(tables), u32(list), u32(0), u32(4096), u32(small), u32(Math.ceil(nextSmall.length / 128)), u32(END), u32(0),
        Array.from({ length: 109 }, (_, i) => u32(i < tables ? own[i] : NONE)));
    const all = [head, ...sectors, table], out = new Uint8Array(all.reduce((n, b) => n + b.length, 0));
    let at = 0;
    for (const b of all) {
        out.set(b, at);
        at += b.length;
    }
    return out;
};

module.exports = { compound, pack, u16, u32, f64, chars, wide, zeros };
