// What bro.lottie draws, by the pixels of small animations made here.

const same = (got, want, what) => assert(got === want, `${what}: ${got}, not ${want}`);

// ---- making animations -------------------------------------------------------

const still = (k) => ({ a: 0, k });
const from = (t0, a, t1, b) => ({ a: 1, k: [
    { t: t0, s: [].concat(a), o: { x: [0], y: [0] }, i: { x: [1], y: [1] } }, { t: t1, s: [].concat(b) }] });
const RED = [1, 0, 0, 1], GREEN = [0, 1, 0, 1], BLUE = [0, 0, 1, 1];
const rect = (x, y, w, h) => ({ ty: 'rc', p: still([x + w / 2, y + h / 2]), s: still([w, h]), r: still(0) });
const fill = (c, o = 100) => ({ ty: 'fl', nm: 'Fill', c: still(c), o: still(o), r: 1 });
const stroke = (c, w) => ({ ty: 'st', nm: 'Stroke', c: still(c), o: still(100), w: still(w), lc: 1, lj: 1, ml: 4 });
const place = (o = {}) => ({ a: still([0, 0]), p: still([0, 0]), s: still([100, 100]), r: still(0), o: still(100), ...o });
const layer = (o) => ({ ip: 0, op: 60, st: 0, sr: 1, ks: place(), ...o });
const shapes = (list, o = {}) => layer({ ty: 4, nm: 'Shapes', shapes: list, ...o });
const loop = (points) => ({ i: points.map(() => [0, 0]), o: points.map(() => [0, 0]), v: points, c: true });
const square = (x, y, s) => still(loop([[x, y], [x + s, y], [x + s, y + s], [x, y + s]]));
const film = (layers, o = {}) => bro.lottie.open({ v: '5.9.0', fr: 60, ip: 0, op: 60, w: 100, h: 100, layers, ...o });

// ---- reading pixels ------------------------------------------------------------

const canvas = document.createElement('canvas');
canvas.width = canvas.height = 100;
const ctx = canvas.getContext('2d');
let seen = null;
const show = (animation, frame = 0, box) => {
    ctx.clearRect(0, 0, 100, 100);
    animation.draw(ctx, frame, box);
    seen = ctx.getImageData(0, 0, 100, 100).data;
};
const pixel = (x, y) => [...seen.slice((y * 100 + x) * 4, (y * 100 + x) * 4 + 4)];
const is = (x, y, want, what, by = 3) => {
    const got = pixel(x, y);
    const none = want[3] === 0 && got[3] <= by;
    assert(none || got.every((v, i) => Math.abs(v - want[i]) <= by), `${what}: ${got} at ${x},${y}, not ${want}`);
};
const red = [255, 0, 0, 255], green = [0, 255, 0, 255], blue = [0, 0, 255, 255], none = [0, 0, 0, 0];

// ---- shapes ----------------------------------------------------------------------

show(film([shapes([rect(20, 20, 40, 40), fill(RED)])]));
is(40, 40, red, 'a rectangle');
is(10, 40, none, 'beside it');

show(film([shapes([{ ty: 'el', p: still([50, 50]), s: still([80, 40]) }, fill(GREEN)])]));
is(50, 50, green, 'an ellipse');
is(14, 34, none, 'its corner');

// The first of a group's items is on top, and so is the first layer.
show(film([shapes([{ ty: 'gr', nm: 'A', it: [rect(0, 0, 60, 60), fill(RED), { ty: 'tr', ...place() }] },
    { ty: 'gr', nm: 'B', it: [rect(40, 40, 60, 60), fill(GREEN), { ty: 'tr', ...place() }] }])]));
is(50, 50, red, 'the first group on top');
is(80, 80, green, 'the second');

const star = (sy) => film([shapes([{ ty: 'sr', sy, p: still([50, 50]), pt: still(5), r: still(0), or: still(40), os: still(0), ir: still(12), is: still(0) }, fill(BLUE)])]);
show(star(1));
is(50, 16, blue, "a star's point");
is(50, 80, none, 'between two of them');
show(star(2));
is(50, 75, blue, 'a polygon');

show(film([shapes([rect(20, 20, 60, 60), stroke(RED, 10)])]));
is(20, 50, red, 'a stroke');
is(50, 50, none, 'inside it');

show(film([shapes([rect(0, 45, 100, 10), { ty: 'gf', nm: 'G', t: 1, s: still([0, 0]), e: still([100, 0]), o: still(100), r: 1,
    g: { p: 2, k: still([0, 1, 0, 0, 1, 0, 0, 1]) } }])]));
is(50, 50, [128, 0, 128, 255], 'the middle of a gradient', 6);
is(1, 50, [252, 0, 3, 255], 'its start', 6);

show(film([shapes([{ ty: 'sh', ks: still({ i: [[0, 0], [0, 0]], o: [[0, 0], [0, 0]], v: [[0, 50], [100, 50]], c: false }) },
    { ty: 'tm', s: still(25), e: still(75), o: still(0), m: 1 }, stroke(RED, 10)])]));
is(50, 50, red, 'a trimmed line');
is(10, 50, none, 'before what is kept');
is(90, 50, none, 'and after');

