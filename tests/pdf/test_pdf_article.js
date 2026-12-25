// A PDF read as a whole (docs/pdf-read-api.js): sections, paragraphs that go on
// over a page, lists, tables and figures with their captions, by how it is set
// and by its tags; and two versions compared.

function pdf(objects) {
    let out = '%PDF-1.7\n';
    const at = [];
    objects.forEach((o, i) => { at.push(out.length); out += `${i + 1} 0 obj\n${o}\nendobj\n`; });
    const start = out.length;
    out += `xref\n0 ${objects.length + 1}\n0000000000 65535 f \n${at.map((a) => `${String(a).padStart(10, '0')} 00000 n \n`).join('')}`;
    out += `trailer\n<< /Size ${objects.length + 1} /Root 1 0 R >>\nstartxref\n${start}\n%%EOF\n`;
    return Uint8Array.from(out, (c) => c.charCodeAt(0));
}
const stream = (s, dict = '') => `<< /Length ${s.length} ${dict} >>\nstream\n${s}\nendstream`;
const text = (x, y, s, size = 10) => `BT /F1 ${size} Tf 1 0 0 1 ${x} ${y} Tm (${s}) Tj ET\n`;

/** Pages of 400 x 500 points; objects after 3 are `more`, of which the first is 4. */
function pages(contents, { catalog = '', more = [], page = () => '' } = {}) {
    const first = 4 + more.length;
    return bro.pdf.open(pdf([
        `<< /Type /Catalog /Pages 2 0 R ${catalog} >>`,
        `<< /Type /Pages /Kids [${contents.map((_, i) => `${first + 2 * i} 0 R`).join(' ')}] /Count ${contents.length} /MediaBox [0 0 400 500] >>`,
        '<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>',
        ...more,
        ...contents.flatMap((c, i) => [`<< /Type /Page /Parent 2 0 R /Contents ${first + 2 * i + 1} 0 R /Resources << /Font << /F1 3 0 R >> >> ${page(i)} >>`, stream(c)]),
    ]));
}
const kinds = (n) => n.children.map((c) => c.type).join();

const body = (y, n, from = 0) => Array.from({ length: n }, (_, i) => text(40, y - i * 12, `line ${from + i} of the words that fill the body of this small paper and`)).join('');
const plot = '0.2 0.4 0.8 rg 100 250 20 60 re f 130 250 20 90 re f 160 250 20 40 re f 0 G 1 w 90 250 m 190 250 l S 90 250 m 90 350 l S\n';

// ── By how it is set ──
{
    const doc = pages([
        text(40, 460, 'A small paper', 20) + text(40, 425, '1 Beginning', 14) + body(400, 3) + plot + text(95, 238, '1998', 7) + text(80, 215, 'Figure 1: Bars of three heights.')
            + text(40, 190, '1.1 Closer', 12) + body(172, 3, 10),
        text(40, 460, 'so this is where it ends.') + text(40, 430, '2 Then', 14) + text(40, 410, '1. The first') + text(40, 396, '2. The second')
            + text(40, 370, 'Table 1. What was sold') + [['Name', 'Amount', 'Year'], ['Copper', '1200', '2021'], ['Tin', '85', '2022'], ['Iron', '40000', '2023']]
            .map((row, r) => row.map((v, c) => text(60 + c * 110, 350 - r * 14, v)).join('')).join(''),
    ]);
    const root = doc.read();
    assert(root.type === 'document' && root.tagged === false, JSON.stringify(root).slice(0, 200));
    const [paper] = root.children;
    assert(paper.type === 'section' && paper.text === 'A small paper' && kinds(paper) === 'section,section', JSON.stringify(paper).slice(0, 600));
    const [one, two] = paper.children;
    assert(one.text === '1 Beginning' && kinds(one) === 'paragraph,figure,section', kinds(one));
    const [, figure, closer] = one.children;
    assert(figure.caption === 'Figure 1: Bars of three heights.' && figure.text === '1998' && figure.page === 1, JSON.stringify(figure));
    const [at] = figure.places;
    assert(at.x > 80 && at.x < 95 && at.y > 140 && at.y < 155 && at.y + at.height < 275, JSON.stringify(at));
    const image = figure.render(null, { scale: 2 });
    assert(Math.abs(image.width - at.width * 2) <= 1, `${image.width} of ${at.width}`);
    const [going] = closer.children;
    assert(closer.level === one.level + 1 && going.text.endsWith('paper and so this is where it ends.') && going.places.map((p) => p.page).join() === '1,2', JSON.stringify(going));
    assert(kinds(two) === 'list,table', kinds(two));
    assert(two.children[0].children.map((i) => `${i.mark}:${i.text}`).join() === '1:The first,2:The second', JSON.stringify(two.children[0]));
    assert(two.children[1].caption === 'Table 1. What was sold' && two.children[1].rows[3].join() === 'Iron,40000,2023', JSON.stringify(two.children[1]));

    const md = doc.read({ as: 'markdown' });
    for (const s of ['# A small paper\n\n## 1 Beginning\n\n', '\n\n![Figure 1: Bars of three heights.](#page=1&rect=', '\n\n### 1.1 Closer\n\n', '\n\n1. The first\n2. The second\n\n', '\n\n| Name | Amount | Year |\n| --- | --- | --- |\n'])
        assert(md.includes(s) || md.startsWith(s), `${JSON.stringify(s)} is not in ${JSON.stringify(md)}`);
    assert(doc.figures().length === 1 && doc.figures({ pages: [2] }).length === 0, 'the figures alone');
}

