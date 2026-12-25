// bro.slides: charts, builds, transitions and templates, written, read and changed.
const eq = (got, want, what) => assert(JSON.stringify(got) === JSON.stringify(want), what + ': ' + JSON.stringify(got) + ', not ' + JSON.stringify(want));
const refused = (f, pattern, what) => {
    let why = '';
    try { f(); } catch (e) { why = e.message; }
    assert(pattern.test(why), what + ': ' + why);
};
const whole = (bytes) => {
    const z = bro.zip.open(bytes), types = z.text('[Content_Types].xml');
    for (const p of z.names()) {
        if (!/\.(xml|rels)$/.test(p)) continue;
        assert(!new DOMParser().parseFromString(z.text(p), 'application/xml').querySelector('parsererror'), p + ' is well formed');
        if (p.startsWith('ppt/') && p.endsWith('.xml')) assert(types.includes('"/' + p + '"'), p + ' has a content type');
        // Whatever a part is related to is there.
        const m = /^(.*)_rels\/[^/]+\.rels$/.exec(p);
        for (const r of m ? z.text(p).matchAll(/<Relationship [^>]*Target="([^"]*)"([^>]*)/g) : []) {
            if (r[2].includes('External')) continue;
            const at = [];
            for (const step of (m[1] + r[1]).split('/')) step === '..' ? at.pop() : at.push(step);
            assert(z.has(at.join('/')), p + ' names ' + at.join('/'));
        }
    }
    return z;
};

const chart = { chart: { type: 'column', title: 'Sales', data: [['', '2024', '2025'], ['Tea', 4, 6], ['Cake', 7, 5]], labels: true }, x: 7, y: 1.8, w: 5, h: 4, size: 14, alt: 'Tea grows' };
const box = { shape: 'rect', x: 1, y: 5, w: 2, h: 1, text: 'Look', name: '!!box' };
const bytes = bro.slides.toBytes([
    {
        title: 'Plan', content: ['One', '', 'Two', 'Three'], items: [chart, box], transition: { type: 'push', direction: 'up', duration: 700, advance: 5000 },
        builds: [{ item: 'content', how: 'fade', by: 'paragraph' }, { item: chart, how: 'wipe', duration: 800 }, { item: 1, how: 'fly', start: 'with', delay: 200 }, { item: box, how: 'fade', out: true, start: 'after' }],
    },
    { title: 'Next', items: [{ ...box, x: 8 }], transition: 'move' },
    { title: 'Last', transition: 'fade' },
]);
const z = whole(bytes), xml = z.text('ppt/slides/slide1.xml');
assert(xml.indexOf('</p:clrMapOvr>') < xml.indexOf('<p:transition') && xml.indexOf('<p:transition') < xml.indexOf('<p:timing>'), 'in the order of the format');
assert(xml.includes('<p:bldGraphic') && xml.includes('build="p"'), 'the list of builds');
assert(z.text('ppt/slides/slide2.xml').includes('p159:morph') && z.text('ppt/slides/slide3.xml').includes('<p:fade/>'), 'transitions');
const inside = bro.sheet.open(z.read(z.names().find((n) => n.endsWith('.xlsx'))));
eq(inside.sheet(0).rows(), [[null, '2024', '2025'], ['Tea', 4, 6], ['Cake', 7, 5]], 'the chart\'s workbook');

const deck = bro.slides.read(bytes), [a, b] = deck.slides, made = a.items[0].chart;
eq([made.type, made.title, made.categories, made.series.map((s) => [s.name, s.values]), made.labels], ['column', 'Sales', ['Tea', 'Cake'], [['2024', [4, 7]], ['2025', [6, 5]]], true], 'the chart');
eq([a.items[0].x, a.items[0].alt, a.items[1].name], [7, 'Tea grows', '!!box'], 'its place and names');
eq(a.transition, { type: 'push', direction: 'up', duration: 700, advance: 5000 }, 'the transition');
eq([b.transition.type, deck.slides[2].transition], ['move', { type: 'fade' }], 'the others');
eq(a.builds, [
    { item: 'content', how: 'fade', start: 'click', duration: 500, by: 'paragraph' }, { item: 0, how: 'wipe', start: 'click', duration: 800 },
    { item: 1, how: 'fly', start: 'with', duration: 500, delay: 200 }, { item: 1, how: 'fade', out: true, start: 'after', duration: 500 },
], 'the builds');
eq(deck.layouts, ['Title Slide', 'Title and Content', 'Title Only', 'Blank'], 'the layouts');
assert(deck.text().includes('Sales'), 'a chart\'s title is text');

