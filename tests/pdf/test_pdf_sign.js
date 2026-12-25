// Signing a PDF and reading signatures (docs/pdf-read-api.js): who, over what,
// and what was changed since.

const throws = (f, what) => { let e = null; try { f(); } catch (x) { e = x; } assert(e instanceof Error, what); return e.message; };
const password = 'correct horse';
const certificate = bro.pdf.createIdentity({ name: 'Ada Lovelace', organization: 'Engines', email: 'ada@example.com', password });

function document() {
    const doc = bro.pdf.create();
    for (const words of ['the first page', 'the second page']) doc.addPage({ width: 400, height: 400 }).annotate({ type: 'text', x: 20, y: 20, text: words });
    return bro.pdf.open(doc.save());
}

// ── One signature, seen on the page ──
const bytes = document().sign({ certificate, password, reason: 'I agree', location: 'London', page: 2, x: 200, y: 300, width: 180, height: 60 });
{
    const doc = bro.pdf.open(bytes), [s] = doc.signatures;
    assert(doc.signatures.length === 1 && s.intact && s.wholeFile && s.problem === '', JSON.stringify(s));
    assert(s.signer === 'Ada Lovelace' && s.issuer === 'Ada Lovelace' && s.name === 'Ada Lovelace', s.signer);
    assert(s.reason === 'I agree' && s.location === 'London' && s.digest === 'SHA256' && s.kind === 'approval', JSON.stringify(s));
    assert(s.coveredBytes === bytes.length && Math.abs(Date.parse(s.signedAt) - Date.now()) < 3600e3, s.signedAt);
    assert(s.timestamp === null && s.changes.length === 0, 'nothing since');
    assert(doc.page(2).text().includes('I agree'), 'it is seen: ' + JSON.stringify(doc.page(2).text()));
}

// ── A byte that is another ──
{
    const forged = bytes.slice();
    forged[forged.length >> 2] ^= 1;
    const doc = bro.pdf.open(forged);
    assert(doc.signatures.every((s) => !s.intact), 'it does not hold');
}

// ── Changed after it, and signed again ──
{
    const doc = bro.pdf.open(bytes);
    doc.page(1).annotate({ type: 'rectangle', x: 50, y: 100, width: 40, height: 40 });
    const more = bro.pdf.open(doc.save()), [s] = more.signatures;
    assert(s.intact && !s.wholeFile, 'an addition leaves it good: ' + s.problem);
    assert(s.changes.length === 1 && s.changes[0].what === 'annotation' && s.changes[0].how === 'added' && s.changes[0].page === 1 && s.changes[0].name === 'square', JSON.stringify(s.changes));
    const was = s.document();
    assert(was.page(1).annotations().length === 1 && more.page(1).annotations().length === 2, 'the document as it was signed');

    const twice = bro.pdf.open(more.sign({ certificate, password, field: 'Second' }));
    assert(twice.signatures.length === 2 && twice.signatures.every((x) => x.intact), JSON.stringify(twice.signatures));
    assert(twice.signatures[1].field === 'Second' && twice.signatures[1].wholeFile, 'over all of it');
    assert(twice.signatures[0].changes.some((c) => c.what === 'signature' && c.how === 'added' && c.name === 'Second'), JSON.stringify(twice.signatures[0].changes));
    throws(() => twice.sign({ certificate, password, field: 'Second' }), 'it is signed');
    throws(() => twice.sign({ certificate, password, certify: 'fill' }), 'only the first certifies');
}

// ── Certified, and encrypted ──
{
    const doc = bro.pdf.open(document().sign({ certificate, password, certify: 'nothing' }));
    assert(doc.signatures[0].kind === 'certification' && doc.signatures[0].allows === 'nothing' && doc.signatures[0].intact, JSON.stringify(doc.signatures));
    throws(() => doc.sign({ certificate, password }), 'nothing may come after it');

    const sealed = bro.pdf.open(document().save({ password: 'open' }), { password: 'open' });
    const signed = bro.pdf.open(sealed.sign({ certificate, password, reason: 'secret' }), { password: 'open' });
    assert(signed.signatures[0].intact && signed.signatures[0].reason === 'secret', JSON.stringify(signed.signatures));
}

// ── What cannot be done ──
{
    const doc = document();
    assert(throws(() => doc.sign({ certificate, password: 'wrong' }), 'a wrong password').includes('password'), 'and says so');
    throws(() => doc.sign({ certificate: new Uint8Array(20) }), 'no certificate');
    throws(() => doc.sign({}), 'none at all');
    throws(() => bro.pdf.createIdentity({ name: 'Ada' }), 'a file without a password');
    assert(doc.signatures.length === 0 && doc.pageCount === 2, 'it stays as it was');
}
