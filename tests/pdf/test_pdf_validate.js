// bro.pdf.validate (docs/pdf-api.js): what bro.pdf.print writes for keeping
// passes, and files with one thing wrong say which clause it is of.

const style = document.createElement('style');
style.textContent = `
    body { width: auto; height: auto; font: 16px/20px sans-serif; }
    .faint { opacity: 0.5; }
    @page { size: 5in 4in; margin: 48px; @bottom-center { content: counter(page); } }
`;
document.head.appendChild(style);
document.getElementById('root').innerHTML = `
    <h1 id="top">Title</h1>
    <p>Some text and <a href="https://example.com/a">a link</a>, <a href="#top">back</a>.</p>
    <h2>Below</h2>
    <p class="faint">Seen through</p>
    <ol><li>One</li><li>Two</li></ol>
    <svg width="40" height="20" role="img" aria-label="A bar"><rect width="40" height="20" fill="#00f"/></svg>
    <table><thead><tr><th>Name</th><th>Square</th></tr></thead><tbody><tr><td>2</td><td>4</td></tr></tbody></table>`;
flush();

const all = ['PDF/A-2a', 'PDF/UA-1'];
const told = (r) => JSON.stringify(r.problems, null, 1);

// ── Our own ──
const kept = bro.pdf.print(document, { archive: true, title: 'Kept', language: 'en' });
{
    const own = bro.pdf.validate(kept);
    assert(own.claims.join() === all.join() && own.standards.join() === all.join(), `it is held to what it claims: ${own.claims}`);
    assert(own.valid && own.complete, told(own));
    assert(own.checked.length > 70 && own.checked.every((r) => r.clause && r.rule), 'every rule has its clause');
}

// ── A plain one is neither ──
{
    const r = bro.pdf.validate(bro.pdf.print(document, { tagged: false, title: 'Plain' }), { as: all });
    const has = (standard, clause) => r.problems.some((p) => p.standard === standard && p.clause === clause);
    assert(!r.valid && r.claims.length === 0, 'it claims nothing');
    assert(has('PDF/A-2', '6.2.4.3') && has('PDF/A-2', '6.6.2.1') && has('PDF/A-2', '6.7.3.3'), told(r));
    assert(has('PDF/UA-1', '7.1') && has('PDF/UA-1', '5'), told(r));
    const plain = bro.pdf.validate(bro.pdf.print(document));
    assert(plain.standards.join() === 'PDF/A-2b', 'and is held to the least');
}

// ── One thing wrong ──
// Put in the bytes of the good one, as long as what was there.
const wrong = (from, to) => {
    assert(from.length === to.length, `${from} is as long as ${to}`);
    const bytes = kept.slice(), want = Array.from(from, (c) => c.charCodeAt(0));
    let at = -1;
    for (let i = 0; at < 0 && i + want.length <= bytes.length; ++i) if (want.every((c, k) => bytes[i + k] === c)) at = i;
    assert(at >= 0, `${from} is in it`);
    for (let k = 0; k < to.length; ++k) bytes[at + k] = to.charCodeAt(k);
    return bro.pdf.validate(bytes, { as: all });
};
for (const [from, to, clause] of [
    ['/Marked true', '/Marked null', '6.7.2.2'],
    ['/Alt (A bar)', '/Abc (A bar)', '7.3'],
    ['/S /H2 ', '/S /H4 ', '7.4.2'],
    ['/F 4 /Border', '/F 2 /Border', '6.3.2'],
    ['/S /URI /URI', '/S /XRI /URI', '6.5.1'],
    ['/Lang (en)', '/Lang (3n)', '6.7.4'],
    ['/Scope /Column', '/Scope /Colour', '7.5'],
    ['<pdfuaid:part>1', '<pdfuaid:part>3', '5'],
]) {
    const r = wrong(from, to);
    assert(!r.valid && r.problems.some((p) => p.clause === clause), `${to}: not ${clause} but ${told(r)}`);
}

let refused = false;
try { bro.pdf.validate(kept, { as: 'PDF/X' }); } catch (e) { refused = e instanceof TypeError; }
assert(refused, 'a standard it does not know');
