// bro.sheet: a workbook written, read back and calculated.
const eq = (got, want, what) => assert(JSON.stringify(got) === JSON.stringify(want), what + ': ' + JSON.stringify(got) + ', not ' + JSON.stringify(want));
const near = (got, want, what) => assert(typeof got === 'number' && Math.abs(got - want) < 1e-9 * Math.max(1, Math.abs(want)), what + ': ' + got + ', not ' + want);

const day = new Date(Date.UTC(2024, 1, 29));
const book = bro.sheet.create();
const s = book.add('Sales', [
    { item: 'Tea', price: 3.5, count: 4, on: day },
    { item: 'Cake & <pie>', price: 5, count: 2, on: new Date(Date.UTC(2024, 2, 1, 12)) },
    { item: ' \u00fc ', price: 1.25, count: 8, on: null },
]);
s.set('E1', 'total').set('E2', '=B2*C2').set('E3', '=B3*C3').set('E4', '=B4*C4').set('E5', '=SUM(E2:E4)');
s.set('G1', { text: '=not a formula' }).set('G2', true).set('G3', '=1/0');
s.style('B2:B4', { format: 'currency', bold: true, fill: '#FFEEDD', border: 'thin', align: 'right' });
s.column('A', 22).merge('G5:H6').freeze('B2').link('A7', 'https://example.com/a?b=1&c=2');
s.validate('C2:C4', { type: 'whole', min: 1, max: 100, message: 'no' }).highlight('C2:C4', { when: '>', value: 3, style: { fill: 'yellow' } });
s.chart({ type: 'column', data: 'A1:B4', title: 'Prices', at: 'J2' });
const t = book.add('Other', [['k', 'v'], ['a', 1], ['b', 2]]);
t.table('A1:B3', { name: 'Pairs', totals: { v: 'sum' } });
t.set('D1', '=SUM(Pairs[v])').set('D2', "=Sales!E5+1").set('D3', '=VLOOKUP("b",A2:B3,2,FALSE)');
book.define('Rate', '0.5');
t.set('D4', '=Rate*4');
eq(s.get('E5'), 34, 'the total before saving');

const bytes = book.toBytes();
const parts = bro.zip.open(bytes);
assert(parts.names()[0] === '[Content_Types].xml', 'content types come first');
for (const p of ['xl/workbook.xml', 'xl/styles.xml', 'xl/sharedStrings.xml', 'xl/tables/table1.xml', 'xl/charts/chart1.xml', 'xl/drawings/drawing1.xml']) assert(parts.has(p), 'part ' + p);
assert(/<f>B2\*C2<\/f><v>14<\/v>/.test(parts.text('xl/worksheets/sheet1.xml')), 'the formula and its value are both in the file');
for (const p of parts.names()) if (p.endsWith('.xml') || p.endsWith('.rels')) assert(!new DOMParser().parseFromString(parts.text(p), 'application/xml').querySelector('parsererror'), p + ' is well formed');

for (const b of [bro.sheet.open(bytes), bro.sheet.open(bro.sheet.open(bytes).toBytes())]) {
    const a = b.sheet('sales'), o = b.sheet(1);
    eq(b.sheets.map((x) => x.name), ['Sales', 'Other'], 'sheets');
    eq(a.rows('A1:E3'), [['item', 'price', 'count', 'on', 'total'], ['Tea', 3.5, 4, day, 14], ['Cake & <pie>', 5, 2, new Date(Date.UTC(2024, 2, 1, 12)), 10]], 'rows');
    eq(a.get('A4'), ' \u00fc ', 'spaces stay');
    eq(a.get('G1'), '=not a formula', 'text with =');
    eq([a.get('G2'), a.get('G3')], [true, { error: '#DIV/0!' }], 'boolean and error');
    eq(a.cell('E5').formula, '=SUM(E2:E4)', 'formula');
    eq(a.cell('B2').text, '$3.50', 'formatted');
    const st = a.cell('B2').style;
    eq([st.bold, st.fill, st.align, st.border.left.style], [true, '#FFEEDD', 'right', 'thin'], 'style');
    eq([a.merges, a.frozen, a.column('A').width, a.cell('A7').link], [['G5:H6'], 'B2', 22, 'https://example.com/a?b=1&c=2'], 'sheet settings');
    eq([a.charts.length, a.charts[0].type, a.charts[0].title, a.charts[0].series[0].name], [1, 'column', 'Prices', 'price'], 'chart');
    eq(o.tables, [{ name: 'Pairs', range: 'A1:B4', columns: ['k', 'v'], totals: true, style: 'TableStyleMedium2' }], 'table');
    a.set('C2', 10);
    eq([o.get('D1'), o.get('D2'), o.get('D3'), o.get('D4')], [3, 56, 2, 2], 'calculated across sheets');
}

