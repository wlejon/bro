// Loads slung as they are in a crane: ropes that meet at one shackle, on bodies that are on joints.
const D = bro.dynamics;
const line = (from, to, n) => { const p = []; for (let i = 0; i <= n; i++) for (let k = 0; k < 3; k++) p.push(from[k] + (to[k] - from[k]) * i / n); return p; };
const near = (a, b, by, what) => assert(Math.abs(a - b) <= by, `${what}: ${a}, not ${b}`);

// --- four slings from one hook, on a rope and on a hook welded to the world ---
for (const welded of [false, true]) {
    const w = D.createWorld();
    const hook = w.addBox({ position: [0, 25.6, 0], half: [0.35, 0.4, 0.35], mass: 600 });
    if (welded) w.addJoint({ kind: 'weld', a: hook, anchor: [0, 26, 0] });
    else {
        const rope = w.addThin({ points: line([0, 26, 0], [0, 40, 0], 28), radius: 0.016, mass: 126, bend: 20 });
        rope.hold(0, { body: hook });
        rope.hold(28);
    }
    const load = w.addBox({ position: [0, 21.8, 0], half: [3.03, 0.12, 1.22], mass: 1800 });
    const slings = [[-1, -1], [1, -1], [1, 1], [-1, 1]].map(([x, z]) => {
        const sling = w.addThin({ points: line([x * 2.88, 21.92, z * 1.1], [0, 25.2, 0], 8), radius: 0.012, mass: 8 });
        sling.hold(0, { body: load });
        sling.hold(8, { body: hook });
        return sling;
    });
    for (let i = 0; i < 180; i++) {
        w.step(1 / 60, 8);
        near(w.pose(load)[1], 21.8, 0.01, `it hangs still, ${welded ? 'welded' : 'on a rope'}`);
    }
    // Each takes its share: a quarter of the weight, over the cosine of how it leans.
    const lean = 3.28 / Math.hypot(2.88, 3.28, 1.1);
    for (const sling of slings) near(sling.pulls()[0] / (1800 * 9.81 / 4 / lean), 1, 0.08, 'a sling pulls its share');
    w.destroy();
}

// --- a load three times as heavy as what it hangs from, off its centre ---
for (const [kind, more] of [['weld', {}], ['hinge', { axis: [0, 0, 1], lower: 0, upper: 0 }], ['hinge', { axis: [1, 0, 0] }]]) {
    const w = D.createWorld();
    const beam = w.addBox({ position: [0, 20.4, 0], half: [0.35, 0.4, 0.35], mass: 600 });
    w.addJoint({ kind, a: beam, anchor: [0, 20.8, 0], ...more });
    const load = w.addBox({ position: [0.3, 15.7, 0], half: [0.3, 0.3, 0.3], mass: 1800 });
    const rope = w.addThin({ points: line([0.3, 16, 0], [0.3, 20, 0], 8), radius: 0.012, mass: 8 });
    rope.hold(0, { body: load });
    rope.hold(8, { body: beam });
    for (let i = 0; i < 240; i++) {
        w.step(1 / 60, 8);
        if (i > 60) near(rope.pulls()[0] / (1800 * 9.81), 1, 0.02, `it pulls with the load, ${kind}`);
        near(w.pose(load)[1], 15.7, 0.02, `it hangs still, ${kind}`);
    }
    w.destroy();
}
