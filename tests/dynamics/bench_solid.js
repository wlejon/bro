// Benchmark (not a test): a Solid city block stepped at 120 Hz while heavy bodies are thrown
// into it, timed against real time.
//
// 3 x 3 towers of 4 m sections, 5 x 5 x 16 each (3600 sections, about 9400 joints), every
// joint as in test_solid. Eight 40 t blocks (a mech's weight) are thrown at 30 to 45 m/s into
// the towers' faces at storeys 2 to 12, two at a time a quarter second apart, and the city is
// stepped on for 4 s (480 steps). Prints each second's step times (mean and its parts, worst),
// the awake bodies, contacts and islands, the poses summed (the same for any --workers), and
// whether the whole ran faster than the time it simulated. --weak, --fall and --grid make it
// harder (below); --why counts the bodies falling asleep and waking in the last second.
//
//   bro-headless tests/test_app tests/dynamics/bench_solid.js
//       [-- --steps 480 --substeps 6 --workers 0 --weak --fall --grid 3 --why]

const argv = bro.app.argv;
const arg = (f, d) => (argv.includes(f) ? +argv[argv.indexOf(f) + 1] : d);
const HZ = 120, STEPS = arg('--steps', 480), SUB = arg('--substeps', 6), WORKERS = arg('--workers', 0);
// --weak: joints that shear or pull apart at one section's weight (not five), and push
// together at what stands on them alone: the towers struck come apart and partly fall.
// --fall: also the middle tower is built awake with the joints between its storeys 5 and 6
// holding half what stands on them pushed together (and a tenth of a section's weight across):
// its top ten storeys crush down onto the six below, all one island while they hold together.
const WEAK = argv.includes('--weak'), FALL = argv.includes('--fall');
// --grid N: N x N towers (3); the throws, and the falling tower, repeated for every nine.
const GRID = arg('--grid', 3), REPEAT = Math.max(1, Math.floor((GRID * GRID) / 9));
const SHEAR = WEAK ? 1 : 5, COMPRESSION = WEAK ? 0 : 20;
const s = bro.dynamics.createSolid({ substeps: SUB, workers: WORKERS });
const NX = 5, NZ = 5, NY = 16, S = 4, m = 19000, g = 9.81, GAP = 12;
const TW = NX * S, TD = NZ * S;
let sections = 0, joints = 0;
const towers = [];
for (let tx = 0; tx < GRID; tx++)
    for (let tz = 0; tz < GRID; tz++) {
        const ox = (tx - (GRID - 1) / 2) * (TW + GAP), oz = (tz - (GRID - 1) / 2) * (TD + GAP);
        const ids = [];
        const id = (x, y, z) => ids[(y * NZ + z) * NX + x];
        for (let y = 0; y < NY; y++)
            for (let z = 0; z < NZ; z++)
                for (let x = 0; x < NX; x++) {
                    ids.push(s.addBox({ position: [ox + (x - (NX - 1) / 2) * S, S / 2 + y * S, oz + (z - (NZ - 1) / 2) * S],
                        half: [S / 2, S / 2, S / 2], mass: m, asleep: !(FALL && towers.length % 9 === 4) }));
                    sections++;
                }
        const join = (a, b, at, carries) => {
            const compression = Math.max(COMPRESSION * m * g, 3 * carries), shear = SHEAR * m * g;
            s.addJoint({ a, b, at, compression, tension: shear, shear, torque: shear * S / 2, give: 0.6, bend: 0.25 });
            joints++;
        };
        for (let y = 0; y < NY; y++)
            for (let z = 0; z < NZ; z++)
                for (let x = 0; x < NX; x++) {
                    const p = [ox + (x - (NX - 1) / 2) * S, S / 2 + y * S, oz + (z - (NZ - 1) / 2) * S], above = (NY - y) * m * g;
                    if (FALL && towers.length % 9 === 4 && y === 6) {
                        const weak = 0.1 * m * g;
                        s.addJoint({ a: id(x, y - 1, z), b: id(x, y, z), at: [p[0], p[1] - S / 2, p[2]], compression: 0.5 * above,
                            tension: weak, shear: weak, torque: weak * S / 2, give: 0.6, bend: 0.25 });
                        joints++;
                    } else join(y ? id(x, y - 1, z) : s.ground, id(x, y, z), [p[0], p[1] - S / 2, p[2]], above);
                    if (x) join(id(x - 1, y, z), id(x, y, z), [p[0] - S / 2, p[1], p[2]], 0);
                    if (z) join(id(x, y, z - 1), id(x, y, z), [p[0], p[1], p[2] - S / 2], 0);
                }
        towers.push({ ox, oz });
    }

// The throws: [tower, side (0 +z face, 1 -x face), storey, speed, step thrown].
const throws = [];
for (let r = 0; r < REPEAT; r++)
    for (const [t, side, storey, speed, at] of [
        [4, 0, 8, 40, 10], [0, 1, 3, 35, 10],
        [2, 0, 11, 45, 40], [6, 1, 6, 30, 40],
        [8, 0, 2, 40, 70], [4, 1, 12, 38, 70],
        [1, 0, 5, 42, 100], [7, 1, 9, 36, 100],
    ]) throws.push([(t + 9 * r) % towers.length, side, storey, speed, at + 3 * r]);
