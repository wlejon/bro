// bro.sheet with other programs' files: .ods written and read, .xls read.
const eq = (got, want, what) => assert(JSON.stringify(got) === JSON.stringify(want), what + ': ' + JSON.stringify(got) + ', not ' + JSON.stringify(want));
const PNG = 'data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==';

// ---- OpenDocument
const day = new Date(Date.UTC(2024, 1, 29));
const book = bro.sheet.create();
const s = book.add('Sales', [['item', 'price', 'on', 'ok'], ['Tea & <milk>', 3.5, day, true], ['  two\nlines', -1234.5, null, false]]);
s.set('E2', '=B2*2').set('E3', '=IF(B3<0,"minus, \'less\'",SUM(B2:B3,1))').set('E4', "=SUM('Other one'!A1:A2)+Rate").set('E5', '=1/0').set('F2', 0.25);
s.style('B2:B3', { format: '#,##0.00;[Red]-#,##0.00', bold: true, fill: '#FFEEDD', border: 'thin' }).style('F2', { format: '0.0%' }).style('A3', { wrap: true, align: 'right' });
s.merge('A6:B7').freeze('B2').link('A9', 'https://example.com/?a=1&b=2').column('A', 22).row(2, 30);
s.image('H2', PNG, { width: 40, height: 20 });
const o = book.add('Other one', [[1], [2]]);
o.state = 'hidden';
book.define('Rate', '0.5');
book.properties = { title: 'T & t' };
const ods = book.toBytes({ format: 'ods' }), z = bro.zip.open(ods);
eq([z.names()[0], z.text('mimetype')], ['mimetype', 'application/vnd.oasis.opendocument.spreadsheet'], 'the kind comes first');
for (const n of z.names()) if (n.endsWith('.xml')) assert(!new DOMParser().parseFromString(z.text(n), 'application/xml').querySelector('parsererror'), n + ' is well formed');
assert(z.text('content.xml').includes('of:=[.B2]*2'), 'formulas are OpenFormula');
for (const b of [bro.sheet.open(ods), bro.sheet.open(bro.sheet.open(ods).toBytes({ format: 'ods' })), bro.sheet.open(bro.sheet.open(ods).toBytes())]) {
    const a = b.sheet('Sales');
    eq(b.sheets.map((x) => [x.name, x.state]), [['Sales', 'visible'], ['Other one', 'hidden']], 'sheets');
    eq(a.rows('A1:F3'), [['item', 'price', 'on', 'ok', null, null], ['Tea & <milk>', 3.5, day, true, 7, 0.25], ['  two\nlines', -1234.5, null, false, "minus, 'less'", null]], 'rows');
    eq([a.cell('E2').formula, a.cell('E3').formula, a.cell('E4').formula], ['=B2*2', '=IF(B3<0,"minus, \'less\'",SUM(B2:B3,1))', "=SUM('Other one'!A1:A2)+Rate"], 'formulas');
    eq([a.get('E4'), a.get('E5')], [3.5, { error: '#DIV/0!' }], 'values');
    const st = a.cell('B2').style;
    eq([st.bold, st.fill, st.border.left.style, a.cell('B2').text, a.cell('B3').text, a.cell('F2').text, a.cell('C2').text], [true, '#FFEEDD', 'thin', '3.50', '-1,234.50', '25.0%', '2024-02-29'], 'looks');
    eq([a.merges, a.frozen, a.cell('A9').link, Math.round(a.column('A').width), a.row(2).height], [['A6:B7'], 'B2', 'https://example.com/?a=1&b=2', 22, 30], 'the sheet');
    eq([a.images.length, a.images[0].at, b.names.Rate, b.properties.title], [1, 'H2', '0.5', 'T & t'], 'the rest');
}

// ---- Excel 97
const { compound, pack, u16, u32, f64, chars, wide } = require('./compound_file.js');
const rec = (type, ...data) => {
    const d = data.flat(Infinity);
    return [u16(type), u16(d.length), d];
};
const font = (weight, height = 200) => rec(0x31, u16(height), u16(0), u16(0x7FFF), u16(weight), u16(0), 0, 0, 0, 0, 5, 0, chars('Arial'));
const xf = (f, format, fill) => rec(0xE0, u16(f), u16(format), u16(1), 0x20, 0, 0, 0, u32(0), u32(fill ? 0x04000000 : 0), u16(fill || 0x20C0));
const R = (r, c) => [u16(r), u16(c | 0xC000)];
const formula = (r, c, value, ...tokens) => rec(0x06, u16(r), u16(c), u16(0), f64(value), u16(0), u32(0), u16(tokens.flat(Infinity).length), tokens);
const shared = 'Two halves';
const globals = (at) => pack(
    rec(0x809, u16(0x600), u16(5), u32(0), u32(0), u32(0)), font(400), font(700), rec(0x41E, u16(165), u16(5), 0, chars('0.000')),
    xf(0, 0), xf(1, 165, 10), xf(0, 14),
    rec(0x85, u32(at[0]), 0, 0, 5, 0, chars('First')), rec(0x85, u32(at[1]), 1, 0, 5, 0, chars('Other')),
    rec(0x1AE, u16(2), u16(0x401)), rec(0x17, u16(1), u16(0), u16(1), u16(1)), rec(0x18, u16(0), 0, 4, u16(9), u16(0), u16(0), u32(0), 0, chars('Rate'), 0x1F, f64(0.5)),
    rec(0xFC, u32(3), u32(3), u16(3), 0, chars('Tea'), u16(5), 1, wide('\u0416\u00fc\u00dfe!'), u16(shared.length), 0, chars('Two h')), rec(0x3C, 1, wide('alves')), rec(0x0A));
