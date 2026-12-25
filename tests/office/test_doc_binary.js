// bro.doc.read of Word 97's .doc and Outlook's .msg, made here byte by byte.
const { compound, pack, u16, u32, chars, wide, zeros } = require('./compound_file.js');
const eq = (got, want, what) => assert(JSON.stringify(got) === JSON.stringify(want), what + ': ' + JSON.stringify(got) + ', not ' + JSON.stringify(want));

// ---- .doc: paragraphs with the changes to their style's look, and runs with theirs
const START = 0x400, inTable = [...u16(0x2416), 1], special = [...u16(0x0855), 1];
const NOTE = '\x02 A note\r';
const paragraphs = [
    { style: 1, runs: [['Title\r']] },
    { look: [...u16(0x2403), 1], runs: [['Plain \x93q\x94 '], ['bold', [...u16(0x0835), 1]], [' to \x13HYPERLINK "https://example.com/"\x14site\x15'], ['\x02', special], ['.\r']] },
    { wide: true, look: inTable, runs: [['a\x07']] },
    { wide: true, look: inTable, runs: [['b\x07']] },
    { wide: true, look: [...inTable, ...u16(0x2417), 1, ...u16(0xD608), ...u16(8), 2, ...u16(0), ...u16(1440), ...u16(4320)], runs: [['\x07']] },
    { wide: true, runs: [['\u0416end\r']] },
    { wide: true, runs: [['\x02', special], [' A note\r']] },
];
const body = [], runs = [], paras = [], pieces = [{ cp: 0, fc: START }];
let text = '';
for (const p of paragraphs) {
    if (p.wide && pieces.length === 1) pieces.push({ cp: text.length, fc: START + body.length, wide: true });
    const from = START + body.length;
    for (const [t, look = []] of p.runs) {
        const at = START + body.length;
        body.push(...(p.wide ? wide(t) : chars(t)));
        text += t;
        runs.push({ from: at, to: START + body.length, look });
    }
    paras.push({ from, to: START + body.length, style: p.style || 0, look: p.look || [] });
}
// A page of looks: where each stretch begins, where its look is on the page, and the looks from the end up.
const page = (spans, size, entry) => {
    const out = new Uint8Array(512), n = spans.length;
    let at = 510;
    out.set(pack(spans.map((s) => u32(s.from)), u32(spans[n - 1].to)));
    spans.forEach((s, k) => {
        const e = pack(entry(s));
        if (!e.length) return;
        at = (at - e.length) & ~1;
        out.set(e, at);
        out[(n + 1) * 4 + k * size] = at / 2;
    });
    out[511] = n;
    return out;
};
const first = Math.ceil((START + body.length) / 512), file = new Uint8Array((first + 2) * 512), fib = new DataView(file.buffer), table = [];
file.set(pack(body), START);
file.set(page(runs, 1, (s) => s.look.length ? [s.look.length, s.look] : []), first * 512);
file.set(page(paras, 13, (s) => {
    const e = [...u16(s.style), ...s.look];
    return e.length & 1 ? [(e.length + 1) / 2, e] : [0, e.length / 2, e];
}), (first + 1) * 512);
const put = (i, ...data) => {
    const b = pack(data);
    fib.setUint32(0x9A + i * 8, table.length, true);
    fib.setUint32(0x9E + i * 8, b.length, true);
    table.push(...b);
};
const upx = (d) => [u16(d.length), d, d.length & 1 ? [0] : []];
const style = (number, base, name, look) => {
    const b = pack(u16(number), u16(base << 4 | 1), u16(2), u16(0), u16(0), u16(name.length), wide(name), u16(0), upx(u16(number)), upx(look));
    return [u16(b.length), [...b]];
};
const main = text.length - NOTE.length;
fib.setUint16(0, 0xA5EC, true);
fib.setUint16(2, 0xC1, true);
fib.setUint16(10, 0x200, true);
fib.setUint32(0x4C, main, true);
fib.setUint32(0x50, NOTE.length, true);
put(1, u16(18), u16(2), u16(10), zeros(8), u16(0), zeros(4), style(0, 0xFFF, 'Normal', [...u16(0x4A43), ...u16(22), ...u16(0x4A4F), ...u16(0)]), style(1, 0, 'heading 1', [...u16(0x0835), 1]));
put(2, u32(text.indexOf('\x02')), u32(main), u16(1));
put(3, u32(0), u32(NOTE.length), u32(NOTE.length + 1));
put(12, u32(START), u32(START + body.length), u32(first));
put(13, u32(START), u32(START + body.length), u32(first + 1));
put(15, u16(1), u16(0), 55, zeros(39), wide('Georgia'), u16(0));
put(33, 2, u32(12 + 16), pieces.map((p) => u32(p.cp)), u32(text.length), pieces.map((p) => [u16(0), u32(p.wide ? p.fc : p.fc * 2 + 0x40000000), u16(0)]));
const d = bro.doc.read(compound({ WordDocument: file, '1Table': pack(table) }));
const para = (t) => ({ type: 'paragraph', runs: [{ text: t }] });
eq(d.blocks.map((b) => b.type), ['heading', 'paragraph', 'table', 'paragraph'], 'blocks');
eq([d.blocks[0].level, d.blocks[0].runs, d.blocks[1].align], [1, [{ text: 'Title' }], 'center'], 'styles and looks');
eq(d.blocks[1].runs, [{ text: 'Plain \u201cq\u201d ' }, { text: 'bold', bold: true }, { text: ' to ' }, { text: 'site', link: 'https://example.com/' }, { note: [{ text: 'A note' }] }, { text: '.' }], 'runs');
eq([d.blocks[2].widths, d.blocks[2].border, d.blocks[2].rows], [[72, 144], false, [{ cells: [{ blocks: [para('a')] }, { blocks: [para('b')] }] }]], 'a table');
eq([d.blocks[3].runs, d.styles.Normal], [[{ text: '\u0416end' }], { size: 11, font: 'Georgia' }], 'the rest');
assert(bro.doc.read(bro.doc.toBytes(d)).text() === d.text(), 'and it is written as .docx');
{
    // A length of two thousand million characters: what is there is read.
    const long = file.slice();
    new DataView(long.buffer).setUint32(0x4C, 0x7FFFFFF0, true);
    assert(bro.doc.read(compound({ WordDocument: long, '1Table': pack(table) })).text().includes('Title'), 'a length beyond the file');
}

