// Fillets that meet in a ball at corners and those that are refused, shells and offsets
// of solids with fillets and splines, some of them through STEP, and colours written.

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
const c = bro.cad, PI = Math.PI, made = {};
const good = (s, what) => {
    const k = s.check();
    assert(k.ok, `${what}: ${k.problems.join('; ')}`);
    made[what] = s;
    return s;
};
// What the shown triangles hold, which knows nothing of the exact faces' integrals.
function meshVolume(s) {
    const { positions: P, indices: I } = s.mesh({ chord: 1e-3 });
    let v = 0;
    for (let i = 0; i < I.length; i += 3) {
        const [a, b, d] = [3 * I[i], 3 * I[i + 1], 3 * I[i + 2]];
        v += (P[a] * (P[b + 1] * P[d + 2] - P[b + 2] * P[d + 1]) + P[a + 1] * (P[b + 2] * P[d] - P[b] * P[d + 2]) + P[a + 2] * (P[b] * P[d + 1] - P[b + 1] * P[d])) / 6;
    }
    return v;
}
const balls = (s) => s.faces({ type: 'sphere' }).length;

// ---- corners ----

// A proud body with all its edges rounded by r is the body smaller by r all round, grown
// by r again: Steiner's formula for a prism of area S, outline P and height h.
const grown = (S, P, h, r) => S * h + (2 * S + P * h) * r + PI * (h + P / 2) * r * r + (4 / 3) * PI * r ** 3;
const rod = c.cylinder(10, 20, { name: 'rod' }).subtract(c.box(20, 40, 30, { at: [6, -20, -5], centered: false, name: 'flat' }));
// A corner at a round face is refused in words, proud or hollow.
throws(() => rod.fillet('all', 1), 'a corner that has no ball', 'a D-shaft rounded all over');
throws(() => c.box(40, 40, 20, { name: 'block' }).subtract(rod.move(0, 0, 10)).fillet({ convex: false }, 1), 'a corner that has no ball', 'a D-pocket with a rounded floor');

// A plate with a slot open to one side: straight edges that go round its end.
const plate = c.box(40, 30, 10, { name: 'plate' }).subtract(c.cylinder(6, 20, { at: [8, 0, -5], name: 'slot' }), c.box(20, 12, 20, { at: [8, -6, -5], centered: false, name: 'slot' }));
const slot = good(plate.fillet('all', 1), 'slot'), off = 1 - PI / 4;
const whole = 10 * (1200 - 12 * 12 - 18 * PI), straight = 2 * (80 + 60 - 12 + 24) + 6 * 10 - 12 * 3;
near(slot.volume, whole - off * straight - 12 * (1 - PI / 6) - 2 * PI * (6 * off + 5 / 6 - PI / 4), 1e-2, 'a slotted plate rounded all over');
assert(balls(slot) === 12, `twelve corners, not ${balls(slot)}`);

throws(() => c.box(20, 20, 10, { name: 'block' }).subtract(c.cylinder(6, 20, { at: [10, 10, -5], name: 'bite' })).fillet('all', 1), 'a corner that has no ball', 'a corner bitten off by a cylinder');

// ---- shells and offsets ----

const cube = c.box(10, 10, 10, { name: 'cube' }), soft = (r) => grown((10 - 2 * 2) ** 2, 4 * (10 - 2 * 2), 10 - 2 * 2, r);
// One that throws is told of, and the rest is still tried.
const attempt = (what, f) => {
    try {
        f();
    } catch (e) {
        assert(false, `${what}: ${e && e.message}`);
    }
};
{
    // `a` wide, rounded all over by `r`.
    const rounded = (a, r) => a ** 3 - 8 * r ** 3 * (1 - Math.PI / 6) - 12 * (a - 2 * r) * r * r * (1 - Math.PI / 4), q = cube.fillet('all', 2);
    attempt('a rounded cube, hollowed', () => near(good(q.shell(0.5), 'a rounded cube, hollowed').volume, rounded(10, 2) - rounded(9, 1.5), 1e-6, 'a rounded cube, hollowed'));
    attempt('walled round', () => near(good(q.shell(0.5, { outward: true }), 'walled round').volume, rounded(11, 2.5) - rounded(10, 2), 1e-6, 'walled round'));
}

