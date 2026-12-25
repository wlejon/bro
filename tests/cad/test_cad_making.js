// What a workshop needs of a part: checks, files read back, drawings, slicing, and
// assemblies.

const near = (a, b, by, what) => assert(Math.abs(a - b) <= by, `${what}: ${a}, not ${b} to within ${by}`);
const c = bro.cad, PI = Math.PI;

// Walls, gaps and clashes.
const cup = c.box(20, 20, 20, { name: 'cup' }).shell(1.5, { open: 'top' });
near(cup.thickness().min, 1.5, 1e-4, 'the wall');
assert(cup.thickness({ min: 2 }).thin.length >= 5 && !cup.thickness({ min: 1 }).thin.length, 'thin walls');
near(c.box(10, 10, 10).distance(c.sphere(5, { at: [20, 0, 5] })).distance, 10, 0.01, 'the gap to a ball');
near(c.box(10, 10, 10).interference(c.box(10, 10, 10, { at: [8, 0, 0] })).volume, 200, 1e-6, 'the clash');
assert(cup.contains([9.5, 0, 10]) && !cup.contains([0, 0, 10]), 'inside the wall and inside the cup');

// Moulds, printing and milling.
const upright = c.box(10, 10, 10).draftAngles('z');
assert(upright.filter((f) => !f.ok).length === 4, 'four sides without draft');
const undercut = c.box(20, 20, 20, { name: 'b' }).subtract(c.cylinder(3, 40, { axis: 'x', at: [-20, 0, 10], name: 'side' }));
assert(undercut.draftAngles('z').some((f) => f.tags.includes('side:side') && f.undercut > 0.9), 'a hole across the pull');
const bridge = c.box(30, 10, 20).subtract(c.box(14, 10, 12)).overhangs();
assert(bridge.length === 1 && !bridge[0].cantilever, `a bridge: ${JSON.stringify(bridge)}`);
near(bridge[0].bridge, 14, 0.1, 'its span');
const shelf = c.box(10, 10, 20).add(c.box(10, 10, 4, { at: [10, 0, 16] })).overhangs();
assert(shelf.length === 1 && shelf[0].cantilever > 8 && !shelf[0].ok, `a shelf: ${JSON.stringify(shelf)}`);
const pocket = c.box(30, 30, 20, { name: 'block' }).subtract(c.box(10, 10, 15, { at: [0, 0, 5], name: 'pocket' }));
const floor = (d, o) => pocket.reach({ diameter: d, ...o }).find((f) => f.tags.includes('pocket:bottom')).reached;
assert(floor(4) > 0.8 && floor(12) < 0.05 && floor(4, { length: 8, holder: 20 }) < 0.05, `reach: ${floor(4)} ${floor(12)}`);

// STEP there and back.
const part = c.box(40, 30, 10, { name: 'plate' }).add(c.cylinder(8, 25, { name: 'boss' })).fillet({ between: ['boss:side', 'plate:top'] }, 3)
    .hole({ on: 'boss:top', diameter: 6, name: 'bore' }).chamfer({ between: ['plate:top', 'plate:side'] }, 1);
assert(part.check().ok, part.check().problems.join());
const step = c.encode({ bracket: part }, 'step');
assert(step.startsWith('ISO-10303-21;') && step.includes('TOROIDAL_SURFACE') && step.includes("'bracket'"), 'STEP');
const back = c.read(step);
assert(back.parts.length === 1 && back.parts[0].name === 'bracket' && !back.warnings.length, `read back: ${back.warnings}`);
near(back.parts[0].solid.volume, part.volume, 1e-3, 'the same volume');
assert(back.parts[0].solid.exact && back.parts[0].solid.faces().length === part.faces().length, 'the same faces');
near(c.read(c.encode(c.sphere(5), 'step')).parts[0].solid.volume, (500 * PI) / 3, 1e-2, 'a ball there and back');
near(c.read(c.encode(c.box(9, 9, 9).shell(1), 'step')).parts[0].solid.volume, 729 - 343, 1e-5, 'a hollow there and back');

// Meshes and flat files.
const stl = c.encode(part, 'stl'), tris = new DataView(stl.buffer, stl.byteOffset).getUint32(80, true);
assert(stl.length === 84 + 50 * tris && tris > 100, 'STL');
const model = new TextDecoder().decode(bro.zip.unpack(c.encode(part, '3mf'))['3D/3dmodel.model']);
assert(model.includes('unit="millimeter"') && model.includes('<triangle '), '3MF');
const flat = c.box(30, 20, 3, { name: 'sheet' }).hole({ diameter: 5 }).outline('sheet:bottom');
const dxf = c.encodeOutline({ cut: flat }, 'dxf'), svg = c.encodeOutline(flat, 'svg');
assert(dxf.includes('CIRCLE') && dxf.split('\nLINE\n').length === 5, 'DXF');
assert(svg.includes('width="32mm"') && svg.includes(' A2.5 2.5 '), 'SVG');
near(part.section({ origin: [0, 0, 5], normal: 'z' }).solid.volume, 5 * (1200 - 9 * PI), 1e-3, 'a section');

