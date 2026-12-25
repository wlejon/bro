// Figures at an edge of a page, `float: top`, `bottom` and `snap-block`
// (docs/pdf-api.js): bro.pdf.print and bro.pdf.pages put them on the same pages,
// the text goes on where they stood, and none is lost or comes too early.

const style = document.createElement('style');
style.textContent = `body { width: auto; height: auto; }
    #text { font: 16px/20px sans-serif; width: 260px; } #text p, #text figure { margin: 0; font: inherit; }`;
document.head.appendChild(style);
const text = document.createElement('div');
text.id = 'text';
document.getElementById('root').appendChild(text);

// Eight lines of 20 px go on a page; a figure is three high, with 12 px beside it.
const paper = { size: { width: 300, height: 200 }, margins: 20 };
const lines = (from, to) => Array.from({ length: to - from }, (_, i) => `<p>Line ${from + i};</p>`).join('');
const figure = (edge, name = 'Fig') => `<figure id="${name}" style="float: ${edge}"><div>${name} one</div><div>${name} two</div><figcaption>${name} caption</figcaption></figure>`;

// What each page has: its lines, and its figures with where they are.
const check = (what, html, want) => {
    text.innerHTML = html;
    const pages = bro.pdf.pages(text, paper), doc = bro.pdf.open(bro.pdf.print(text, paper));
    assert(doc.problems.length === 0, `${what}: ${JSON.stringify(doc.problems)}`);
    const onScreen = Array.from({ length: pages.count }, (_, i) => pages.page(i).figures.map((f) => `${f.element.id}@${Math.round(f.y)}`).join());
    const printed = Array.from({ length: doc.pageCount }, (_, i) => doc.page(i + 1).text());
    const said = `${what}: ${JSON.stringify({ onScreen, printed })}`;
    assert(pages.count === want.length && doc.pageCount === want.length, said);
    want.forEach(([has, figures], i) => {
        assert(onScreen[i] === figures, `page ${i + 1} of ${said}`);
        const got = [...printed[i].matchAll(/Line (\d+);/g)].map((m) => +m[1]).sort((a, b) => a - b);
        assert(got.join() === has.join(), `page ${i + 1} of ${said}`);
        for (const f of figures ? figures.split(',') : []) {
            const name = f.split('@')[0];
            for (const part of ['one', 'two', 'caption']) assert(printed[i].includes(`${name} ${part}`), `page ${i + 1} of ${said}`);
        }
    });
    for (const f of text.querySelectorAll('figure'))
        assert(printed.join('\n').split(`${f.id} caption`).length === 2, `${f.id} once: ${said}`);
    return { pages, doc, printed };
};
const run = (from, to) => Array.from({ length: to - from }, (_, i) => from + i);

// ── No room where it stands: the text goes on, and it is on top of the next page ──
{
    const { pages, printed } = check('snap', lines(0, 6) + figure('snap-block') + lines(6, 14),
        [[run(0, 8), ''], [run(8, 12), 'Fig@0'], [run(12, 14), '']]);
    const second = pages.page(1);
    assert(Math.abs(second.above - 72) < 0.6 && Math.abs(second.filled - 152) < 0.6, JSON.stringify([second.above, second.filled]));
    assert(pages.pageOf(document.getElementById('Fig')) === 1 && pages.pageOf(text.children[7]) === 0, 'the page of a figure');
    assert(printed[1].includes('Line 8;'), printed[1]);
}
check('snap with room', lines(0, 2) + figure('snap-block') + lines(2, 6), [[run(0, 5), ''], [[5], '']]);

// ── At the foot of the page it stands on ──
check('bottom', lines(0, 2) + figure('bottom') + lines(2, 14), [[run(0, 4), 'Fig@100'], [run(4, 12), ''], [run(12, 14), '']]);

// ── On top, but never over what mentions it ──
{
    const mention = '<p><a href="#Fig">Line 0;</a></p>';
    const { doc } = check('top, mentioned here', mention + lines(1, 2) + figure('top') + lines(2, 14),
        [[run(0, 8), ''], [run(8, 12), 'Fig@0'], [run(12, 14), '']]);
    assert(doc.page(1).links().some((l) => l.page === 2), 'a link leads to where it is: ' + JSON.stringify(doc.page(1).links()));
    check('top, mentioned before', mention + lines(1, 10) + figure('top') + lines(10, 14),
        [[run(0, 8), ''], [run(8, 12), 'Fig@0'], [run(12, 14), '']]);
}

// ── Two keep their order; together they are more than four fifths of a page ──
check('two', lines(0, 6) + figure('snap-block', 'One') + figure('bottom', 'Two') + lines(6, 12),
    [[run(0, 8), ''], [run(8, 12), 'One@0'], [[], 'Two@0']]);

// ── A break is not passed, nor the end ──
check('before a break', lines(0, 7) + figure('snap-block') + '<p style="break-before: page">Line 7;</p>',
    [[run(0, 7), ''], [[], ''], [[7], '']]);
check('at the end', lines(0, 7) + figure('snap-block') + lines(7, 8), [[run(0, 8), ''], [[], 'Fig@0']]);