const thrown = [];
function throwOne([t, side, storey, speed]) {
    const { ox, oz } = towers[t], y = S / 2 + storey * S;
    const position = side === 0 ? [ox + 0.7, y, oz + TD / 2 + 3] : [ox - TW / 2 - 3, y, oz - 0.5];
    const velocity = side === 0 ? [0, 0, -speed] : [speed, 0, 0];
    thrown.push(s.addBox({ position, half: [1.7, 2.6, 1.5], mass: 40000, velocity }));
}

const secs = [];
let cur = null, total = 0, worst = 0, maxAwake = 0, maxContacts = 0, slept = 0, woke = 0;
const was = new Uint8Array(sections + 1 + throws.length);
for (let i = 0; i < STEPS; i++) {
    for (const t of throws) if (t[4] === i) throwOne(t);
    s.step(1 / HZ);
    if (argv.includes('--why') && i >= STEPS - HZ)
        for (let b = 1; b <= sections; b++) {
            const a = s.awake(b) ? 1 : 0;
            if (a && !was[b]) woke++;
            if (!a && was[b]) slept++;
            was[b] = a;
        }
    else if (argv.includes('--why')) for (let b = 1; b <= sections; b++) was[b] = s.awake(b) ? 1 : 0;
    const c = s.counts, ms = c.stepMs;   // (headless time is virtual: the solver's own clock)
    if (i % HZ === 0)
        secs.push((cur = { n: 0, sum: 0, worst: 0, awake: 0, contacts: 0, collide: 0, islandsMs: 0, solve: 0, after: 0, islands: 0, largest: 0 }));
    cur.islandsMs += c.islandsMs;
    cur.solve += c.solveMs;
    cur.after += c.afterMs;
    cur.islands = Math.max(cur.islands, c.islands);
    cur.largest = Math.max(cur.largest, c.largest);
    cur.n++;
    cur.sum += ms;
    cur.worst = Math.max(cur.worst, ms);
    cur.awake = Math.max(cur.awake, c.awake);
    cur.contacts = Math.max(cur.contacts, c.contacts);
    cur.collide += c.collideMs;
    total += ms;
    worst = Math.max(worst, ms);
    maxAwake = Math.max(maxAwake, c.awake);
    maxContacts = Math.max(maxContacts, c.contacts);
}
const c = s.counts;
console.log(`BENCH ${sections} sections, ${joints} joints, ${thrown.length} thrown; ${HZ} Hz, ${SUB} substeps, ${c.workers} threads${WEAK ? ', weak joints' : ''}${FALL ? ', the middle tower falling' : ''}; ${c.broken} joints broken`);
secs.forEach((q, k) =>
    console.log(`BENCH second ${k}: step mean ${(q.sum / q.n).toFixed(2)} ms (collide ${(q.collide / q.n).toFixed(2)}, islands ${(q.islandsMs / q.n).toFixed(2)}, solve ${(q.solve / q.n).toFixed(2)}, after ${(q.after / q.n).toFixed(2)}), worst ${q.worst.toFixed(2)}; awake up to ${q.awake}, contacts up to ${q.contacts}, islands up to ${q.islands} (largest ${q.largest} bodies)`));
// (Every pose summed: the same city for any number of workers.)
const P = s.poses();
let sum = 0;
for (let k = 0; k < P.length; k++) sum += P[k] * ((k % 7) + 1);
console.log(`BENCH poses sum ${sum.toFixed(3)}`);
const simulated = STEPS / HZ, took = total / 1000;
console.log(`BENCH ${simulated.toFixed(2)} s simulated in ${took.toFixed(2)} s (${(simulated / took).toFixed(2)}x real time); worst step ${worst.toFixed(2)} ms against ${(1000 / HZ).toFixed(2)} ms; awake up to ${maxAwake}, contacts up to ${maxContacts}`);
if (argv.includes('--why')) {
    // The awake bodies by speed: still ones that ought to be asleep, or moving.
    const buckets = [0.05, 0.2, 1, 5, Infinity], count = buckets.map(() => 0), spin = buckets.map(() => 0);
    for (let b = 1; b <= c.bodies; b++) {
        if (!s.awake(b)) continue;
        const v = s.velocity(b), sp = Math.hypot(v[0], v[1], v[2]), w = Math.hypot(v[3], v[4], v[5]);
        count[buckets.findIndex((x) => sp < x)]++;
        spin[buckets.findIndex((x) => w < x)]++;
    }
    console.log(`BENCH in the last second ${slept} fell asleep, ${woke} woke`);
    console.log(`BENCH awake by speed (m/s) under ${buckets.join(', ')}: ${count.join(', ')}; by spin (rad/s): ${spin.join(', ')}`);
}
s.destroy();
