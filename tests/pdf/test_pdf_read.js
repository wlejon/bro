// bro.pdf.open (docs/pdf-read-api.js): text in reading order, tables, search,
// information, outline, links and fields, drawing, a damaged file, and a PDF in
// a viewer. The files are written here.

// `objects` by number from 1; `cut` leaves the cross-references out.
function pdf(objects, { cut = false, info = '' } = {}) {
    let out = '%PDF-1.7\n';
    const at = [];
    objects.forEach((o, i) => { at.push(out.length); out += `${i + 1} 0 obj\n${o}\nendobj\n`; });
    if (!cut) {
        const start = out.length;
        out += `xref\n0 ${objects.length + 1}\n0000000000 65535 f \n`;
        for (const a of at) out += `${String(a).padStart(10, '0')} 00000 n \n`;
        out += `trailer\n<< /Size ${objects.length + 1} /Root 1 0 R ${info} >>\nstartxref\n${start}\n%%EOF\n`;
    }
    return Uint8Array.from(out, (c) => c.charCodeAt(0));
}
const stream = (s, dict = '') => `<< /Length ${s.length} ${dict} >>\nstream\n${s}\nendstream`;
const text = (x, y, s, size = 12) => `BT /F1 ${size} Tf 1 0 0 1 ${x} ${y} Tm (${s}) Tj ET\n`;

// One page of 400 x 400 points.
function onePage(contents, { page = '', catalog = '', more = [], ...options } = {}) {
    return pdf([
        `<< /Type /Catalog /Pages 2 0 R ${catalog} >>`,
        '<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 400 400] >>',
        `<< /Type /Page /Parent 2 0 R /Contents 4 0 R /Resources << /Font << /F1 5 0 R >> >> ${page} >>`,
        stream(contents),
        '<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>',
        ...more,
    ], options);
}

// ── Text, its places and its paragraphs ──
{
    const doc = bro.pdf.open(onePage(
        text(50, 350, 'Heading', 24) + text(50, 300, 'The first line of a para-') + text(50, 286, 'graph goes on here.') + text(50, 240, 'Another one.')));
    assert(doc.pageCount === 1 && doc.version === '1.7' && !doc.encrypted, 'the document');
    const page = doc.page(1);
    assert(page.width === 400 && page.height === 400, 'the size of the page');
    assert(page.text() === 'Heading\n\nThe first line of a para-\ngraph goes on here.\n\nAnother one.', JSON.stringify(page.text()));
    const paragraphs = page.paragraphs().map((p) => p.text);
    assert(paragraphs[1] === 'The first line of a paragraph goes on here.', JSON.stringify(paragraphs));
    const word = page.words()[0];
    assert(word.text === 'Heading' && word.size === 24 && Math.abs(word.x - 50) < 1, JSON.stringify(word));
    assert(word.y < 50 && word.y + word.height > 50, 'its box is around the baseline, 50 points down');

    const hits = doc.search('PARAGRAPH');
    assert(hits.length === 1 && hits[0].page === 1 && hits[0].boxes.length === 2, 'a divided word is found: ' + JSON.stringify(hits));
    assert(doc.search('para', { wholeWords: true }).length === 0, 'whole words');
    assert(doc.search('heading', { matchCase: true }).length === 0, 'case');
    doc.close();
    let threw = false;
    try { page.text(); } catch { threw = true; }
    assert(threw, 'a closed document answers nothing');
}

// ── Two columns are read one after the other ──
{
    let s = '';
    for (let i = 0; i < 8; i++) s += text(40, 340 - i * 14, `left column text ${i}`) + text(220, 333 - i * 14, `right column text ${i}`);
    const lines = bro.pdf.open(onePage(s)).page(1).lines().map((l) => l.text);
    assert(lines.length === 16 && lines[7] === 'left column text 7' && lines[8] === 'right column text 0', JSON.stringify(lines));
}

// ── Tables: ruled with a merged cell, and only lined up ──
{
    let s = '1 w\n';
    for (const y of [300, 280, 260, 240]) s += `50 ${y} m 350 ${y} l S\n`;
    for (const x of [50, 350]) s += `${x} 240 m ${x} 300 l S\n`;
    for (const x of [150, 250]) s += `${x} 240 m ${x} 280 l S\n`;   // the first row is one cell
    s += text(60, 285, 'Totals');
    [['a', 'b', 'c'], ['1', '2', '3']].forEach((row, r) => row.forEach((t, c) => { s += text(60 + c * 100, 265 - r * 20, t); }));
    const [t] = bro.pdf.open(onePage(s)).page(1).tables();
    assert(t && t.ruled && t.rows.length === 3, JSON.stringify(t));
    assert(t.rows[0][0] === 'Totals' && t.cells[0][0].across === 3 && t.cells[0][1].across === 0, JSON.stringify(t.cells[0]));
    assert(t.rows[2].join() === '1,2,3', JSON.stringify(t.rows));

    s = '';
    [['Name', 'Amount', 'Year'], ['Copper', '1200', '2021'], ['Tin', '85', '2022'], ['Iron', '40000', '2023']]
        .forEach((row, r) => row.forEach((v, c) => { s += text(60 + c * 110, 300 - r * 16, v); }));
    const [u] = bro.pdf.open(onePage(s)).page(1).tables();
    assert(u && !u.ruled && u.rows.length === 4 && u.rows[3].join() === 'Iron,40000,2023', JSON.stringify(u));
}

