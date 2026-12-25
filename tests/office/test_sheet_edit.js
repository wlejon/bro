// bro.sheet: rows, columns and cells put in and taken out with all that names them,
// charts moved, earlier states, formulas in no cell, and conditional formats drawn.
const eq = (got, want, what) => assert(JSON.stringify(got) === JSON.stringify(want), what + ': ' + JSON.stringify(got) + ', not ' + JSON.stringify(want));
const thrown = (f, what) => {
    try { f(); } catch (e) { return e; }
    assert(false, what + ' is refused');
};

const book = bro.sheet.create();
const s = book.add('Data', [['item', 'price', 'count'], ['Tea', 3, 4], ['Cake', 5, 2], ['Milk', 2, 10], ['Rice', 4, 1]]);
const o = book.add('Other');
s.set('D2', '=B2*C2').set('D5', '=SUM($B$2:B5)').set('F1', '=SUM(B:B)');
o.set('A1', '=SUM(Data!B2:B5)').set('A2', "=Data!C4+1").set('A3', '=Data!A3');
book.define('Prices', 'Data!$B$2:$B$5');
s.merge('H4:I6').link('A4', '#Data!A2').freeze('B2').column('B', { width: 20 });
s.highlight('B2:B5', { formula: '=$B2>$C2' }).validate('C2:C5', { type: 'whole', min: 1, max: 99 });
s.chart({ type: 'bar', data: 'A1:B5', at: 'K3', title: 'Prices' });
o.chart({ series: [{ name: 'Count', values: 'Data!C2:C5', categories: 'Data!A2:A5' }], at: 'C3' });
o.pivot('A10', { source: 'Data!A1:C5', rows: 'item', values: 'price' });

const start = book.mark();
s.insertRows(3, 2);
eq([s.get('A5'), s.cell('D7').formula, o.cell('A1').formula, o.cell('A2').formula, o.cell('A3').formula], ['Cake', '=SUM($B$2:B7)', '=SUM(Data!B2:B7)', '=Data!C6+1', '=Data!A5'], 'formulas follow rows');
eq([book.names.Prices, s.merges, s.cell('A6').link, s.highlights[0].ref, s.validations[0].ref], ['Data!$B$2:$B$7', ['H6:I8'], '#Data!A2', 'B2:B7', 'C2:C7'], 'and what is around them');
eq([s.charts[0].at, s.charts[0].series[0].values, o.charts[0].series[0].data, o.pivots[0].source], ['K5', 'Data!$B$2:$B$7', [4, null, null, 2, 10, 1], 'Data!A1:C7'], 'and charts and pivots');
eq(o.get('A1'), 14, 'the values stay');
s.deleteRows(3, 2);
eq([o.cell('A1').formula, s.merges, s.highlights[0].ref, s.charts[0].at, s.frozen], ['=SUM(Data!B2:B5)', ['H4:I6'], 'B2:B5', 'K3', 'B2'], 'and back');

s.insertColumns('B');
eq([s.cell('E2').formula, s.cell('G1').formula, s.column('C').width, s.highlights[0].formula, s.frozen], ['=C2*D2', '=SUM(C:C)', 20, '=$C2>$D2', 'B2'], 'columns');
s.deleteColumns(3);
eq([s.get('B1'), s.cell('D2').formula, o.get('A1'), o.cell('A2').formula], ['Column1','=#REF!*C2', { error: '#REF!' }, '=Data!C4+1'], 'a column that went');
eq(s.charts[0].series.length, 1, 'its chart keeps the other values');

book.rewind(start);
eq([s.rows('A1:D5'), s.merges, o.get('A1'), s.cell('D2').formula, book.names.Prices, s.charts[0].series[0].values], [[['item', 'price', 'count', null], ['Tea', 3, 4, 12], ['Cake', 5, 2, null], ['Milk', 2, 10, null], ['Rice', 4, 1, 14]], ['H4:I6'], 14, '=B2*C2', 'Data!$B$2:$B$5', 'Data!$B$2:$B$5'], 'as it was');
s.set('B2', 10);
eq([s.get('D2'), o.get('A1')], [40, 21], 'and it goes on calculating');
const later = book.mark();
book.remove('Data');
eq([o.get('A1'), o.charts[0].series[0].data], [{ error: '#REF!' }, [4, 2, 10, 1]], 'without its sheet');
book.rewind(later);
eq([book.sheets.length, o.get('A1'), s.get('B2')], [2, 21, 10], 'the sheet is back');
book.rewind(start);
eq(s.get('B2'), 3, 'and further');

