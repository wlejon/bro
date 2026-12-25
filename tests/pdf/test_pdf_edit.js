// Changing a PDF (docs/pdf-read-api.js): pages, forms, annotations, redaction,
// information, encryption, and each of them still there in the file saved.

function pdf(objects, trailer = '') {
    let out = '%PDF-1.7\n';
    const at = [];
    objects.forEach((o, i) => { at.push(out.length); out += `${i + 1} 0 obj\n${o}\nendobj\n`; });
    const start = out.length;
    out += `xref\n0 ${objects.length + 1}\n0000000000 65535 f \n`;
    for (const a of at) out += `${String(a).padStart(10, '0')} 00000 n \n`;
    out += `trailer\n<< /Size ${objects.length + 1} /Root 1 0 R ${trailer} >>\nstartxref\n${start}\n%%EOF\n`;
    return Uint8Array.from(out, (c) => c.charCodeAt(0));
}
const stream = (s, dict = '') => `<< /Length ${s.length} ${dict} >>\nstream\n${s}\nendstream`;
const text = (x, y, s, size = 12) => `BT /F1 ${size} Tf 1 0 0 1 ${x} ${y} Tm (${s}) Tj ET\n`;
const FONT = '<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>';

// Pages of 400 x 400 points; `extra(i)` goes into their dictionaries. Page i is object 4 + 2i.
function pages(contents, { catalog = '', extra = () => '', more = [], first = 4 + 2 * contents.length } = {}) {
    const objects = [`<< /Type /Catalog /Pages 2 0 R ${catalog} >>`, '', FONT];
    const kids = [];
    contents.forEach((c, i) => {
        kids.push(`${4 + 2 * i} 0 R`);
        objects.push(`<< /Type /Page /Parent 2 0 R /Contents ${5 + 2 * i} 0 R /Resources << /Font << /F1 3 0 R >> >> ${extra(i, first)} >>`, stream(c));
    });
    objects[1] = `<< /Type /Pages /Kids [${kids.join(' ')}] /Count ${contents.length} /MediaBox [0 0 400 400] >>`;
    return pdf([...objects, ...more]);
}
const said = (doc) => Array.from({ length: doc.pageCount }, (_, i) => doc.page(i + 1).text()).join('|');
const again = (doc, options) => bro.pdf.open(doc.save(options));
const throws = (f, what) => { let e = null; try { f(); } catch (x) { e = x; } assert(e instanceof Error, what); return e; };
const latin = (bytes) => { let s = ''; for (let i = 0; i < bytes.length; i += 4096) s += String.fromCharCode(...bytes.subarray(i, i + 4096)); return s; };
const pixel = (image, x, y) => Array.from(image.data.slice((y * image.width + x) * 4, (y * image.width + x) * 4 + 3));

const three = () => bro.pdf.open(pages(['one', 'two', 'three'].map((w) => text(50, 350, w))));

// ── Pages: order, doubled, joined, taken apart, turned and cut ──
{
    const doc = three(), last = doc.page(3);
    doc.arrange([3, 1, 1]);
    assert(said(doc) === 'three|one|one' && last.number === 1, said(doc) + ' ' + last.number);
    assert(said(again(doc)) === 'three|one|one', 'and in the file');
    assert(said(again(doc, { incremental: true })) === 'three|one|one', 'and behind it');

    const two = three();
    doc.append(two, { pages: [2], at: 1 });
    assert(said(doc) === 'two|three|one|one', said(doc));
    doc.append(doc, { pages: [1] });
    assert(said(again(doc)) === 'two|three|one|one|two', said(doc));
    assert(said(again(doc.extract([2, 5]))) === 'three|two', 'some of them');
    throws(() => doc.arrange([9]), 'no page 9');

    const page = doc.page(1);
    page.rotate(90);
    page.crop({ x: 0, y: 0, width: 200, height: 100 });
    assert(page.rotation === 90 && Math.round(page.width) === 200 && Math.round(page.height) === 100, `${page.width} x ${page.height}`);
    const gone = doc.page(5);
    doc.arrange([1]);
    throws(() => gone.text(), 'a page that was taken out');

    const made = bro.pdf.create();
    made.addPage({ width: 300, height: 200 });
    made.append(two);
    made.setInfo({ Title: 'Joined \u2014 all' });
    const saved = again(made);
    assert(saved.pageCount === 4 && saved.page(1).width === 300 && saved.info.Title === 'Joined \u2014 all', JSON.stringify(saved.info));
}

