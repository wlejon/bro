// bro.cad's solids against volumes and shapes worked out by hand: makers, booleans
// where faces coincide and touch, fillets, chamfers, shells, drafts, holes, threads.

const near = (a, b, by, what) => assert(Math.abs(a - b) <= by, `${what}: ${a}, not ${b} to within ${by}`);
const throws = (f, words, what) => {
    let said = null;
    try {
        f();
    } catch (e) {
        said = String(e && e.message);
    }
    assert(said !== null && said.includes(words), `${what}: said ${said}`);
};
const good = (s, what) => {
    const c = s.check();
    assert(c.closed && c.exact, `${what}: ${c.problems.join('; ')}`);
    return s;
};
const c = bro.cad, PI = Math.PI;

// Makers.
near(good(c.box(10, 20, 30), 'box').volume, 6000, 1e-6, 'a box');
near(good(c.cylinder(5, 10), 'cylinder').volume, 250 * PI, 1e-4, 'a cylinder');
near(c.cylinder(5, 10).area, 150 * PI, 1e-4, "a cylinder's area");
near(good(c.cone(5, 0, 12), 'cone').volume, 100 * PI, 1e-4, 'a cone');
near(good(c.cone(5, 2, 12), 'cut cone').volume, (PI * 12 * (25 + 10 + 4)) / 3, 1e-4, 'a cut cone');
near(good(c.sphere(6), 'sphere').volume, 288 * PI, 1e-3, 'a sphere');
near(good(c.torus(10, 3), 'torus').volume, 180 * PI * PI, 1e-3, 'a torus');
near(good(c.extrude(c.rect(40, 20, { radius: 5 }), 3), 'rounded').volume, 3 * (800 - (4 - PI) * 25), 1e-5, 'a rounded plate');
near(good(c.extrude(c.circle(10).with(c.circle(4)), 5), 'ring').volume, 5 * PI * 84, 1e-4, 'a ring');
near(good(c.revolve(c.rect(4, 6, { at: [10, 0] }), { angle: 90 }), 'quarter').volume, 24 * 10 * (PI / 2), 1e-4, 'a quarter turn');
near(good(c.sweep(c.circle(2), [[0, 0, 0], [30, 0, 0], [30, 40, 0]], { bend: 10 }), 'pipe').volume, 4 * PI * (20 + 30 + 5 * PI), 1e-3, 'a bent pipe');
near(good(c.sweep(c.rect(4, 4), [[0, 0, 0], [30, 0, 0], [30, 40, 0]]), 'mitre').volume, 16 * 70, 1e-6, 'a mitred bar');
near(good(c.sweep(c.rect(2, 2), [[0, 0, 0], [30, 0, 0], [30, 20, 0], [0, 20, 0]], { closed: true }), 'frame').volume, 4 * 100, 1e-6, 'a closed frame');
near(good(c.loft([{ outline: c.rect(10, 10) }, { outline: c.rect(20, 20), offset: 15 }]), 'loft').volume, (15 * (100 + 200 + 400)) / 3, 1e-6, 'a pyramid cut off');
assert(c.sphere(6).faces().length === 1, 'a sphere is one face');
assert(c.cylinder(5, 10).faces().length === 3 && c.cylinder(5, 10).edges().length === 2, 'a cylinder has three faces and two edges');

// Booleans, with faces that coincide, touch or are shared.
const cube = c.box(10, 10, 10, { name: 'cube' });
let s = good(cube.add(c.box(10, 10, 10, { at: [10, 0, 0] })), 'side by side');
near(s.volume, 2000, 1e-6, 'side by side');
assert(s.faces().length === 6, `side by side is one box, not ${s.faces().length} faces`);
near(good(cube.subtract(c.box(10, 10, 5)), 'flush').volume, 500, 1e-6, 'a flush cut');
s = good(c.cylinder(5, 10).add(c.cylinder(5, 10, { at: [0, 0, 10] })), 'stacked');
near(s.volume, 500 * PI, 1e-3, 'stacked cylinders');
assert(s.faces().length === 3, 'stacked cylinders are one');
s = good(cube.subtract(c.cylinder(5, 10)), 'touching');  // the hole touches four sides
near(s.volume, 1000 - 250 * PI, 1e-3, 'a hole as wide as the block');
near(good(c.cylinder(5, 10).intersect(c.cylinder(5, 10, { axis: 'x', at: [-5, 0, 5] })), 'crossed').volume, (16 * 125) / 3, 1e-2, 'two crossed cylinders');
s = good(c.box(40, 20, 20).subtract(c.cylinder(4, 40, { at: [0, 0, -5] }), c.cylinder(3, 60, { axis: 'x', at: [-30, 0, 10] })), 'cross drilled');
throws(() => cube.subtract(c.box(50, 50, 50, { at: [0, 0, -5] })), 'nothing is left', 'all cut away');
assert(cube.add(c.box(2, 2, 2, { at: [50, 0, 0] })).check().lumps === 2, 'two lumps');

