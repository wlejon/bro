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

// ── A line's fill ──
// An SVG path is filled black unless it says otherwise. Of a straight line
// that is nothing, but a PDF reader would draw it a pixel thick.
{
    const drawn = (d) => {
        const { raw } = print(`<svg width="96" height="96"><path d="${d}" stroke="#ccc"/></svg>`);
        const streams = [...raw.matchAll(/stream\n([\s\S]*?)\nendstream/g)].map((m) => Uint8Array.from(m[1], (c) => c.charCodeAt(0)));
        let text = '', left = streams.length;
        for (const s of streams)
            new Response(new Blob([s]).stream().pipeThrough(new DecompressionStream('deflate'))).text()
                .then((t) => { text += t; }, () => {}).finally(() => { left--; });
        assert(waitUntil(() => left === 0), 'streams read');
        return text;
    };
    const fills = (t) => (t.match(/^0 0 0 rg$/gm) ?? []).length;
    for (const d of ['M20 2V38', 'M2 2L38 20', 'M2 2C10 10 20 20 30 30', 'M2 2H38M2 9H38', 'M5 5L30 30L10 10Z']) {
        const t = drawn(d);
        assert(/0\.8 0\.8 0\.8 RG/.test(t), `${d}: stroked`);
        assert(fills(t) === 0, `${d}: a flat shape is not filled`);
    }
    assert(fills(drawn('M2 2H38V9')) === 1, 'a shape with an inside is');
}

// ── What cannot be ──
{
    const { raw } = print('<div class="box" style="filter: grayscale(1)"><div class="box" style="mix-blend-mode: multiply; background: #f00"></div></div>');
    assert(raw.includes('/Subtype /Image'), 'a blend under a filter is a picture');
}

// ── SVG text with a stroke is still text, whichever is painted first ──
for (const attrs of ['paint-order="stroke"', '', 'paint-order="stroke" transform="rotate(8)"', 'rotate="10"']) {
    const { raw, doc, at } = print(`<svg width="200" height="60"><text x="10" y="40" font-size="32" font-weight="bold" stroke="#f00" stroke-width="6" fill="#00f" ${attrs}>Pancakes</text></svg>`);
    const text = doc.text().replace(/\s+/g, '');
    assert(text.includes('Pancakes') && !raw.includes('/Subtype /Image'), `${attrs}: found in the page, which reads "${text}"`);
    let blue = 0, red = 0;
    for (let y = 5; y < 60; y++) for (let x = 5; x < 190; x++) { blue += near(at(x, y), [0, 0, 255], 40); red += near(at(x, y), [255, 0, 0], 40); }
    assert(red > 200, `${attrs}: the stroke is drawn, ${red}`);
    if (attrs.startsWith('paint')) assert(blue > 200, `${attrs}: the fill is over the stroke, ${blue}`);
}