// ── White behind the text is paper: its edges are no table's, and the lines on it stay lines ──
{
    let s = '1 g 40 -500 320 850 re f 0 g 1 w\n';
    s += text(50, 330, 'A first line') + text(50, 316, 'and a second');
    for (const y of [280, 260, 240]) s += `40 ${y} m 360 ${y} l S\n`;
    for (const x of [40, 200, 360]) s += `${x} 240 m ${x} 280 l S\n`;
    [['a', 'b'], ['1', '2']].forEach((row, r) => row.forEach((t, c) => { s += text(50 + c * 160, 265 - r * 20, t); }));
    const page = bro.pdf.open(onePage(s)).page(1), tables = page.tables();
    assert(tables.length === 1 && tables[0].rows.join('|') === 'a,b|1,2', JSON.stringify(tables.map((t) => t.rows)));
    assert(page.lines().map((l) => l.text).join('|') === 'A first line|and a second|a\tb|1\t2', JSON.stringify(page.lines().map((l) => l.text)));
}

// ── A page of contents is read across, entry and number, also with a page number under it ──
{
    let s = text(50, 350, 'Contents', 16) + text(198, 20, '1');
    ['One', 'Part', 'Two'].forEach((t, i) => { s += text(50, 320 - i * 16, t) + text(340, 319.6 - i * 16, String(2 + i)); });
    const lines = bro.pdf.open(onePage(s)).page(1).lines().map((l) => l.text.replace(/\s+/g, ' '));
    assert(lines.join('|') === 'Contents|One 2|Part 3|Two 4|1', JSON.stringify(lines));
}

// ── Information, outline, links and fields ──
{
    const doc = bro.pdf.open(onePage(text(50, 350, 'x'), {
        catalog: '/Outlines 6 0 R /AcroForm << /Fields [9 0 R] /DR << /Font << /F1 5 0 R >> >> /DA (/F1 10 Tf 0 g) >>',
        page: '/Annots [8 0 R 9 0 R]',
        info: '/Info 10 0 R',
        more: [
            '<< /First 7 0 R /Last 7 0 R /Count 1 >>',
            '<< /Title (Chapter) /Parent 6 0 R /Dest [3 0 R /XYZ 0 300 0] >>',
            '<< /Type /Annot /Subtype /Link /Rect [50 340 100 360] /A << /S /URI /URI (https://example.com/) >> >>',
            '<< /Type /Annot /Subtype /Widget /FT /Tx /T (city) /V (Lisbon) /Rect [50 200 200 220] >>',
            '<< /Title (A \\(good\\) title) /CreationDate (D:20240131120000Z) >>',
        ],
    }));
    assert(doc.info.Title === 'A (good) title' && doc.info.CreationDate === '2024-01-31T12:00:00Z', JSON.stringify(doc.info));
    assert(doc.outline.length === 1 && doc.outline[0].page === 1 && doc.outline[0].toY === 100, JSON.stringify(doc.outline));
    const [link] = doc.page(1).links();
    assert(link.url === 'https://example.com/' && link.y === 40 && link.page === null, JSON.stringify(link));
    const [field] = doc.fields;
    assert(field.name === 'city' && field.value === 'Lisbon' && field.page === 1, JSON.stringify(field));
    assert(doc.page(1).text().includes('Lisbon'), 'a field without an appearance is drawn with its value');
}

// ── Drawing: a fill, half of it transparent, a tiling pattern, a shading ──
{
    const contents = '1 0 0 rg 0 300 100 100 re f\n/G gs 0 0 1 rg 50 300 50 100 re f\n'
        + '/Pattern cs /P scn 200 300 100 100 re f\nq 0 0 100 100 re W n /S sh Q\n';
    const doc = bro.pdf.open(onePage(contents, {
        page: '/Resources << /ExtGState << /G << /ca 0.5 >> >> /Pattern << /P 6 0 R >> /Shading << /S 7 0 R >> >>',
        more: [
            stream('0 1 0 rg 0 0 5 10 re f', '/Type /Pattern /PatternType 1 /PaintType 1 /TilingType 1 /BBox [0 0 10 10] /XStep 10 /YStep 10 /Resources << >>'),
            '<< /ShadingType 2 /ColorSpace /DeviceGray /Coords [0 0 100 0] /Function << /FunctionType 2 /Domain [0 1] /C0 [0] /C1 [1] /N 1 >> >>',
        ],
    }));
    const near = (image, x, y, want, what) => {
        const p = Array.from(image.data.slice((y * image.width + x) * 4, (y * image.width + x) * 4 + 3));
        assert(p.every((v, i) => Math.abs(v - want[i]) < 12), `${what}: ${p} is not ${want}`);
    };
    const image = doc.page(1).render();
    assert(image.width === 400 && image.height === 400, 'a pixel to a point');
    near(image, 25, 50, [255, 0, 0], 'a fill');
    near(image, 75, 50, [128, 0, 128], 'one half transparent over it');
    near(image, 150, 50, [255, 255, 255], 'the paper');
    near(image, 202, 55, [128, 255, 128], 'the pattern, under the same alpha');
    near(image, 207, 55, [255, 255, 255], 'between its marks');
    near(image, 2, 350, [130, 130, 130], 'the shading where it is black, at half');
    near(image, 97, 350, [252, 252, 252], 'and where it is white');

    const canvas = document.createElement('canvas');
    document.body.appendChild(canvas);
    const made = doc.page(1).render(canvas, { width: 200, region: { x: 0, y: 0, width: 100, height: 100 } });
    assert(made.width === 200 && canvas.width === 200 && canvas.height === 200 && made.scale === 2, JSON.stringify(made));
    near(canvas.getContext('2d').getImageData(0, 0, 200, 200), 50, 50, [255, 0, 0], 'on a canvas');
}

