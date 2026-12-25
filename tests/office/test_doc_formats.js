// bro.doc in other formats: one document written as each and read back, printed to
// PDF, and mail read.
const eq = (got, want, what) => assert(JSON.stringify(got) === JSON.stringify(want), what + ': ' + JSON.stringify(got) + ', not ' + JSON.stringify(want));
const PNG = 'data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==';
const SITE = 'https://example.com/a?b=1&c=2';
const text = (x) => bro.doc.toText(x).trim();

const blocks = [
    { type: 'heading', level: 1, runs: 'Report & more' },
    { type: 'paragraph', align: 'center', runs: ['Plain ', { text: 'bold', bold: true }, ' and ', { text: 'site', link: SITE }, '.', { note: 'A note' }] },
    { type: 'list', ordered: true, start: 3, items: ['Three', { blocks: [{ type: 'paragraph', runs: 'Four' }, { type: 'list', ordered: false, items: ['Deep'] }] }] },
    { type: 'table', widths: [100, 200], rows: [['a', { text: 'b|\u0416', fill: '#FFEEDD' }], [{ text: 'wide', colspan: 2 }]] },
    { type: 'quote', blocks: [{ type: 'paragraph', runs: 'Said' }] },
    { type: 'code', text: 'let a = 1;\n  let b = {};' },
    { type: 'rule' },
    { type: 'paragraph', runs: [{ image: PNG, width: 40, height: 20 }] },
];
const content = { blocks, properties: { title: 'The <title>', creator: 'Ann' } };
for (const format of ['odt', 'rtf', 'epub', 'html', 'md', 'docx']) {
    const bytes = bro.doc.toBytes(content, { format }), d = bro.doc.read(bytes, format === 'md' ? { format } : {}), b = d.blocks, md = format === 'md';
    eq(b.map((x) => x.type), blocks.map((x) => x.type), format + ': the blocks');
    eq([text([b[0]]), b[0].level], ['Report & more', 1], format + ': the heading');
    const find = (look) => b[1].runs.find((r) => r[look] !== undefined && r[look] !== false) || {};
    eq([find('bold').text, find('link').text, find('link').link], ['bold', 'site', SITE], format + ': runs');
    eq(text([{ type: 'paragraph', runs: find('note').note }]), 'A note', format + ': the note');
    eq([b[2].ordered, b[2].start, b[2].items.length, text([b[2].items[1].blocks[1]])], [true, 3, 2, '- Deep'], format + ': lists');
    eq([text([b[4]]), b[5].text], ['Said', 'let a = 1;\n  let b = {};'], format + ': quote and code');
    const picture = b[7].runs.find((r) => r.image);
    assert(picture, format + ': the picture');
    const rows = b[3].rows.slice(md ? 1 : 0), cell = (r, c) => rows[r].cells[c];
    eq([rows.length, text(cell(0, 0).blocks), text(cell(0, 1).blocks), text(cell(1, 0).blocks)], [2, 'a', 'b|\u0416', 'wide'], format + ': the table');
    if (md) continue;
    eq([cell(0, 1).fill, cell(1, 0).colspan, b[3].widths.map(Math.round)], ['#FFEEDD', 2, [100, 200]], format + ': its look');
    eq([b[1].align, picture.width, picture.height], ['center', 40, 20], format + ': looks');
    if (format !== 'html') eq([d.properties.title, d.properties.creator], ['The <title>', 'Ann'], format + ': properties');
}
assert(text(bro.doc.read(bro.doc.toBytes(content, { format: 'txt' }), { format: 'txt' })).includes('Plain bold and site.'), 'plain text');

// ---- pages, headers and styles
const more = { page: { size: 'A5', landscape: true, margin: 36 }, header: 'Page {page} of {pages}', styles: { Warning: { bold: true, color: '#C00000' } } };
for (const format of ['odt', 'rtf']) {
    const d = bro.doc.read(bro.doc.toBytes([{ type: 'paragraph', style: 'Warning', runs: 'Hot' }, { type: 'pageBreak' }, { type: 'paragraph', runs: 'Next' }], { ...more, format }));
    eq([Math.round(d.page.size[0]), Math.round(d.page.margin.left), d.page.landscape], [595, 36, true], format + ': the page');
    eq(d.header[0].runs.filter((r) => r.field).map((r) => r.field), ['page', 'pages'], format + ': the header');
    eq([d.blocks[0].style, d.styles.Warning.bold, d.styles.Warning.color], ['Warning', true, '#C00000'], format + ': a style');
    eq(d.blocks.map((b) => b.type), ['paragraph', 'pageBreak', 'paragraph'], format + ': a page break');
}