// ---- .msg
const time = (Date.UTC(2024, 1, 29, 12) + 11644473600000) * 10000, high = Math.floor(time / 4294967296);
const numbers = (head, ...list) => pack(zeros(head), list.map(([id, type, a, b = 0]) => [u16(type), u16(id), u32(6), u32(a), u32(b)]));
const name = (id, type = '001F') => '__substg1.0_' + id + type, who = '__recip_version1.0_#00000000/', attached = '__attach_version1.0_#00000000/';
const m = bro.doc.read(compound({
    '__properties_version1.0': numbers(32, [0x0039, 0x40, time - high * 4294967296, high]),
    [name('0037')]: pack(wide('Caf\u00e9')), [name('0C1A')]: pack(wide('Ann')), [name('5D01')]: pack(wide('ann@example.com')), [name('1000')]: pack(wide('Hello\r\nyou\r\n')),
    [who + '__properties_version1.0']: numbers(8, [0x0C15, 3, 1]), [who + name('3001')]: pack(wide('Bob')), [who + name('39FE')]: pack(wide('bob@example.com')),
    [attached + '__properties_version1.0']: numbers(8), [attached + name('3707')]: pack(wide('a.bin')), [attached + name('3701', '0102')]: new Uint8Array(5000).fill(7),
}));
eq([m.mail.subject, m.mail.from, m.mail.to, m.mail.cc, m.mail.date.toISOString()], ['Caf\u00e9', { name: 'Ann', address: 'ann@example.com' }, [{ name: 'Bob', address: 'bob@example.com' }], [], '2024-02-29T12:00:00.000Z'], 'a message');
eq([m.text(), m.mail.attachments.map((a) => [a.name, a.data.length, a.data[4999]])], ['Hello\nyou', [['a.bin', 5000, 7]]], 'what it holds');
console.log('doc binary ok');