// The engine.
const engine = bro.sheet.create();
const f = engine.add('F',[[1, 2, 3], [4, 5, 6], ['x', 'y', 'x']]);
const calc = (formula) => f.set('H1', formula).get('H1');
for (const [formula, want] of [
    ['=-2^2', 4], ['=1+2*3&"a"', '7a'], ['=50%', 0.5], ['=IF(A1>B1,"a","b")', 'b'], ['=SUMIF(A1:C1,">1")', 5], ['=COUNTIF(A3:C3,"x")', 2], ['=SUMPRODUCT(A1:C1,A2:C2)', 32],
    ['=INDEX(A1:C2,2,3)', 6], ['=MATCH(5,A2:C2,0)', 2], ['=XLOOKUP(2,A1:C1,A2:C2)', 5], ['=IFERROR(1/0,"e")', 'e'], ['=ROUND(2.5,0)', 3], ['=MOD(-3,2)', 1], ['=TEXT(1234.5,"#,##0.00")', '1,234.50'],
    ['=TEXT(DATE(2024,2,29),"yyyy-mm-dd")', '2024-02-29'], ['=EDATE(DATE(2024,1,31),1)=DATE(2024,2,29)', true], ['=LEFT("abc",2)&RIGHT("abc")', 'abc'], ['=TEXTJOIN("-",TRUE,A3:C3)', 'x-y-x'],
    ['=SUM(FILTER(A1:C1,A1:C1>1))', 5], ['=LET(a,2,a*a)', 4], ['=SUM(SEQUENCE(4))', 10], ['=MEDIAN(A1:C2)', 3.5],
]) eq(calc(formula), want, formula);
near(calc('=PMT(0.05/12,360,-200000)'), 1073.6432460242797, 'PMT');
near(calc('=STDEV(A1:C2)'), 1.8708286933869707, 'STDEV');
f.set('J1', '=J2').set('J2', '=J1').set('K1', '=NOSUCH(1)');
const report = engine.calculate();
assert(report.circular.length > 0 && report.unsupported.includes('NOSUCH'), 'the report: ' + JSON.stringify(report));

// CSV, tables, and a renamed sheet.
const c = bro.sheet.csv('name;n;d\n"a ""q"";b";1.5;2024-02-29\nplain;-2;\n').sheet(0);
eq(c.rows(), [['name', 'n', 'd'], ['a "q";b', 1.5, day], ['plain', -2, null]], 'CSV in');
eq(bro.sheet.csv(c.toCSV()).sheet(0).rows(), c.rows(), 'CSV out');
const table = c.toTable();
const back = bro.sheet.create().add('T');
eq(back.fromTable('A1', table, { dates: ['d'] }), 3, 'rows written from a table');
eq(back.rows(), c.rows(), 'through a table');
const r = bro.sheet.open(bytes);
r.sheet(0).name = 'My Sales';
eq(r.sheet(1).cell('D2').formula, "='My Sales'!E5+1", 'renamed in formulas');

// A large sheet.
const big = [];
for (let i = 0; i < 50000; i++) big.push([i, i / 3, 'row ' + (i % 1000), i % 2 === 0]);
const start = performance.now();
const b2 = bro.sheet.open(bro.sheet.from([['a', 'b', 'c', 'd'], ...big]).toBytes()).sheet(0);
eq([b2.rowCount, b2.get('B50001')], [50001, 49999 / 3], 'a large sheet');
console.log('bro.sheet ok; 200,000 cells out and in: ' + Math.round(performance.now() - start) + ' ms');