// ── Damaged files, and what is no PDF ──
{
    const doc = bro.pdf.open(onePage(text(50, 350, 'still here'), { cut: true }));
    assert(doc.repaired && doc.page(1).text() === 'still here', 'without its cross-references');
    let error = null;
    try { bro.pdf.open(new Uint8Array(100)); } catch (e) { error = e; }
    assert(error && error.code === 'unreadable', 'not a PDF: ' + error);
    const whole = onePage(text(50, 350, 'word '.repeat(20)));
    for (let i = 0; i < 200; i++) {   // whatever happens to it, it is answered
        const broken = whole.slice();
        for (let k = 0; k < 5; k++) broken[(i * 7919 + k * 104729) % broken.length] = (i * 31 + k * 17) & 255;
        try { const d = bro.pdf.open(broken); if (d.pageCount) { d.page(1).text(); d.page(1).render(undefined, { scale: 0.2 }); } } catch (e) { assert(e instanceof Error, 'an Error: ' + e); }
    }
}

// ── The viewer: scrolled, searched and selected ──
{
    const kids = [], objects = ['<< /Type /Catalog /Pages 2 0 R >>', ''];
    for (let i = 0; i < 6; i++) {
        kids.push(`${objects.length + 1} 0 R`);
        objects.push(`<< /Type /Page /Parent 2 0 R /Contents ${objects.length + 2} 0 R /Resources << /Font << /F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> >> >> >>`);
        objects.push(stream(text(50, 350, `Page number ${i + 1}`)));
    }
    objects[1] = `<< /Type /Pages /Kids [${kids.join(' ')}] /Count 6 /MediaBox [0 0 400 400] >>`;
    const host = document.createElement('div');
    host.style.width = '500px';
    host.style.height = '300px';
    document.body.appendChild(host);
    flush();
    const view = bro.pdf.view(host, pdf(objects), { scale: 1 });
    flush();
    assert(view.page === 1 && host.querySelectorAll('canvas').length >= 1, 'the first page is drawn');
    view.goTo(5);
    assert(view.page === 5, 'at page ' + view.page);
    view.search('number 3');
    assert(waitUntil(() => !view.searching) && view.found.length === 1 && view.page === 3, 'found on page ' + view.page);
    assert(view.document.pageSizes.length === 6 && view.document.pageSizes[5].width === 400, 'the sizes of all pages');
    // Larger than one canvas holds: tiles over it, and none left when it is small again.
    const canvases = () => view.pageElement(3).querySelectorAll('canvas').length;
    view.scale = 8;
    view.goTo(3);
    assert(waitUntil(() => canvases() > 1), 'drawn in tiles');
    view.scale = 1;
    view.goTo(3);
    assert(waitUntil(() => canvases() === 1), canvases() + ' canvases are left');
    view.select({ page: 3, word: 0 }, { page: 4, word: 1, char: 6 });
    assert(view.selection === 'Page number 3\n\nPage number', JSON.stringify(view.selection));
    view.close();
    assert(host.children.length === 0, 'and gone');
    // A row of a table with two lines in a cell is marked by line, and not as one block.
    let s = '1 w\n';
    for (const y of [300, 260, 240]) s += `40 ${y} m 360 ${y} l S\n`;
    for (const x of [40, 200, 360]) s += `${x} 240 m ${x} 300 l S\n`;
    s += text(50, 285, 'over') + text(50, 270, 'under') + text(210, 285, 'beside') + text(50, 246, 'last') + text(210, 246, 'one');
    const table = bro.pdf.view(host, onePage(s), { scale: 1 });
    flush();
    table.select({ page: 1, word: 0 }, { page: 1, word: 4, char: 3 });
    const tall = table.selectionBoxes.flatMap((p) => p.boxes).filter((b) => b.height > 20);
    assert(tall.length === 0, 'a line high each: ' + JSON.stringify(table.selectionBoxes));
    table.close();
}
