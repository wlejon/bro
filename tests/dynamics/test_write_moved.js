// Structure.writeMoved: the cells the last step moved, written straight into a picture's
// rows. Each row gets the cell's position and its turn from how it was built (q * conj(q0),
// q0 its frame's rotation). With `previous`, what each row was drawn at before it is caught
// up first, both for the cells written now and for the ones written last time that have
// stopped since. It answers with the rows touched, the moved cells' extent and their bins,
// and they agree with moved() in every step of a wall, turned 30 degrees, that a ball breaks.

const w = bro.dynamics.createWorld();
w.addBox({ half: [60, 0.5, 60], position: [0, -1.3, 0], mass: 0 });
const yaw = Math.PI / 6, F = [0, Math.sin(yaw / 2), 0, Math.cos(yaw / 2)];
const wall = w.addStructure({
    frames: [{ position: [0, 0, 0], rotation: F }],
    members: [
        { frame: 0, center: [0, -0.4, 0], half: [7, 0.4, 0.6], anchored: true },
        { frame: 0, center: [0, 4.8, 0], half: [6, 4.8, 0.15] },
    ],
    ties: [[0, 1]],
});
const n = wall.cells.length;
const dir = [Math.sin(yaw), 0, Math.cos(yaw)];   // the wall's +z, in the world
w.addSphere({ radius: 0.8, position: [dir[0] * 6, 3, dir[2] * 6], mass: 5000, velocity: [-dir[0] * 40, 0, -dir[2] * 40] });

const S = 20, FIRST = 3, POS = 4, ROT = 12, PPOS = 8, PROT = 16, BIN = 2;
const rows = new Float32Array((n + FIRST + 1) * S);
const mine = new Float32Array((n + FIRST + 1) * S);   // the same, kept here from moved()
let lastCells = [], movedSteps = 0, stoppedCaught = 0, maxMoved = 0;

const conjMul = (q, b) => {
    const bx = -b[0], by = -b[1], bz = -b[2], bw = b[3];
    return [q[3] * bx + q[0] * bw + q[1] * bz - q[2] * by, q[3] * by - q[0] * bz + q[1] * bw + q[2] * bx,
        q[3] * bz + q[0] * by - q[1] * bx + q[2] * bw, q[3] * bw - q[0] * bx - q[1] * by - q[2] * bz];
};

for (let step = 0; step < 240; step++) {
    w.step(1 / 60);
    const mv = wall.moved();
    const r = wall.writeMoved(rows, { stride: S, first: FIRST, position: POS, rotation: ROT,
        previous: { position: PPOS, rotation: PROT }, bins: BIN });
    // The same, from moved().
    const now = [];
    for (let i = 0; i < mv.length; i += 8) now.push(mv[i] | 0);
    const nowSet = new Set(now);
    for (const c of lastCells) if (!nowSet.has(c)) stoppedCaught++;
    for (const c of [...lastCells, ...now]) {
        const o = (FIRST + c) * S;
        for (let k = 0; k < 3; k++) mine[o + PPOS + k] = mine[o + POS + k];
        for (let k = 0; k < 4; k++) mine[o + PROT + k] = mine[o + ROT + k];
    }
    let mn = [Infinity, Infinity, Infinity], mx = [-Infinity, -Infinity, -Infinity];
    const bins = new Map();
    for (let i = 0; i < mv.length; i += 8) {
        const c = mv[i] | 0, o = (FIRST + c) * S, p = [mv[i + 1], mv[i + 2], mv[i + 3]];
        mine.set(p, o + POS);
        mine.set(conjMul([mv[i + 4], mv[i + 5], mv[i + 6], mv[i + 7]], F), o + ROT);
        for (let k = 0; k < 3; k++) { mn[k] = Math.min(mn[k], p[k]); mx[k] = Math.max(mx[k], p[k]); }
        const key = `${Math.floor(p[0] / BIN)},${Math.floor(p[2] / BIN)}`;
        bins.set(key, (bins.get(key) ?? 0) + 1);
    }
    lastCells = now;
    if (now.length) movedSteps++;
    maxMoved = Math.max(maxMoved, now.length);

    assert(r.count === now.length, `step ${step}: ${r.count} written, ${now.length} moved`);
    let worst = 0;
    for (let i = 0; i < rows.length; i++) worst = Math.max(worst, Math.abs(rows[i] - mine[i]));
    assert(worst < 1e-5, `step ${step}: the rows are moved()'s, turned out of the frame (off by ${worst})`);
    if (now.length) {
        for (let k = 0; k < 3; k++) {
            assert(Math.abs(r.bounds[k] - mn[k]) < 1e-6 && Math.abs(r.bounds[3 + k] - mx[k]) < 1e-6, `step ${step}: the extent`);
        }
        let binned = 0;
        for (let i = 0; i < r.bins.length; i += 6) {
            const key = `${r.bins[i]},${r.bins[i + 1]}`;
            assert(bins.get(key) === r.bins[i + 5], `step ${step}: bin ${key} holds ${r.bins[i + 5]}, moved() puts ${bins.get(key)} there`);
            binned += r.bins[i + 5];
        }
        assert(binned === now.length, `step ${step}: every moved cell binned`);
        assert(r.lo >= FIRST && r.hi <= FIRST + n && r.lo < r.hi, `step ${step}: the rows touched, ${r.lo}..${r.hi}`);
    }
}
// Nothing outside the cells' rows written.
for (let i = 0; i < FIRST * S; i++) assert(rows[i] === 0, 'rows before `first` untouched');
assert(movedSteps > 30, `the ball broke the wall: cells moved in ${movedSteps} steps, at most ${maxMoved}`);
assert(stoppedCaught > 0, `cells that stopped had their previous caught up (${stoppedCaught})`);
// A row that does not fit is skipped, never written past the array's end.
{
    const short = new Float32Array(S * 2);
    const r = wall.writeMoved(short, { stride: S, position: POS });
    assert(r.count <= 2, 'only the cells whose rows fit');
}
w.destroy();
console.log(`test_write_moved: ${movedSteps} steps moved cells (${maxMoved} at most), ${stoppedCaught} stopped and caught up`);