// ---- RTF as other programs write it
const rtf = Uint8Array.from('{\\rtf1\\ansi\\ansicpg1252{\\fonttbl{\\f0\\fcharset204 Arial;}{\\f1 Times;}}{\\*\\unknown gone}\\f1 A\\\'e9 {\\f0 \\\'c6}\\u8364 ?{\\b B}\\par\\pard\\qr {\\v hidden}right\\par}', (c) => c.charCodeAt(0));
const r = bro.doc.read(rtf);
eq([r.text(), r.blocks[1].align], ['A\u00e9 \u0416\u20acB\nright', 'right'], 'code pages');

// ---- Markdown
const md = '# One #\n\nTwo\n---\n\na *b **c*** `d*` \\*e\\* [f][g] <h@example.com>  \nnext\n\n[g]: https://example.com/g "t"\n\n- [x] done\n- open\n\n  more\n\n| l | r |\n|---|--:|\n| 1 | 2 |\n\n```js\nx\n```\n';
const m = bro.doc.fromMarkdown(md);
eq(m.map((b) => b.type), ['heading', 'heading', 'paragraph', 'list', 'table', 'code'], 'Markdown');
eq(m[2].runs.map((x) => [x.text, x.bold ? 'b' : '', x.italic ? 'i' : '', x.code ? 'c' : '', x.link || '']), [
    ['a ', '', '', '', ''], ['b ', '', 'i', '', ''], ['c', 'b', 'i', '', ''], [' ', '', '', '', ''], ['d*', '', '', 'c', ''], [' *e* ', '', '', '', ''], ['f', '', '', '', 'https://example.com/g'], [' ', '', '', '', ''],
    ['h@example.com', '', '', '', 'mailto:h@example.com'], ['\nnext', '', '', '', '']], 'its runs');
eq([text(m[3].items[0].blocks), m[3].items[1].blocks.length, m[4].rows[1].cells[1].align], ['\u2611 done', 2, 'right'], 'its lists and tables');
const again = bro.doc.fromMarkdown(bro.doc.toMarkdown(m));
eq([again.map((b) => b.type), text(again), again[2].runs.length], [m.map((b) => b.type), text(m), 11], 'and back');  // the space after b is no longer slanted

// ---- PDF
const pdf = bro.doc.toPDF([{ type: 'toc', title: 'Contents' }, { type: 'pageBreak' }, ...blocks], { page: { size: 'A5' }, footer: 'Page {page} of {pages}' }), p = bro.pdf.open(pdf);
eq(p.pageCount, 2, 'pages');
eq([Math.round(p.page(1).width), Math.round(p.page(1).height)], [420, 595], 'their size');
for (const t of ['Report & more', 'A note', 'Page 2 of 2', 'Said']) assert(p.page(2).text().includes(t), 'the second page has ' + t + ': ' + p.page(2).text());
assert(!document.querySelector('.bro-doc'), 'the page is as it was');

// ---- mail
const eml = ['From: =?utf-8?Q?Zo=C3=AB?= <zoe@example.com>', 'To: Ann <ann@example.com>', 'Subject: Hi', 'Date: Tue, 3 Mar 2026 10:00:00 +0100', 'MIME-Version: 1.0', 'Content-Type: multipart/mixed; boundary=o', '',
    '--o', 'Content-Type: multipart/related; boundary=r', '', '--r', 'Content-Type: text/html; charset=utf-8', '', '<h2>Dear</h2><p>See <b>this</b> <img src="cid:p1"></p>',
    '--r', 'Content-Type: image/png', 'Content-Transfer-Encoding: base64', 'Content-ID: <p1>', 'Content-Disposition: inline', '', PNG.split(',')[1], '--r--',
    '--o', 'Content-Type: text/plain; name=a.txt', 'Content-Disposition: attachment; filename=a.txt', '', 'file', '--o--', ''].join('\r\n');
const e = bro.doc.read(new TextEncoder().encode(eml));
eq([e.mail.subject, e.mail.from, e.mail.to, e.mail.date.toISOString()], ['Hi', { name: 'Zo\u00eb', address: 'zoe@example.com' }, [{ name: 'Ann', address: 'ann@example.com' }], '2026-03-03T09:00:00.000Z'], 'who wrote');
eq([e.blocks.map((b) => b.type), !!e.blocks[1].runs.find((x) => x.image && x.image.length > 60)], [['heading', 'paragraph'], true], 'its body');
eq(e.mail.attachments.map((a) => [a.name, a.type, new TextDecoder().decode(a.data).trim()]), [['a.txt', 'text/plain', 'file']], 'what is attached');
console.log('doc formats ok');
