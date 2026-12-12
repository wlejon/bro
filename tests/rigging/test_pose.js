// Pose — bindPose, world matrices, skinning matrices, blend, socketWorld.

const skel = Skeleton.fromBones([
    { name: 'root', parent: -1, localT: [1, 0, 0] },
    { name: 'tip',  parent:  0, localT: [0, 2, 0] },
]);

// ── computeWorldMatrices on bind pose ───────────────────────────────────────
{
    const pose  = skel.bindPose();
    const world = pose.computeWorldMatrices(skel);
    assert(world.length === 32, 'world matrices: 16 floats * 2 bones');

    // Root world matrix should equal the bind translation (1, 0, 0). Column-
    // major: translation lives in indices 12, 13, 14.
    assert(Math.abs(world[12] - 1) < 1e-5, 'root world tx');
    assert(Math.abs(world[13] - 0) < 1e-5, 'root world ty');
    assert(Math.abs(world[14] - 0) < 1e-5, 'root world tz');

    // Tip world is root * (0,2,0) -> (1, 2, 0).
    assert(Math.abs(world[16 + 12] - 1) < 1e-5, 'tip world tx');
    assert(Math.abs(world[16 + 13] - 2) < 1e-5, 'tip world ty');
    assert(Math.abs(world[16 + 14] - 0) < 1e-5, 'tip world tz');
}

// ── computeSkinningMatrices = world * inverseBind ───────────────────────────
{
    // Bones given without inverseBind get inverse(worldBind), so the bind
    // pose skins to identity.
    const pose = skel.bindPose();
    const skin = pose.computeSkinningMatrices(skel);
    assert(skin.length === 32, 'skinning matrices length');
    for (let i = 0; i < skin.length; i++) {
        const want = (i % 16) % 5 === 0 ? 1 : 0;
        assert(Math.abs(skin[i] - want) < 1e-5, 'bind-pose skinning == identity at ' + i);
    }
}
{
    // An explicit identity inverseBind is kept: skinning == world.
    const id = [1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1];
    const s = Skeleton.fromBones([
        { name: 'root', parent: -1, localT: [1, 0, 0], inverseBind: id },
        { name: 'tip',  parent:  0, localT: [0, 2, 0], inverseBind: id },
    ]);
    const pose = s.bindPose();
    const skin = pose.computeSkinningMatrices(s);
    const world = pose.computeWorldMatrices(s);
    for (let i = 0; i < skin.length; i++)
        assert(Math.abs(skin[i] - world[i]) < 1e-5, 'skinning == world at ' + i);
}

// ── pose.data is a copy; assigning it back is how a pose is edited ──────────
{
    const pose = skel.bindPose();
    pose.data[10] = 7;                       // writes into a throwaway copy
    assert(pose.data[10] === 0, 'writing an element of pose.data leaves the pose alone');
    const d = pose.data;
    d[10] = 7;
    pose.data = d;
    assert(pose.data[10] === 7, 'assigning the edited array back takes effect');
}

// ── Blend two poses ─────────────────────────────────────────────────────────
{
    const a = skel.bindPose();
    const b = skel.bindPose();
    // Shift bone 0 of b by (10, 0, 0) in translation slots.
    const bdata = b.data;
    bdata[0] = 10;
    b.data = bdata;
    Pose.blend(a, b, 0.5);
    // bone 0 bind T.x = 1, override to 10 in b -> 0.5 * 1 + 0.5 * 10 = 5.5
    assert(Math.abs(a.data[0] - 5.5) < 1e-5, 'blend lerps translation: got ' + a.data[0]);
    // bone 1 bind T = (0, 2, 0); b unchanged; lerp(2, 2, 0.5) = 2.
    assert(Math.abs(a.data[10 + 1] - 2) < 1e-5, 'blend leaves bone 1');
}

// ── Socket world matrix ─────────────────────────────────────────────────────
{
    const skel2 = Skeleton.fromBones([
        { name: 'root', parent: -1, localT: [0, 0, 0] },
    ]);
    skel2.addSocket({ name: 'mount', bone: 0, offset: [
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        3, 4, 5, 1,
    ]});
    const pose = skel2.bindPose();
    const m = pose.socketWorld(skel2, 'mount');
    assert(m !== null,            'socketWorld found');
    assert(m.length === 16,       'socketWorld is mat4');
    assert(Math.abs(m[12] - 3) < 1e-5, 'socket tx');
    assert(Math.abs(m[13] - 4) < 1e-5, 'socket ty');
    assert(Math.abs(m[14] - 5) < 1e-5, 'socket tz');

    const miss = pose.socketWorld(skel2, 'nope');
    assert(miss === null, 'missing socket -> null');
}

console.log('PASS test_pose');
