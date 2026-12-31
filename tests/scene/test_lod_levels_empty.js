// Levels of an instanced LOD chain that hold no row are left out before they
// are drawn, and every one that holds a row is there: as the eye walks along
// a line of posts, each post in sight is drawn in its level at every step.
const canvas = document.createElement('canvas');
canvas.width = 200; canvas.height = 120;
document.body.appendChild(canvas);
const scene = canvas.getContext('scene');
// (A level is known by its triangles: so many boxes in one.)
const boxes = (n) => { const m = Mesh.box(0.5, 0.5, 0.5); const p = [], q = [], i = [], c = m.positions.length / 3; for (let k = 0; k < n; k++) { p.push(...m.positions); q.push(...m.normals); for (const v of m.indices) i.push(v + k * c); } return new Mesh({ positions: new Float32Array(p), normals: new Float32Array(q), indices: new Uint32Array(i) }); };
const LEVELS = [boxes(3), boxes(2), boxes(1)];
const rows = [];
for (const x of [0, 30, 31, 90, 400]) rows.push(1, 0, 0, x, 0, 1, 0, 0, 0, 0, 1, 0, 1, 1, 1, 1);
const node = scene.createInstancedMesh({ mesh: LEVELS[0], instances: new Float32Array(rows), color: [1, 1, 1], castsShadow: false });
node.name = 'post';
node.setLodMeshes([
    { mesh: LEVELS[0], minDistance: 0, maxDistance: 12, fade: 1 },
    { mesh: LEVELS[1], minDistance: 12, maxDistance: 40, fade: 1 },
    { mesh: LEVELS[2], minDistance: 40, maxDistance: 70, fade: 1 },
]);
const at = [0, 30, 31, 90, 400];
const look = (x) => {
    // From behind, along the line: everything at a greater x is in sight.
    scene.setCamera({ position: [x, 0, 0.01], target: [x + 10, 0, 0], fov: 60, near: 0.1, far: 1000 });
    flush();
    const by = [0, 0, 0];
    for (const d of perf.drawCounts()) if (d.name === 'post') by[3 - Math.round(d.each / 12)] += d.instances;
    return by;
};
perf.drawCounts();
look(-5);
let most = 0, steps = 0;
for (let x = -120; x <= 420; x += 1.7) {
    const by = look(x);
    // What must be there: well inside a band, not in a crossfade, not hidden behind a nearer post.
    const ahead = at.map((p) => p - x).filter((d) => d > 1.5);
    // (A post right before the eye hides those behind it.)
    const first = at.some((p) => p - x > -1 && p - x <= 1.5) ? 0 : Math.min(...ahead);
    if (first > 1.5 && first < 11) assert(by[0] >= 1, `x ${x.toFixed(1)}: a post ${first.toFixed(1)} m off is in level 0: ${by}`);
    if (first > 17.5 && first < 39) assert(by[1] >= 1, `x ${x.toFixed(1)}: a post ${first.toFixed(1)} m off is in level 1: ${by}`);
    if (first > 55 && first < 69) assert(by[2] >= 1, `x ${x.toFixed(1)}: a post ${first.toFixed(1)} m off is in level 2: ${by}`);
    if (at.every((p) => p - x < -2 || p - x > 96)) assert(by[0] + by[1] + by[2] === 0, `x ${x.toFixed(1)}: nothing within reach is drawn: ${by}`);
    most = Math.max(most, perf.drawCounts().filter((d) => d.name === 'post').length);
    steps++;
}
// Far from all of them no level is even asked for.
look(-1000);
assert(perf.drawCounts().filter((d) => d.name === 'post').length === 0, 'no level is drawn that holds nothing');
assert(most >= 1 && steps > 300, `the walk saw levels (${most}) in ${steps} steps`);
console.log('test_lod_levels_empty passed');
