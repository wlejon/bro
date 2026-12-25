// What is stood on a face is one solid with it, though the face's middle is found
// with a rounding error; and the drawing's slanted view keeps clear of the others.
const { cad } = bro;
const one = (s, volume, what) => {
    const c = s.check();
    assert(c.ok && c.lumps === 1 && Math.abs(s.volume - volume) < 1e-3 * volume, `${what}: ${JSON.stringify(c)}, ${s.volume} for ${volume}`);
};
for (const [w, d, h] of [[60, 40, 20], [33.3, 17.1, 7.7], [1, 2, 3], [900, 70, 0.3]]) {
    const block = cad.box(w, d, h, { name: 'block' }), r = d / 8;
    for (const side of ['>z', '<z', '>x', '<x', '>y', '<y']) {
        const face = block.face(side), out = Math.min(r, h / 3);
        one(block.add(cad.extrude(cad.circle(out), h, { plane: face })), block.volume + Math.PI * out * out * h, `a boss on ${side} of ${w} by ${d} by ${h}`);
    }
    const top = block.face('>z').center[2];
    one(cad.union(block, cad.box(w / 2, d / 2, h, { at: [0, 0, top] }), cad.box(w / 4, d / 4, h, { at: [0, 0, 2 * top] })), w * d * h * (1 + 1 / 4 + 1 / 16), 'three on one another');
}

for (const [w, d, h] of [[80, 50, 30], [20, 200, 20], [300, 20, 10], [50, 50, 200], [400, 300, 200]]) for (const projection of ['first', 'third']) {
    const sheet = cad.drawing(cad.box(w, d, h), { sheet: 'A3', projection }), v = Object.values(sheet.standard());
    const box = v.map((q) => [q.at[0] - q.size[0] / 2, q.at[1] - q.size[1] / 2, q.at[0] + q.size[0] / 2, q.at[1] + q.size[1] / 2]);
    box.forEach((a, i) => {
        assert(a[0] > 5 && a[1] > 5 && a[2] < 415 && a[3] < 292, `${v[i].name} of ${w} by ${d} by ${h} is on the sheet: ${a.map(Math.round)}`);
        box.slice(i + 1).forEach((b, k) => assert(a[2] <= b[0] || b[2] <= a[0] || a[3] <= b[1] || b[3] <= a[1], `${projection}: ${v[i].name} and ${v[i + 1 + k].name} of ${w} by ${d} by ${h} apart: ${a.map(Math.round)} and ${b.map(Math.round)}`));
    });
}

// A place on a face is from its middle as it is without holes: one hole does not move the next.
for (const [plate, what] of [[cad.box(80, 50, 5, { name: 'p' }), 'box'], [cad.extrude(cad.rect(80, 50, { radius: 6 }), 5, { name: 'p' }), 'round corners'], [cad.cylinder(45, 5, { name: 'p' }), 'disc']]) {
    const on = 'p:top', want = [[-16, -14, 4], [20, 6, 9], [3, 17, 2.5]];
    let s = plate;
    for (const [x, y, diameter] of want) s = s.hole({ on, at: [x, y], diameter });
    const got = s.edges((e) => e.type === 'circle' && e.closed && e.center[2] > 4 && e.radius < 5).map((e) => [e.center[0], e.center[1], 2 * e.radius]);
    for (const w of want) assert(got.some((g) => g.every((v, k) => Math.abs(v - w[k]) < 1e-6)), `${what}: a hole at ${w}, not in ${JSON.stringify(got)}`);
    // And a face with a slot from its border has the middle of what is left.
    assert(Math.abs(s.face(on).middle[0]) < 1e-6 && Math.abs(s.face(on).center[0]) > 1e-3, `${what}: middle ${s.face(on).middle}, centre ${s.face(on).center}`);
}
const cutIn = cad.box(40, 40, 10, { name: 'p' }).subtract(cad.box(10, 40, 40, { at: [15, 0, 0] })).face('p:top');
assert(cutIn.middle.every((v, k) => Math.abs(v - cutIn.center[k]) < 1e-9), 'one rim: middle and centre are the same');

// Round edges seen from the side are drawn to both ends, wherever on them their curve begins.
{
    const round = cad.cylinder(55, 12).add(cad.cylinder(26, 28, { at: [0, 0, 12] })), sheet = cad.drawing(round, { sheet: 'A3' }), { front, left } = sheet.standard();
    for (const v of [front, left]) for (const [r, z] of [[55, 0], [55, 12], [26, 40]]) {
        const level = v.strokes.filter((s) => !s.hidden && s.points.every((p, i) => i % 2 === 0 || Math.abs(p - s.points[1]) < 1e-3)), at = (s) => s.points.filter((_, i) => i % 2 === 0);
        const y0 = Math.min(...v.strokes.flatMap((s) => s.points.filter((_, i) => i % 2))), xs = level.filter((s) => Math.abs(s.points[1] - y0 - z) < 1e-3).flatMap(at);
        assert(Math.abs(Math.max(...xs) - r) < 0.01 && Math.abs(Math.min(...xs) + r) < 0.01, `${v.name}: the edge at ${z} goes from ${Math.min(...xs)} to ${Math.max(...xs)}, not ${r}`);
    }
}
