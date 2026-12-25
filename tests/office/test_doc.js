// bro.doc: documents written from HTML and blocks, and read back.
const eq = (got, want, what) => assert(JSON.stringify(got) === JSON.stringify(want), what + ': ' + JSON.stringify(got) + ', not ' + JSON.stringify(want));
const PNG = 'data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==';

const html = '<h1 id="top">Report &amp; more</h1><p style="text-align:center">Some <b>bold</b>, <i>italic</i> and <a href="https://example.com/?a=1&amp;b=2">a link</a>.<br>Next</p>'
    + '<ul><li>one</li><li>two<ol><li>inner</li></ol></li></ul><ol start="3"><li>three</li></ol>'
    + '<table><tr><th>A</th><th>B</th></tr><tr><td rowspan="2">x</td><td>1</td></tr><tr><td>2</td></tr></table>'
    + '<blockquote>said</blockquote><pre>a\n  b</pre><hr><p><img src="' + PNG + '" width="40" height="20" alt="dot"></p>';
const bytes = bro.doc.toBytes(html, {
    page: { size: 'Letter', landscape: true, margin: 36 }, header: 'Top', footer: 'Page {page} of {pages}', properties: { title: 'T & t', creator: 'me' },
    styles: { 'Heading 1': { color: '#112233' }, Fancy: { bold: true, align: 'right' } },
});
const z = bro.zip.open(bytes);
assert(z.names()[0] === '[Content_Types].xml', 'content types come first');
for (const p of ['word/document.xml', 'word/styles.xml', 'word/numbering.xml', 'word/settings.xml', 'word/header1.xml', 'word/footer1.xml', 'word/media/image1.png', 'word/_rels/document.xml.rels']) assert(z.has(p), 'part ' + p);
for (const p of z.names()) if (/\.(xml|rels)$/.test(p)) assert(!new DOMParser().parseFromString(z.text(p), 'application/xml').querySelector('parsererror'), p + ' is well formed');
assert(/w:instr=" PAGE "/.test(z.text('word/footer1.xml')), 'the page number is a field');

const d = bro.doc.read(bytes);
eq(d.blocks.map((b) => b.type), ['heading', 'paragraph', 'list', 'list', 'table', 'quote', 'code', 'rule', 'paragraph'], 'blocks');
eq([d.blocks[0].level, d.blocks[0].id, d.blocks[0].runs], [1, 'top', [{ text: 'Report & more' }]], 'heading');
eq(d.blocks[1].align, 'center', 'alignment');
eq(d.blocks[1].runs, [{ text: 'Some ' }, { bold: true, text: 'bold' }, { text: ', ' }, { italic: true, text: 'italic' }, { text: ' and ' }, { link: 'https://example.com/?a=1&b=2', text: 'a link' }, { text: '.\nNext' }], 'runs');
const list = d.blocks[2];
eq([list.ordered, list.items.length, list.items[1].blocks[1].type, list.items[1].blocks[1].ordered, d.blocks[3].start], [false, 2, 'list', true, 3], 'lists');
const table = d.blocks[4];
eq([table.rows[0].header, table.rows[1].cells[0].rowspan, table.rows[2].cells.length], [true, 2, 1], 'table');
eq(d.blocks[6].text, 'a\n  b', 'code');
const image = d.blocks[8].runs[0];
eq([image.width, image.height, image.alt, image.image[1]], [40, 20, 'dot', 0x50], 'picture');
eq([d.properties.title, d.page.size, d.page.margin.left], ['T & t', [792, 612], 36], 'page');
eq(d.footer[0].runs, [{ text: 'Page ' }, { field: 'page' }, { text: ' of ' }, { field: 'pages' }], 'footer');
eq(d.styles['heading 1'].color, '#112233', 'styles');

// What was read is written again the same, and through HTML.
const again = bro.doc.read(bro.doc.toBytes(d));
eq(again.blocks.map((b) => b.type), d.blocks.map((b) => b.type), 'written again');
eq(again.text(), d.text(), 'the same text');
eq(bro.doc.toText(bro.doc.fromHTML(d.html())), d.text(), 'the same through HTML');

// Blocks with a note, contents, and a style; and what is refused.
const more = bro.doc.read(bro.doc.toBytes([
    { type: 'toc', title: 'Contents' }, { type: 'heading', level: 2, text: 'First' },
    { type: 'paragraph', style: 'Fancy', runs: ['noted', { note: 'the note' }] }, { type: 'pageBreak' }, { type: 'list', ordered: true, format: 'a', items: ['x', ['y ', { text: 'z', bold: true }]] },
], { styles: { Fancy: { bold: true } } }));
const fancy = more.blocks.find((b) => b.style === 'Fancy');
eq(fancy.runs, [{ text: 'noted' }, { note: 'the note' }], 'a note and a style');
assert(more.blocks.some((b) => b.type === 'pageBreak') && more.blocks[more.blocks.length - 1].format === 'a', 'page break and list format');

