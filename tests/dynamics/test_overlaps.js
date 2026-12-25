// World.overlaps: whether a body fits somewhere, asked without moving it.
const w = bro.dynamics.createWorld();
const floor = w.addBox({ position: [0, -1, 0], half: [50, 1, 50], mass: 0 });
const a = w.addBox({ position: [0, 0.5, 0], half: [2, 0.5, 0.5], mass: 10 });
const b = w.addBox({ position: [6, 0.5, 0], half: [2, 0.5, 0.5], mass: 10 });
const ball = w.addSphere({ position: [0, 0.5, 5], radius: 0.5, mass: 1 });
const at = (x, y, z, turn = 0) => [x, y, z, 0, Math.sin(turn / 2), 0, Math.cos(turn / 2)];
const is = (got, want, what) => assert(JSON.stringify([...got]) === JSON.stringify(want), what + ': ' + JSON.stringify([...got]) + ', not ' + JSON.stringify(want));
const throws = (f, what) => { let e = null; try { f(); } catch (x) { e = x; } assert(e, what + ' throws'); };

is(w.overlaps(a), [], 'resting on the floor is in nothing\'s way');
is(w.overlaps(a, at(3, 0.5, 0)), [b], 'into the other');
is(w.overlaps(a, at(2, 0.5, 0)), [], 'end against end');
is(w.overlaps(a, at(1.9, 0.5, 0), { gap: 0.2 }), [floor, b], 'with room to keep, the floor is too near as well');
is(w.overlaps(a, at(1.9, 0.8, 0), { gap: 0.2 }), [b], 'lifted, only the other');
is(w.overlaps(a, at(1.7, 0.8, 0), { gap: 0.2 }), [], '30 cm off');
is(w.overlaps(a, at(0, 0.5, 3)), [], 'beside the ball, along x');
is(w.overlaps(a, at(0, 0.5, 3, Math.PI / 2)), [ball], 'turned, into the ball');
is(w.overlaps(a, at(6, 0.3, 0)), [floor, b], 'in both');
is(w.overlaps(ball, at(6, 1.4, 0)), [b], 'a ball asks too');
is(w.overlaps(ball, at(6, 1.5, 0)), [], 'a ball on top');
is(w.pose(a).slice(0, 3), [0, 0.5, 0], 'it was not moved');

const ghost = w.addBox({ position: [0, 0.5, -5], half: [1, 0.5, 1], mass: 1, layers: 2, mask: 2 });
is(w.overlaps(ghost, at(0, 0.5, 0)), [], 'what it does not collide with is not in its way');
is(w.overlaps(a, at(6, 0.3, 0), { mask: 0 }), [], 'no layers, nothing');

const mesh = w.addMesh({ positions: [20, 0, -5, 20, 5, -5, 20, 5, 5, 20, 0, 5], indices: [0, 1, 2, 0, 2, 3] });
is(w.overlaps(a, at(20.5, 0.5, 0)), [mesh], 'through a wall of triangles');
is(w.overlaps(a, at(17.5, 0.5, 0)), [], 'before it');
throws(() => w.overlaps(mesh), 'a mesh asking');
throws(() => w.overlaps(9999), 'no such body');
throws(() => w.overlaps(a, [1, 2, 3]), 'half a pose');
w.removeBody(b);
is(w.overlaps(a, at(3, 0.5, 0)), [], 'gone with the body');
