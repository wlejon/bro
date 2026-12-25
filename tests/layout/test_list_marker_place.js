// A marker stands on the first line: under the item's padding, in the middle of a tall line, beside the first line of a
// block in it. Padding at the side parts an outside marker from its text, and moves an inside one with it.
document.body.style.cssText = 'margin:0;background:#fff;font:20px/24px sans-serif;color:#fff';
document.body.innerHTML = '<style>summary, li { width: 200px } ul { margin: 0; padding: 0 0 0 60px } summary, li { color: #000 } span { color: #fff }</style>' +
    '<details><summary id="plain"><span>x</span></summary></details><details><summary id="padded" style="padding:30px 0 0 40px"><span>x</span></summary></details>' +
    '<details><summary id="tall" style="line-height:80px"><span>x</span></summary></details>' +
    '<ul><li id="bullet"><span>x</span></li><li id="low" style="padding:30px 0 0 40px"><span>x</span></li><li id="block"><p style="margin:0;padding-top:30px"><span>x</span></p></li></ul>';
flush();
/** The dark pixels of an item, about its box: { left, top, bottom }. */
function marker(id) {
    const r = document.getElementById(id).getBoundingClientRect(), x0 = Math.max(0, Math.round(r.left) - 40), y0 = Math.round(r.top), w = 120, high = Math.round(r.height), p = getPixels(x0, y0, w, high), out = { left: 1e9, top: 1e9, bottom: -1 };
    for (let y = 0; y < high; y++) for (let x = 0; x < w; x++) if (p.data[(y * w + x) * 4] < 100) { out.left = Math.min(out.left, x + x0 - r.left); out.top = Math.min(out.top, y); out.bottom = Math.max(out.bottom, y); }
    assert(out.bottom >= 0, `${id} has a marker`);
    return out;
}
const near = (a, b, what) => assert(Math.abs(a - b) <= 1.5, `${what}: ${a}, not ${b}`), middle = (m) => (m.top + m.bottom) / 2;
const plain = marker('plain'), padded = marker('padded'), tall = marker('tall'), bullet = marker('bullet'), low = marker('low'), block = marker('block');
near(middle(padded), middle(plain) + 30, 'a triangle under the padding'); near(padded.left, plain.left + 40, 'and after it');
near(middle(tall), middle(plain) + 28, 'a triangle in a tall line');
near(middle(low), middle(bullet) + 30, 'a bullet under the padding'); near(low.left, bullet.left, 'and before it');
near(middle(block), middle(bullet) + 30, 'a bullet beside the line of its block');

// A number stands a space of its own font before the text: twice as far at twice the size.
document.body.innerHTML = '<style>ol { margin: 0; padding: 0 0 0 200px } li { width: 100px; color: #000 } span { color: #fff }</style>' +
    [20, 40, 80].map(s => `<ol style="font:${s}px/1.2 sans-serif"><li id="n${s}"><span>x</span></li></ol><b id="s${s}" style="font:${s}px/1.2 sans-serif;white-space:pre"> </b>`).join('');
flush();
/** How far the dark pixels left of the item end before it. */
function gap(size) {
    const r = document.getElementById('n' + size).getBoundingClientRect(), w = 190, high = Math.round(r.height), p = getPixels(Math.round(r.left) - w, Math.round(r.top), w, high);
    let last = -1;
    for (let y = 0; y < high; y++) for (let x = 0; x < w; x++) if (p.data[(y * w + x) * 4] < 100) last = Math.max(last, x);
    assert(last >= 0, `a number at ${size}px`);
    return w - 1 - last;
}
for (const size of [20, 40, 80]) {
    const space = document.getElementById('s' + size).getBoundingClientRect().width, g = gap(size);
    // (The full stop's own right side bearing is part of what is seen.)
    assert(g >= space - 1.5 && g <= space + size * 0.15 + 1.5, `the gap of a number at ${size}px: ${g}, of a space of ${space}`);
}
console.log('PASS');
