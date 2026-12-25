// Damaged office files: what is only incomplete is passed over, and what cannot
// be read is refused in words of the reader's own.

const read = (kind, bytes) => kind === 'sheet' ? bro.sheet.open(bytes) : bro[kind].read(bytes);
const files = {
    doc: bro.doc.toBytes([{ type: 'heading', level: 1, runs: 'Title' }, { type: 'paragraph', runs: 'Some text' }]),
    slides: bro.slides.toBytes([{ title: 'One' }, { title: 'Two' }]),
};
{
    const book = bro.sheet.create();
    book.add('One', [[1.5]]);
    files.sheet = book.toBytes();
}
// The file with one of its parts changed.
function changed(bytes, part, change) {
    const z = bro.zip.open(bytes), w = bro.zip.create();
    let met = false;
    for (const n of z.names()) {
        const was = n === part ? z.text(n) : null, is = was === null ? z.read(n) : change(was);
        if (was !== null) met = is !== was;
        if (!n.endsWith('/')) w.add(n, is);
    }
    assert(met, part + ' is changed');
    return w.finish();
}
for (const [kind, bytes] of Object.entries(files)) {
    read(kind, changed(bytes, '[Content_Types].xml', (t) => t.replace(/(<Types[^>]*>)/, '$1<Default/><Override ContentType="x"/>')));
    read(kind, changed(bytes, '_rels/.rels', (t) => t.replace(/(<Relationships[^>]*>)/, '$1<Relationship Id="a"/><Relationship Id="b" Type="c"/>')));
}

// Old Word's, cut or overwritten anywhere: read, or refused.
for (const [name, bytes] of [['rtf', bro.doc.toBytes([{ type: 'list', items: ['a', 'b'] }], { format: 'rtf' })], ['odt', bro.doc.toBytes('Text', { format: 'odt' })]]) {
    for (let at = 0; at < bytes.length; at += Math.ceil(bytes.length / 60)) {
        for (const b of [bytes.slice(0, at), bytes.map((v, i) => i === at ? 125 : v)]) {
            try { bro.doc.read(b); } catch (e) { assert(!/^Cannot |bounds|^undefined/.test(e.message), `${name} at ${at}: ${e.message}`); }
        }
    }
}
bro.doc.read(new TextEncoder().encode('{\\rtf1{\\*\\listtable\\levelnfc23\\levelstartat2\\listid7{\\list\\levelnfc0}}text}'));

// Formats that end in the middle, and a value too large for a fraction.
{
    const book = bro.sheet.create();
    const s = book.add('One');
    for (const [i, format] of ['0.0\\', '\\', ';\\', '"open', '[', '_', '*', '# ?/?', '?/?'].entries()) {
        s.set(`A${i + 1}`, 1e300, { format });
        assert(typeof s.cell(`A${i + 1}`).text === 'string', 'shown as ' + format);
    }
}
console.log('damaged office files: ok');
