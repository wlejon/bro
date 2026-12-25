// What bro.pdf.print keeps as vectors (docs/pdf-api.js): conic gradients and
// what is under filters that change colours or cast a shadow.

const style = document.createElement('style');
style.textContent = `
    body { width: auto; height: auto; margin: 0; font: 16px/20px sans-serif; }
    .box { width: 96px; height: 96px; }
    @page { size: 4in 4in; margin: 0; }
`;
document.head.appendChild(style);
const root = document.getElementById('root');

const print = (html) => {
    root.innerHTML = html;
    flush();
    const bytes = bro.pdf.print(document);
    let raw = '';
    for (let i = 0; i < bytes.length; i += 4096) raw += String.fromCharCode(...bytes.subarray(i, i + 4096));
    const doc = bro.pdf.open(bytes);
    assert(doc.problems.length === 0, JSON.stringify(doc.problems));
    const seen = doc.page(1).render();
    const at = (x, y) => {   // of the page's CSS px
        const i = (Math.floor(y * seen.height / 384) * seen.width + Math.floor(x * seen.width / 384)) * 4;
        return Array.from(seen.data.subarray(i, i + 3));
    };
    return { raw, doc, at };
};
const near = (a, b, by = 12) => a.every((v, k) => Math.abs(v - b[k]) <= by);

// ── A conic gradient ──
{
    const { raw, at } = print('<div class="box" style="background: conic-gradient(#f00 0 25%, #0f0 25% 50%, #00f 50% 75%, #ff0 75%)"></div>');
    assert(raw.includes('/ShadingType 6') && !raw.includes('/Subtype /Image'), 'a mesh, not a picture');
    for (const [x, y, want] of [[72, 24, [255, 0, 0]], [72, 72, [0, 255, 0]], [24, 72, [0, 0, 255]], [24, 24, [255, 255, 0]]])
        assert(near(at(x, y), want), `${x}, ${y}: ${at(x, y)}, not ${want}`);
}

// ── Colours changed ──
{
    const { raw, doc, at } = print('<div class="box" style="filter: invert(1); background: #00f">Words</div>');
    assert(!raw.includes('/Subtype /Image') && doc.text().includes('Words'), 'no picture');
    assert(near(at(80, 80), [255, 255, 0]), `inverted: ${at(80, 80)}`);
}

// ── A shadow ──
{
    const { raw, doc, at } = print('<div class="box" style="filter: drop-shadow(48px 0 0 #0f0); background: #f00">Words</div>');
    assert(raw.includes('/Subtype /Image') && doc.text().includes('Words'), 'the shadow alone is a picture');
    assert(near(at(80, 80), [255, 0, 0]) && near(at(130, 80), [0, 255, 0]), `${at(80, 80)} over ${at(130, 80)}`);
}

// ── What cannot be ──
{
    const { raw } = print('<div class="box" style="filter: grayscale(1)"><div class="box" style="mix-blend-mode: multiply; background: #f00"></div></div>');
    assert(raw.includes('/Subtype /Image'), 'a blend under a filter is a picture');
}
