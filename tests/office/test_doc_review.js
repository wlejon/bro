// bro.doc: comments, tracked changes, formulas, boxes to tick, fields, captions,
// sections and text boxes, written, read, and written into their own file again.
const eq = (got, want, what) => assert(JSON.stringify(got) === JSON.stringify(want), what + ': ' + JSON.stringify(got) + ', not ' + JSON.stringify(want));
const wellFormed = (bytes) => {
    const z = bro.zip.open(bytes);
    for (const p of z.names()) if (/\.(xml|rels)$/.test(p)) assert(!new DOMParser().parseFromString(z.text(p), 'application/xml').querySelector('parsererror'), p + ' is well formed');
    return z;
};
const date = new Date('2026-01-02T03:04:05Z'), by = (kind, more) => ({ kind, author: 'Ann', date, ...more });

// ---- comments and changes ----
const bytes = bro.doc.toBytes([
    { type: 'paragraph', runs: ['Plain ', { text: 'noted', comments: ['a'] }, ' and ', { text: 'new', changes: [by('insert')] }, { text: 'old', changes: [by('delete')] }] },
    { type: 'paragraph', runs: [{ text: 'big', bold: true, changes: [by('format', { was: { italic: true } })] }], changes: [by('format', { was: { align: 'right' } })] },
    { type: 'paragraph', runs: [{ text: 'here', changes: [by('moveFrom', { move: 'm' })] }, 'kept'] },
    { type: 'paragraph', runs: [{ text: 'here', changes: [by('moveTo', { move: 'm' })] }] },
    { type: 'paragraph', runs: ['Joined '], changes: [by('delete')] }, { type: 'paragraph', text: 'line' },
    { type: 'table', rows: [{ cells: ['stays'] }, { cells: ['goes'], changes: [by('delete')] }] },
], { comments: [{ id: 'a', author: 'Bob', date, text: 'Why?\nReally', done: true, replies: [{ id: 'b', author: 'Ann', text: 'Because' }] }] });
let z = wellFormed(bytes), xml = z.text('word/document.xml');
for (const s of ['<w:ins ', '<w:del ', '<w:delText>old<', '<w:rPrChange ', '<w:pPrChange ', '<w:moveFromRangeStart ', '<w:moveToRangeEnd ', '<w:commentRangeStart w:id="0"/>', '<w:commentReference w:id="1"/>']) assert(xml.includes(s), 'the document has ' + s);
assert(z.has('word/comments.xml') && /w15:done="1"/.test(z.text('word/commentsExtended.xml')), 'comments and their state');

const d = bro.doc.read(bytes);
// The last line is the empty paragraph Word wants after a table that ends a document.
eq(d.text(), 'Plain noted and new\nbig\nkept\nhere\nJoined line\nstays\n', 'read as accepted');
eq([d.comments.length, d.comments[0].author, d.comments[0].text, d.comments[0].done, d.comments[0].replies[0].text], [1, 'Bob', 'Why?\nReally', true, 'Because'], 'a thread');
eq(d.blocks[0].runs.find((r) => r.comments).text, 'noted', 'what it is on');

const t = bro.doc.read(bytes, { changes: true }), kinds = (x) => (x.changes || []).map((c) => c.kind);
eq(t.blocks[0].runs.map((r) => [r.text, kinds(r)]).slice(-2), [['new', ['insert']], ['old', ['delete']]], 'inserted and deleted');
eq([t.blocks[0].runs[3].changes[0].author, t.blocks[0].runs[3].changes[0].date.getTime()], ['Ann', date.getTime()], 'by whom and when');
eq([t.blocks[1].runs[0].changes[0].was, t.blocks[1].changes[0].was], [{ italic: true }, { align: 'right' }], 'the looks before');
eq([t.blocks[2].runs[0].changes[0].move, t.blocks[3].runs[0].changes[0].kind, kinds(t.blocks[4]), kinds(t.blocks[6].rows[1])], ['m', 'moveTo', ['delete'], ['delete']], 'a move, a paragraph end and a row');
assert(/<del data-author="Ann"[^>]*>old<\/del>/.test(t.html({ changes: true })) && !t.html().includes('old'), 'changes in HTML when asked for');

// Written again: what is new joins what was there.
t.blocks[0].runs[0].text = 'Plainly ';
t.comments[0].replies.push({ id: 'c', author: 'Cy', text: 'Fine' });
const again = bro.doc.toBytes(t);
wellFormed(again);
const u = bro.doc.read(again, { changes: true });
eq([u.blocks[0].runs[0].text, u.comments[0].text, u.comments[0].done, u.comments[0].replies.map((r) => r.text)], ['Plainly ', 'Why?\nReally', true, ['Because', 'Fine']], 'a reply is added');
eq([u.blocks[0].runs.map(kinds), u.blocks[2].runs[0].changes[0].move], [t.blocks[0].runs.map(kinds), 'm'], 'the changes stay');

