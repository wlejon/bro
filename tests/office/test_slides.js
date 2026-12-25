// bro.slides: a presentation written and read back.
const eq = (got, want, what) => assert(JSON.stringify(got) === JSON.stringify(want), what + ': ' + JSON.stringify(got) + ', not ' + JSON.stringify(want));
const PNG = 'data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==';

const bytes = bro.slides.toBytes([
    { title: 'Our & year', subtitle: 'In slides', notes: 'Say hello.\nThen go on.' },
    { title: 'Points', content: ['One', { text: 'inner', level: 1 }, ['Two ', { text: 'bold', bold: true, color: 'red' }]], background: '#EEF4FF' },
    { items: [
        { text: 'Free text', x: 1, y: 1, w: 4, h: 0.5, size: 24, align: 'center' },
        { image: PNG, x: 6, y: 1, w: 2, h: 2, alt: 'dot' },
        { shape: 'roundRect', x: 1, y: 3, w: 3, h: 1, fill: '#70AD47', text: 'Up' },
        { x: 5, y: 5, x2: 3, y2: 6, color: '#404040', width: 2, end: true },
        { table: [['Item', 'Count'], [{ text: 'Tea', colspan: 2 }], ['Cake', 4]], x: 1, y: 4.5, w: 5 },
    ], hidden: true },
], { properties: { title: 'Deck' } });

const z = bro.zip.open(bytes);
assert(z.names()[0] === '[Content_Types].xml', 'content types come first');
for (const p of ['ppt/presentation.xml', 'ppt/slideMasters/slideMaster1.xml', 'ppt/slideLayouts/slideLayout4.xml', 'ppt/theme/theme2.xml', 'ppt/slides/slide3.xml', 'ppt/notesSlides/notesSlide1.xml', 'ppt/media/image1.png']) assert(z.has(p), 'part ' + p);
const types = z.text('[Content_Types].xml');
for (const p of z.names()) {
    if (!/\.(xml|rels)$/.test(p)) continue;
    assert(!new DOMParser().parseFromString(z.text(p), 'application/xml').querySelector('parsererror'), p + ' is well formed');
    if (p.startsWith('ppt/') && p.endsWith('.xml')) assert(types.includes('"/' + p + '"'), p + ' has a content type');
}

for (const deck of [bro.slides.read(bytes), bro.slides.read(bro.slides.toBytes(bro.slides.read(bytes)))]) {
    const [a, b, c] = deck.slides;
    eq([deck.slides.length, deck.size, deck.properties.title], [3, [13.333, 7.5], 'Deck'], 'the deck');
    eq([a.title, a.subtitle, a.notes, a.layout], ['Our & year', 'In slides', 'Say hello.\nThen go on.', 'Title Slide'], 'title slide');
    eq(b.content, [{ runs: [{ text: 'One' }] }, { runs: [{ text: 'inner' }], level: 1 }, { runs: [{ text: 'Two ' }, { text: 'bold', bold: true, color: '#FF0000' }] }], 'content');
    eq([b.background, c.hidden, c.items.length], ['#EEF4FF', true, 5], 'background and items');
    const [text, image, shape, line, table] = c.items;
    eq([text.x, text.w, text.text[0].runs[0].text, text.text[0].align, text.shape], [1, 4, 'Free text', 'center', undefined], 'text');
    eq([image.x, image.w, image.alt, image.image[1]], [6, 2, 'dot', 0x50], 'picture');
    eq([shape.shape, shape.fill, shape.text[0].runs[0].text], ['roundRect', '#70AD47', 'Up'], 'shape');
    eq([line.x, line.y, line.x2, line.y2, line.width, line.end], [5, 5, 3, 6, 2, true], 'line');
    eq([table.table[0].map((x) => x.text), table.table[1][0].colspan, table.table[2][1].text], [['Item', 'Count'], 2, '4'], 'table');
}

