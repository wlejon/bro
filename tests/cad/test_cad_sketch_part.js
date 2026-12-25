// Sketches solved, their freedom and conflicts told, and parts that keep their picks
// when a parameter changes.

const near = (a, b, by, what) => assert(Math.abs(a - b) <= by, `${what}: ${a}, not ${b} to within ${by}`);
const c = bro.cad, PI = Math.PI;

// A rectangle, held bit by bit.
let k = c.sketch('xy'), [a, b, back, left] = k.rect(0, 0, 41, 19);
assert(k.solve().ok && k.solve().freedom === 4, `a loose rectangle: ${k.solve().freedom}`);
k.fix(a.from);
const width = k.distance(a, 40);
k.distance(b, 20);
let r = k.solve();
assert(r.ok && r.freedom === 0 && !r.free.length && !r.redundant.length, 'held');
near(back.from.x, 40, 1e-8, 'width');
near(back.from.y, 20, 1e-8, 'height');
width.value = 50;
near((k.solve(), back.from.x), 50, 1e-8, 'another width');
near(c.extrude(k, 2).volume, 2000, 1e-5, 'extruded');

// Said twice, and in conflict.
const twice = k.equal(a, back);
r = k.solve();
assert(r.ok && r.redundant.length === 1 && r.redundant[0].constraint === twice, 'said twice');
twice.remove();
const wrong = k.distance(back, 45);
r = k.solve();
assert(!r.ok && r.conflicts.includes(wrong) && r.conflicts.includes(width), `in conflict: ${r.conflicts.map((x) => x.name)}`);
assert(!r.conflicts.some((x) => x.value === 20), 'the height is not in the conflict');
wrong.remove();
assert(k.solve().ok, 'and well again');

// Tangent arcs at both ends of lines: a slot.
k = c.sketch();
const p = [k.point(-10, -4), k.point(11, -5), k.point(10, 5), k.point(-11, 4)], o0 = k.point(-10, 0), o1 = k.point(10, 0);
const low = k.line(p[0], p[1]), high = k.line(p[2], p[3]), e1 = k.arc(o1, p[1], p[2]), e0 = k.arc(o0, p[3], p[0]);
k.fix(o0);
k.horizontal(o0, o1);
k.distance(o0, o1, 20);
k.tangent(low, e1), k.tangent(high, e1), k.tangent(low, e0), k.tangent(high, e0);
k.radius(e0, 5);
// So far the ends may differ, with the lines aslant.
assert(k.solve().ok && k.solve().freedom === 1 && k.solve().free.includes(e1), `one end is free: ${k.solve().freedom}`);
k.equal(e0, e1);
r = k.solve();
assert(r.ok, `the slot is solved, off by ${r.error}`);
near(c.extrude(k, 1).volume, 200 + 25 * PI, 1e-4, 'the slot');
near(e1.radius, 5, 1e-7, 'both ends are alike');

// Symmetric, on a curve, at an angle.
k = c.sketch();
const axis = k.line(k.point(0, 0, { fixed: true }), k.point(0, 10, { fixed: true }));
axis.construction = true;
const l = k.point(-3, 2), q = k.point(4, 2.5), ring = k.circle(k.point(0, 0, { fixed: true }), 5);
k.symmetric(l, q, axis), k.on(q, ring), k.radius(ring, 5), k.distance(l, q, 6);
assert(k.solve().ok && k.solve().freedom === 0, 'symmetric');
near(q.x, 3, 1e-7, 'half of it');
near(q.y, 4, 1e-7, 'on the circle');

// A part over parameters.
const runs = [];
const part = c.part('block', { w: 40, d: (v) => v.w / 2, h: 10, bore: 8 });
part.step('base', (v) => (runs.push('base'), c.extrude(c.rect(v.w, v.d), v.h)))
    .step('boss', (v, s) => (runs.push('boss'), s.add(c.cylinder(6, 8, { at: [0, 0, v.h] }))))
    .step('bore', (v, s) => (runs.push('bore'), s.hole({ on: 'boss:top', diameter: v.bore })))
    .step('round', (v, s) => (runs.push('round'), s.fillet({ direction: 'z', of: 'base:side' }, 3)));
const volume = () => part.solid.volume;
const want = (w, h, bore) => (w * (w / 2) - (4 - PI) * 9) * h + 36 * PI * 8 - (PI * bore * bore * (h + 8)) / 4;
near(volume(), want(40, 10, 8), 1e-3, 'the part');
runs.length = 0;
part.set({ bore: 6 });
near(volume(), want(40, 10, 6), 1e-3, 'another bore');
assert(runs.join() === 'bore,round', `only what changed: ${runs}`);
part.set({ w: 60, h: 12 });
near(volume(), want(60, 12, 6), 1e-3, 'another size: the picks still hold');
assert(part.params.d === 30 && part.solid.check().ok, 'the depth follows');
near(part.solid.face('boss:top').center[2], 20, 1e-6, 'the top of the boss');
part.suppress('round');
assert(part.solid.faces('round').length === 0, 'left out');
part.set({ bore: 200 }).suppress('round', false);
const steps = part.steps;
assert(steps.some((s) => !s.ok), 'a step fails and says so');
