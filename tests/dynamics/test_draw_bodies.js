// What a world hands to the scene to draw: nodes put where bodies are, cords as tubes.
const w = bro.dynamics.createWorld();
const canvas = document.createElement('canvas');
const scene = canvas.getContext('scene');
const crate = w.addBox({ position: [1, 5, 2], rotation: [0, Math.SQRT1_2, 0, Math.SQRT1_2], half: [0.5, 0.5, 0.5], mass: 10 });
const ball = w.addSphere({ position: [-3, 4, 0], radius: 0.5, mass: 5 });
const nodes = [crate, ball].map(() => scene.createMesh({ mesh: Mesh.box(0.5, 0.5, 0.5) }));
const same = (node, body) => { const p = w.pose(body); return Math.abs(node.x - p[0]) + Math.abs(node.y - p[1]) + Math.abs(node.z - p[2]) < 1e-5; };

assert(w.syncInstances([crate, ball], nodes) === 2, 'two are put');
assert(same(nodes[0], crate) && same(nodes[1], ball), 'where the bodies are');
for (let i = 0; i < 20; i++) w.step(1 / 60);
assert(!same(nodes[0], crate), 'they fall, and the nodes wait');
assert(w.syncInstances([crate, ball], [nodes[0], null]) === 1, 'null has none');
assert(same(nodes[0], crate) && !same(nodes[1], ball), 'only the one');
const refused = (f, name) => { try { f(); } catch (e) { return e.name === name; } return false; };
assert(refused(() => w.syncInstances([crate, ball], [nodes[0]]), 'RangeError'), 'one node for two bodies');
assert(refused(() => w.syncInstances([crate], [{}]), 'TypeError'), 'not a node');

const none = w.cordTubes();
assert(none.segments.length === 0, 'no cords yet');
const rope = w.addThin({ points: [0, 3, 0, 1, 3, 0, 1, 3, 1], radius: 0.02, mass: 1 });
w.addThin({ points: [0, 6, 0, 1, 6, 0, 0, 6, 1], triangles: [0, 1, 2], radius: 0.01, mass: 1 });
const { segments, tangents } = w.cordTubes();
assert(segments.length === 16 && tangents.length === 12, 'two edges of the rope, the cloth left out');
assert(Math.abs(segments[3] - 0.02) < 1e-6 && Math.abs(segments[4] - 1) < 1e-6 && segments[11] === segments[3], 'from, radius, to, radius');
assert(Math.abs(tangents[3] - Math.SQRT1_2) < 1e-5 && Math.abs(tangents[5] - Math.SQRT1_2) < 1e-5 && Math.abs(tangents[3] - tangents[6]) < 1e-6, 'mitred where it turns');
assert(w.cordTubes([rope]).segments.length === 16, 'one by name');
rope.cut(0);
assert(w.cordTubes().segments.length === 8, 'and not where it is cut');
scene.createInstancedMesh({ color: [0.3, 0.27, 0.22, 1] }).setTubeSegments(w.cordTubes());
w.destroy();
