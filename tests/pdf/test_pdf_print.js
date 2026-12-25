// bro.pdf.print (docs/pdf-api.js): pages cut by the page's CSS, their text, margin
// boxes, repeated table heads, links, bookmarks and vectors, read back with
// bro.pdf.open; the same bytes twice; and the screen as it was.

const style = document.createElement('style');
style.textContent = `
    body { width: auto; height: auto; font: 16px/20px sans-serif; }
    td, th { padding: 0; }
    @media print { .screen { display: none; } }
    @page { size: 5in 4in; margin: 48px; @bottom-center { content: "Page " counter(page) " of " counter(pages); } }
    @page :first { @top-left { content: "Only here"; } }
`;
document.head.appendChild(style);

const name = (i) => `row-${String(i).padStart(2, '0')}`;
const rows = Array.from({ length: 40 }, (_, i) => `<tr><td>${name(i)}</td></tr>`).join('');
document.getElementById('root').innerHTML = `
    <p class="screen">On the screen</p>
    <h1>First part</h1>
    <p>Text in ελληνικά, <a href="https://example.com/a">outside</a> and <a href="#second">within</a>.</p>
    <canvas id="drawn" width="100" height="40"></canvas>
    <h2 id="second" style="break-before: page">Second part</h2>
    <table><thead><tr><th>Header cell</th></tr></thead><tbody>${rows}</tbody></table>`;
const g = document.getElementById('drawn').getContext('2d');
g.fillStyle = '#f00';
g.beginPath();
g.arc(50, 20, 18, 0, Math.PI * 2);
g.fill();
flush();

const places = () => JSON.stringify(['.screen', 'h1', '#second', 'table'].map((s) => document.querySelector(s).getBoundingClientRect()));
const before = places();
const bytes = bro.pdf.print();
assert(places() === before, 'the screen is as it was');
assert(!matchMedia('print').matches, 'and is a screen again');

// ── The file ──
const again = bro.pdf.print(document);
assert(bytes.length === again.length && bytes.every((b, i) => b === again[i]), 'printed twice, it is the same');
let raw = '';
for (let i = 0; i < bytes.length; i += 4096) raw += String.fromCharCode(...bytes.subarray(i, i + 4096));
assert(raw.startsWith('%PDF-1.7') && raw.endsWith('%%EOF\n'), 'a PDF');
assert(/\/FontFile[23]/.test(raw), 'its fonts are in it');
assert(!raw.includes('/Subtype /Image'), 'the canvas is no picture');
assert(!raw.includes('/CreationDate'), 'it does not say when it was made');

// ── Its pages ──
const doc = bro.pdf.open(bytes);
const texts = Array.from({ length: doc.pageCount }, (_, i) => doc.page(i + 1).text());
assert(doc.problems.length === 0, JSON.stringify(doc.problems));
assert(doc.pageCount >= 4 && doc.pageCount <= 7, `${doc.pageCount} pages`);
assert(doc.page(1).width === 360 && doc.page(1).height === 288, 'the size @page gives');
for (const want of ['First part', 'ελληνικά', 'Only here']) assert(texts[0].includes(want), `${want}: ${JSON.stringify(texts[0])}`);
assert(!texts[0].includes('On the screen') && !texts[0].includes('Second part'), JSON.stringify(texts[0]));
texts.forEach((t, i) => {
    assert(t.includes(`Page ${i + 1} of ${doc.pageCount}`), 'numbered: ' + JSON.stringify(t));
    if (i > 0) assert(t.includes('Header cell') && !t.includes('Only here'), `page ${i + 1}: ${JSON.stringify(t)}`);
});
assert(texts[1].includes('Second part'), 'the break: ' + JSON.stringify(texts[1]));
const all = texts.join('\n');
for (let i = 0; i < 40; i++) assert(all.split(name(i)).length === 2, `${name(i)} is there once`);

// ── Marks ──
const links = doc.page(1).links();
assert(links.some((l) => l.url === 'https://example.com/a') && links.some((l) => l.page === 2), JSON.stringify(links));
assert(doc.outline.map((o) => `${o.title}@${o.page}`).join() === 'First part@1,Second part@2', JSON.stringify(doc.outline));

// ── The canvas is drawn ──
const seen = doc.page(1).render();
let red = 0;
for (let i = 0; i < seen.data.length; i += 4) if (seen.data[i] > 200 && seen.data[i + 1] < 50 && seen.data[i + 2] < 50) red++;
assert(red > 400 && red < 700, `a disc of 13.5 points: ${red} pixels`);

// ── One element, and options over the page's CSS ──
{
    const one = bro.pdf.open(bro.pdf.print(document.querySelector('table'), { size: 'A4 landscape', margins: 24, author: 'Someone' }));
    assert(Math.round(one.page(1).width) === 842 && Math.round(one.page(1).height) === 595, `${one.page(1).width} x ${one.page(1).height}`);
    assert(one.info.Title === 'Test App' && one.info.Author === 'Someone', JSON.stringify(one.info));
    const text = one.text();
    assert(text.includes(name(0)) && text.includes(name(39)) && !text.includes('part'), JSON.stringify(text));
}
for (const bad of [{ size: 'nonsense' }, { dpi: 5 }, { margins: '1 2 x' }]) {
    let error = null;
    try { bro.pdf.print(document, bad); } catch (e) { error = e; }
    assert(error instanceof TypeError, JSON.stringify(bad));
}
