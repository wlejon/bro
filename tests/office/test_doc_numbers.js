// bro.doc: headings numbered by the document, listings, its language, and charts.
const eq = (got, want, what) => assert(JSON.stringify(got) === JSON.stringify(want), what + ': ' + JSON.stringify(got) + ', not ' + JSON.stringify(want));
const parts = (bytes) => {
    const z = bro.zip.open(bytes);
    for (const p of z.names()) if (/\.(xml|rels)$/.test(p)) assert(!new DOMParser().parseFromString(z.text(p), 'application/xml').querySelector('parsererror'), p + ' is well formed');
    return z;
};
const heading = (level, text, more) => ({ type: 'heading', level, text, ...more });

// ---- numbers ----
const blocks = [
    { type: 'toc', levels: 2 }, heading(1, 'Preface', { numbered: false }), heading(1, 'One'), heading(2, 'Part', { id: 'part' }), heading(2, 'Next'), heading(1, 'Two'), heading(2, 'Last'),
    { type: 'paragraph', runs: ['See ', { ref: 'part', show: 'number' }] },
];
const bytes = bro.doc.toBytes(blocks, { numbering: [{ text: 'Chapter %1', format: 'I' }, { text: '%1.%2', legal: true }], language: 'en-GB' });
let z = parts(bytes);
const lists = z.text('word/numbering.xml'), styles = z.text('word/styles.xml');
assert(/w:multiLevelType w:val="multilevel"/.test(lists) && /<w:numFmt w:val="upperRoman"\/><w:pStyle w:val="Heading1"\/>/.test(lists) && /<w:isLgl\/><w:lvlText w:val="%1.%2"\/>/.test(lists), 'one list, tied to the styles');
assert(/w:styleId="Heading2"[\s\S]*?<w:numPr><w:ilvl w:val="1"\/><w:numId w:val="\d+"\/><\/w:numPr>/.test(styles) && /<w:lang w:val="en-GB"\/>/.test(styles), 'and the styles to it');
assert(/<w:numId w:val="0"\/>/.test(z.text('word/document.xml')) && !/Chapter I[^<]*One/.test(z.text('word/document.xml')), 'numbers are not text');

const d = bro.doc.read(bytes);
eq(d.numbering, [{ text: 'Chapter %1', format: 'I' }, { text: '%1.%2', legal: true }], 'the numbering is read');
eq(d.language, 'en-GB', 'and the language');
eq(d.blocks.filter((b) => b.type === 'heading').map((b) => [b.level, b.runs[0].text, b.numbered]), [[1, 'Preface', false], [1, 'One', undefined], [2, 'Part', undefined], [2, 'Next', undefined], [1, 'Two', undefined], [2, 'Last', undefined]], 'the headings');
const lines = d.text().split('\n');
for (const s of ['Preface', 'Chapter I One', '1.1 Part', '1.2 Next', 'Chapter II Two', '2.1 Last', 'See 1.1']) assert(lines.includes(s), 'the text has ' + s + ': ' + d.text());
assert(d.html().includes('>1.2 Next</h2>') && bro.doc.toMarkdown(d).includes('## 1.2 Next'), 'as HTML and Markdown');

// Written into its own file: as it is, with other numbers, and with none.
d.blocks.push(heading(1, 'Three'));
eq(bro.doc.read(bro.doc.toBytes(d)).numbering, d.numbering, 'the numbering stays');
assert(bro.doc.read(bro.doc.toBytes(d)).text().endsWith('Chapter III Three'), 'a new heading goes on');
d.numbering = true;
d.language = 'fr-FR';
let again = bro.doc.toBytes(d);
z = parts(again);
eq([bro.doc.read(again).numbering.slice(0, 3), bro.doc.read(again).language], [['%1', '%1.%2', '%1.%2.%3'], 'fr-FR'], 'other numbers and another language');
eq((z.text('word/styles.xml').match(/<w:style [^>]*w:styleId="Heading1"[\s\S]*?<\/w:style>/)[0].match(/<w:numPr>/g) || []).length, 1, 'a style is in one list');
delete d.numbering;
again = bro.doc.read(bro.doc.toBytes(d));
eq([again.numbering, again.text().includes('Chapter')], [undefined, true], 'no numbers; the contents are the text they were');