// Moved.
near(cube.rotate('z', 30).move(3, 4, 5).volume, 1000, 1e-6, 'turned and moved');
near(good(c.cone(5, 2, 10).mirror('z'), 'mirrored').volume, c.cone(5, 2, 10).volume, 1e-6, 'mirrored');
near(cube.scale(2).volume, 8000, 1e-6, 'scaled');
// What was measured goes along with a move: the same as measuring where it is now.
{
    const make = () => c.box(30, 20, 10).subtract(c.cylinder(3, 40, { at: [8, 4, -5] })).add(c.cone(4, 1, 9, { at: [-9, 2, 10] }));
    const go = (q) => q.rotate([1, 2, 3], 40).scale(1.5).move(7, -4, 11).rotate('x', -25, [3, 0, 2]);
    const from = make(), asked = from.mass().volume, along = go(from), fresh = go(make());   // `fresh` is measured first
    for (const [q, what] of [[along, 'moved'], [go(make().mirror('y')).mirror('y'), 'mirrored']]) {
        const a = q.mass(2700), b = what === 'moved' ? fresh.mass(2700) : a, [f, g] = [q.faces(), (what === 'moved' ? fresh : q).faces()];
        near(a.volume, asked * 1.5 ** 3, 1e-5, `${what}: volume`);
        near(a.area, b.area, 1e-5, `${what}: area`);
        for (let i = 0; i < 3; i++) {
            near(a.center[i], b.center[i], 1e-7, `${what}: centre`);
            for (let k = 0; k < 3; k++) near(a.inertia[i][k], b.inertia[i][k], 1e-5 * b.inertia[0][0], `${what}: inertia ${i}${k}`);
        }
        f.forEach((p, i) => { near(p.area, g[i].area, 1e-5, `${what}: a face's area`); for (let k = 0; k < 3; k++) near(p.center[k], g[i].center[k], 1e-6, `${what}: a face's centre`); });
    }
    // Its edges are the ones it had, and it is worked on as before.
    const pipe = c.cylinder(6, 40).add(c.cylinder(4, 30, { axis: 'x', at: [0, 0, 20] })), sweep = c.sweep(c.circle(2), [[0, 0, 0], [30, 0, 0], [30, 40, 0]], { bend: 10 });
    for (const [q, name] of [[make(), 'block'], [pipe, 'pipe'], [sweep, 'bent pipe']]) {
        const w = good(q.rotate([3, -1, 2], 77).move(120, -35, 8), `${name}, moved`), e = q.edges(), g = w.edges();
        assert(e.length === g.length, `${name}: ${g.length} edges, not ${e.length}`);
        e.forEach((p, i) => { assert(p.type === g[i].type, `${name}: an edge is a ${g[i].type}, not a ${p.type}`); near(g[i].length, p.length, 1e-6, `${name}: an edge's length`); });
        near(good(w.subtract(w.move(1, 0, 0)), `${name}, cut`).volume, good(q.rotate([3, -1, 2], 77).subtract(q.rotate([3, -1, 2], 77).move(1, 0, 0)), `${name}, cut where it was`).volume, 1e-4, `${name}: cut`);
    }
    // Rounded all over: six flats, twelve edges and eight corners, however it is turned.
    const line = (k) => k.type === 'line', round = 1000 - 8 * (1 - PI / 6) - 12 * 8 * (1 - PI / 4);
    for (const [axis, by] of [['x', 0], ['x', 30], ['x', 77], [[1, 2, 3], 10], [[1, 2, 3], 45]]) {
        const w = good(cube.rotate(axis, by).move(5, 6, 7).fillet(line, 1), `rounded, turned ${by}`);
        assert(w.faces().length === 26, `rounded, turned ${by}: ${w.faces().length} faces, not 26`);
        near(w.volume, round, 1e-5, `rounded, turned ${by}`);
    }
    const back = from.move(3, 4, 5).move(-3, -4, -5);
    assert(from.sameAs(back) && back.sameAs(from) && from.sameAs(make()), 'the same, moved away and back, and made again');
    assert(!from.sameAs(along) && !from.sameAs(from.move(0.001, 0, 0)) && !from.sameAs(cube), 'not the same in another place, or another solid');
}

// Picking.
assert(cube.face('cube:top').normal[2] === 1 && cube.face('>z').id === cube.face('top').id, 'the top');
assert(cube.edges('|z').length === 4 && cube.edges({ of: 'top' }).length === 4 && cube.edges({ between: ['top', 'front'] }).length === 1, 'edges');
throws(() => cube.face('nosuch'), 'cube:top', 'a pick of nothing names what there is');

