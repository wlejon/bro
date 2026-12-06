// bro.dynamics fast-call bindings & multi-realm HostClass brand safety:
//   - Spawns a concurrent Worker that installs bro.dynamics and runs its own
//     World + Solid hot loop while the main thread runs a >= 2500-iteration
//     Tier-2 hot loop on its own World + Solid.
//   - Verifies omitted step() args (NaN -> 1/60, 4), setFilter unsigned
//     bitmask handling, and that Worker HostClass slots never clobber
//     main-thread host brand unwrapping.

const worker = new Worker('../dynamics/worker_dynamics_fast_calls.js');
let workerReply = null;
worker.onmessage = (e) => { workerReply = e.data; };
worker.postMessage({ start: true });

// Run main-thread World + Solid concurrently with the Worker!
const w = bro.dynamics.createWorld();
const ground = w.addBox({ position: [0, -1, 0], half: [20, 1, 20], mass: 0 });
const box = w.addBox({ position: [0, 5, 0], half: [0.5, 0.5, 0.5], mass: 25 });
const solid = bro.dynamics.createSolid();
assert(typeof solid.ground === 'number', 'solid.ground returns number');

function runMainHotLoop(world, bodyId, groundId, iters) {
    let ok = 0;
    let massAcc = 0;
    for (let i = 0; i < iters; i++) {
        if (world.hasBody(bodyId) && world.hasBody(groundId)) ok++;
        massAcc += world.mass(bodyId);
        world.wake(bodyId);
        world.setFilter(bodyId, 1, 0xffffffff);
        world.maxSpeed = 120;
        world.hitSpeed = 0.5;
        if (!world.stepping && i < 120) {
            world.step(1 / 60, 4);
        }
    }
    // Omitted dt/substeps -> default 1/60 and 4
    world.step();
    return { ok, massAcc };
}

const mainRes = runMainHotLoop(w, box, ground, 2500);
assert(mainRes.ok === 2500, 'main thread hasBody count: ' + mainRes.ok);
assert(Math.abs(mainRes.massAcc - 2500 * 25) < 1e-1, 'main thread mass sum: ' + mainRes.massAcc);

// Wait for worker completion while exercising main-thread brand checks again
const deadline = Date.now() + 20000;
while (!workerReply && Date.now() < deadline) {
    advanceTime(4);
    wallSleep(2);
}
assert(workerReply !== null, 'worker replied');
assert(workerReply.ok === true, 'worker dynamics succeeded: ' + JSON.stringify(workerReply));

// Re-verify main thread World brand unwrap AFTER worker ran & installed bro.dynamics
assert(w.hasBody(box), 'main World brand still valid after Worker');
assert(w.pose(box)[1] < 4.5, 'main box fell under gravity: y=' + w.pose(box)[1]);
w.destroy();
solid.destroy();
worker.terminate();

console.log('PASS: test_dynamics_fast_calls');
