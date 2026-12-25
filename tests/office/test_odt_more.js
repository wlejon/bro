// What an .odt has beside text and tables: comments, formulas, boxes to tick,
// references, captions, text boxes and sections, written and read back.
const eq = (got, want, what) => assert(JSON.stringify(got) === JSON.stringify(want), what + ': ' + JSON.stringify(got) + ', not ' + JSON.stringify(want));
const date = new Date(Date.UTC(2024, 4, 6, 7, 8, 9));
const blocks = [
    { type: 'paragraph', runs: ['The ', { text: 'third', comments: ['a'] }, { text: ' try', bold: true, comments: ['a'] }, ', see ', { ref: 'fig-a' }, '.'] },
    { type: 'paragraph', runs: ['As ', { latex: 'x^2' }, ' says'] },
    { type: 'math', latex: '\\frac{a}{b}' },
    { type: 'caption', id: 'fig-a', text: 'Energy' },
    { type: 'list', items: [{ check: true, text: 'Measured' }, { check: false, text: 'Written up' }] },
    { type: 'textbox', width: 150, height: 60, float: 'left', fill: '#FFEEDD', blocks: [{ type: 'paragraph', text: 'Boxed' }] },
    { type: 'section', start: 'continuous', columns: { count: 2, gap: 20, line: true } },
    { type: 'paragraph', text: 'Left' }, { type: 'columnBreak' }, { type: 'paragraph', text: 'Right' },
    { type: 'section', page: { size: 'A4', landscape: true, margin: 50 } },
    { type: 'paragraph', text: 'Wide' },
];
const comments = [{ id: 'a', author: 'Bob', initials: 'B', date, text: 'Sure?\nReally?', done: true, replies: [{ author: 'Ann', text: 'Yes.' }] }];
const bytes = bro.doc.toBytes(blocks, { format: 'odt', comments });

const zip = bro.zip.open(bytes);
assert(zip.has('Object 1/content.xml') && zip.has('Object 2/content.xml'), 'the formulas are files of their own');

const d = bro.doc.read(bytes, { boxes: true }), b = d.blocks;
eq(b.map((x) => x.type), ['paragraph', 'paragraph', 'paragraph', 'paragraph', 'list', 'textbox', 'section', 'paragraph', 'columnBreak', 'paragraph', 'section', 'paragraph'], 'the blocks');

const c = d.comments[0];
eq([d.comments.length, c.author, c.initials, c.date.getTime(), c.text, c.done], [1, 'Bob', 'B', date.getTime(), 'Sure?\nReally?', true], 'a comment');
eq(c.replies.map((r) => [r.author, r.text]), [['Ann', 'Yes.']], 'its reply');
eq(b[0].runs.filter((r) => r.comments).map((r) => [r.text, r.comments[0] === c.id]), [['third', true], [' try', true]], 'where it is');

const ref = b[0].runs.find((r) => r.ref);
eq([ref.ref, ref.text], ['fig-a', 'Figure 1'], 'a reference');
eq([b[3].id, b[3].runs.map((r) => r.text).join(''), b[3].runs.find((r) => r.instr).instr], ['fig-a', 'Figure 1: Energy', 'SEQ Figure \\* ARABIC'], 'a caption');

const inline = b[1].runs.find((r) => r.math);
assert(/<msup>/.test(inline.math) && !inline.display, 'a formula in a line: ' + inline.math);
assert(/<mfrac>/.test(b[2].runs[0].math) && b[2].runs[0].display, 'and one on its own: ' + b[2].runs[0].math);

const ticks = b[4].items.map((i) => i.blocks[0].runs);
eq(ticks.map((r) => r[0].check), [true, false], 'boxes to tick');
eq(ticks.map((r) => r.slice(1).map((x) => x.text).join('').trim()), ['Measured', 'Written up'], 'and what is beside them');

eq([b[5].width, b[5].height, b[5].float, b[5].fill, bro.doc.toText(b[5].blocks).trim()], [150, 60, 'left', '#FFEEDD', 'Boxed'], 'a text box');
eq([b[6].start, b[6].columns], ['continuous', { count: 2, gap: 20, line: true }], 'columns');
eq([b[10].start, b[10].page.size.map(Math.round), b[10].page.margin.left], ['page', [842, 595], 50], 'a page of its own');
assert(bro.doc.read(bytes).blocks.every((x) => x.type !== 'textbox') && bro.doc.read(bytes).text().includes('Boxed'), 'a box as its content');

// As a .docx and back it says the same.
const again = bro.doc.read(bro.doc.toBytes(d.blocks, { comments: d.comments }));
eq(again.comments.map((x) => [x.author, x.text, x.replies.length]), [['Bob', 'Sure?\nReally?', 1]], 'as a docx');