// Fillets and chamfers.
const quarter = (r) => (1 - PI / 4) * r * r;
near(good(cube.fillet({ between: ['top', 'front'] }, 2), 'one edge').volume, 1000 - 10 * quarter(2), 1e-5, 'one filleted edge');
s = good(cube.fillet('|z', 2), 'four edges');
near(s.volume, 1000 - 40 * quarter(2), 1e-5, 'four filleted edges');
assert(s.faces({ type: 'cylinder', radius: 2 }).length === 4, 'four cylinders');
s = good(cube.fillet('all', 2), 'all edges');
// A cube of 6 with slabs, quarter rounds and a ball about it.
near(s.volume, 216 + 6 * 36 * 2 + 12 * 6 * PI + (32 * PI) / 3, 1e-3, 'all edges filleted');
near(good(cube.chamfer('|z', 1), 'chamfer').volume, 1000 - 4 * 5, 1e-6, 'chamfered');
near(good(cube.chamfer({ of: 'top' }, 1), 'top chamfer').volume, 900 + (100 + 80 + 64) / 3, 1e-6, 'chamfered round the top');
s = good(c.cylinder(5, 10).fillet({ max: 'z' }, 1), 'round edge');
near(s.volume, 250 * PI - 2 * PI * (quarter(1) * 5 - (5 / 6 - PI / 4)), 1e-3, "a cylinder's rim");
// Boss on a plate: a hollow fillet, a torus.
s = good(c.box(40, 40, 5, { name: 'plate' }).add(c.cylinder(8, 20, { name: 'boss' })).fillet({ between: ['boss:side', 'plate:top'] }, 3), 'boss');
near(s.face({ type: 'torus' }).tube, 3, 1e-9, "the torus's tube");
// Round the top of a rounded plate: a chain of lines and arcs from one edge.
s = good(c.extrude(c.rect(40, 20, { radius: 5 }), 6, { name: 'p' }).fillet({ between: ['p:top', 'p:side:front'] }, 2), 'chain');
assert(s.faces('fillet').length === 8, `the chain goes round: ${s.faces('fillet').length}`);
throws(() => cube.fillet({ between: ['top', 'front'] }, 12), 'smaller', 'too large a fillet');

// Shell, offset, draft.
near(good(cube.shell(1, { open: 'top' }), 'shell').volume, 1000 - 8 * 8 * 9, 1e-6, 'an open box');
near(good(cube.shell(1), 'hollow').volume, 1000 - 512, 1e-6, 'a closed hollow');
near(good(c.cylinder(5, 10).shell(1, { open: '>z' }), 'cup').volume, PI * (250 - 16 * 9), 1e-3, 'a cup');
near(good(cube.offsetFaces('top', 2), 'offset').volume, 1200, 1e-6, 'the top raised');
s = good(c.extrude(c.rect(20, 20), 10, { draft: 5 }), 'draft');
const top = 20 - 20 * Math.tan((5 * PI) / 180);
near(s.volume, (10 * (400 + 20 * top + top * top)) / 3, 1e-5, 'drafted');

// Holes and threads.
s = good(cube.hole({ diameter: 4 }), 'through hole');
near(s.volume, 1000 - 40 * PI, 1e-4, 'a through hole');
s = good(cube.hole({ diameter: 4, depth: 5, flat: true }), 'blind hole');
near(s.volume, 1000 - 20 * PI, 1e-4, 'a blind hole');
s = good(c.box(30, 30, 12).hole({ at: [[-8, 0], [8, 0]], clears: 'M5', counterbore: true, name: 'm' }), 'counterbores');
assert(s.faces('m:side:counterbore').length === 2 && s.faces({ tag: 'm', radius: 2.75 }).length === 2, 'two counterbores');
s = cube.hole({ thread: 'M4', depth: 8 });
assert(s.threads.length === 1 && s.threads[0].internal && s.threads[0].pitch === 0.7, 'a thread that is said');
const rod = c.cylinder(3, 20, { name: 'rod' }), screw = rod.thread('rod:side', { size: 'M6', from: 'z', length: 12, real: true });
assert(screw.check().closed && screw.volume < rod.volume && screw.volume > rod.volume * 0.8, `a cut thread: ${screw.volume}`);
near(good(c.cylinder(20, 5).circularPattern({ count: 6, cut: c.cylinder(2, 5, { at: [14, 0, 0] }) }), 'pattern').volume, PI * 5 * (400 - 24), 1e-2, 'six holes');

// Measures.
const m = c.box(10, 20, 30).mass(1000);
near(m.mass, 6, 1e-9, 'grams');
near(m.inertia[0][0], (6 * (400 + 900)) / 12, 1e-6, "a box's inertia");
near(c.sphere(6).mass().inertia[2][2], 0.4 * c.sphere(6).mass().mass * 36, 1e-6, "a sphere's inertia");
near(c.torus(10, 3).bounds.max[0], 13, 1e-9, "a torus's width");
