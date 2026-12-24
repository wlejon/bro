// World.contacts: what presses on what, of bodies and of rope and cloth. The wanted numbers are weights
// and Coulomb's law, not what the solver gave.
const D = bro.dynamics, G = 9.81;
const near = (a, b, by) => Math.abs(a - b) <= by;
const sum = (l) => l.reduce((s, c) => s + c.press, 0);
{
    const w = D.createWorld();
    const floor = w.addBox({ position: [0, -0.5, 0], half: [2, 0.5, 2], mass: 0, friction: 0.5 });
    const low = w.addBox({ position: [0, 0.1, 0], half: [0.1, 0.1, 0.1], mass: 2, friction: 0.5 });
    const top = w.addBox({ position: [0, 0.3, 0], half: [0.1, 0.1, 0.1], mass: 1, friction: 0.5 });
    for (let i = 0; i < 60; i++) w.step(1 / 60);
    assert(near(sum(w.contacts(floor)), 3 * G, 0.1), 'the floor bears both: ' + sum(w.contacts(floor)));
    assert(near(sum(w.contacts(top)), G, 0.05), 'the upper one its own weight: ' + sum(w.contacts(top)));
    assert(near(sum(w.contacts()), 4 * G, 0.15), 'each contact is told once among all: ' + sum(w.contacts()));
    for (const c of w.contacts(top)) {
        assert(c.a.body === top && c.b.body === low, 'the one asked of comes first');
        assert(c.normal[1] > 0.99 && near(c.at[1], 0.2, 0.002), 'pushed up, where the two meet');
    }
    assert(w.contacts(low).filter((c) => c.b.body === top).every((c) => c.normal[1] < -0.99), 'and the other is pushed down');

    for (let i = 0; i < 20; i++) { w.applyForce(low, [40, 0, 0]); w.step(1 / 60); }
    const under = w.contacts(low).filter((c) => c.b.body === floor);
    const held = under.reduce((s, c) => s + c.friction[0], 0);
    assert(near(held, -0.5 * sum(under), 0.2), 'slipping, the floor holds back half of what presses: ' + held);
    assert(under.every((c) => c.grip > 0.98 && c.slide > 0.05), 'and says it slips');

    // A rope lying on the floor.
    const points = [];
    for (let i = 0; i <= 20; i++) points.push(-1 + i * 0.02, 0.02, 1);
    const rope = w.addThin({ points, radius: 0.01, mass: 0.5, friction: 0.5 });
    for (let i = 0; i < 90; i++) w.step(1 / 60);
    const on = w.contacts(rope);
    assert(near(sum(on), 0.5 * G, 0.05), 'the rope lies with its weight: ' + sum(on));
    assert(on.every((c) => c.a.thin === rope.id && c.a.points.length >= 1 && c.b.body === floor && c.normal[1] > 0.99), 'on the floor, by its points');
    const back = w.contacts(floor).filter((c) => c.b.thin === rope.id);
    assert(back.length === on.length && back.every((c) => c.normal[1] < -0.99), 'which tells the same from its side');

    for (const wrong of [99, 'x', {}]) {
        let said = '';
        try { w.contacts(wrong); } catch (e) { said = e.message; }
        assert(said.includes('contacts'), 'of what is not there it says so');
    }
    rope.destroy();
    assert(w.contacts().every((c) => c.a.thin === undefined), 'gone with it');
    w.destroy();
}
