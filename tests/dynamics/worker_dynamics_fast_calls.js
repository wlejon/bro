// Worker half of test_dynamics_fast_calls.js:
// Creates its own bro.dynamics World and Solid and runs a >= 2500-iteration
// Tier-2 hot loop concurrently with the main thread to verify both fast-call
// lowering and that Worker HostClass registration does not clobber main-thread
// host brand tags.

onmessage = (e) => {
    try {
        const w = bro.dynamics.createWorld();
        const ground = w.addBox({ position: [0, -1, 0], half: [20, 1, 20], mass: 0 });
        const box = w.addBox({ position: [0, 5, 0], half: [0.5, 0.5, 0.5], mass: 10 });
        const s = bro.dynamics.createSolid();
        const sGround = s.ground;

        let okCount = 0;
        let massSum = 0;
        for (let i = 0; i < 2500; i++) {
            if (w.hasBody(box) && w.hasBody(ground)) okCount++;
            massSum += w.mass(box);
            w.wake(box);
            w.setFilter(box, 1, 0xffffffff);
            w.maxSpeed = 100;
            w.hitSpeed = 1;
            if (!w.stepping && i < 120) {
                w.step(1 / 60, 4);
            }
        }
        // Omitted dt/substeps defaults (NaN -> 1/60, 4)
        w.step();
        const y = w.pose(box)[1];
        w.destroy();
        s.destroy();

        postMessage({
            ok: okCount === 2500 && Math.abs(massSum - 25000) < 1e-2 && sGround === 0 && y < 4.5,
            okCount,
            massSum,
            y,
            sGround,
        });
    } catch (err) {
        postMessage({ ok: false, error: String(err && err.stack ? err.stack : err) });
    }
};