// Through three circles alike: a spline that is a cylinder.
const tube = good(c.loft([0, 10, 20].map((offset) => ({ outline: c.circle(10), offset })), { name: 'tube' }), 'loft');
assert(tube.faces({ type: 'spline' }).length === 1, 'its side is a spline');
near(tube.volume, 2000 * PI, 2e-2, 'a lofted cylinder');
attempt('hollowed', () => near(good(tube.shell(1), 'hollow loft').volume, PI * (2000 - 81 * 18), 5e-2, 'hollowed'));
attempt('open at the top', () => near(good(tube.shell(1, { open: '>z' }), 'open loft').volume, PI * (2000 - 81 * 19), 5e-2, 'open at the top'));
attempt('its side moved out', () => near(good(tube.offsetFaces({ type: 'spline' }, 1), 'wider loft').volume, 121 * 20 * PI, 5e-2, 'its side moved out'));
const vase = c.loft([[10, 0], [7, 10], [10, 20]].map(([r, offset]) => ({ outline: c.circle(r), offset })), { name: 'vase' });
attempt('a vase', () => {
    const thin = good(vase.shell(0.8, { open: '>z' }), 'vase');
    near(thin.thickness().min, 0.8, 0.02, "the vase's wall");
    near(thin.volume, meshVolume(thin), 1e-3 * thin.volume, 'as much as its triangles hold');
});

// A branch whose fillet is rolled.
const cross = c.cylinder(10, 40, { name: 'a' }).add(c.cylinder(6, 25, { axis: 'x', at: [0, 0, 20], name: 'b' })), between = { between: ['a:side', 'b:side'] };
attempt('a branch', () => {
    const branch = good(cross.fillet(between, 1.5), 'branch');
    near(branch.volume, meshVolume(branch), 1e-3 * branch.volume, 'as much as its triangles hold');
});

// ---- what is refused ----

throws(() => c.extrude(c.polygon([[0, 0], [20, 0], [20, 8], [8, 8], [8, 20], [0, 20]]), 10).fillet('all', 1), 'a corner that has no ball', 'proud and hollow edges at one corner');
throws(() => cube.fillet('all', 5.5), 'take more than the edge between them', 'two balls on one edge');
throws(() => cube.fillet('|z', 2).shell(2.5), 'as much as the radius of a cylinder', 'a wall thicker than the fillet');
throws(() => vase.shell(8), 'as much as a spline face is bent', 'a wall thicker than the waist');
throws(() => cross.subtract(c.cylinder(4, 100, { axis: 'y', at: [10, -50, 26] })).fillet(between, 1.5), 'a face that is not flat', 'a rolled fillet that ends at a round face');

// ---- STEP there and back ----

const kinds = (s) => s.faces().map((f) => f.type).sort().join(), names = (s) => s.faces().map((f) => [...f.tags].sort().join()).sort().join('|');
attempt('more to read back', () => Object.assign(made, {
    'rounded cube, hollow': cube.fillet('all', 2).shell(0.5), 'slotted plate, rounded': slot, 'hollow loft': tube.shell(1), 'open loft': tube.shell(1, { open: '>z' }),
    'wider loft': tube.offsetFaces({ type: 'spline' }, 1), 'thin vase': vase.shell(0.8, { open: '>z' }),
}));
for (const name of ['hollow cube', 'cube in a skin', 'loft', 'rounded cube, hollow', 'slotted plate, rounded', 'hollow loft', 'open loft', 'wider loft', 'thin vase']) {
    const s = made[name];
    if (!s) continue;  // told of above
    const r = c.read(c.encode({ [name]: s }, 'step'));
    assert(r.parts.length === 1 && !r.warnings.length, `${name} is read back: ${r.warnings}`);
    if (!r.parts.length) continue;
    const b = r.parts[0].solid, k = b.check();
    assert(k.ok, `${name} read back: ${k.problems.join('; ')}`);
    assert(r.parts[0].name === name, `${name} is called ${r.parts[0].name}`);
    assert(kinds(b) === kinds(s), `${name}'s faces: ${kinds(b)}, not ${kinds(s)}`);
    assert(names(b) === names(s), `${name}'s names: ${names(b)}, not ${names(s)}`);
    near(b.volume, s.volume, 1e-4 * Math.max(s.volume, 2 * s.area), `${name}'s volume`);  // a wall is as good as its two sides
}

// Colours go with an assembly where one solid has two of them, there and back.
const red = [0.8, 0.1, 0], blue = [0, 0.25, 1];
const asm = c.assembly('pair').add('left', cube, { color: red }).add('right', cube, { at: [30, 0, 0], color: blue }).add('again', cube, { at: [60, 0, 0], color: red }).add('bare', tube, { at: [0, 40, 0] });
const once = c.encode(asm, 'step', { schema: 'AP242' });
assert(once.split('MANIFOLD_SOLID_BREP(').length === 4, 'the cube is written once in each colour, and the tube once');
assert(once.split('STYLED_ITEM(').length === 3,'two solids have a colour, and the tube none');
{
    const got = Object.fromEntries(c.read(once).parts.map((p) => [p.name, p.color]));
    for (const [name, want] of Object.entries({ left: red, right: blue, again: red })) assert(got[name] && want.every((v, i) => Math.abs(got[name][i] - v) < 1 / 255), `${name} is ${got[name]}, not ${want}`);
    assert('bare' in got && got.bare === undefined, `the tube has no colour: ${got.bare}`);
}
