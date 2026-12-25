// bro.sheet: conditional formats, validation, charts and pivots as data; how
// values came to be, what looks wrong, and circles.
const eq = (got, want, what) => assert(JSON.stringify(got) === JSON.stringify(want), what + ': ' + JSON.stringify(got) + ', not ' + JSON.stringify(want));
const refused = (f, what) => {
    let threw = false;
    try { f(); } catch { threw = true; }
    assert(threw, what + ' is refused');
};

const book = bro.sheet.create();
const s = book.add('Data', [
    ['region', 'product', 'sales'],
    ['East', 'Tea', 4], ['West', 'Tea', 3], ['East', 'Cake', 5], ['East', 'Tea', 2],
]);
s.highlight('C2:C5', { when: 'between', value: [3, 4], style: { bold: true, fill: '#FFEB9C' } })
    .highlight('C2:C5', { scale: ['#FF0000', '#00FF00'] })
    .highlight('A2:A5', { when: 'contains', value: 'as' })
    .highlight('C2:C5', { icons: '3Arrows' })
    .highlight('C2:C5', { top: 2 })
    .highlight('A2:C5', { formula: '=$C2>4', stop: true });
s.validate('B2:B9', { list: ['Tea', 'Cake'], message: 'one of the two' })
    .validate('C2:C9', { type: 'whole', min: 1, max: 9, severity: 'warning' })
    .validate('D2:D9', { type: 'date', when: '>', value: new Date(Date.UTC(2024, 0, 1)) });
s.chart({ type: 'bar', data: [['', '2023', '2024'], ['Tea', 1, 2], ['Cake', 3, null]], title: 'Typed', at: 'F2' });
s.chart({ type: 'line', series: [{ name: 'Sales', values: 'C2:C5', categories: 'B2:B5', color: '#112233' }], at: 'F20' });
const p = book.add('Pivot');
p.pivot('A3', { source: 'Data!A1:C5', rows: 'region', columns: 'product', values: 'sales', name: 'Totals' });
eq(p.rows('A3:D7'), [['Sum of sales', 'Column Labels', null, null], ['Row Labels', 'Cake', 'Tea', 'Grand Total'], ['East', 5, 6, 11], ['West', null, 3, 3], ['Grand Total', 5, 9, 14]], 'the pivot');
const q = book.add('Shares');
q.pivot('A1', { source: 'Data!A1:C5', rows: ['region'], filters: [{ field: 'product', value: 'Tea' }], values: [{ field: 'sales', as: 'average', name: 'Mean' }, { field: 'sales', show: 'percentOfTotal', name: 'Share' }] });
eq(q.rows('A1:C6'), [['product', 'Tea', null], [null, null, null], ['Row Labels', 'Mean', 'Share'], ['East', 3, 6 / 9], ['West', 3, 3 / 9], ['Grand Total', 3, 1]], 'a filter and two values');
refused(() => p.pivot('H1', { source: 'Data!A1:C5', rows: 'nothing', values: 'sales' }), 'a field that is not there');
refused(() => s.highlight('A1', { when: 'odd' }), 'a rule that is not one');

