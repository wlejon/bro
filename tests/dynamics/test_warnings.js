// World.warnings: what a world was asked that does not work out is said, and a world used right says nothing.
const D = bro.dynamics;
const kinds = (w) => w.warnings().map((g) => g.kind).sort().join();
const line = (n, x, y, z, by) => Array.from({ length: n }, (_, i) => [x + i * by, y, z]).flat();
{
    // Used right: a stack, a leg walked by hand, a rope led by hand and one hung on a body.
    const w = D.createWorld();
    w.addBox({ position: [0, -0.5, 0], half: [2, 0.5, 2], mass: 0 });
    const box = w.addBox({ position: [0, 0.1, 0], half: [0.1, 0.1, 0.1], mass: 1 });
    const leg = w.addCapsule({ position: [1, 1, 0], radius: 0.07, halfHeight: 0.3, kinematic: true });
    const rope = w.addThin({ points: line(21, -1, 0.02, 1, 0.02), radius: 0.005, mass: 0.05 });
    const hung = w.addThin({ points: line(11, 1.08, 1, 0, 0.02), radius: 0.005, mass: 0.02 });
    hung.hold(0, { body: leg });
    for (let i = 0; i < 60; i++) {
        const a = 0.5 * Math.sin(i / 10);
        w.moveTo(leg, [1, 1, 0, Math.sin(a / 2), 0, 0, Math.cos(a / 2)], 1 / 60);
        rope.hold(0, [-1, 0.02 + i * 0.005, 1]);
        w.applyForce(box, [1, 0, 0]);
        w.step(1 / 60);
    }
    assert(kinds(w) === '', 'nothing to say of a world used right: ' + JSON.stringify(w.warnings()));

    w.moveTo(leg, [1, 1, 0, 1, 0, 0, 0], 1 / 60);
    w.applyForce(leg, [1, 0, 0]);
    w.applyImpulse(99, [1, 0, 0]);
    w.setVelocity(box, [NaN, 0, 0]);
    rope.hold(0, [-1, 1.5, 1]);
    w.step(1 / 60);
    const said = kinds(w);
    for (const k of ['moveTo turn', 'applyForce', 'applyImpulse', 'setVelocity', 'hold far']) assert(said.includes(k), 'said: ' + k + ' in ' + said);
    const turn = w.warnings().find((g) => g.kind === 'moveTo turn');
    assert(turn.body === leg && turn.times === 1 && turn.text.includes('body ' + leg), 'of which body, and how often: ' + turn.text);
    w.destroy();
}
{
    // Held by both ends, farther apart than it is long.
    const w = D.createWorld();
    const rope = w.addThin({ points: line(11, 0, 1, 0, 0.02), radius: 0.004, mass: 0.02 });
    rope.hold(0);
    for (let i = 1; i <= 60; i++) { rope.hold(10, [0.2 + i * 0.002, 1, 0]); w.step(1 / 60); }
    assert(kinds(w) === 'stretched', 'said of what cannot reach: ' + kinds(w));
    w.destroy();
}
{
    // Held within a body, by the world.
    const w = D.createWorld();
    const ball = w.addSphere({ position: [0, 1, 0], radius: 0.1, mass: 0 });
    const rope = w.addThin({ points: line(11, 0.05, 1, 0, 0.02), radius: 0.004, mass: 0.02 });
    rope.hold(0);
    w.step(1 / 60);
    const g = w.warnings().find((q) => q.kind === 'held inside');
    assert(g && g.body === ball && g.thin === rope.id && g.text.includes('50.0 mm'), 'how deep, in what: ' + JSON.stringify(w.warnings()));
    assert(kinds(w).includes('begins inside'), 'and that it began so');
    w.destroy();
}
{
    // A push with no place given is at the centre: it does not turn.
    const w = D.createWorld({ gravity: [0, 0, 0] });
    const box = w.addBox({ position: [3, 2, 1], half: [0.1, 0.1, 0.1], mass: 1 });
    w.applyImpulse(box, [1, 0, 0]);
    w.applyForce(box, [0, 60, 0]);
    w.step(1 / 60);
    const v = w.velocity(box);
    assert(Math.abs(v[0] - 1) < 1e-3 && Math.abs(v[1] - 1) < 1e-3, 'pushed: ' + v);
    assert(Math.hypot(v[3], v[4], v[5]) < 1e-4, 'and not turned: ' + v);
    for (const wrong of [() => w.applyForce(box, 5), () => w.applyForce(box, [1, 0, 0], 'x'), () => w.setPose(box, [0, 0, 0]), () => w.moveTo(box, [0, 0, 0])]) {
        let said = '';
        try { wrong(); } catch (e) { said = e.message; }
        assert(said.startsWith('bro.dynamics:'), 'what it cannot read it says: ' + wrong);
    }
    w.destroy();
}
