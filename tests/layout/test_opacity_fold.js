// An element faded with opacity whose paint is one fill (or a background's
// pieces side by side) is recorded as that fill at the faded alpha, with no
// offscreen layer (render::CommandBuffer::foldLayerAlpha). It must look as
// the layer did. Each faded box here has a twin holding, well to its side, a
// mark of another kind (a rounded border's stroke): a second draw, which
// keeps the twin's layer while each pixel compared is painted once in both.
// They match, for a solid fill, a gradient, a radial gradient, a rounded
// fill and a faded label.

const root = document.getElementById('root');
const FILLS = {
    solid: 'background: rgb(200, 20, 10)',
    gradient: 'background: linear-gradient(90deg, rgb(255, 140, 0), rgb(40, 0, 220))',
    radial: 'background: radial-gradient(circle at 30% 40%, rgb(250, 250, 40), rgb(10, 90, 60))',
    rounded: 'background: rgb(20, 120, 220); border-radius: 12px',
};
const KEEP = '<i style="position: absolute; left: 300px; top: 0; width: 6px; height: 6px; border: 1px solid #000; border-radius: 3px"></i>';
let html = '<style>.box { position: absolute; width: 80px; height: 60px; opacity: 0.55; } ' +
    '.label { position: absolute; opacity: 0.6; font: 28px sans-serif; color: rgb(10, 30, 200); }</style>';
let y = 10;
for (const [name, fill] of Object.entries(FILLS)) {
    html += `<div class="box" style="left: 10px; top: ${y}px; ${fill}"></div>`;
    html += `<div class="box" style="left: 110px; top: ${y}px; ${fill}">${KEEP}</div>`;
    y += 80;
}
html += `<div class="label" style="left: 10px; top: ${y}px">Tier</div>`;
html += `<div class="label" style="left: 110px; top: ${y}px">Tier${KEEP}</div>`;
root.innerHTML = html;
flush();

y = 10;
for (const name of [...Object.keys(FILLS), 'label']) {
    const a = getPixels(10, y, 80, 60).data, b = getPixels(110, y, 80, 60).data;
    let worst = 0, inked = 0;
    for (let i = 0; i < a.length; i++) {
        worst = Math.max(worst, Math.abs(a[i] - b[i]));
        if (i % 4 === 0 && a[i] + a[i + 1] + a[i + 2] < 700) ++inked;
    }
    console.log(`${name}: worst channel difference ${worst} over ${inked} painted pixels`);
    assert(inked > 50, `the faded ${name} was painted (${inked} pixels)`);
    // (An antialiased edge's coverage and the alpha round in another order:
    // a level or two.)
    assert(worst <= 2, `a faded ${name} looks as its layer did (worst ${worst})`);
    y += 80;
}
console.log('test_opacity_fold: OK');
