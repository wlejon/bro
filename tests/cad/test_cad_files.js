// Assemblies as STEP trees, DXF read, fillets that a ball is rolled for, details and
// tolerance frames on a drawing, and the patterns that fill a print.

const near = (a, b, by, what) => assert(Math.abs(a - b) <= by, `${what}: ${a}, not ${b} to within ${by}`);
const c = bro.cad, PI = Math.PI;

// An assembly there and back: names, places, and a solid that is used twice.
const pin = c.cylinder(2, 12, { name: 'pin' }), base = c.box(40, 20, 5, { name: 'base' });
const asm = c.assembly('stand').add('base', base).add('left pin', pin, { at: [-12, 0, 5] }).add('right pin', pin, { at: [12, 0, 5], rotate: ['x', 90] });
const text = c.encode(asm, 'step');
assert(text.split('MANIFOLD_SOLID_BREP(').length === 3, 'the pin is written once');
const back = c.read(text);
assert(back.parts.map((p) => p.name).sort().join() === 'base,left pin,right pin', `names: ${back.parts.map((p) => p.name)}`);
assert(back.nodes.length === 4 && back.nodes[0].parent === -1 && !back.warnings.length, `a tree: ${back.warnings}`);
for (const p of back.parts) {
    const was = asm.solid(p.name).center, is = p.solid.center;
    near(Math.hypot(was[0] - is[0], was[1] - is[1], was[2] - is[2]), 0, 1e-4, `${p.name} is where it was`);
}
const again = c.read(c.encode(back, 'step'));
near(again.parts.reduce((v, p) => v + p.solid.volume, 0), 4000 + 96 * PI, 1e-3, 'and there and back again');