// Headings that say themselves what list they are in.
const direct = bro.zip.create(), plain = bro.zip.open(bro.doc.toBytes([heading(1, 'A'), heading(1, 'B'), { type: 'list', ordered: true, items: ['x'] }]));
const num = /<w:numId w:val="(\d+)"/.exec(plain.text('word/document.xml'))[1];
for (const n of plain.names()) direct.add(n, n === 'word/document.xml' ? plain.text(n).replace(/<w:pStyle w:val="Heading1"\/>/g, '$&<w:numPr><w:ilvl w:val="0"/><w:numId w:val="' + num + '"/></w:numPr>') : plain.text(n));
const own = bro.doc.read(direct.finish());
eq([own.numbering, own.text().split('\n')[1]], [['%1.'], '2. B'], 'numbers of the headings themselves');
own.blocks.splice(2, 0, heading(1, 'C'));
assert(bro.doc.read(bro.doc.toBytes(own)).text().includes('3. C'), 'and of a new one');

// ---- listings ----
const listed = bro.doc.read(bro.doc.toBytes([
    { type: 'toc', levels: 2 }, { type: 'figures' }, { type: 'figures', label: 'Table' }, heading(1, 'H1'), heading(2, 'H2'), { type: 'caption', text: 'a' }, { type: 'caption', text: 'b' }, { type: 'caption', label: 'Table', text: 'c' },
    { type: 'paragraph', runs: ['Tea', { instr: 'XE "Tea"', text: '' }] }, { type: 'paragraph', listing: { kind: 'index' }, text: 'Cake, 1' }, { type: 'paragraph', listing: { kind: 'index' }, text: 'Tea, 1' }, { type: 'paragraph', text: 'After' },
]));
const kinds = (doc) => doc.blocks.filter((b) => b.listing).map((b) => [b.listing.kind, b.listing.levels || b.listing.label]);
const all = [['contents', 2], ['contents', 2], ['figures', 'Figure'], ['figures', 'Figure'], ['tables', 'Table'], ['index', undefined], ['index', undefined]];
eq(kinds(listed), all, 'the kinds of the listings');
eq(listed.blocks[listed.blocks.length - 1].listing, undefined, 'what comes after is in none');
const fresh = bro.doc.toBytes(listed.blocks.map((b) => ({ ...b })));
eq((parts(fresh).text('word/document.xml').match(/<w:instrText[^>]*> (TOC|INDEX) /g) || []).length, 4, 'fields again in a new file');
eq(kinds(bro.doc.read(fresh)), all, 'of the same kinds');

// ---- charts ----
const chart = { type: 'column', title: 'Sales', data: [['', '2025', '2026'], ['Tea', 4, 5], ['Cake', 7, 6]] };
const drawn = bro.doc.toBytes([{ type: 'chart', chart, width: 400, height: 240, alt: 'Sales by year' }, { type: 'paragraph', runs: ['Inline ', { chart: { type: 'pie', categories: ['a', 'b'], series: [{ name: 's', values: [1, 2] }] }, width: 200, height: 200 }] }]);
z = parts(drawn);
for (const p of ['word/charts/chart1.xml', 'word/charts/chart2.xml', 'word/charts/_rels/chart1.xml.rels', 'word/embeddings/Microsoft_Excel_Sheet1.xlsx']) assert(z.has(p), 'part ' + p);
assert(/PartName="\/word\/charts\/chart1.xml" ContentType="[^"]*drawingml.chart\+xml"/.test(z.text('[Content_Types].xml')) && /<c:externalData r:id="rId1">/.test(z.text('word/charts/chart1.xml')), 'a chart part with its workbook');
eq(bro.sheet.open(z.read('word/embeddings/Microsoft_Excel_Sheet1.xlsx')).sheet(0).rows()[1], ['Tea', 4, 5], 'whose cells are the numbers');
const c = bro.doc.read(drawn), one = c.blocks[0].runs[0];
eq([one.width, one.height, one.alt, one.chart.type, one.chart.title, one.chart.categories, one.chart.series.map((s) => [s.name, s.values])], [400, 240, 'Sales by year', 'column', 'Sales', ['Tea', 'Cake'], [['2025', [4, 7]], ['2026', [5, 6]]]], 'a chart is read');
eq(c.blocks[1].runs.map((r) => r.text || r.chart.type), ['Inline ', 'pie'], 'and one in a line');
one.chart.series[0].values[0] = 9;
const redrawn = bro.doc.read(bro.doc.toBytes(c));
eq([redrawn.blocks[0].runs[0].chart.series[0].values, redrawn.blocks[1].runs[1].chart.series[0].values], [[9, 7], [1, 2]], 'changed, and as it was');
assert(/<td[^>]*>Cake<\/td>/.test(c.html()) && c.text().includes('Tea\t9\t5'), 'a table where there are no charts');
const odt = bro.doc.read(bro.doc.toBytes(c, { format: 'odt', language: 'de-DE' })), there = odt.blocks[0].runs[0];
eq([there.chart.type, there.chart.series.map((s) => s.values), odt.language], ['column', [[9, 7], [5, 6]], 'de-DE'], 'a chart in an .odt');
console.log('bro.doc numbers, listings and charts ok');