// A file with things the blocks do not say keeps them when it is written again.
const W = 'http://schemas.openxmlformats.org/wordprocessingml/2006/main', REL = 'http://schemas.openxmlformats.org/officeDocument/2006/relationships/';
const theirs = bro.zip.open(bro.doc.toBytes('<p>First one</p><p>Second</p><ol><li>a</li><li>b</li></ol><p>With<span data-note="old note"></span></p>', { header: 'Head' }));
const patched = bro.zip.create();
for (const n of theirs.names()) {
    let x = theirs.text(n);
    if (n === 'word/document.xml') {
        x = x.replace('<w:p><w:r><w:t>First one</w:t></w:r></w:p>', '<w:p><w:pPr><w:contextualSpacing/></w:pPr><w:commentRangeStart w:id="0"/><w:r><w:rPr><w:kern w:val="28"/></w:rPr><w:t>First one</w:t></w:r><w:commentRangeEnd w:id="0"/><w:r><w:commentReference w:id="0"/></w:r></w:p>')
            .replace('<w:p><w:r><w:t>Second</w:t></w:r></w:p>', '<w:p><w:r><w:t>Second</w:t></w:r><w:del w:id="9" w:author="x"><w:r><w:delText>gone</w:delText></w:r></w:del></w:p>');
        assert(x.includes('w:kern') && x.includes('w:del '), 'the test file is made');
    }
    if (n === 'word/_rels/document.xml.rels') x = x.replace('</Relationships>', '<Relationship Id="rId90" Type="' + REL + 'comments" Target="comments.xml"/></Relationships>');
    if (n === '[Content_Types].xml') x = x.replace('</Types>', '<Override PartName="/word/comments.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.comments+xml"/></Types>');
    if (n === 'word/theme/theme1.xml') x = x.replace('name="Office"', 'name="Theirs"');
    patched.add(n, x);
}
patched.add('word/comments.xml', '<w:comments xmlns:w="' + W + '"><w:comment w:id="0" w:author="me"><w:p><w:r><w:t>Why?</w:t></w:r></w:p></w:comment></w:comments>');
const kept = bro.doc.read(patched.finish()), before = kept.text();
let out = bro.zip.open(bro.doc.toBytes(kept));
assert(out.text('word/document.xml').includes('w:delText') && out.text('word/comments.xml').includes('Why?') && out.text('word/theme/theme1.xml').includes('Theirs'), 'all is kept');
eq(bro.doc.read(bro.doc.toBytes(kept)).text(), before, 'unchanged');
kept.blocks[0].runs[0].text = 'First, changed';
kept.blocks[2].items.push('c');
kept.blocks.push({ type: 'list', ordered: true, items: ['new'] }, { type: 'paragraph', runs: ['more', { note: 'new note' }] });
kept.header = 'New head';
const changed = bro.doc.toBytes(kept);
out = bro.zip.open(changed);
const xml = out.text('word/document.xml');
assert(/<w:contextualSpacing\/><\/w:pPr><w:commentRangeStart w:id="0"\/><w:r><w:rPr><w:kern w:val="28"\/><\/w:rPr><w:t>First, changed</.test(xml) && xml.includes('w:commentReference'), 'a changed paragraph keeps its comment and looks');
assert(out.text('word/footnotes.xml').includes('old note') && out.text('word/footnotes.xml').includes('new note'), 'both notes');
for (const p of out.names()) if (/\.(xml|rels)$/.test(p)) assert(!new DOMParser().parseFromString(out.text(p), 'application/xml').querySelector('parsererror'), p + ' is well formed');
const back = bro.doc.read(changed);
eq(back.blocks.map((b) => b.type), ['paragraph', 'paragraph', 'list', 'paragraph', 'list', 'paragraph'], 'changed blocks');
eq([back.blocks[2].items.length, back.blocks[3].runs[1], back.blocks[5].runs[1], back.header[0].runs], [3, { note: 'old note' }, { note: 'new note' }, [{ text: 'New head' }]], 'what changed');

let refused = 0;
for (const bad of [[{ type: 'nothing' }], [{ type: 'paragraph', style: 'Unknown', text: 'x' }], [{ type: 'paragraph', align: 'up', text: 'x' }]]) try { bro.doc.toBytes(bad); } catch (e) { refused++; }
eq(refused, 3, 'mistakes are refused');
console.log('bro.doc ok');
