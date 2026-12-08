// A world stepped on its own thread (World.stepAsync) steps the same, bit for bit, as one
// stepped here: test_same_everywhere's wall comes to its hashes, and a structure broken by
// a heavy ball breaks the same in a world stepped each way. Any call joins the step in
// flight first, so what it reads is the step's end.

// --- test_same_everywhere's scene, stepped on the world's thread ----------------------
{
    const w = bro.dynamics.createWorld();
    w.addBox({ half: [30, 0.5, 30], position: [0, -0.5, 0], mass: 0 });
    const bodies = [];
    for (let y = 0; y < 8; y++)
        for (let x = 0; x < 5; x++)
            for (let z = 0; z < 3; z++)
                bodies.push(w.addBox({ half: [0.5, 0.5, 0.5], position: [x * 1.02 - 2, 0.5 + y * 1.01, z * 1.02 - 1], mass: 20 }));
    bodies.push(w.addSphere({ radius: 0.8, position: [-25, 3, 0.2], mass: 400, velocity: [30, 2, 0.3] }));
    bodies.push(w.addCapsule({ radius: 0.3, halfHeight: 0.6, position: [0.3, 14, 0.1], mass: 15, angular: [1, 2, 3] }));

    const f = new Float32Array(7), u = new Uint32Array(f.buffer);
    let h = 2166136261 >>> 0, seenStepping = 0;
    const at = {};
    for (let i = 1; i <= 600; i++) {
        w.stepAsync(1 / 60);
        if (w.stepping) seenStepping++;
        if (i % 100) continue;
        for (const b of bodies) {
            f.set(w.pose(b), 0);   // (joins)
            for (let k = 0; k < 7; k++) h = Math.imul(h ^ u[k], 16777619) >>> 0;
        }
        assert(!w.stepping, 'a read joined the step');
        at[i] = h.toString(16);
    }
    w.join();
    assert(!w.stepping, 'joined, nothing is in flight');
    w.destroy();
    assert(at[100] === '562c4942', 'the wall at step 100: ' + at[100]);
    assert(at[300] === '77eca5d4', 'the wall at step 300: ' + at[300]);
    assert(at[600] === '5df7b192', 'the wall at step 600: ' + at[600]);
    assert(seenStepping > 0, 'some steps were still in flight when asked');
}

// --- a structure broken, each world stepped its own way -------------------------------
{
    const make = () => {
        const w = bro.dynamics.createWorld();
        w.addBox({ half: [60, 0.5, 60], position: [0, -1.3, 0], mass: 0 });
        const wall = w.addStructure({
            members: [
                { center: [0, -0.4, 0], half: [7, 0.4, 0.6], anchored: true },
                { center: [0, 4.8, 0], half: [6, 4.8, 0.15] },
            ],
            ties: [[0, 1]],
        });
        const ball = w.addSphere({ radius: 0.8, position: [0, 3, 6], mass: 5000, velocity: [0, 0, -40] });
        return { w, wall, ball };
    };
    const A = make(), B = make();
    const fa = new Float32Array(7), fb = new Float32Array(7);
    const ua = new Uint32Array(fa.buffer), ub = new Uint32Array(fb.buffer);
    let differ = 0;
    for (let i = 1; i <= 240; i++) {
        A.w.step(1 / 60);
        B.w.stepAsync(1 / 60);
        // The host's side between steps, the same on both: what moved and was crushed read.
        const ma = A.wall.moved(), mb = B.wall.moved();
        if (ma.length !== mb.length) differ++;
        A.wall.crushed(); B.wall.crushed();
        fa.set(A.w.pose(A.ball)); fb.set(B.w.pose(B.ball));
        for (let k = 0; k < 7; k++) if (ua[k] !== ub[k]) differ++;
    }
    const ca = A.wall.counts, cb = B.wall.counts;
    assert(ca.standing < 92, 'the ball broke the wall: ' + ca.standing + ' standing');
    assert(differ === 0, 'every step the same, bit for bit: ' + differ + ' differences');
    assert(ca.standing === cb.standing && ca.pieces === cb.pieces && A.w.counts.bodies === B.w.counts.bodies,
        'and the same broken: ' + JSON.stringify(ca) + ' vs ' + JSON.stringify(cb));
    // Destroyed with a step in flight: it is finished first.
    B.w.stepAsync(1 / 60);
    B.w.destroy();
    A.w.destroy();
}
console.log('test_step_async: PASS');
