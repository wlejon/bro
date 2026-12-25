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