// What did not change stays, and what is done to a shape goes with it.
a.title = 'Our plan';
let next = whole(bro.slides.toBytes(deck));
eq(next.text('ppt/slides/slide1.xml').split('<p:timing>')[1], xml.split('<p:timing>')[1], 'the same builds');
a.items.pop();
next = bro.slides.read(bro.slides.toBytes(deck)).slides[0];
eq([next.builds.map((x) => x.item), next.items.length], [['content', 0], 1], 'without the box');

// Changed in place: numbers of the chart, builds, a transition taken away.
made.series[1].values[0] = 9;
a.builds = [{ item: 'title', how: 'rise' }, ...a.builds.slice(0, 2), { item: 'content', how: 'grow', paragraphs: [2, 3], out: true }];
a.items.push({ text: 'New', x: 1, y: 6 });
a.builds.push({ item: 1, how: 'appear', start: 'with' });
a.transition = undefined;
b.items[0].name = '!!other';
const out = bro.slides.toBytes(deck), zip = whole(out), read = bro.slides.read(out);
eq(zip.names().filter((n) => n.startsWith('ppt/charts/chart') && n.endsWith('.xml')).length, 1, 'the old chart is gone');
eq([read.slides[0].items[0].chart.series[1].values, read.slides[0].transition, read.slides[1].items[0].name], [[9, 5], undefined, '!!other'], 'changes');
eq(read.slides[0].builds.map((x) => [x.item, x.how, x.by || x.paragraphs || null]), [['title', 'rise', null], ['content', 'fade', 'paragraph'], [0, 'wipe', null], ['content', 'grow', [2, 3]], [1, 'appear', null]], 'the new builds');

// On another's masters.
const theirs = bro.zip.create();
for (const n of z.names()) {
    let x = /\.(xml|rels)$/.test(n) ? z.text(n) : z.read(n);
    if (n === 'ppt/theme/theme1.xml') x = x.replace('name="Office"', 'name="Theirs"');
    if (n === 'ppt/slideLayouts/slideLayout3.xml') x = x.replace('name="Title Only"', 'name="Big picture"');
    theirs.add(n, x);
}
const on = bro.slides.toBytes([{ title: 'Mine', layout: 'Big picture', items: [chart], builds: [{ item: chart, how: 'fade' }] }, ...deck.slides.slice(1, 2)], { template: theirs.finish() });
const t = whole(on), mine = bro.slides.read(on);
eq([mine.slides.map((s) => s.title), mine.slides[0].layout, mine.slides[0].builds.length, mine.slides[1].transition.type], [['Mine', 'Next'], 'Big picture', 1, 'move'], 'on a template');
assert(t.text('ppt/theme/theme1.xml').includes('Theirs') && t.names().filter((n) => /^ppt\/slides\/slide\d+\.xml$/.test(n)).length === 2, 'its theme, without its slides');

refused(() => bro.slides.toBytes([{ title: 'x', builds: [{ item: 'content', how: 'fade' }] }]), /item is/, 'a build of nothing');
refused(() => bro.slides.toBytes([{ title: 'x', builds: [{ item: 'title', how: 'spin' }] }]), /spin/, 'an unknown build');
refused(() => bro.slides.toBytes([{ title: 'x', transition: 'swirl' }]), /swirl/, 'an unknown transition');
console.log('bro.slides charts and motion ok');
