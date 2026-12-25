// What a drawing says of its circles stands on free paper: no size over another, nor over a line.
const c = bro.cad;
const plate = c.cylinder(55, 12, { name: 'body' }).hole({ on: 'body:top', diameter: 52, depth: 3, name: 'seat' }).hole({ on: 'body:top', diameter: 46, depth: 6, name: 'step' }).hole({ on: 'body:top', diameter: 40, name: 'bore' });
const d = c.drawing(plate, { sheet: 'A3' }), v = d.standard(), top = plate.bounds.max[2];
d.dimension(v.front, [-55, 0, 0], [55, 0, 0], { along: 'x', offset: 10 });
const rings = [110, 52, 46, 40];
for (const size of rings) d.diameter(v.top, plate.edges((e) => e.type === 'circle' && Math.abs(2 * e.radius - size) < 1e-6).sort((a, b) => b.center[2] - a.center[2])[0]);
const svg = d.svg(), h = 3.5, labels = [...svg.matchAll(/<text x="([\d.]+)" y="([\d.]+)"[^>]*text-anchor="(start|end)"[^>]*>(\u2300\d+)</g)].map(([, x, y, side, text]) => { const w = text.length * h * 0.55; return { text, x0: side === 'end' ? x - w : +x, x1: side === 'end' ? +x : +x + w, y0: y - h * 0.8, y1: +y }; });
assert(labels.length === 4, `four sizes, not ${labels.length}`);
for (const a of labels) for (const b of labels) assert(a === b || a.x1 <= b.x0 || b.x1 <= a.x0 || a.y1 <= b.y0 || b.y1 <= a.y0, `${a.text} lies over ${b.text}`);
const [mx, my] = v.top.place([0, 0, top]), k = (v.top.place([10, 0, top])[0] - mx) / 10;
for (const l of labels) for (const size of rings) {
    const corners = [[l.x0, l.y0], [l.x1, l.y0], [l.x0, l.y1], [l.x1, l.y1]].map(([x, y]) => Math.hypot(x - mx, y - my)), r = (size / 2) * k;
    assert(Math.max(...corners) < r || Math.min(...corners) > r, `${l.text} lies over the circle of ${size}`);
}
const ways = labels.map((l) => Math.round(Math.atan2(my - (l.y0 + l.y1) / 2, (l.x0 + l.x1) / 2 - mx) * 1e3));
assert(new Set(ways).size === 4, 'each size has a line of its own');
assert(d.svg() === svg, 'the same sheet each time');
// An angle that is given is kept.
const e = c.drawing(plate, { sheet: 'A3' }), w = e.standard();
e.diameter(w.top, plate.edges((x) => x.type === 'circle' && x.radius > 54)[0], { angle: 90 });
const [, tx] = e.svg().match(/<text x="([\d.]+)"[^>]*>\u2300110</);
assert(Math.abs(tx - 4 - w.top.place([0, 0, top])[0]) < 0.01, 'straight up');
console.log('PASS');