// ── By its tags: another order than it is set in, a merged cell, a figure said in words ──
{
    const marked = (tag, id, s) => `/${tag} << /MCID ${id} >> BDC\n${s}EMC\n`;
    const contents = marked('P', 1, text(40, 400, 'Read second.')) + marked('Head', 0, text(40, 300, 'Read first', 10)) + '/Artifact BMC\n' + text(40, 20, 'not read') + 'EMC\n'
        + marked('Figure', 2, plot) + marked('TH', 3, text(40, 200, 'Both')) + marked('TD', 4, text(40, 186, 'a')) + marked('TD', 5, text(140, 186, 'b'))
        + marked('Lbl', 6, text(40, 150, '7.')) + marked('LBody', 7, text(60, 150, 'An item'));
    const doc = pages([contents], {
        catalog: '/MarkInfo << /Marked true >> /StructTreeRoot 4 0 R',
        more: [
            '<< /Type /StructTreeRoot /RoleMap << /Head /H1 >> /K << /S /Document /Pg 5 0 R /K [<< /S /Head /K 0 >> << /S /P /K [1] >> << /S /Figure /Alt (Three bars) /K 2 >> << /S /Table /K ['
                + '<< /S /TR /K << /S /TH /A << /O /Table /ColSpan 2 >> /K 3 >> >> << /S /TR /K [<< /S /TD /K 4 >> << /S /TD /K 5 >>] >>] >>'
                + '<< /S /L /K << /S /LI /K [<< /S /Lbl /K 6 >> << /S /LBody /K 7 >>] >> >>] >> >>',
        ],
    });
    const root = doc.read(), [head] = root.children;
    assert(root.tagged && head.type === 'section' && head.text === 'Read first' && kinds(head) === 'paragraph,figure,table,list', JSON.stringify(root).slice(0, 800));
    const [p, figure, table, list] = head.children;
    assert(p.text === 'Read second.' && figure.alt === 'Three bars' && Math.abs(figure.places[0].x - 90) < 2, JSON.stringify(figure));
    assert(table.rows.length === 2 && table.cells[0][0].header && table.cells[0][0].across === 2 && table.cells[0][1].across === 0 && table.rows[1].join() === 'a,b', JSON.stringify(table.cells));
    assert(list.children[0].mark === '7' && list.children[0].text === 'An item', JSON.stringify(list));
    assert(!JSON.stringify(root).includes('not read'), 'an artifact is not part of it');
    assert(!doc.read({ tags: false }).tagged, 'or by how it is set all the same');
}

// ── Two versions ──
{
    const lines = (words) => words.map((w, i) => text(40, 450 - i * 14, w)).join('');
    const before = ['The first line of it stays', 'the second has a wrong word in', 'the third is taken out later', 'and the last line stays too'];
    const after = ['A new line comes before all', 'The first line of it stays', 'the second has a right word in', 'and the last line stays too'];
    const square = (x) => `1 0 0 rg ${x} 100 50 50 re f\n`, round = '0 0 1 rg 300 300 40 40 re f\n';
    const a = pages([lines(before) + square(40), text(40, 400, 'another page as it was')]), b = pages([lines(after) + square(200) + round, text(40, 400, 'another page as it was')]);
    const c = a.compare(b), said = c.text.map((t) => `${t.how}|${t.before}|${t.after}`);
    assert(!c.same && c.whole && c.pages.map((p) => `${p.before}${p.after}`).join() === '11,22', JSON.stringify(c.pages));
    assert(said.join('; ') === 'added||A new line comes before all; changed|wrong|right; removed|the third is taken out later|', said.join('; '));
    const [spot] = c.text[1].afterAt;
    assert(spot.page === 1 && spot.y > 60 && spot.y < 90, JSON.stringify(spot));
    const drawn = c.drawing.map((d) => d.how).sort().join();
    assert(drawn === 'added,moved', JSON.stringify(c.drawing));
    const moved = c.drawing.find((d) => d.how === 'moved');
    assert(Math.abs(moved.beforeAt.x - 40) < 2 && Math.abs(moved.afterAt.x - 200) < 2, JSON.stringify(moved));
    assert(a.compare(a).same && a.compare(b, { drawing: false }).drawing.length === 0, 'the same is the same');
}
