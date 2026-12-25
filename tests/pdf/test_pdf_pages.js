// bro.pdf.pages (docs/pdf-api.js): the pages of an element on the screen are
// those print makes, gaps between them do not move them, and an edit says which
// are other ones.

const style = document.createElement('style');
style.textContent = `body { width: auto; height: auto; }
    #text { font: 16px/20px sans-serif; width: 260px; } #text p, #text h1 { margin: 0; font: inherit; }
    #text table { border-collapse: collapse; } #text td, #text th { padding: 0; font: inherit; }
    div.gap { height: 97px; } span.gap { display: inline-block; width: 100%; height: 97px; vertical-align: top; }`;
document.head.appendChild(style);
const root = document.getElementById('root');
root.innerHTML = '<div id="text"></div>';
const text = document.getElementById('text');

// Eight lines of 20 px go on a page.
const paper = { size: { width: 300, height: 200 }, margins: 20 };
const lines = (n, name = 'Line') => Array.from({ length: n }, (_, i) => `<p>${name} ${i}</p>`).join('');
const all = (pages) => Array.from({ length: pages.count }, (_, i) => pages.page(i));
const near = (a, b) => Math.abs(a - b) < 0.6;
const firstWords = (page) => page.start.node.textContent.slice(page.start.offset).trim();

// ── The pages, and that print has the same ──
{
    text.innerHTML = lines(20);
    const pages = bro.pdf.pages(text, paper), list = all(pages), said = JSON.stringify(list.map((p) => [p.y, p.filled]));
    assert(pages.count === 3 && list.map(firstWords).join() === 'Line 0,Line 8,Line 16', said);
    assert(near(list[1].y, 160) && near(list[0].filled, 160) && near(list[2].filled, 80), said);
    assert(list[0].width === 300 && list[0].margins.left === 20 && list[0].first && !list[0].left && list[1].left, JSON.stringify(list[0]));
    assert(pages.page(3) === undefined, 'no more');
    assert(pages.pageOf(text.children[7]) === 0 && pages.pageOf(text.children[8].firstChild, 2) === 1, 'the page of a place');
    assert(pages.pageOf(document.body) === -1, 'and of one that is elsewhere');

    const doc = bro.pdf.open(bro.pdf.print(text, paper));
    assert(doc.pageCount === 3, `${doc.pageCount} in print`);
    list.forEach((p, i) => assert(doc.page(i + 1).text().trim().startsWith(firstWords(p)), doc.page(i + 1).text()));
}

// ── What an edit changes ──
{
    text.innerHTML = lines(12) + '<p style="break-before: page">After</p>' + lines(12, 'More');
    const pages = bro.pdf.pages(text, paper);
    assert(pages.count === 4, `${pages.count}`);
    text.children[2].firstChild.data = 'Other';
    let c = pages.update();
    assert(c.from === c.to && c.moved === 0, 'none for a word: ' + JSON.stringify(c));
    text.children[3].insertAdjacentHTML('afterend', '<p>New</p>');
    c = pages.update();
    assert(c.from === 1 && c.to === 2 && near(c.moved, 20), 'the page after it, up to the break: ' + JSON.stringify(c));
    assert(firstWords(pages.page(1)) === 'Line 7' && firstWords(pages.page(2)) === 'After', 'as they begin now');
    text.children[0].remove();
    text.children[0].remove();
    c = pages.update({ ...paper, size: { width: 300, height: 400 } });
    assert(c.from === 0 && c.to === pages.count && pages.count === 2, 'other paper: ' + JSON.stringify(c));
}

// ── Gaps opened where the pages begin, between blocks and within one ──
{
    text.innerHTML = lines(6) + `<p>${Array.from({ length: 9 }, (_, i) => `Word${i}`).join('<br>')}</p>` + lines(9, 'More');
    const pages = bro.pdf.pages(text, { ...paper, skip: '.gap' }), before = all(pages).map(firstWords), filled = all(pages).map((p) => p.filled);
    assert(before.join() === 'Line 0,Word2,More 1,More 9'.split(',').slice(0, pages.count).join(), before.join());
    const at = all(pages).slice(1).map((p) => p.start);
    for (const { node, offset } of at.reverse()) {
        const block = node.parentNode.closest('p'), gap = document.createElement(node.previousSibling || offset ? 'span' : 'div');
        gap.className = 'gap';
        if (gap.tagName === 'DIV') block.before(gap);
        else {
            const r = document.createRange();
            r.setStart(node, offset);
            r.insertNode(gap);
        }
    }
    assert(text.querySelectorAll('.gap').length === pages.count - 1, 'a gap before each page but the first');
    for (let turn = 0; turn < 2; turn++) {
        pages.update();
        assert(all(pages).map(firstWords).join() === before.join(), 'the same pages: ' + all(pages).map(firstWords).join());
        all(pages).forEach((p, i) => assert(near(p.filled, filled[i]), `page ${i}: ${p.filled}, not ${filled[i]}`));
        assert(near(pages.page(1).y, 160 + 97), `where the screen has it: ${pages.page(1).y}`);
    }
}

// ── Footnotes, and a table that goes on ──
{
    text.innerHTML = lines(5) + '<p>Calls<sup class="call">1</sup></p>' + lines(4, 'More');
    const css = document.createElement('style');
    css.textContent = '#text sup { font-size: 10px; line-height: 0; }';
    document.head.appendChild(css);
    const pages = bro.pdf.pages(text, { ...paper, footnotes: '.call', footnoteHeight: () => 25 });
    const [one, two] = all(pages), said = JSON.stringify([one.notes.length, one.notes[0]?.y, one.filled]);
    assert(one.notes.length === 1 && one.notes[0].call === text.querySelector('.call') && near(one.notes[0].y, 135), said);
    assert(one.filled <= one.notesTop + 0.5 && one.notesTop < 135 && two.notes.length === 0, said);
    let threw = false;
    try { bro.pdf.pages(text, { footnotes: '.call' }); } catch (e) { threw = e instanceof TypeError; }
    assert(threw, 'a height is needed');

    text.innerHTML = `<table><thead><tr><th>Head</th></tr></thead><tbody>${Array.from({ length: 10 }, (_, i) => `<tr><td>Row ${i}</td></tr>`).join('')}</tbody></table>`;
    const table = bro.pdf.pages(text, paper), second = table.page(1);
    assert(table.count === 2 && near(second.head, 20) && firstWords(second) === 'Row 7' && near(second.filled, 80), JSON.stringify([table.count, second.head, second.filled]));
}
