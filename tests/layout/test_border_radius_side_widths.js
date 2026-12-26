// border-radius rounds a border whatever its sides are: one thicker than the
// others (a key cap), one alone (an accent stripe), and dashed, dotted or double.

const box = (id, left, css) => `<div id="${id}" style="position:absolute;left:${left}px;top:40px;width:100px;height:100px;` +
    `box-sizing:border-box;border-radius:24px;${css}"></div>`;
document.body.style.cssText = 'margin:0;background:#000;';
document.body.innerHTML = [
    box('cap', 20, 'border:4px solid #0f0;border-bottom-width:12px;background:#00f'),
    box('stripe', 140, 'border-left:8px solid #0f0;background:#00f'),
    box('two', 260, 'border-left:8px solid #0f0;border-top:8px solid #f00'),
    box('dashed', 380, 'border:6px dashed #0f0'),
    box('dotted', 500, 'border:6px dotted #0f0'),
    box('double', 620, 'border:12px double #0f0'),
    box('bevel', 740, 'border:6px solid #0f0;corner-shape:bevel'),
].join('');
flush();

const at = (id, dx, dy) => {
    const r = document.getElementById(id).getBoundingClientRect(), p = getPixel(Math.round(r.left + dx), Math.round(r.top + dy));
    const on = (v) => v > 140;
    return on(p.g) ? 'green' : on(p.b) ? 'blue' : on(p.r) ? 'red' : 'none';
};
const is = (id, dx, dy, want, what) => { const got = at(id, dx, dy); assert(got === want, `${id} ${what}: want ${want}, got ${got}`); };

// Nothing is painted in the corner of any of them, outside the curve.
for (const id of ['cap', 'stripe', 'two', 'dashed', 'dotted', 'double', 'bevel'])
    for (const [dx, dy] of [[2, 2], [97, 2], [97, 97], [2, 97]]) is(id, dx, dy, 'none', `corner ${dx},${dy}`);

// Each side as wide as it says, and the corners between them.
is('cap', 50, 1, 'green', 'top');
is('cap', 50, 7, 'blue', 'under the top');
is('cap', 50, 90, 'green', 'the thick bottom');
is('cap', 50, 85, 'blue', 'above the bottom');
is('cap', 9, 9, 'green', 'along the top left curve');
is('cap', 14, 89, 'green', 'along the bottom left curve');

// One side tapers off round its two corners.
is('stripe', 4, 50, 'green', 'left');
is('stripe', 12, 50, 'blue', 'beside it');
is('stripe', 9, 9, 'green', 'into the corner');
is('stripe', 50, 1, 'blue', 'no top');
is('stripe', 97, 50, 'blue', 'no right');

// Two of two colours split their corner; the corners they have alone are all theirs.
is('two', 4, 50, 'green', 'left');
is('two', 50, 4, 'red', 'top');
is('two', 6, 14, 'green', 'below the split');
is('two', 14, 6, 'red', 'above the split');
is('two', 8, 90, 'green', 'the bottom left corner');
is('two', 90, 8, 'red', 'the top right corner');
is('two', 97, 50, 'none', 'no right');

// Dashes and dots with gaps, along the curves too.
for (const id of ['dashed', 'dotted']) {
    let on = 0, changes = 0, was = null;
    for (let i = 0; i < 90; i++) {
        const a = Math.PI + (Math.PI / 2) * (i / 90), now = at(id, 24 + 21 * Math.cos(a), 24 + 21 * Math.sin(a)) === 'green';
        if (now) on++;
        if (was !== null && now !== was) changes++;
        was = now;
    }
    assert(on > 25 && on < 80 && changes >= 2, `${id}: gaps on the curve, ${on} of 90 painted, ${changes} changes`);
}

// Double: a line, a gap, a line, on the side and on the curve.
for (const [what, point] of [['side', (d) => [50, d]], ['curve', (d) => [24 - (24 - d) * Math.SQRT1_2, 24 - (24 - d) * Math.SQRT1_2]]]) {
    is('double', ...point(1.5), 'green', `${what}, the outer line`);
    is('double', ...point(6), 'none', `${what}, the gap`);
    is('double', ...point(10), 'green', `${what}, the inner line`);
}

// A border follows its corner-shape.
is('bevel', 14, 14, 'green', 'along the cut corner');
is('bevel', 9, 9, 'none', 'outside it');

console.log('PASS border-radius with sides of several widths and styles');