// DXF: what is written is read, and a file of other hands.
const plate = c.rect(30, 20, { radius: 4 }).with(c.circle(3)), read = c.readOutlines(c.encodeOutline({ cut: plate }, 'dxf'));
assert(!read.open.length && !read.warnings.length && read.layers.cut.rings.length === 2, `an outline there and back: ${read.warnings}`);
near(c.extrude(read.layers.cut, 1).volume, 600 - (4 - PI) * 16 - 9 * PI, 1e-3, 'as large as it was');
const dxf = (rows) => rows.flat().join('\n') + '\n';
const file = dxf([
    [0, 'SECTION', 2, 'HEADER', 9, '$INSUNITS', 70, 1, 0, 'ENDSEC'],
    [0, 'SECTION', 2, 'BLOCKS', 0, 'BLOCK', 2, 'dot', 10, 0, 20, 0, 0, 'CIRCLE', 8, 0, 10, 0, 20, 0, 40, 0.25, 0, 'ENDBLK', 0, 'ENDSEC'],
    [0, 'SECTION', 2, 'ENTITIES'],
    // A square whose last side bulges out to a half circle.
    [0, 'LWPOLYLINE', 8, 'body', 90, 4, 70, 1, 10, 0, 20, 0, 10, 2, 20, 0, 42, 1, 10, 2, 20, 2, 10, 0, 20, 2],
    [0, 'INSERT', 8, 'holes', 2, 'dot', 10, 0.5, 20, 1, 70, 2, 71, 1, 44, 1],
    [0, 'LINE', 8, 'bend', 10, 0, 20, 1, 11, 2, 21, 1],
    [0, 'TEXT', 8, 'notes', 10, 0, 20, 0, 40, 1, 1, 'hello'],
    [0, 'ENDSEC', 0, 'EOF'],
]);
const other = c.readOutlines(file), inch = 25.4 * 25.4;
near(c.extrude(other.layers.body, 1).volume, (4 + PI / 2) * inch, 1e-2, 'inches, and a bulge');
assert(other.layers.holes.rings.length === 2, 'a block put twice, on the layer it was put on');
assert(other.open.length === 1 && other.open[0].layer === 'bend' && Math.abs(other.open[0].points[1][0] - 50.8) < 1e-6, 'a line by itself is open');
assert(other.warnings.length === 1 && other.warnings[0].includes('TEXT'), `what is not read is told of: ${other.warnings}`);
{
    const far = c.readOutlines(dxf([[0, 'SECTION', 2, 'ENTITIES'], [0, 'LINE', 8, 'a', 10, -1e300, 20, 0, 11, 1e300, 21, 1e300, 70, 1e300], [0, 'ENDSEC', 0, 'EOF']]));
    assert(far.open.length <= 1, 'a line longer than a grid has cells');
    // A use of a part whose transformation says nothing.
    const bare = text.replace(/REPRESENTATION_RELATIONSHIP_WITH_TRANSFORMATION\s*\(\s*#\d+\s*\)/, 'REPRESENTATION_RELATIONSHIP_WITH_TRANSFORMATION()');
    assert(bare !== text, 'the file has a transformation');
    c.read(bare);
    c.read(text.replace('DATA;', 'DATA;\n#900001=();'));
}

// Edges that are neither straight nor round.
const cross = c.cylinder(10, 40, { name: 'a' }).add(c.cylinder(6, 25, { axis: 'x', at: [0, 0, 20], name: 'b' }));
const soft = cross.fillet({ between: ['a:side', 'b:side'] }, 1.5), rolled = soft.check();
assert(rolled.closed && rolled.exact, `a branch: ${rolled.problems}`);
assert(soft.volume > cross.volume + 5 && soft.volume < cross.volume + 60, `the branch is filled: ${soft.volume - cross.volume}`);
const slant = c.cylinder(8, 30, { name: 'rod' }).split({ origin: [0, 0, 18], normal: [0.5, 0, 1] })[1], bevelled = slant.chamfer({ max: 'z' }, 1);
assert(bevelled.check().closed && bevelled.volume < slant.volume - 10 && bevelled.volume > slant.volume - 60, `a slanted end: ${slant.volume - bevelled.volume}`);

// A detail, a datum and a frame.
const d = c.drawing(base.hole({ diameter: 6, name: 'bore' }), { sheet: 'A3' }), v = d.standard();
const detail = d.detail('B', { of: v.top, center: { of: 'bore', max: 'z' }, radius: 5, at: [330, 200] });
assert(detail.scale > v.top.scale && detail.strokes.every((s) => s.points.every((_, i) => i % 2 || Math.hypot(s.points[i] - detail.middle[0], s.points[i + 1] - detail.middle[1]) < 5 + 1e-6)), 'the detail ends at its circle');
near(d.diameter(detail, { of: 'bore', max: 'z' }), 6, 1e-9, 'measured in the detail');
d.datum(v.front, [0, -10, 0], 'A').tolerance(v.top, { of: 'bore', max: 'z' }, 'position', 0.1, { diameter: true, material: 'M', datums: 'A' });
const sheet = d.svg();
assert(sheet.includes('>\u23000.1<') && sheet.includes('>B (') && !sheet.includes('NaN') && !sheet.includes('undefined'), 'the frame and the detail are drawn');

// What fills a print lays about as much as is asked for, and stays within the walls.
const block = c.box(40, 40, 6), empty = c.slice(block, { infill: 0, skirt: 0 }).volume;
for (const pattern of ['lines', 'grid', 'triangles', 'honeycomb', 'gyroid', 'concentric']) {
    const g = c.slice(block, { infill: 0.2, pattern, skirt: 0 }), fill = g.paths(15).filter((p) => p.kind === 'infill');
    const laid = (g.volume - empty) / (0.2 * 37.3 * 37.3 * 0.2 * (g.layers - 8));
    assert(laid > 0.75 && laid < 1.6, `${pattern} fills ${laid} of what is asked`);
    assert(fill.length && fill.every((p) => p.points.every((x) => x > 110 - 19 && x < 110 + 19)), `${pattern} is within the walls`);
}
assert(c.slice(block, { infill: 0.2, skirt: 0 }).paths(15).filter((p) => p.kind === 'infill').length < 8, 'lines hang together');
let said = '';
try {
    c.slice(block, { pattern: 'stars' });
} catch (e) {
    said = String(e.message);
}
assert(said.includes('gyroid'), 'a pattern that is not known');
