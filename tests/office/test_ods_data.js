// Charts, conditional formats and validation in .ods files, and charts in .odp files.
const eq = (got, want, what) => assert(JSON.stringify(got) === JSON.stringify(want), what + ': ' + JSON.stringify(got) + ', not ' + JSON.stringify(want));

const book = bro.sheet.create();
const s = book.add('My data', [['item', '2024', '2025'], ['Tea', 3, 4], ['Cake', 5, 2], ['Milk', 2, 10]]);
s.chart({ type: 'bar', data: 'A1:C4', at: 'E2', title: 'Sales', stacked: true, y: { title: 'Pieces', min: 0, max: 20 }, width: 400, height: 300 });
s.chart({ type: 'line', data: [['', 'a'], ['x', 1], ['y', null], ['z', 3]], at: 'E20', markers: true, legend: 'bottom', labels: true });
s.chart({ type: 'scatter', series: [{ name: 'pairs', values: [4, 5, 6], categories: [1, 2, 4], color: '#112233' }], lines: true, at: 'N2' });
s.highlight('B2:B4', { when: '>', value: 4, style: { bold: true, fill: '#FFEEDD', color: '#AA0000' } }).highlight('B2:C4', { when: 'between', value: [1, '=$B$2'] });
s.highlight('A2:A4', { when: 'begins', value: 'T "x", y' }).highlight('A2:A4', { formula: '=AND($B2>$C2,$B2<>7)' }).highlight('A2:A4', { when: 'blank' });
s.highlight('C2:C4', { scale: ['#FF0000', '#FFFFFF', '#00FF00'], at: ['min', '50p', 9] }).highlight('B2:B4', { bars: '#638EC6' }).highlight('C2:C4', { icons: '3Arrows' });
s.highlight('B2:B4', { top: 2 }).highlight('B2:B4', { average: 'below' }).highlight('B2:B4', { when: 'duplicate' }).highlight('B2:B4', { date: 'last7Days' });
s.validate('A2:A500', { list: ['Tea', 'Cake'], message: 'Tea or Cake', title: 'Kind' }).validate('B2:B4', { type: 'whole', min: 1, max: 99, blank: false, severity: 'warning' });
s.validate('C2:C4', { list: "'My data'!$A$2:$A$4", dropdown: false }).validate('D2:D4', { formula: '=LEN(D2)>LEN($A2)', prompt: 'Longer' }).validate('E1:F2', { type: 'textLength', when: '<>', value: 5 });
s.validate('G1', { type: 'date', min: new Date(Date.UTC(2024, 0, 1)) });

const ods = book.toBytes({ format: 'ods' }), z = bro.zip.open(ods);
for (const n of z.names()) if (n.endsWith('.xml')) assert(!new DOMParser().parseFromString(z.text(n), 'application/xml').querySelector('parsererror'), n + ' is well formed');
assert(z.has('Object 1/content.xml') && z.text('META-INF/manifest.xml').includes('opendocument.chart'), 'charts are objects of the file');
assert(z.text('content.xml').includes('formula-is(AND([.$B2]&gt;[.$C2];[.$B2]&lt;&gt;7))'), 'a rule in OpenFormula');

const plain = (sheet) => sheet.highlights.map(({ style, ...x }) => x);
for (const b of [bro.sheet.open(ods), bro.sheet.open(bro.sheet.open(ods).toBytes({ format: 'ods' })), bro.sheet.open(bro.sheet.open(ods).toBytes())]) {
    const a = b.sheet(0), [bar, line, pairs] = a.charts;
    eq(a.rows('A1:C4'), s.rows('A1:C4'), 'the cells');
    eq([a.charts.length, bar.type, bar.title, bar.at, Math.round(bar.width), bar.stacked, bar.y], [3, 'bar', 'Sales', 'E2', 400, true, { title: 'Pieces', min: 0, max: 20 }], 'a chart');
    eq(bar.series.map((x) => [x.name, x.values, x.categories, x.data]), [['2024', "'My data'!$B$2:$B$4", "'My data'!$A$2:$A$4", [3, 5, 2]], ['2025', "'My data'!$C$2:$C$4", "'My data'!$A$2:$A$4", [4, 2, 10]]], 'its ranges');
    eq([line.type, line.legend, line.series[0].name, line.series[0].data, line.series[0].labels], ['line', 'bottom', 'a', [1, null, 3], ['x', 'y', 'z']], 'one of values');
    eq([pairs.type, pairs.series[0].name, pairs.series[0].data, pairs.series[0].labels, pairs.series[0].color], ['scatter', 'pairs', [4, 5, 6], [1, 2, 4], '#112233'], 'pairs');
    eq(plain(a), plain(s), 'conditional formats');
    eq(a.highlights[0].style, { bold: true, color: '#AA0000', fill: '#FFEEDD' }, 'and their looks');
    eq(a.validations, s.validations, 'validation');
}

const deck = bro.slides.read(bro.slides.toBytes([{ title: 'Chart', items: [{ chart: { type: 'pie', title: 'Parts', data: [['', 'n'], ['a', 1], ['b', 3]], labels: 'percent' }, x: 1, y: 2, w: 6, h: 4, alt: 'parts' }] }], { format: 'odp' }));
const [item] = deck.slides[0].items;
eq([item.x, item.y, item.w, item.h, item.alt], [1, 2, 6, 4, 'parts'], 'its place on a slide');
eq([item.chart.type, item.chart.title, item.chart.categories, item.chart.series[0].values, item.chart.series[0].name, item.chart.labels], ['pie', 'Parts', ['a', 'b'], [1, 3], 'n', 'percent'], 'a chart on a slide');
console.log('charts and rules in OpenDocument files ok');