// Cells alone; what may not be torn; tables.
s.insertCells('B3:B4', 'down');
eq([s.rows('A2:C7'), o.cell('A1').formula], [[['Tea', 3, 4], ['Cake', null, 2], ['Milk', null, 10], ['Rice', 5, 1], [null, 2, null], [null, 4, null]], '=SUM(Data!B2:B7)'], 'cells moved down');
s.deleteCells('B3:B4');
eq(s.rows('B2:B5'), [[3], [5], [2], [4]], 'and up');
assert(/apart/.test(thrown(() => s.insertCells('H5', 'right'), 'half a merged range').message), 'it says why');
eq(s.merges, ['H4:I6'], 'and nothing changed');
const t = book.add('Tabled', [['a', 'b', 'c'], [1, 2, 3], [4, 5, 6]]);
t.table('A1:C3', { name: 'T', totals: { c: 'sum' } }).set('E1', '=SUM(T[b])').set('E2', '=SUM(T[c])');
t.insertRows(3).insertColumns(2);
eq([t.tables[0].range, t.tables[0].columns, t.get('B1')], ['A1:D5', ['a', 'Column1', 'b', 'c'], 'Column1'], 'a table grows');
t.deleteColumns('C');
eq([t.tables[0].columns, t.cell('E1').formula, t.get('E2')], [['a', 'Column1', 'c'], '=SUM(#REF!)', 9], 'and loses a column');
t.set('G1', '=SEQUENCE(3)').insertRows(2);
eq(t.rows('G1:G4'), [[1], [2], [3], [null]], 'a result that spills is worked out again');
t.set('J1', { formula: 'A3:A4*2', range: 'J1:J2' });
assert(/array/.test(thrown(() => t.insertRows(2), 'half an array formula').message), 'an array stays whole');

// In no cell.
eq([s.evaluate('=SUM(B2:B5)*2'), s.evaluate('B2:B3'), s.evaluate('B2+1', 'C9'), s.evaluate('ROW()', 'C9'), s.evaluate('1/0')], [28, [[3], [5]], 4, 9, { error: '#DIV/0!' }], 'worked out');
eq(s.cell('A1').value, 'item', 'and not written');
const bad = thrown(() => s.set('A9', '=SUM(1,2'), 'a formula without its end');
eq([bad.position, bad instanceof SyntaxError, s.get('A9')], [8, true, null], 'where it is wrong');
eq(thrown(() => s.evaluate('1+*2'), 'two operators').position, 2, 'and in evaluate');

// Conditional formats as they come out.
const h = book.add('Rules', [[1], [2], [3], [4], [-4]]);
h.highlight('A1:A4', { when: '>', value: 3, style: { bold: true } }).highlight('A1:A4', { scale: ['#000000', '#FFFFFF'], at: [1, 3] });
h.highlight('A1:A5', { bars: '#112233' }).highlight('A1:A4', { icons: '3Arrows' }).highlight('A1:A5', { formula: '=A1=2', style: { italic: true } });
eq([h.highlighted('A1').style, h.highlighted('A2').style, h.highlighted('A4').style], [{ fill: '#000000' }, { italic: true, fill: '#808080' }, { fill: '#FFFFFF', bold: true }], 'styles');
eq([h.highlighted('A4').bar, h.highlighted(5, 1).bar.at, h.highlighted('A4').icon, h.highlighted('A1').icon.index], [{ at: 0.5, size: 0.5, axis: 0.5, color: '#112233' }, 0, { set: '3Arrows', index: 2, count: 3 }, 0], 'bars and icons');
h.set('A1', 9);
eq([h.highlighted('A1').style.bold, h.highlighted('A1:B2').map((r) => r.map((x) => !!x)), h.highlighted('C1')], [true, [[true, false], [true, false]], null], 'after a change');

// Charts moved, here and in a file, where the comments go along.
s.moveChart(0, { at: 'M4', dx: 10, width: 300, height: 200 });
eq([s.charts[0].at, s.charts[0].dx, s.charts[0].width, s.charts[0].height], ['M4', 10, 300, 200], 'a chart moved');
const again = bro.sheet.open(book.toBytes()), d = again.sheet('Data');
eq([d.charts[0].at, d.charts[0].dx, d.charts[0].width, d.charts[0].title], ['M4', 10, 300, 'Prices'], 'and read');
d.insertRows(1, 3).insertColumns('A');
d.moveChart(0, { width: 400 });
d.name = 'New data';
const third = bro.sheet.open(again.toBytes()), n = third.sheet('New data');
eq([n.charts.length, n.charts[0].at, n.charts[0].width, n.charts[0].series[0].values, third.sheet('Other').charts[0].series[0].values, third.sheet('Other').pivots[0].source], [1, 'N7', 400, "'New data'!$C$5:$C$8", "'New data'!$D$5:$D$8", "'New data'!B4:D8"], 'a file\'s chart follows');
n.removeChart(0);
eq(bro.sheet.open(third.toBytes()).sheet('New data').charts.length, 0, 'and goes');
console.log('bro.sheet edits ok');
