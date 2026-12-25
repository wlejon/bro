// bro.pdf.print (docs/pdf-api.js): the leaders of a table of contents fill their
// lines and take no others, and the numbers in it are those of the pages.

const style = document.createElement('style');
document.head.appendChild(style);
const root = document.getElementById('root');
const print = (css, html) => {
    style.textContent = `body { width: auto; height: auto; font: 16px/20px sans-serif; } h1, p { margin: 0; font-size: 16px; line-height: 20px; }
        @page { size: 4in 3in; margin: 48px; } ${css}`;
    root.innerHTML = html;
    flush();
    const doc = bro.pdf.open(bro.pdf.print());
    assert(doc.problems.length === 0, JSON.stringify(doc.problems));
    return doc;
};
const right = 4 * 72 - 36;   // where lines end, in points

// ── One line of dots to each entry, up to the line's end, whatever the font ──
for (const [what, css] of Object.entries({
    plain: '',
    bold: '.toc { font-weight: 700; }',
    spaced: '.toc a::after { letter-spacing: 0.2em; }',
    small: '.toc a::after { font-size: 9px; }',
    padded: '.toc a { padding-right: 12px; }',
})) {
    const titles = ['I', 'A title of some words', 'A title so long that it goes on over to a second line of the page', 'Another title that is just about long'];
    const doc = print(`.toc a::after { content: leader('.') target-counter(attr(href), page); } h1 { break-before: page; } ${css}`,
        titles.map((t, i) => `<p class="toc"><a href="#h${i}">${t}</a></p>`).join('') +
        titles.map((t, i) => `<h1 id="h${i}">${t}</h1>`).join(''));
    const lines = doc.page(1).lines(), said = `${what}: ${JSON.stringify(lines.map((l) => l.text))}`;
    // Dots set wide apart are read with spaces between them.
    const dotted = lines.filter((l) => l.text.replace(/\s/g, '').includes('...'));
    assert(dotted.length === titles.length, said);
    dotted.forEach((l, i) => {
        assert(l.text.replace(/\s/g, '').endsWith(`...${i + 2}`), said);
        const short = right - (what === 'padded' ? 9 : 0) - (l.x + l.width);
        assert(short > -1 && short < 4, `${said} ends ${short}pt short`);
    });
}

// ── A number that moves its own target: V is narrow and has the target on
//    page 4, IV is wide, breaks its line and has it on page 5. ──
{
    const doc = print(`p { font-family: monospace; orphans: 1; widows: 1; } .new { break-before: page; }
        .wide { display: inline-block; width: 264px; height: 10px; }
        .at::after { content: target-counter(attr(href), page, upper-roman); }`,
        `<p>1</p><p class="new">2</p><p class="new">3</p>
         <p class="new"><span class="wide"></span> <a class="at" href="#t"></a></p>
         ${'<p>x</p>'.repeat(7)}<p id="t">Target</p>`);
    const texts = Array.from({ length: doc.pageCount }, (_, i) => doc.page(i + 1).text()), said = JSON.stringify(texts);
    const page = texts.findIndex((t) => t.includes('Target')) + 1;
    assert(page === 4 || page === 5, said);
    const number = texts[3].match(/\b(IV|V)\b/);
    assert(number && number[1] === (page === 4 ? 'IV' : 'V'), said);
}

// ── Glyphs taller than their line stand into the one above: a page is cut by the
//    lines all the same, whether their text is written or generated. ──
{
    const css = `p { font-size: 16px; line-height: 14px; orphans: 1; widows: 1; } .new { break-before: page; } .at::after { content: "IV"; }`;
    const texts = (at) => {
        const doc = print(css, `<p>1</p><p class="new">A<br>${at}</p>${'<p>x</p>'.repeat(14)}`);
        return Array.from({ length: doc.pageCount }, (_, i) => doc.page(i + 1).text().split(/\s+/).filter(Boolean).length);
    };
    for (const at of ['<a class="at"></a>', '<a>IV</a>']) assert(JSON.stringify(texts(at)) === '[1,13,3]', `${at}: ${JSON.stringify(texts(at))}`);
}