show(film([shapes([rect(0, 0, 10, 10), fill(RED),
    { ty: 'rp', c: still(3), o: still(0), m: 1, tr: { ...place({ p: still([30, 0]) }), so: still(100), eo: still(100) } }])]));
is(5, 5, red, 'a repeater');
is(65, 5, red, 'its third copy');
is(95, 5, none, 'no fourth');

show(film([shapes([rect(30, 30, 40, 40), rect(0, 0, 100, 100), { ty: 'mm', mm: 3 }, fill(RED)])]));
is(10, 10, red, 'a merge that subtracts');
is(50, 50, none, 'what is cut');

show(film([shapes([rect(0, 0, 100, 100), { ty: 'rd', r: still(40) }, fill(RED)])]));
is(3, 3, none, 'a rounded corner');
is(50, 3, red, 'the side by it');

const line = { ty: 'sh', ks: still({ i: [[0, 0], [0, 0]], o: [[0, 0], [0, 0]], v: [[0, 50], [100, 50]], c: false }) };
show(film([shapes([rect(30, 30, 40, 40), { ty: 'op', a: still(10), lj: 1, ml: still(4) }, fill(RED)])]));
is(22, 22, red, 'an offset path, its corner mitred');
is(16, 50, none, 'no further than it was moved');
show(film([shapes([rect(30, 30, 40, 40), { ty: 'op', a: still(10), lj: 3, ml: still(4) }, fill(RED)])]));
is(22, 22, none, 'its corner cut off');
is(22, 50, red, 'and its side');
show(film([shapes([rect(30, 30, 40, 40), { ty: 'op', a: still(-10), lj: 1, ml: still(4) }, fill(RED)])]));
is(50, 50, red, 'one that shrank');
is(35, 50, none, 'its side');

show(film([shapes([line, { ty: 'zz', s: still(20), r: still(1), pt: still(1) }, stroke(RED, 10)])]));
is(50, 32, red, "a zig zag's ridge");
is(50, 60, none, 'the line it was');
is(5, 66, red, 'its start, to the other side');

show(film([shapes([rect(20, 20, 60, 60), { ty: 'tw', a: still(90), c: still([50, 50]) }, fill(RED)])]));
is(50, 50, red, 'a twist');
is(81, 45, red, 'a side that bends out');
is(77, 73, none, 'and in');

// ---- time --------------------------------------------------------------------------

const moving = film([shapes([rect(0, 0, 10, 10), fill(RED)], { ks: place({ p: from(0, [0, 0], 40, [80, 0]) }) })]);
show(moving, 20);
is(45, 5, red, 'halfway');
is(5, 5, none, 'gone from where it was');
show(moving, 59);
is(85, 5, red, 'at its end');

show(film([shapes([rect(0, 0, 50, 50), fill(RED)], { ip: 10, op: 20 })]), 5);
is(25, 25, none, 'before its layer');

const held = { a: 1, k: [{ t: 0, s: [100], h: 1 }, { t: 30, s: [0], h: 1 }] };
const blink = film([shapes([rect(0, 0, 50, 50), fill(RED)], { ks: place({ o: held }) })]);
show(blink, 29);
is(25, 25, red, 'held');
show(blink, 30);
is(25, 25, none, 'until the next key');

const morph = film([shapes([{ ty: 'sh', ks: { a: 1, k: [
    { t: 0, s: [square(0, 0, 20).k], o: { x: 0, y: 0 }, i: { x: 1, y: 1 } }, { t: 20, s: [square(0, 0, 100).k] }] } }, fill(RED)])]);
show(morph, 10);
is(55, 55, red, 'a path between two');
is(70, 70, none, 'no further');

// ---- layers --------------------------------------------------------------------------

show(film([shapes([rect(0, 0, 10, 10), fill(RED)], { ind: 1, parent: 2 }),
    layer({ ty: 3, ind: 2, ks: place({ p: still([50, 0]), s: still([200, 200]) }) })]));
is(65, 15, red, 'placed by a parent');

show(film([layer({ ty: 1, nm: 'Solid', sw: 50, sh: 100, sc: '#00ff00' })]));
is(25, 50, green, 'a solid');
is(75, 50, none, 'no wider than it is');

const matte = (tt) => film([shapes([rect(0, 0, 50, 100), fill([1, 1, 1, 1])], { td: 1 }), shapes([rect(0, 0, 100, 100), fill(RED)], { tt })]);
show(matte(1));
is(25, 50, red, 'an alpha matte');
is(75, 50, none, 'outside it');
show(matte(2));
is(25, 50, none, 'one inverted');
is(75, 50, red, 'outside that');
show(matte(3));
is(25, 50, red, 'a luma matte');

