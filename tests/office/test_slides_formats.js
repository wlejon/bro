// bro.slides with other programs' files: .odp written and read, PowerPoint 97's .ppt read.
const { compound, pack, u16, u32, chars, wide, zeros } = require('./compound_file.js');
const eq = (got, want, what) => assert(JSON.stringify(got) === JSON.stringify(want), what + ': ' + JSON.stringify(got) + ', not ' + JSON.stringify(want));
const PNG = 'data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==';

// ---- OpenDocument
const slides = [
    { title: 'A & <b>', subtitle: 'Under it', notes: 'Say\nhello' },
    { title: 'Two', content: ['One', { text: 'Deep', level: 1, bold: true }], background: '#112233', hidden: true, items: [
        { text: 'Box', x: 1, y: 2, w: 3, h: 1 }, { shape: 'star', x: 5, y: 2, w: 2, h: 1, rotate: 30, fill: '#FF0000', text: 'S' }, { x: 1, y: 5, x2: 4, y2: 6, color: '#00FF00', width: 2, end: true },
        { image: PNG, x: 8, y: 1, w: 2, h: 1, alt: 'dot' }, { table: [['h', 'i'], [{ text: 'wide', colspan: 2, fill: '#FFEEDD' }]], x: 1, y: 6, w: 4, h: 1, widths: [1, 3] },
    ] },
];
const odp = bro.slides.toBytes(slides, { format: 'odp', size: '4:3', properties: { title: 'T' } }), z = bro.zip.open(odp);
eq([z.names()[0], z.text('mimetype')], ['mimetype', 'application/vnd.oasis.opendocument.presentation'], 'the kind comes first');
const first = bro.slides.read(odp);
for (const d of [first, bro.slides.read(bro.slides.toBytes(first, { format: 'odp' })), bro.slides.read(bro.slides.toBytes(first))]) {
    const [a, b] = d.slides;
    eq([d.size, d.slides.length, a.title, a.subtitle, a.notes, d.properties.title], [[10, 7.5], 2, 'A & <b>', 'Under it', 'Say\nhello', 'T'], 'the first slide');
    eq([b.title, b.hidden, b.background, b.content.map((p) => [p.runs[0].text, p.level || 0, !!p.runs[0].bold])], ['Two', true, '#112233', [['One', 0, false], ['Deep', 1, true]]], 'the second');
    const [box, star, line, image, table] = b.items, near = (o, ...keys) => keys.map((k) => Math.round(o[k] * 100) / 100);
    eq([near(box, 'x', 'y', 'w', 'h'), box.text[0].runs[0].text], [[1, 2, 3, 1], 'Box'], 'a box');
    eq([star.shape, star.fill, star.text[0].runs[0].text, near(star, 'x', 'y', 'w', 'h', 'rotate')], ['star', '#FF0000', 'S', [5, 2, 2, 1, 30]], 'a shape');
    eq([near(line, 'x', 'y', 'x2', 'y2'), (line.line || line).color, line.end || line.line.end], [[1, 5, 4, 6], '#00FF00', true], 'a line');
    eq([near(image, 'x', 'y', 'w', 'h'), image.alt, image.image.length > 60], [[8, 1, 2, 1], 'dot', true], 'a picture');
    eq([table.table.map((r) => r.map((c) => typeof c === 'string' ? c : c.text).filter((t) => t)), table.table[1][0].colspan, table.table[1][0].fill], [[['h', 'i'], ['wide']], 2, '#FFEEDD'], 'a table');
}

// ---- PowerPoint 97: records in records
const rec = (type, inst, data, version = 0) => {
    const d = [...pack(data)];
    return [u16(inst << 4 | version), u16(type), u32(d.length), d];
};
const box = (type, inst, ...kids) => rec(type, inst, kids, 15);
const header = (kind) => rec(3999, 0, u32(kind));
const shape = (kind, look, corners, ...more) => box(0xF004, 0, rec(0xF00A, kind, [u32(1025), u32(0xA00)], 2), look.length ? rec(0xF00B, look.length, look.map(([id, v]) => [u16(id), u32(v)]), 3) : [], corners ? rec(0xF010, 0, corners.map(u16)) : [], ...more);
const holder = (type, n, corners) => shape(1, [], corners, box(0xF011, 0, rec(3011, 0, [u32(n), type, 0, u16(0)])), box(0xF00D, 0, rec(3998, 0, u32(n))));
const persist = (part, id) => rec(1011, 0, [u32(part), u32(0), u32(2), u32(id), u32(0)]);
const drawing = (shapes, ground = []) => box(1036, 0, box(0xF002, 0, box(0xF003, 0, shape(0, []), ...shapes), ground));
const parts = [
    box(1000, 0, rec(1001, 0, [u32(5760), u32(4320), zeros(32)], 1), box(4080, 0, persist(2, 256), header(0), rec(4000, 0, wide('T\u0416')), header(1), rec(4008, 0, chars('One\rTwo')),
        rec(4001, 0, [u32(4), u16(0), u32(1), u16(1), u32(4), u16(1), u32(0), u32(3), u32(1), u16(1), u32(5), u32(0)])), box(4080, 2, persist(3, 256))),
    box(1006, 0, rec(1007, 0, [zeros(12), u32(0x80000000), u32(256), u16(0), u16(0)], 2), drawing([
        holder(13, 0, [100, 288, 5472, 900]), holder(14, 1, [1000, 288, 5472, 4000]),
        shape(3, [[0x181, 0x08000004], [0x1C0, 0x0000FF00], [0x1CB, 25400]], [1152, 576, 1728, 1728], box(0xF00D, 0, header(4), rec(4000, 0, wide('Hi')))),
    ], shape(1, [[0x181, 0x000000FF]])), rec(2032, 1, [0, 1, 2, 3, 0x336699, 5, 6, 7].map(u32))),
    box(1008, 0, rec(1009, 0, [u32(256), u32(0)], 1), drawing([shape(1, [], [0, 0, 100, 100], box(0xF00D, 0, header(2), rec(4000, 0, wide('Say hello'))))])),
];
const at = [], stream = [];
for (const p of parts) {
    at.push(stream.length);
    stream.push(...pack(p));
}
const list = stream.length;
stream.push(...pack(rec(6002, 0, [u32(3 << 20 | 1), at.map(u32)])));
const edit = stream.length;
stream.push(...pack(rec(4085, 0, [u32(256), u32(0), u32(0), u32(list), u32(1), u32(4), u32(0)])));
const deck = bro.slides.read(compound({ 'PowerPoint Document': pack(stream), 'Current User': pack(rec(4086, 0, [u32(20), u32(0xE391C05F), u32(edit), u32(0)])) })), s = deck.slides[0];
eq([deck.size, deck.slides.length, s.title, s.notes, s.background], [[10, 7.5], 1, 'T\u0416', 'Say hello', '#FF0000'], 'a slide');
eq(s.content, [{ runs: [{ text: 'One', bold: true }], bullet: '\u2022' }, { runs: [{ text: 'Two' }], level: 1 }], 'its text');
eq(s.items, [{ x: 1, y: 2, w: 2, h: 1, shape: 'ellipse', fill: '#996633', line: { color: '#00FF00', width: 2 }, text: [{ runs: [{ text: 'Hi' }] }] }], 'its shapes');
assert(bro.slides.read(bro.slides.toBytes(deck)).slides[0].title === 'T\u0416', 'and it is written as .pptx');
console.log('slides formats ok');
