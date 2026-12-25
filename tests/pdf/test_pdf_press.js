// bro.pdf.print (docs/pdf-api.js): bleed and marks, pages and leaders read from
// the right, writing directions in the tags, footnote-policy.

const style = document.createElement('style');
document.head.appendChild(style);
const root = document.getElementById('root');
const make = (css, html, options) => {
    style.textContent = `body { width: auto; height: auto; font: 16px/20px sans-serif; } p { margin: 0; } ${css}`;
    root.innerHTML = html;
    flush();
    return bro.pdf.print(document, options);
};
const raw = (bytes) => { let s = ''; for (const b of bytes) s += String.fromCharCode(b); return s; };

// ── Bleed and marks: what is cut off lies outside the page's own coordinates ──
{
    const page = (more) => `@page { size: 4in 3in; margin: 48px; ${more} }`;
    const plain = raw(make(page(''), '<p id="a">Text</p>'));
    assert(plain.includes('/MediaBox [0 0 288 216 ]') && !plain.includes('/TrimBox'), 'a page as it is');
    const bytes = make(page('marks: crop cross; bleed: 8px;'), '<p>Text</p>');
    const file = raw(bytes);
    assert(file.includes('/MediaBox [-24 -24 312 240 ]'), file.match(/\/MediaBox [^\]]*\]/)[0]);
    assert(file.includes('/BleedBox [-6 -6 294 222 ]') && file.includes('/TrimBox [0 0 288 216 ]'), 'where it is cut');
    assert(bro.pdf.open(bytes).page(1).text().trim() === 'Text', 'marks are no text');
    const bled = raw(make(page('bleed: 4px;'), '<p>Text</p>'));
    assert(bled.includes('/MediaBox [-3 -3 291 219 ]'), 'bleed alone');
}

// ── From the right: the first page is a left one, and dots go left to the number ──
{
    document.documentElement.setAttribute('dir', 'rtl');
    const css = `html { direction: rtl; }
        @page { size: 5in 4in; margin: 48px; }
        @page :left { @bottom-center { content: "L" counter(page); } }
        @page :right { @bottom-center { content: "R" counter(page); } }
        .toc a::after { content: leader('.') target-counter(attr(href), page); }
        #two { break-before: page; } .ltr { direction: ltr; }`;
    const bytes = make(css, '<p class="toc"><a href="#two">\u05E9\u05DC\u05D5\u05DD</a></p><p class="ltr">Latin</p><h1 id="two">\u05E9\u05E0\u05D9</h1>');
    document.documentElement.removeAttribute('dir');
    const doc = bro.pdf.open(bytes), file = raw(bytes);
    const texts = [1, 2].map((n) => doc.page(n).text()), said = JSON.stringify(texts);
    assert(doc.pageCount === 2 && texts[0].includes('L1') && texts[1].includes('R2'), said);
    assert(/\.{10,}/.test(texts[0]), said);
    const [dots] = doc.search('..........', { pages: [1] });
    assert(dots.boxes[0].x < 5 * 72 / 2, 'they fill the left: ' + JSON.stringify(dots));
    assert(file.includes('/Direction /R2L'), 'pages are turned from the right');
    assert(file.includes('/WritingMode /RlTb') && file.includes('/WritingMode /LrTb'), 'and the tags say how each part runs');
    assert(!raw(make('', '<p>Text</p>')).includes('/WritingMode'), 'nothing is said of what runs as usual');
}

// ── A footnote that does not fit takes its line along, or its paragraph ──
{
    const lines = (policy) => {
        const css = `@page { size: 4in 260px; margin: 40px; } .note { float: footnote; footnote-policy: ${policy}; }
            p { orphans: 1; widows: 1; }`;
        const html = `<p>Before<br>Before</p>
            <p>First<br>Second<br>Third<br>Calls<span class="note">Note<br>more<br>more<br>more</span><br>After</p>`;
        return bro.pdf.open(make(css, html)).page(1).text();
    };
    const line = lines('line'), block = lines('block');
    assert(line.includes('First') && !line.includes('Calls') && !line.includes('Note'), JSON.stringify(line));
    assert(block.includes('Before') && !block.includes('First'), JSON.stringify(block));
}