// ── A form ──
{
    const first = 6;
    const field = (rect, rest) => `<< /Type /Annot /Subtype /Widget /Rect [${rect}] /P 4 0 R ${rest} >>`;
    const doc = bro.pdf.open(pages([''], {
        catalog: `/AcroForm << /Fields [${[0, 1, 2].map((i) => `${first + i} 0 R`).join(' ')}] /DR << /Font << /Helv 3 0 R >> >> /DA (/Helv 0 Tf 0 g) >>`,
        extra: () => `/Annots [${[0, 1, 2].map((i) => `${first + i} 0 R`).join(' ')}]`,
        more: [
            field('50 300 250 320', '/FT /Tx /T (name)'),
            field('50 250 70 270', '/FT /Btn /T (member)'),
            field('50 200 250 220', '/FT /Ch /Ff 131072 /T (country) /Opt [[(pt) (Portugal)] [(no) (Norway)]]'),
        ],
    }));
    throws(() => doc.fill({ name: 'x', nobody: 'y' }), 'no such field');
    throws(() => doc.fill({ country: 'Atlantis' }), 'no such option');
    assert(doc.fields[0].value === null, 'and nothing was changed');
    doc.fill({ name: 'Zo\u00eb \u4e2d', member: true, country: 'Norway' });
    for (const d of [doc, again(doc), again(doc, { incremental: true })]) {
        const [name, member, country] = d.fields;
        assert(name.value === 'Zo\u00eb \u4e2d' && member.checked && country.value === 'no', JSON.stringify(d.fields));
        assert(d.page(1).text().includes('Zo\u00eb') && d.page(1).text().includes('Norway'), 'they are seen: ' + JSON.stringify(d.page(1).text()));
    }
    doc.fill({ name: null, member: false });
    assert(doc.fields[0].value === null && !doc.fields[1].checked, 'emptied');
}

// ── Annotations ──
{
    const doc = bro.pdf.open(pages([text(50, 350, 'mark this word')])), page = doc.page(1);
    const id = page.annotate({ type: 'highlight', boxes: doc.search('this')[0].boxes, text: 'why?', author: 'Ada', color: '#ffff00' });
    page.annotate({ type: 'rectangle', x: 100, y: 200, width: 50, height: 40, fill: '#00ff00', lineWidth: 0 });
    const box = page.annotate({ type: 'text', x: 200, y: 100, text: 'a remark' });
    page.annotate({ type: 'ink', strokes: [[[10, 10], [20, 30], [40, 10]]] });
    {   // a text's box goes with what it says
        const other = bro.pdf.open(pages([text(50, 350, 'x')])).page(1), a = (id) => other.annotations().find((o) => o.id === id);
        const long = 'Ben and all of his many friends from the street', one = other.annotate({ type: 'text', x: 20, y: 20, text: 'Ben' }), small = a(one);
        other.annotate({ id: one, text: long }); const wide = a(one);
        assert(wide.width > 5 * small.width && Math.abs(wide.height - small.height) < 0.1, 'longer, wider');
        other.annotate({ id: one, size: 24 }); assert(Math.abs(a(one).width - 2 * wide.width) < 8, 'larger letters, a larger box');
        const two = other.annotate({ type: 'text', x: 20, y: 90, width: 100, text: long }), tall = a(two);
        assert(tall.width === 100 && tall.height > 2 * small.height, 'as high as its lines');
        other.annotate({ id: two, text: long + long }); assert(a(two).width === 100 && a(two).height > 1.5 * tall.height, 'and still when they are more');
        other.annotate({ id: two, text: 'Ben' }); assert(a(two).width === 100, 'its own width stays');
    }
    page.annotate({ type: 'link', x: 0, y: 380, width: 50, height: 20, url: 'https://example.com/' });
    const answer = page.annotate({ type: 'note', x: 300, y: 50, text: 'because', replyTo: id });
    throws(() => page.annotate({ type: 'line', points: [[1, 1]] }), 'a line of one point');
    throws(() => page.annotate({ type: 'sparkle' }), 'no such type');

    const check = (d) => {
        const all = d.page(1).annotations(), types = all.map((a) => a.type).join();
        assert(types === 'highlight,rectangle,text,ink,link,note', types);
        assert(all[0].text === 'why?' && all[0].author === 'Ada' && all[0].color === '#ffff00' && all[0].boxes.length === 1, JSON.stringify(all[0]));
        assert(Math.abs(all[1].x - 100) < 0.01 && Math.abs(all[1].height - 40) < 0.01, JSON.stringify(all[1]));
        assert(all[3].strokes[0].length === 3 && all[5].replyTo === all[0].id, 'strokes and answers');
        assert(d.page(1).links()[0].url === 'https://example.com/', 'the link leads');
        const image = d.page(1).render();
        assert(pixel(image, 125, 220).join() === '0,255,0', 'the rectangle is filled: ' + pixel(image, 125, 220));
        assert(d.page(1).text().includes('a remark'), 'the text is on the page');
    };
    check(doc);
    check(again(doc));
    page.annotate({ id: box, x: 210, y: 150 });
    const moved = page.annotations().find((a) => a.id === box);
    assert(Math.abs(moved.x - 210) < 0.01 && Math.abs(moved.y - 150) < 0.01 && moved.text === 'a remark', JSON.stringify(moved));
    page.removeAnnotation(id);
    assert(!page.annotations().some((a) => a.id === id || a.id === answer), 'with its answer');
}

