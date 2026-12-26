// What is inside an <svg> is painted once, in its place, whatever would make a
// box a stacking context: the box painter leaves it to the SVG painter.

document.body.innerHTML = '<style>html, body { margin: 0; background: #fff; }</style><div id="at"></div>';
const at = document.getElementById('at');
const ink = (x0, y0, x1, y1) => {
    const { data } = getPixels(x0, y0, x1 - x0, y1 - y0);
    let n = 0;
    for (let i = 0; i < data.length; i += 4) n += data[i + 1] < 200;
    return n;
};
const words = (g, t = '') => `<svg width="150" height="120" style="display: block"><g ${g}><text x="60" y="90" font-size="20" ${t}>Words</text></g></svg>`;
const cases = [
    words(''), words('opacity=".5"'), words('', 'opacity=".5"'), words('', 'opacity=".5" stroke="#000"'),
    words('style="opacity: .5; isolation: isolate"'), words('style="mix-blend-mode: multiply"'),
    words('style="will-change: opacity"'), words('style="position: relative; z-index: 1"'),
    words('style="float: left"'), words('transform="translate(0 0)"'),
];
for (const html of cases) {
    at.innerHTML = html;
    flush();
    assert(ink(58, 70, 130, 98) > 40, `in its place: ${html}`);
    assert(ink(0, 0, 150, 60) === 0 && ink(0, 60, 56, 120) === 0, `and nowhere else: ${html}`);
}

// What a foreignObject holds is boxes, and stacks as they do.
at.innerHTML = '<svg width="150" height="120" style="display: block"><foreignObject x="60" y="60" width="60" height="40"><div style="opacity: .5; width: 60px; height: 40px; background: #000"></div></foreignObject></svg>';
flush();
assert(ink(62, 62, 118, 98) > 1500, 'the box in a foreignObject is painted');
