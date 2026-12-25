// bro.pdf.print (docs/pdf-api.js): a long document is gone through once and cut
// by page. Each page has what lies on it and nothing of the others, and how long
// it took is printed.

const style = document.createElement('style');
document.head.appendChild(style);
const root = document.getElementById('root');
const make = (css, html, options) => {
    style.textContent = `html, body { width: auto; height: auto; margin: 0; } body { font: 16px/20px sans-serif; } h1, p { margin: 0; font-size: 16px; line-height: 20px; } ${css}`;
    root.innerHTML = html;
    flush();
    const t = perf.now(), bytes = bro.pdf.print(document, options), ms = perf.now() - t;
    const doc = bro.pdf.open(bytes);
    assert(doc.problems.length === 0, JSON.stringify(doc.problems));
    return { bytes, doc, ms };
};

// ── 300 pages: a heading and 39 lines each ──
{
    const N = 300, two = (i) => String(i + 1).padStart(3, '0');
    const chapters = Array.from({ length: N }, (_, i) => `<h1 id="c${i}">Chapter ${two(i)}</h1>`
        + Array.from({ length: 39 }, (_, k) => `<p>Line ${k + 1} of ${two(i)}, with <b>some</b> words and <a href="#c${(i * 7) % N}">a link</a>.</p>`).join('')).join('');
    const { bytes, doc, ms } = make('@page { size: 6in 912px; margin: 48px; } h1 { break-before: page; }', chapters);
    console.log(`pdf long: ${(ms / 1000).toFixed(2)} s for ${N} pages, ${(bytes.length / 1024).toFixed(0)} KB`);
    assert(doc.pageCount === N, `${doc.pageCount} pages`);
    for (const n of [1, 2, 150, N]) {
        const text = doc.page(n).text(), lines = text.split('\n').filter((l) => l.trim());
        assert(lines.length === 40 && lines[0].includes(`Chapter ${two(n - 1)}`), `page ${n}: ${JSON.stringify(text)}`);
        assert(lines.slice(1).every((l, k) => l.startsWith(`Line ${k + 1} of ${two(n - 1)},`)), `page ${n}: ${JSON.stringify(text)}`);
        const links = doc.page(n).links();
        assert(links.length === 39 && links.every((l) => l.page === ((n - 1) * 7) % N + 1), `page ${n}: ${links.length} links`);
    }
}

// ── What spans pages is on each, the body's background begins again on each, and what is fixed is on all ──
{
    const { doc } = make(`@page { size: 4in 4in; margin: 0; } body { background: linear-gradient(#f00, #00f); }
        .long { position: relative; left: 96px; width: 96px; height: 900px; background: #0f0; }
        .stamp { position: fixed; top: 48px; left: 288px; width: 48px; height: 48px; background: #000; }`,
        '<div class="long"></div><div class="stamp"></div>');
    assert(doc.pageCount === 3, `${doc.pageCount} pages`);
    for (const n of [1, 2, 3]) {
        const seen = doc.page(n).render();
        const at = (x, y) => {   // of the page's CSS px
            const i = (Math.floor(y * seen.height / 384) * seen.width + Math.floor(x * seen.width / 384)) * 4;
            return Array.from(seen.data.subarray(i, i + 3));
        };
        const is = (x, y, want) => assert(at(x, y).every((v, k) => Math.abs(v - want[k]) <= 24), `page ${n}, ${x}, ${y}: ${at(x, y)}, not ${want}`);
        is(24, 4, [255, 0, 0]);
        is(144, 60, [0, 255, 0]);
        is(312, 72, [0, 0, 0]);
        if (n < 3) is(24, 380, [0, 0, 255]);
    }
}
