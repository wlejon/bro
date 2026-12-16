// Regression tests for dynamics fixes:
// - transferBody preserves exact snapshot shape geometry (sphere/capsule/box) for raycasts
// - stepAsync + concurrent snapshot reads serialize cleanly under rapid cycling
// - setWorkers() updates worker count cleanly when structures are present

// 1. transferBody preserves snapGeom/localRadius/localHalf for snapshot raycasts.
{
    const w1 = bro.dynamics.createWorld({ gravity: [0, 0, 0] });
    const w2 = bro.dynamics.createWorld({ gravity: [0, 0, 0] });

    const sphere = w1.addSphere({ position: [0, 0, 0], radius: 1.0, mass: 1.0 });
    const transferred = w1.transferBody(sphere, w2);
    assert(transferred >= 0, 'transferBody returned valid id');
    w2.step(1 / 60);

    // Ray grazing the corner of the unit sphere's AABB (0.85, 0.85, 5) -> -Z:
    // distance from origin in XY is sqrt(0.85^2 + 0.85^2) = 1.202 > 1.0 (misses sphere, hits AABB!).
    // If snapGeom were lost (reverted to AABB=0), this ray would falsely hit!
    const miss = w2.raycast([0.85, 0.85, 5], [0, 0, -1], 10);
    assert(miss === null, 'transferred sphere raycast must use exact sphere geometry, not AABB: ' + JSON.stringify(miss));

    const hit = w2.raycast([0, 0, 5], [0, 0, -1], 10);
    assert(hit && Math.abs(hit.distance - 4.0) < 0.05,
           'transferred sphere center ray hits at ~4.0, got ' + JSON.stringify(hit));

    w1.destroy();
    w2.destroy();
}

// 2. stepAsync + snapshot reads + setWorkers cycling.
{
    const w = bro.dynamics.createWorld({ gravity: [0, -9.81, 0] });
    w.addBox({ position: [0, -0.5, 0], half: [20, 0.5, 20], mass: 0 });
    const s = w.addStructure({
        members: [{ center: [0, 0.5, 0], half: [1, 0.5, 1], anchored: true }],
        ties: [],
    });
    for (let i = 0; i < 40; i++) {
        w.stepAsync(1 / 60);
        // Trigger snapshot reads while async steps are starting/running.
        const c = w.counts;
        assert(c && c.bodies >= 1, 'snapshot counts valid');
        if (i === 10) { w.join(); w.setWorkers(2); }
        if (i === 25) { w.join(); w.setWorkers(4); }
    }
    w.join();
    assert(s.counts.standing >= 1, 'structure intact after setWorkers changes');
    w.destroy();
}

console.log('test_dynamics_regressions: OK');