// ---- formulas, boxes, fields, captions ----
const more = bro.doc.toBytes([
    { type: 'figures', title: 'Figures' },
    { type: 'paragraph', runs: ['Inline ', { latex: 'x^2+\\frac{1}{2}' }, ' and see ', { ref: 'fig' }, ' on ', { ref: 'fig', show: 'page' }] },
    { type: 'math', latex: '\\sum_{i=1}^{n} i = \\sqrt{n}' },
    { type: 'caption', text: 'First' }, { type: 'caption', id: 'fig', text: 'Second' },
    { type: 'list', items: [{ check: true, text: 'done' }, { check: false, text: 'open' }] },
    { type: 'paragraph', runs: [{ instr: 'AUTHOR', text: 'Ann' }] },
]);
z = wellFormed(more);
xml = z.text('word/document.xml');
for (const s of ['<m:oMath>', '<m:oMathPara>', '<m:f>', '<m:nary>', '<m:rad>', '<w14:checkbox>', ' REF fig \\h ', ' PAGEREF fig \\h ', ' SEQ Figure \\* ARABIC ', ' AUTHOR ']) assert(xml.includes(s), 'the document has ' + s);
const m = bro.doc.read(more);
const all = (list) => list.flatMap((b) => [b, ...all(b.blocks || []), ...(b.items || []).flatMap((i) => all(i.blocks))]);
const runs = all(m.blocks).flatMap((b) => b.runs || []), math = runs.filter((r) => r.math);
eq([math.length, math[0].display, math[1].display], [2, undefined, true], 'formulas');
assert(/<mfrac>/.test(math[0].math) && /<msqrt>/.test(math[1].math) && /alttext="[^"]*\\sum/.test(math[1].math), 'as MathML with its LaTeX');
eq(runs.filter((r) => r.ref).map((r) => [r.ref, r.show, r.text]), [['fig', undefined, 'Figure 2'], ['fig', 'page', '1']], 'references');
eq(runs.filter((r) => r.check !== undefined).map((r) => r.check), [true, false], 'boxes to tick');
eq(runs.filter((r) => r.instr).map((r) => [r.instr, r.text]), [['SEQ Figure \\* ARABIC', '1'], ['SEQ Figure \\* ARABIC', '2'], ['AUTHOR', 'Ann']], 'fields');
assert(m.text().includes('Figure 2: Second') && m.html().includes('<math') && /<input type="checkbox" checked/.test(m.html()), 'as text and HTML');
assert(/- \[x\] done/.test(bro.doc.toMarkdown(m)) && /\$[^$]*\\frac/.test(bro.doc.toMarkdown(m)), 'as Markdown');

// ---- sections and text boxes ----
const paged = bro.doc.toBytes([
    { type: 'paragraph', text: 'One' }, { type: 'section', start: 'continuous', columns: { count: 2, gap: 20, line: true } },
    { type: 'paragraph', text: 'Left' }, { type: 'columnBreak' }, { type: 'paragraph', text: 'Right' },
    { type: 'section', page: { size: 'A4', landscape: true } }, { type: 'textbox', width: 200, height: 50, float: 'right', fill: '#FFEEDD', blocks: [{ type: 'paragraph', text: 'Boxed' }] }, { type: 'paragraph', text: 'Wide' },
], { header: 'Head' });
assert((wellFormed(paged).text('word/document.xml').match(/<w:sectPr>/g) || []).length === 3, 'three sections');
const s = bro.doc.read(paged, { boxes: true }), parts = s.blocks.filter((b) => b.type === 'section'), box = s.blocks.find((b) => b.type === 'textbox');
eq([parts.length, parts[0].start, parts[0].columns, parts[1].start, parts[1].page.landscape, s.page.landscape], [2, 'continuous', { count: 2, gap: 20, line: true }, 'page', true, false], 'sections');
eq([box.width, box.height, box.float, box.fill, box.blocks[0].runs[0].text], [200, 50, 'right', '#FFEEDD', 'Boxed'], 'a text box');
assert(s.blocks.some((b) => b.type === 'columnBreak') && !bro.doc.read(paged).blocks.some((b) => b.type === 'textbox'), 'a column break; and boxes only when asked for');

const sectionsOf = (bytes) => wellFormed(bytes).text('word/document.xml').match(/<w:sectPr\b[\s\S]*?<\/w:sectPr>/g);
s.blocks[0].runs[0].text = 'Changed';
eq(sectionsOf(bro.doc.toBytes(s)), sectionsOf(paged), 'sections stay as they were');
s.blocks.splice(s.blocks.indexOf(parts[0]), 1);
const fewer = bro.doc.read(bro.doc.toBytes(s));
eq([fewer.blocks.filter((b) => b.type === 'section').length, fewer.header[0].runs[0].text, fewer.columns], [1, 'Head', undefined], 'one section fewer');
console.log('bro.doc review ok');