// ── Redaction: the text, the pixels and the shapes are gone from the file ──
{
    const contents = text(50, 350, 'Agent Smith was here') + 'q 100 0 0 100 50 200 cm BI /W 2 /H 2 /BPC 8 /CS /G ID \x10\x20\x30\x40 EI Q\n1 0 0 rg 200 200 100 100 re f\n';
    const doc = bro.pdf.open(pages([contents])), page = doc.page(1);
    const gone = page.redact(doc.search('Smith'));
    assert(gone.characters === 5, JSON.stringify(gone));
    assert(!page.text().includes('Smith') && page.text().includes('Agent') && page.text().includes('was here'), JSON.stringify(page.text()));
    const cut = page.redact({ x: 50, y: 100, width: 200, height: 50 }, { color: null });
    assert(cut.pictures === 1 && cut.shapes === 1, JSON.stringify(cut));
    const image = page.render();
    assert(pixel(image, 75, 125).join() === '255,255,255' && pixel(image, 75, 175)[0] < 80, 'the upper half of the picture');
    assert(pixel(image, 225, 125).join() === '255,255,255' && pixel(image, 225, 175).join() === '255,0,0' && pixel(image, 275, 125).join() === '255,0,0', 'a corner of the square');
    throws(() => doc.save({ incremental: true }), 'the old file may not be in it');
    const bytes = doc.save(), saved = bro.pdf.open(bytes);
    assert(!saved.text().includes('Smith') && saved.text().includes('was here'), 'in the file too');
    assert(!latin(bytes).includes('Smith'), 'nor as it was written');
}

// ── Back and forth ──
{
    const doc = three(), start = doc.mark();
    doc.arrange([2, 1]);
    doc.page(1).redact(doc.search('two'));
    const after = doc.mark();
    doc.rewind(start);
    assert(said(doc) === 'one|two|three' && said(again(doc, { incremental: true })) === 'one|two|three', said(doc));
    doc.rewind(after);
    assert(said(doc) === '|one', said(doc));
    throws(() => doc.save({ incremental: true }), 'what was taken out may not be in it');
    throws(() => doc.rewind(7), 'no such mark');
}

// ── Encryption ──
{
    const doc = three();
    const bytes = doc.save({ password: 'open', ownerPassword: 'boss', allow: ['print'] });
    assert(throws(() => bro.pdf.open(bytes), 'it is locked').code === 'password', 'and says so');
    for (const password of ['open', 'boss']) {
        const d = bro.pdf.open(bytes, { password });
        assert(d.encrypted && said(d) === 'one|two|three', password);
        d.page(1).annotate({ type: 'note', x: 10, y: 10, text: 'kept secret' });
        const more = bro.pdf.open(d.save({ incremental: true }), { password });
        assert(more.page(1).annotations()[0].text === 'kept secret', 'an addition is encrypted alike');
        assert(!again(d, { password: '', ownerPassword: '' }).encrypted, 'and it is taken off');
    }
}

// ── Headings and Markdown ──
{
    const doc = bro.pdf.open(pages([text(50, 350, 'The title', 24) + text(50, 310, 'Some words that make up the body of it.') + text(50, 296, 'And a second line of the same words.')]));
    const [p] = doc.page(1).paragraphs();
    assert(p.role === 'heading' && p.level === 1 && doc.headings()[0].text === 'The title', JSON.stringify(p));
    const md = doc.read({ as: 'markdown' });
    assert(md.startsWith('# The title\n\nSome words'), JSON.stringify(md));
    assert(doc.signatures.length === 0, 'nothing is signed');
}
