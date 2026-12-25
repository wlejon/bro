// bro.pdf.print (docs/pdf-api.js): running heads, footnotes, leaders, page numbers
// of what links lead to, page counters and bookmarks by the page's CSS, read back
// with bro.pdf.open; and nothing of them on the screen.

const style = document.createElement('style');
style.textContent = `
    body { width: auto; height: auto; font: 16px/20px sans-serif; }
    h1, p { margin: 0; font-size: 16px; }
    @page { size: 5in 4in; margin: 48px;
        @top-left { content: string(chapter); }
        @top-right { content: element(head); }
        @bottom-center { content: "Leaf " counter(page) " of " counter(pages); } }
    h1 { string-set: chapter "Ch. " content(); break-before: page; }
    .head { position: running(head); text-align: right; }
    .note { float: footnote; }
    .toc a::after { content: leader('.') target-counter(attr(href), page); }
    #two { counter-reset: page 10; bookmark-label: "Renamed"; }
    .marked { bookmark-level: 2; }
`;
document.head.appendChild(style);
document.getElementById('root').innerHTML = `
    <div class="head">Running along</div>
    <p class="toc"><a href="#one">Alpha</a></p>
    <p class="toc"><a href="#two">Beta</a></p>
    <h1 id="one">Alpha part</h1>
    <p>Before the call<span class="note">The note itself</span> after it.</p>
    <p class="marked">A marked line</p>
    <h1 id="two">Beta part</h1>
    <p>The end<span class="note">Another note</span></p>`;
flush();

const places = () => JSON.stringify([...document.querySelectorAll('#root *')].map((e) => e.getBoundingClientRect()));
const before = places();
const bytes = bro.pdf.print();
assert(places() === before, 'the screen is as it was');
const again = bro.pdf.print();
assert(bytes.length === again.length && bytes.every((b, i) => b === again[i]), 'printed twice, it is the same');

const doc = bro.pdf.open(bytes);
assert(doc.problems.length === 0, JSON.stringify(doc.problems));
assert(doc.pageCount === 3, `${doc.pageCount} pages`);
const texts = [1, 2, 3].map((n) => doc.page(n).text());
const said = JSON.stringify(texts);

// ── Contents: dots to the page's number, which the third page counts from 10 ──
assert(/Alpha\s*\.{10,}\s*2/.test(texts[0]), said);
assert(/Beta\s*\.{10,}\s*10/.test(texts[0]), said);

// ── Page counters and running heads ──
['Leaf 1 of 3', 'Leaf 2 of 3', 'Leaf 10 of 3'].forEach((t, i) => assert(texts[i].includes(t), `${t}: ${said}`));
assert(!texts[0].includes('Ch.') && texts[1].includes('Ch. Alpha part') && texts[2].includes('Ch. Beta part'), said);
texts.forEach((t) => assert(t.split('Running along').length === 2, 'once a page: ' + said));
{
    // Each in its own box: the running element at the right edge of the content.
    const [hit] = doc.search('Running along', { pages: [2] });
    const [box] = hit.boxes;
    assert(Math.abs(box.x + box.width - (5 * 72 - 36)) < 2, 'in the right box: ' + JSON.stringify(hit));
}

// ── Footnotes, each on the page that calls it, numbered ──
assert(/1\.\s*The note itself/.test(texts[1]) && !texts[1].includes('Another note'), said);
assert(/2\.\s*Another note/.test(texts[2]), said);
assert(texts[1].indexOf('The note itself') > texts[1].indexOf('A marked line'), 'at the foot: ' + said);
assert(doc.page(2).links().some((l) => l.page === 2), 'the call leads to its note');

// ── Bookmarks ──
const outline = JSON.stringify(doc.outline);
assert(doc.outline.map((o) => `${o.depth} ${o.title}@${o.page}`).join() === '0 Alpha part@2,1 A marked line@2,0 Renamed@3', outline);
