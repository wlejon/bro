// Thin.lead: a surface led where it goes (an animated body's skin) that cloth lies on and is
// carried by, and that carries bodies too.
const D = bro.dynamics;
const w = D.createWorld({ gravity: [0, -9.81, 0], workers: 4 });
const R = 0.2, ball = Mesh.icosphere ? Mesh.icosphere(R, 3) : Mesh.sphere(R, 24, 16);
ball.weld?.(1e-5);
const rest = ball.positions, moved = new Float32Array(rest.length);
const skin = w.addThin({ points: rest, triangles: ball.indices, radius: 0.003, touchSelf: false });
// It swells, squashes and goes about: nothing a rigid body does.
const shape = (t) => {
    const s = 1 + 0.2 * Math.sin(3 * t);
    for (let i = 0; i < rest.length; i += 3) {
        moved[i] = rest[i] * s + 0.3 * (1 - Math.cos(2 * t));
        moved[i + 1] = rest[i + 1] / s;
        moved[i + 2] = rest[i + 2] * s;
    }
    return { s, x: 0.3 * (1 - Math.cos(2 * t)) };
};
shape(0);
skin.lead(moved);

const N = 25, side = 0.8, points = [], triangles = [];
for (let j = 0; j < N; j++) for (let i = 0; i < N; i++) {
    points.push((i / (N - 1) - 0.5) * side, R + 0.02, (j / (N - 1) - 0.5) * side);
    if (i && j) { const p = j * N + i; triangles.push(p - N - 1, p - N, p, p - N - 1, p, p - 1); }
}
const cloth = w.addThin({ points, triangles, radius: 0.003, mass: 0.12, friction: 0.8, bend: 1e-5 });

let deepest = 0;
for (let s = 1; s <= 120; s++) {
    const { s: wide, x } = shape(s / 60);
    skin.lead(moved);
    w.step(1 / 60, 4);
    const at = cloth.positions();
    for (let i = 0; i < at.length; i += 3) {
        const l = Math.hypot((at[i] - x) / wide, at[i + 1] * wide, at[i + 2] / wide);
        deepest = Math.max(deepest, (R - l) * Math.min(wide, 1 / wide));
    }
}
const now = skin.positions();
assert(now.every((v, i) => Math.abs(v - moved[i]) < 1e-6), 'the skin is where it was led');
assert(deepest < 0.002, `no cloth inside it: ${(deepest * 1000).toFixed(2)} mm`);
let x = 0;
const lies = cloth.positions();
for (let i = 0; i < lies.length; i += 3) x += lies[i] / (N * N);
const its = 0.3 * (1 - Math.cos(4));
assert(Math.abs(x - its) < 0.12 && lies[1 + 3 * (N * N >> 1)] > 0, `the cloth went with it: at ${x.toFixed(2)}, the ball at ${its.toFixed(2)}`);
assert(!w.warnings().some((q) => q.thin === skin.id), `a body that changes its shape is not said to be stretched: ${JSON.stringify(w.warnings())}`);

// A tray of cloth led up takes a crate with it; let go, it is cloth again.
const v = D.createWorld({ gravity: [0, -9.81, 0] });
const up = (y) => Float32Array.from({ length: 27 }, (_, i) => [0.3 * (Math.floor(i / 3) % 3 - 1), y, 0.3 * (Math.floor(i / 9) - 1)][i % 3]);
const tray = v.addThin({ points: up(0), triangles: [0, 4, 1, 0, 3, 4, 1, 5, 2, 1, 4, 5, 3, 7, 4, 3, 6, 7, 4, 8, 5, 4, 7, 8], radius: 0.01 });
const crate = v.addBox({ position: [0.05, 0.12, 0], half: [0.1, 0.1, 0.1], density: 100 });
for (let s = 1; s <= 120; s++) { tray.lead(up(0.5 * s / 120)); v.step(1 / 60, 4); }
const high = v.pose(crate)[1];
assert(Math.abs(high - 0.61) < 0.03, `the crate rides on it: at ${high.toFixed(3)}`);
for (let i = 0; i < 9; i++) tray.letGo(i);
for (let s = 0; s < 20; s++) v.step(1 / 60, 4);
assert(tray.positions()[1] < 0.35, 'let go, it falls');

let said = '';
try { skin.lead(new Float32Array(6)); } catch (e) { said = String(e); }
assert(/every point/.test(said), `too few places: ${said}`);