const first = pack(
    rec(0x809, u16(0x600), u16(16), u32(0), u32(0), u32(0)), rec(0x7D, u16(0), u16(0), u16(5120), u16(0), u16(0), u16(0)),
    rec(0xFD, u16(0), u16(0), u16(1), u32(0)), rec(0x203, u16(0), u16(1), u16(1), f64(2.5)), rec(0x27E, u16(0), u16(2), u16(0), u32(4 << 2 | 2)), formula(0, 3, 10, 0x44, R(0, 1), 0x44, R(0, 2), 0x05),
    formula(0, 4, 3.5, 0x01, u16(0), u16(4)), rec(0x4BC, u16(0), u16(1), 4, 4, 0, 2, u16(9), 0x4C, u16(0), u16(0xC0FD), 0x1E, u16(1), 0x03),
    rec(0xFD, u16(1), u16(0), u16(0), u32(1)), rec(0xBD, u16(1), u16(1), u16(0), u32(700 << 2 | 3), u16(2), u32(45351 << 2 | 2), u16(2)),
    formula(1, 3, 3, 0x3B, u16(0), R(0, 0).slice(0, 1), u16(1), u16(0xC000), u16(0xC000), 0x42, 1, u16(4), 0x43, u32(1), 0x05), formula(1, 4, 8, 0x01, u16(0), u16(4)),
    rec(0xFD, u16(2), u16(0), u16(0), u32(2)), rec(0x205, u16(2), u16(1), u16(0), 1, 0), rec(0x205, u16(2), u16(2), u16(0), 7, 1),
    rec(0xE5, u16(1), u16(4), u16(5), u16(0), u16(1)), rec(0x23E, u16(10), new Array(16).fill(0)), rec(0x41, u16(1), u16(1), u16(1), u16(1), u16(0)), rec(0x0A));
const other = pack(rec(0x809, u16(0x600), u16(16), u32(0), u32(0), u32(0)), rec(0x203, u16(0), u16(0), u16(0), f64(2)), rec(0x203, u16(1), u16(0), u16(0), f64(4)), rec(0x0A));
const before = globals([0, 0]).length;
const xls = compound({ Workbook: pack([...globals([before, before + first.length])], [...first], [...other]) });
for (const b of [bro.sheet.open(xls), bro.sheet.open(bro.sheet.open(xls).toBytes())]) {
    const a = b.sheet(0);
    eq(b.sheets.map((x) => [x.name, x.state]), [['First', 'visible'], ['Other', 'hidden']], 'xls sheets');
    eq(a.rows('A1:E3'), [['Tea', 2.5, 4, 10, 3.5], ['\u0416\u00fc\u00dfe!', 7, new Date(Date.UTC(2024, 1, 29)), 3, 8], [shared, true, { error: '#DIV/0!' }, null, null]], 'xls cells');
    eq(['D1', 'E1', 'D2', 'E2'].map((r) => a.cell(r).formula), ['=B1*C1', '=B1+1', '=SUM(Other!A1:A2)*Rate', '=B2+1'], 'xls formulas');
    eq([a.cell('B1').style.bold, a.cell('B1').style.fill, a.cell('B1').text, a.merges, a.frozen, a.column('A').width], [true, '#FF0000', '2.500', ['A5:B6'], 'B2', 20], 'xls looks');
    a.set('B1', 3);
    eq([a.get('D1'), a.get('E1')], [12, 4], 'xls calculated');
}
eq(bro.sheet.read(xls, { header: false, sheet: 'Other' }), [[2], [4]], 'its rows');
{   // Numbers at the ends of what there is, scaled past them by the format.
    const s = bro.sheet.create().add('A');
    for (const v of [1.7e308, -1.7e308, 5e-324]) for (const format of ['0.0E+0%%', '#####0.0E+00', '0%%%', '0,,,', '# ?/?']) {
        s.set('A1', v).style('A1', { format });
        assert(typeof s.cell('A1').text === 'string', `${v} as ${format}`);
    }
}
console.log('bro.sheet formats ok');