// A drawing: hidden lines, a section, dimensions.
const d = c.drawing(part, { sheet: 'A3', title: { name: 'Bracket' } }), v = d.standard();
assert(v.front.strokes.some((s) => s.hidden) && v.top.strokes.some((s) => !s.hidden && Math.abs(s.radius - 3) < 1e-6), 'the bore is hidden from the front and seen from the top');
near(d.dimension(v.front, [-20, 0, 0], [20, 0, 0], { tolerance: 0.1 }), 40, 1e-9, 'a dimension');
near(d.diameter(v.top, { of: 'bore', max: 'z' }, { tolerance: 'H7' }), 6, 1e-9, 'a diameter');
d.section('A', { plane: 'xz', at: [330, 200], on: v.top });
const sheet = d.svg();
assert(sheet.includes('40 \u00b10.1') && sheet.includes('\u23006 H7') && sheet.includes('A-A') && sheet.includes('Bracket') && !sheet.includes('NaN'), 'the sheet');

// Slicing.
const g = c.slice(c.box(20, 20, 10), { layer: 0.2, infill: 0.2 });
assert(g.layers === 50 && g.gcode.includes('G28') && !g.gcode.includes('nan'), 'fifty layers');
assert(g.volume > 0.25 * 4000 && g.volume < 0.75 * 4000, `plastic for part of it: ${g.volume}`);
near(c.slice(c.box(20, 20, 10), { infill: 1 }).volume, 4000, 400, 'plastic for all of it');
assert(g.paths(25).some((p) => p.kind === 'infill') && g.paths(0).some((p) => p.kind === 'solid') && !g.paths(0).some((p) => p.kind === 'infill'), 'what is where');
const held = c.box(10, 10, 20).add(c.box(10, 10, 4, { at: [10, 0, 16] }));
assert(c.slice(held, { supports: true }).paths(20).some((p) => p.kind === 'support') && !c.slice(held).paths(20).some((p) => p.kind === 'support'), 'supports');
// A roof from one wall to another: its beads go across, and not where it hangs out.
const gate = c.box(30, 20, 14).subtract(c.box(16, 30, 10)), first = c.slice(gate).paths(50), across = first.filter((p) => p.kind === 'bridge');
assert(across.length > 20 && across.every((p) => Math.abs(p.points[1] - p.points[3]) < 1e-6 && Math.abs(p.points[0] - p.points[2]) > 16), 'a bridge');
assert(!c.slice(held).paths(80).some((p) => p.kind === 'bridge'), 'with one end free it is none');
const brim = c.slice(c.box(20, 20, 2), { brim: 5 }).paths(0), wide = Math.max(...brim.filter((p) => p.kind === 'brim').flatMap((p) => Array.from(p.points)));
near(wide, 110 + 10 + 5, 0.5, 'a brim of 5 mm');
assert(!brim.some((p) => p.kind === 'skirt'), 'in place of the skirt');

// A sheet of two flat parts and a bend.
const edge = (a, b, name = '') => ({ k: 0, a, b, name }), strip = (h, from, to) => new c.CadOutline([[edge([0, 0], [30, 0], from), edge([30, 0], [30, h]), edge([30, h], [0, h], to), edge([0, h], [0, 0])]]);
for (const angle of [30, 90, 137]) {
    const a = angle * Math.PI / 180, s = Math.sin(a), k = Math.cos(a), x = [0, -1, 0];
    const bent = c.foldSheet(2, [
        { name: 'a', outline: strip(20, '', '|lip'), plane: { origin: [0, 0, 0], x, normal: [0, 0, 1] } },
        { name: 'b', outline: strip(20, '|lip', ''), plane: { origin: [20 + 4 * s, 0, 4 - 4 * k], x, normal: [-s, 0, k] } },
    ], [{ name: 'lip', outline: strip(4.2, '|lip', '|lip'), plane: { origin: [20, 0, 0], x, normal: [0, 0, 1] }, radius: 2, angle, length: 4.2 }]);
    assert(bent.check().ok, `${angle} degrees: ${bent.check().problems.join('; ')}`);
    near(bent.volume, 2 * 20 * 30 * 2 + a / 2 * 12 * 30, 1e-3, 'as much as is in it');
}

// An assembly: a lid on a hinge that would hit a post.
const asm = c.assembly('case');
asm.add('case', c.box(40, 30, 20)).add('lid', c.box(40, 30, 3, { at: [0, 0, 20] })).add('post', c.box(4, 4, 30, { at: [0, 40, 0] }));
asm.joint('hinge', { kind: 'hinge', a: 'case', b: 'lid', origin: [0, 15, 20], axis: 'x', min: -170, max: 0 });
assert(!asm.clashes().length, 'closed, nothing clashes');
asm.set('hinge', -90);
near(asm.solid('lid').bounds.max[2], 50, 1e-6, 'the lid stands');
asm.set('hinge', 0);
const swing = asm.sweep('hinge', { steps: 17 });
assert(!swing.ok && swing.at.every((s) => s.clashes.every((k) => [k.a, k.b].sort().join() === 'lid,post')), `the lid hits the post: ${JSON.stringify(swing.at.map((s) => s.value))}`);
const world = bro.dynamics.createWorld({ gravity: [0, -9.81, 0] });
const made = asm.toDynamics(world, { fixed: ['case', 'post'] });
assert(Object.keys(made.bodies).length === 3 && world.hasBody(made.bodies.lid) && made.joints.hinge !== undefined, 'in a world');
