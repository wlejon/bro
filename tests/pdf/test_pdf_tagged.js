// bro.pdf.print's structure and PDF/A (docs/pdf-api.js): what the parts of a
// document are, figures with their text, decoration left out, every mark in the
// tree, and what a file for keeping says of itself.

const style = document.createElement('style');
style.textContent = `
    body { width: auto; height: auto; font: 16px/20px sans-serif; }
    .faint { opacity: 0.5; }
    @page { size: 5in 4in; margin: 48px; @bottom-center { content: counter(page); } }
`;
document.head.appendChild(style);
const rows = Array.from({ length: 30 }, (_, i) => `<tr><th>Row ${i}</th><td>${i * i}</td></tr>`).join('');
document.getElementById('root').innerHTML = `
    <h1>Title</h1>
    <p>Some text and <a href="https://example.com/a">a link</a>.</p>
    <p class="faint">Seen through</p>
    <ol><li>One</li><li>Two</li></ol>
    <svg width="40" height="20" role="img" aria-label="A bar"><rect width="40" height="20" fill="#00f"/></svg>
    <svg width="40" height="20" aria-hidden="true"><rect width="40" height="20" fill="#0f0"/></svg>
    <table><thead><tr><th>Name</th><th>Square</th></tr></thead><tbody>${rows}</tbody></table>`;
flush();

const textOf = (bytes) => {
    let raw = '';
    for (let i = 0; i < bytes.length; i += 4096) raw += String.fromCharCode(...bytes.subarray(i, i + 4096));
    return raw;
};
const count = (raw, what) => raw.split(what).length - 1;

// ── The structure ──
const bytes = bro.pdf.print(document);
const raw = textOf(bytes);
assert(raw.includes('/MarkInfo << /Marked true >>') && raw.includes('/Type /StructTreeRoot'), 'it is tagged');
for (const [type, n] of [['Document', 1], ['H1', 1], ['L', 1], ['LI', 2], ['Lbl', 2], ['LBody', 2], ['Link', 1], ['Table', 1],
                         ['THead', 1], ['TR', 31], ['TD', 30], ['TH', 32], ['Figure', 1]])
    assert(count(raw, `/S /${type} `) === n, `${type}: ${count(raw, `/S /${type} `)}, not ${n}`);
assert(raw.includes('/Alt (A bar)'), 'the figure has its text');
assert(count(raw, '/Scope /Row') === 30 && count(raw, '/Scope /Column') === 2, 'what the heads are of');
assert(/\/Subtype \/Link[^>]*>>[^>]*\/Contents \(a link\) \/StructParent \d+/.test(raw) && raw.includes('/Type /OBJR'), 'the link is in it');
assert(/\/Subtype \/Form[^\n]*\/StructParents \d+/.test(raw) && raw.includes('/Stm '), 'so is what is in a group');

const doc = bro.pdf.open(bytes);
assert(doc.problems.length === 0, JSON.stringify(doc.problems));
assert(doc.text().includes('Seen through') && doc.text().includes('Row 29'), 'and it reads as before');

const again = bro.pdf.print(document);
assert(bytes.length === again.length && bytes.every((b, i) => b === again[i]), 'printed twice, it is the same');
assert(!textOf(bro.pdf.print(document, { tagged: false })).includes('/StructTreeRoot'), 'not when it is not wanted');

// ── A formula is one thing with its text, and a footnote's call a link ──
{
    const root = document.getElementById('root'), was = root.innerHTML, note = document.createElement('style');
    note.textContent = '.note { float: footnote; }';
    document.head.appendChild(note);
    root.innerHTML = `<div>Say <math alttext="a over b, and c"><mfrac><mi>a</mi><mi>b</mi></mfrac><mo>+</mo><mi>c</mi></math> now.</div>
        <math display="block" alttext="d over e"><mfrac><mi>d</mi><mi>e</mi></mfrac></math>
        <p>Called<span class="note">The note</span> here.</p>`;
    flush();
    const raw = textOf(bro.pdf.print(document));
    assert(count(raw, '/S /Formula ') === 2 && raw.includes('/Alt (a over b, and c)') && raw.includes('/Alt (d over e)'), 'formulas are whole');
    assert(count(raw, '/S /P ') === 2, `the text about one is one paragraph: ${count(raw, '/S /P ')}`);
    assert(count(raw, '/S /Link ') === 1 && /\/S \/Reference \/P \d+ 0 R \/K \[ \d+ 0 R \]/.test(raw), 'the call and its link are in a Link');
    root.innerHTML = was;
    note.remove();
    flush();
}

// ── For keeping ──
{
    const kept = textOf(bro.pdf.print(document, { archive: true, title: 'Kept & <safe>', date: Date.UTC(2026, 0, 2, 3, 4, 5) }));
    assert(kept.includes('<pdfaid:part>2</pdfaid:part>') && kept.includes('<pdfaid:conformance>A</pdfaid:conformance>'), 'it says what it is');
    assert(kept.includes('Kept &amp; &lt;safe&gt;') && kept.includes('2026-01-02T03:04:05Z'), 'and its title and date');
    assert(kept.includes('/S /GTS_PDFA1') && !kept.includes('/Interpolate true'), 'with its colours');
    const plain = textOf(bro.pdf.print(document, { archive: true, tagged: false }));
    assert(plain.includes('<pdfaid:conformance>U</pdfaid:conformance>'), 'untagged, it is level U');
}
