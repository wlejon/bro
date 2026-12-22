// Two frames whose hashes differ say what differs, also when no pose does: timeline.diff()
// names the records of the Box3D world that are not the same.

const world = bro.dynamics.createWorld({ gravity: [0, -9.81, 0], workers: 1 });
world.addBox({ mass: 0, position: [0, -0.5, 0], half: [20, 0.5, 20], friction: 0.5 });
// A removed body, so that ids here and Box3D's indices need not agree.
const gone = world.addBox({ mass: 1, position: [9, 0.5, 0], half: [0.5, 0.5, 0.5] });
const low = world.addBox({ mass: 2, position: [0, 0.45, 0], half: [0.45, 0.45, 0.45], friction: 0.5 });
const high = world.addBox({ mass: 2, position: [0, 1.36, 0], half: [0.45, 0.45, 0.45], friction: 0.5 });
world.removeBody(gone);
for (let i = 0; i < 10; i++) world.step(1 / 60, 4);

const tl = bro.timeline.create();
tl.trackDynamics('phys', world, [low, high]);
const h0 = tl.checkpoint('start');

const same = tl.diff(h0, h0);
assert(same.identical && same.tracks.phys.changedRecords === undefined, `a frame against itself: ${JSON.stringify(same)}`);

// Far too small for changedBodies, and enough for another hash.
world.applyImpulse(high, [1e-7, 0, 0]);
const h1 = tl.checkpoint('nudged');
const nudged = tl.diff(h0, h1).tracks.phys;
assert(nudged.changed && nudged.changedBodies.length === 0, `no pose or velocity to speak of: ${JSON.stringify(nudged)}`);
assert(nudged.changedRecords.includes(`body ${high} state.linearVelocity`)
    && !nudged.changedRecords.some((n) => n.startsWith(`body ${low} `)),
    `the nudged body's velocity is named, and not the other's: ${JSON.stringify(nudged.changedRecords)}`);
assert(nudged.changedRecordCount === nudged.changedRecords.length, `${nudged.changedRecordCount} records`);

// One more body: its records are only in the second, and those after it still match up.
tl.restore(h0);
const extra = world.addBox({ mass: 1, position: [5, 3, 0], half: [0.5, 0.5, 0.5] });
const h2 = tl.checkpoint('one more');
const more = tl.diff(h0, h2).tracks.phys;
assert(more.changedRecords.includes(`body ${extra} sim.transform (only in b)`),
    `the new body is only in b: ${JSON.stringify(more.changedRecords)}`);
assert(!more.changedRecords.some((n) => n.includes('manifold')), `the contacts did not change: ${JSON.stringify(more.changedRecords)}`);

// A step apart, everything moves: the names stop at 64 and the count goes on.
world.step(1 / 60, 4);
const h3 = tl.checkpoint('stepped');
const stepped = tl.diff(h2, h3).tracks.phys;
assert(stepped.changedRecords.includes('world.stepIndex'), `the step is named: ${JSON.stringify(stepped.changedRecords)}`);
assert(stepped.changedRecords.length === Math.min(64, stepped.changedRecordCount), `${stepped.changedRecords.length} of ${stepped.changedRecordCount}`);

// Two peers, each with its own timeline: the frame they part at, and what is not the same.
{
    const peer = (nudgeAt) => {
        const w = bro.dynamics.createWorld({ gravity: [0, -9.81, 0], workers: 1 });
        w.addBox({ mass: 0, position: [0, -0.5, 0], half: [20, 0.5, 20], friction: 0.5 });
        const box = w.addBox({ mass: 2, position: [0, 3, 0], half: [0.45, 0.45, 0.45] });
        const t = bro.timeline.create();
        t.trackDynamics('phys', w, [box]);
        const rb = t.createRollbackSession((inputs, frame) => {
            if (frame === nudgeAt) w.applyImpulse(box, [1e-7, 0, 0]);
            w.step(1 / 60, 4);
        }, { playerCount: 1 });
        for (let f = 1; f <= 12; f++) rb.advanceFrame(0);
        return { tl: t, rb, box };
    };
    const a = peer(0), b = peer(7);
    const bad = a.rb.bisectDesync((f) => b.rb.frameHash(f)).firstBadFrame;
    assert(bad === 7, `they part at frame 7, not ${bad}`);
    const phys = a.tl.diff(a.rb.frameHash(bad), b.rb.frameHash(bad), b.tl).tracks.phys;
    assert(phys.changedBodies.length === 0 && phys.changedRecords.includes(`body ${a.box} state.linearVelocity`),
        `what differs between the peers: ${JSON.stringify(phys)}`);
    let e = null;
    try { a.tl.diff(a.rb.frameHash(bad), b.rb.frameHash(bad), {}); } catch (x) { e = x; }
    assert(e instanceof TypeError, `other must be a Timeline: ${e}`);
}

// Only looking: the tracked world is where it was.
assert(tl.checkpoint('after the diffs') && tl.diff(h3, 'main').identical, 'diff() leaves the world alone');

console.log('PASS test_timeline_diff_names');