const masked = (list) => film([shapes([rect(0, 0, 100, 100), fill(RED)], { hasMask: true, masksProperties: list })]);
show(masked([{ mode: 'a', pt: square(0, 0, 50), o: still(100), x: still(0) }]));
is(25, 25, red, 'a mask');
is(75, 75, none, 'outside it');
show(masked([{ mode: 'a', pt: square(0, 0, 100), o: still(100), x: still(0) }, { mode: 's', pt: square(20, 20, 40), o: still(100), x: still(0) }]));
is(10, 10, red, 'two masks');
is(40, 40, none, 'what the second takes away');
show(masked([{ mode: 'a', pt: square(0, 0, 100), o: still(50), x: still(0) }]));
is(50, 50, [255, 0, 0, 128], 'a mask let half through');
show(masked([{ mode: 'a', pt: square(0, 0, 50), o: still(100), x: still(0), f: still([20, 20]) }]));
is(25, 25, red, 'a feathered mask');
is(50, 25, [255, 0, 0, 122], 'half at its edge', 16);
is(75, 25, none, 'nothing past it');

const nested = { assets: [{ id: 'c', layers: [shapes([rect(0, 0, 10, 10), fill(RED)], { ks: place({ p: from(0, [0, 0], 40, [40, 0]) }) })] }] };
show(film([layer({ ty: 0, refId: 'c', w: 100, h: 100, st: 10 })], nested), 30);
is(25, 5, red, "a composition's own time");
show(film([layer({ ty: 0, refId: 'c', w: 100, h: 100, tm: still(0.5) })], nested), 0);
is(35, 5, red, 'a time given to it');
show(film([layer({ ty: 0, refId: 'c', w: 5, h: 100 })], nested), 0);
is(8, 5, none, 'cut to its size');

const effect = (ty, values) => [{ ty, nm: 'E', en: 1, ef: values.map(([type, k]) => ({ ty: type, v: still(k) })) }];
show(film([shapes([rect(0, 0, 100, 100), fill(RED)], { ef: effect(21, [[10, 0], [7, 0], [2, BLUE], [7, 0], [0, 0], [0, 0], [0, 1]]) })]));
is(50, 50, blue, 'a fill effect');
show(film([shapes([rect(10, 10, 20, 20), fill(RED)], { ef: effect(25, [[2, [0, 0, 0, 1]], [0, 255], [0, 90], [0, 40], [0, 0], [7, 0]]) })]));
is(20, 20, red, 'under a drop shadow');
is(60, 20, [0, 0, 0, 255], 'the shadow');

// Red over blue, added.
show(film([shapes([rect(0, 0, 100, 100), fill(RED)], { bm: 16 }), shapes([rect(0, 0, 100, 100), fill(BLUE)])]));
is(50, 50, [255, 0, 255, 255], 'a blend mode');

// One that is half there does not show through itself.
show(film([shapes([rect(0, 0, 60, 60), fill(RED), rect(40, 40, 60, 60), fill(RED)], { ks: place({ o: still(50) }) })]));
is(50, 50, [255, 0, 0, 128], 'opacity over all of a layer');

// ---- text -------------------------------------------------------------------------------

// The file's own character: a square of half its size.
const letters = {
    fonts: { list: [{ fName: 'F', fFamily: 'Fam', fStyle: 'Regular', ascent: 75 }] },
    chars: [{ ch: 'a', size: 100, style: 'Regular', fFamily: 'Fam', w: 100, data: { shapes: [{ ty: 'gr', it: [{ ty: 'sh', ks: still(loop([[0, 0], [50, 0], [50, -50], [0, -50]])) }] }] } }],
};
const words = (t, a = []) => layer({ ty: 5, nm: 'Title', ks: place({ p: still([0, 50]) }),
    t: { d: { k: [{ t: 0, s: { t, f: 'F', s: 20, j: 0, tr: 0, lh: 24, ls: 0, fc: [1, 0, 0] } }] }, p: {}, m: { g: 1, a: still([0, 0]) }, a } });
show(film([words('aaa')], letters));
is(5, 45, red, 'a character of the file');
is(45, 45, red, 'the third');
is(15, 45, none, 'between them');
show(film([words('aaa', [{ s: { t: 0, r: 2, b: 1, sh: 1, s: still(1), e: still(2) }, a: { p: still([0, 30]), fc: still(GREEN) } }])], letters));
is(5, 45, red, 'one no animator has');
is(25, 75, green, 'one moved and coloured');
is(25, 45, none, 'gone from the line');

// In the page's fonts something is drawn, on the line.
show(film([words('MMM')], { fonts: letters.fonts }));
let inked = 0;
for (let i = 3; i < seen.length; i += 4) if (seen[i] > 128 && i < 100 * 51 * 4) inked++;
assert(inked > 60, `text in a font of the page's: ${inked} pixels`);

// ---- boxes ---------------------------------------------------------------------------------

const wide = film([layer({ ty: 1, sw: 100, sh: 50, sc: '#ff0000' })], { h: 50 });
show(wide, 0, { width: 100, height: 100 });
is(50, 10, none, 'contain leaves room');
is(50, 50, red, 'about the middle');
show(wide, 0, { width: 100, height: 100, fit: 'fill' });
is(50, 5, red, 'fill does not');
show(wide, 0, { x: 50, y: 50, width: 50, height: 50, fit: 'none' });
is(99, 60, red, 'its own size, about the middle of the box');
same(wide.width / wide.height, 2, 'its size');