// How a title and a table's cells look, and that neither is lost when words are changed.
{
    const look = (t) => ['color', 'size', 'bold', 'align', 'valign'].map((k) => t[k]);
    const own = bro.slides.read(bro.slides.toBytes([{ title: { text: 'Small', size: 24, x: 1, y: 0.5, w: 8, h: 0.5 }, items: [{ table: [['h', 'i'], [{ text: 'wide', colspan: 2, color: '#112233', size: 20, bold: true, align: 'right', valign: 'bottom' }]], x: 1, y: 2, w: 4 }] }]));
    const [s] = own.slides, { title } = s.frames, cells = s.items[0].table;
    eq([s.title, title.text[0].runs[0].size, title.x, title.w, Object.keys(s).includes('frames')], ['Small', 24, 1, 8, false], 'the title as a shape');
    eq([look(cells[1][0]), look(cells[0][0])], [['#112233', 20, true, 'right', 'bottom'], ['#FFFFFF', 14, true, undefined, 'middle']], 'the look of cells');
    // Where a text stands in its box: a title's, and an item's.
    const stands = bro.slides.toBytes([{ title: { text: 'Low', x: 1, y: 1, w: 8, h: 2, valign: 'bottom', padding: 0 }, items: [{ text: 'mid', x: 1, y: 4, w: 4, h: 2, valign: 'middle' }, { text: 'up', x: 6, y: 4, w: 4, h: 2 }] }, { title: 'As the layout has it' }]), back = bro.slides.read(stands).slides;
    eq([back[0].frames.title.valign, back[0].items.map((i) => i.valign), back[1].frames.title.valign], ['bottom', ['middle', undefined], undefined], 'where a text stands');
    eq(/<a:bodyPr lIns="0" tIns="0" rIns="0" bIns="0" anchor="b">/.test(bro.zip.open(stands).text('ppt/slides/slide1.xml')), true, "a title's padding");
    cells[1][0].text = 'other';
    const [t] = bro.slides.read(bro.slides.toBytes(own)).slides;
    eq([t.items[0].table[1][0].text, look(t.items[0].table[1][0]), t.frames.title.text[0].runs[0].size], ['other', look(cells[1][0]), 24], 'after a change');
}

// A file with things the slides do not say keeps them when it is written again.
const patched = bro.zip.create();
for (const n of z.names()) {
    let x = /\.(xml|rels)$/.test(n) ? z.text(n) : z.read(n);
    if (n === 'ppt/slides/slide2.xml') x = x.replace('</p:cSld><p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr>', '</p:cSld><p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr><p:transition><p:fade/></p:transition>');
    if (n === 'ppt/slides/slide3.xml') x = x.replace('</p:spTree>', '<p:sp><p:nvSpPr><p:cNvPr id="40" name="Theirs"/><p:cNvSpPr/><p:nvPr/></p:nvSpPr><p:spPr/></p:sp></p:spTree>');
    if (n === 'ppt/theme/theme1.xml') x = x.replace('name="Office"', 'name="Theirs"');
    patched.add(n, x);
}
const deck = bro.slides.read(patched.finish());
let same = bro.zip.open(bro.slides.toBytes(deck));
assert(same.text('ppt/slides/slide2.xml').includes('p:transition') && same.text('ppt/theme/theme1.xml').includes('Theirs'), 'all is kept');
const [one, two, three] = deck.slides;
two.title = 'New points';
two.content[1].runs[0].text = 'changed';
three.items[4].table.push(['Bread', 5]);
three.items[2].x = 2;
three.items.splice(3, 1);
one.notes = 'Say more.';
deck.slides = [two, three, one, { ...two, title: 'A copy' }, { title: 'New', content: ['x'], notes: 'n' }];
const changed = bro.slides.toBytes(deck);
const c = bro.zip.open(changed);
for (const p of c.names()) if (/\.(xml|rels)$/.test(p)) assert(!new DOMParser().parseFromString(c.text(p), 'application/xml').querySelector('parsererror'), p + ' is well formed');
assert(c.text('ppt/slides/slide2.xml').includes('p:transition') && c.text('ppt/slides/slide3.xml').includes('name="Theirs"'), 'changed slides keep the rest');
const now = bro.slides.read(changed).slides;
eq(now.map((s) => s.title), ['New points', undefined, 'Our & year', 'A copy', 'New'], 'the order');
eq([now[0].content[1].runs, now[0].content[2].runs[1].bold, now[3].content.length], [[{ text: 'changed' }], true, 3], 'text');
eq([now[1].items.length, now[1].items[2].x, now[1].items[2].fill, now[1].items[3].table.map((r) => r.map((x) => x.text))], [4, 2, '#70AD47', [['Item', 'Count'], ['Tea'], ['Cake', '4'], ['Bread', '5']]], 'items');
eq([now[2].notes, now[4].notes, now[4].layout], ['Say more.', 'n', 'Title and Content'], 'notes and layouts');
eq(bro.slides.read(bro.slides.toBytes({ ...deck, slides: [one] })).slides.length, 1, 'slides taken out');

assert(bro.slides.read(bytes).text().includes('Free text'), 'all text');
console.log('bro.slides ok');