const bytes = book.toBytes(), parts = bro.zip.open(bytes);
for (const n of parts.names()) if (/\.(xml|rels)$/.test(n)) assert(!new DOMParser().parseFromString(parts.text(n), 'application/xml').querySelector('parsererror'), n + ' is well formed');
for (const n of ['xl/pivotCache/pivotCacheDefinition1.xml', 'xl/pivotCache/pivotCacheRecords1.xml', 'xl/pivotTables/pivotTable1.xml', 'xl/pivotTables/pivotTable2.xml']) assert(parts.has(n), 'part ' + n);
for (const b of [bro.sheet.open(bytes), bro.sheet.open(bro.sheet.open(bytes).toBytes())]) {
    const a = b.sheet('Data'), h = a.highlights, v = a.validations;
    eq(h.map((r) => r.ref), ['C2:C5', 'C2:C5', 'A2:A5', 'C2:C5', 'C2:C5', 'A2:C5'], 'rules');
    eq([h[0].when, h[0].value, h[0].style], ['between', [3, 4], { bold: true, fill: '#FFEB9C' }], 'a comparison');
    eq([h[1].scale, h[2].when, h[2].value, h[3].icons, h[4].top, h[5].formula, h[5].stop], [['#FF0000', '#00FF00'], 'contains', 'as', '3Arrows', 2, '=$C2>4', true], 'the others');
    eq([v[0].list, v[0].message, v[1].type, v[1].min, v[1].max, v[1].severity], [['Tea', 'Cake'], 'one of the two', 'whole', 1, 9, 'warning'], 'validations');
    eq([v[2].when, v[2].value.toISOString()], ['>', '2024-01-01T00:00:00.000Z'], 'a date');
    const [one, two] = a.charts;
    eq([one.type, one.title, one.at, one.series.map((x) => [x.name, x.data, x.labels])], ['bar', 'Typed', 'F2', [['2023', [1, 3], ['Tea', 'Cake']], ['2024', [2, null], ['Tea', 'Cake']]]], 'a chart of values');
    eq([two.type, two.series[0].name, two.series[0].data, two.series[0].color], ['line', 'Sales', [4, 3, 5, 2], '#112233'], 'a chart of cells');
    const [pivot] = b.sheet('Pivot').pivots, [shares] = b.sheet('Shares').pivots;
    eq([pivot.name, pivot.range, pivot.source, pivot.rows, pivot.columns, pivot.values[0].field, pivot.values[0].as], ['Totals', 'A3:D7', 'Data!A1:C5', ['region'], ['product'], 'sales', 'sum'], 'the pivot read');
    eq([shares.filters, shares.values.map((x) => [x.name, x.as, x.show || null])], [[{ field: 'product', value: 'Tea' }], [['Mean', 'average', null], ['Share', 'sum', 'percentOfTotal']]], 'the other');
}
s.set('C2', 10);
book.refreshPivots();
eq(p.get('D7'), 20, 'worked out again');
s.clearHighlights('A2:A5').clearValidations('B2');
eq([s.highlights.length, s.validations.length], [4, 2], 'cleared where they touch');

// How a value came to be; what looks wrong.
const c = bro.sheet.create(), a = c.add('One', [[1, 2], [3, 4], [5, 6], [7, 8]]);
for (let r = 1; r <= 4; r++) a.set('C' + r, '=A' + r + '*B' + r);
a.set('C3', '=A3*2').set('E1', '=IF(SUM(C1:C2)>10,Z9+1,0)').set('F1', { text: '12' });
const why = a.explain('E1');
eq([why.at, why.value], ['One!E1', 1], 'explained: ' + JSON.stringify(why));
assert(why.steps.length > 0 && JSON.stringify(why).includes('empty'), 'its steps say that a cell is empty');
const kinds = c.check().map((f) => f.kind + ' ' + f.range);
for (const k of ['pattern C3', 'text F1', 'empty E1']) assert(kinds.includes(k), 'found ' + k + ' in ' + kinds.join(', '));

// Sheets through each other, tables, and only what changed.
const b1 = c.add('Two', [[10]]), b2 = c.add('Three', [[20]]);
a.set('H1', '=SUM(One:Three!A1)');
eq(a.get('H1'), 31, 'through three sheets');
b2.set('A1', 30);
const report = c.calculate();
eq([a.get('H1'), report.worked], [41, 1], 'one formula worked');
b1.set('C1', '=C2/2+1').set('C2', '=C1');
assert(c.calculate().circular.length > 0, 'a circle is named');
c.iterate = { iterations: 100, change: 1e-9 };
c.calculate({ all: true });
assert(Math.abs(b1.get('C1') - 2) < 1e-6, 'and goes round to 2: ' + b1.get('C1'));
console.log('bro.sheet data ok');
