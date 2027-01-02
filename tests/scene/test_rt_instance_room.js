// test_rt_instance_room.js — the ray world has room for 16,384 things. With
// more there than that, what stands there once goes in whatever order things
// were made in, then the nearest of what is there many times over; plants a
// shader moves, which never go in, take no room. Exercises the choice in
// SceneRayWorld (src/scene/vulkan/rt/scene_ray_world.cpp).

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '160');
canvas.setAttribute('height', '120');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');

function hasRays() {
    const seed = scene.createMesh({ mesh: Mesh.sphere(0.5, 8, 6) });
    const ok = waitUntil(() => { advanceTime(16); flush(); return scene.rayQuery; });
    seed.destroy();
    return ok;
}

if (!scene) {
    missingGpuContext('scene');
} else if (!hasRays()) {
    skipTest('test_rt_instance_room: no hardware ray queries');
} else {
    scene.setCamera({ fov: 55, near: 0.1, far: 900, position: [0, 0, 0], target: [0, 0, -1], up: [0, 1, 0] });
    scene.createLight({ type: 'directional', direction: [-0.3, -0.8, -0.4], color: [1, 1, 1], intensity: 2.5 });

    // Sets of 2,000 boxes in a sheet each, the farthest made first: 24,000 in all.
    const SETS = 12, SIDE = 50, PER = 2000, away = (s) => 20 + 10 * (SETS - 1 - s);
    const sheet = (z, extra = {}) => {
        const at = new Float32Array(16 * PER);
        for (let k = 0; k < PER; k++) {
            const o = 16 * k;
            at[o] = at[o + 5] = at[o + 10] = 1;
            at[o + 3] = (k % SIDE) - SIDE / 2; at[o + 7] = Math.floor(k / SIDE) - PER / SIDE / 2; at[o + 11] = z;
            at[o + 12] = at[o + 13] = at[o + 14] = at[o + 15] = 1;
        }
        const n = scene.createInstancedMesh({ mesh: Mesh.box(), color: 'red', ...extra });
        n.setInstances(at);
        return n;
    };
    // Nearer than all of them, and moved by a shader: not for the rays.
    const sways = `
        module hook;
        import mesh;
        pub fn vertex(v: mesh::Vertex) -> mesh::Vertex { var out = v; out.pos = v.pos + vec3<f32>(0.0, 0.01, 0.0); return out; }
    `;
    for (let k = 0; k < 9; k++) sheet(10 + k, { module: sways });
    for (let s = 0; s < SETS; s++) sheet(-away(s));
    // The last made, and farther off than any: one thing by itself.
    const lone = scene.createMesh({ mesh: Mesh.box(), color: 'blue' });
    lone.setPosition(0, 500, -400);

    // (The picture's own rays leave out what is far off and small, until somebody asks with theirs.
    // The first who ask are answered by the CPU, which finds everything.)
    advanceTime(16); flush();
    const first = scene.raycastBatch([0, 0, 0], [0, 500, -400], 900);
    assert(first[0] > 0, `asked before the rays' world is whole, it is found all the same (${first[0]})`);
    advanceTime(16); flush();
    assert(waitUntil(() => { advanceTime(16); flush(); return scene.cullStats().rtInstances === 16384; }),
           `the ray world fills its room (${scene.cullStats().rtInstances})`);
    const left = scene.cullStats().rtLeftOut;
    assert(left === SETS * PER + 1 - 16384, `and says how many it left out (${left})`);

    // Ahead: the nearest sheet. Beside the sheets, straight at the lone one. And from behind the
    // nearest eight, on: the far sheets are not there.
    const l = Math.hypot(500, 400), past = -(20 + 10 * 9 - 5);
    const hits = scene.raycastBatch([0.1, 0.1, 0, 0, 0, 0, 0.1, 0.1, past], [0, 0, -1, 0, 500 / l, -400 / l, 0, 0, -1], 900);
    console.log('hits', hits[0].toFixed(2), hits[9].toFixed(2), hits[18].toFixed(2));
    assert(hits[0] > 19 && hits[0] < 20, `the nearest are in (got ${hits[0]})`);
    assert(hits[9] > 0 && Math.abs(hits[9] - l) < 1.5, `so is what is there once, made last and farthest off (got ${hits[9]})`);
    assert(!(hits[18] > 0 && hits[18] < 100), `the farthest are left out (got ${hits[18]})`);
    console.log('PASS');
}
