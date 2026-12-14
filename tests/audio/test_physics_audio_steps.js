// The dynamics audio bridge hears every step of a frame, stamps on the bound clock,
// stops a body's slide when it stops sliding, and gives back the voice of an
// emitter that leaves earshot.

const ctx = new AudioContext();
ctx.masterGain = 1.0;
bro.audio.setListener([0, 1.5, 4], [0, 0, -1], [0, 1, 0]);

function impacts(cap) {
    return cap.events.filter((e) => e.kind === 'impact');
}

// 1. Two steps a frame: the hits of the first step of each frame are heard too.
{
    const world = bro.dynamics.createWorld({ gravity: [0, -9.81, 0] });
    world.hitSpeed = 0.5;
    bro.audio.bindWorld(world);
    world.addBox({ position: [0, 0, 0], half: [1.5, 0.08, 1.5], mass: 0, material: 'steel' });
    // Staggered heights so the hits fall on both steps of a frame.
    for (let i = 0; i < 8; i++) {
        world.addSphere({ position: [-1.2 + i * 0.34, 0.6 + i * 0.11, 0], radius: 0.12, mass: 3.0,
                          restitution: 0.1, material: 'steel' });
    }
    let jsHits = 0;
    bro.audio.startCapture();
    for (let f = 0; f < 40; f++) {
        for (let s = 0; s < 2; s++) {
            world.step(1 / 120, 4);
            const h = world.hits();
            for (let k = 0; k < h.length; k += 9) {
                if (h[k + 8] > 0.6) jsHits++;
            }
        }
        advanceTime(16.67);
    }
    const cap = bro.audio.stopCapture();
    bro.audio.unbindWorld(world);
    world.destroy();
    const heard = impacts(cap).length;
    console.log('hits seen by JS (fast):', jsHits, 'impact excitations:', heard);
    assert(jsHits >= 8, 'the spheres hit the slab: ' + jsHits);
    // Each hit excites both bodies.
    assert(heard >= 2 * jsHits, 'every step\'s hits are heard: ' + heard + ' excitations for ' + jsHits + ' hits');
}

// 2. A world bound to its own clock: excitations are stamped on that clock.
{
    const clock = bro.audio.registerClock('phys', { simLead: 0 });
    bro.audio.setClockTime(clock, 1000.0);
    const world = bro.dynamics.createWorld({ gravity: [0, -9.81, 0] });
    world.hitSpeed = 0.5;
    bro.audio.bindWorld(world, { clock });
    world.addBox({ position: [0, 0, 0], half: [1.5, 0.08, 1.5], mass: 0, material: 'steel' });
    world.addSphere({ position: [0, 0.8, 0], radius: 0.15, mass: 2.0, restitution: 0.1, material: 'wood' });
    bro.audio.startCapture();
    for (let f = 0; f < 40; f++) {
        world.step(1 / 120, 4);
        world.step(1 / 120, 4);
        advanceTime(16.67);
    }
    // An emitter on that clock excited with no simTime takes the clock's time.
    const em = bro.audio.createEmitter({ material: 'steel', size: 0.5, position: [0, 1, 0], clock });
    em.excite('impact', 0.5);
    const cap = bro.audio.stopCapture();
    em.destroy();
    bro.audio.unbindWorld(world);
    world.destroy();
    bro.audio.unregisterClock(clock);
    const hits = impacts(cap);
    assert(hits.length > 0, 'the drop was heard');
    for (const e of hits) {
        // At most a frame's steps before the clock's drawn time.
        assert(e.simTime <= 1000.0 + 1e-9 && e.simTime >= 1000.0 - 1 / 60 - 1e-6,
            'impact stamped on the bound clock, got ' + e.simTime);
    }
    const last = cap.events[cap.events.length - 1];
    assert(Math.abs(last.simTime - 1000.0) < 1e-9, 'excite() without simTime takes its clock\'s time, got ' + last.simTime);
}

// 3. A body that slides and stops: its slide is stopped and its voice freed.
{
    const world = bro.dynamics.createWorld();
    world.addBox({ position: [0, -0.5, 0], half: [20, 0.5, 20], mass: 0 });
    bro.audio.bindWorld(world);
    const box = world.addBox({ position: [0, 0.25, 0], half: [0.25, 0.25, 0.25], mass: 20, friction: 0.6 });
    world.setVelocity(box, [4, 0, 0]);
    bro.audio.setBodyMaterial(world, box, 'steel');
    bro.audio.startCapture();
    let sawVoice = false;
    for (let f = 0; f < 240; f++) {
        world.step(1 / 60);
        advanceTime(16.67);
        if (bro.audio.stats().activeVoices > 0) sawVoice = true;
    }
    const cap = bro.audio.stopCapture();
    const slides = cap.events.filter((e) => e.kind === 'slide');
    assert(sawVoice, 'the sliding box was voiced');
    assert(slides.some((e) => e.magnitude > 0), 'the box was heard sliding');
    assert(slides.length > 0 && slides[slides.length - 1].magnitude === 0,
        'its slide was stopped when it came to rest');
    const st = bro.audio.stats();
    console.log('box at rest stats:', JSON.stringify(st));
    assert(st.activeVoices === 0, 'no voice is held once the box rests, got ' + st.activeVoices);
    bro.audio.unbindWorld(world);
    world.destroy();
}

// 4. A sliding emitter that leaves earshot gives its voice back.
{
    // As many sliding emitters as the pool can hold: slots they kept once far would
    // leave none for the near one.
    const n = Math.max(1, bro.audio.stats().pooledSlots);
    bro.audio.setBudget({ maxVoices: n, maxDistance: 50 });
    const far = [];
    for (let i = 0; i < n; i++) {
        const em = bro.audio.createEmitter({ material: 'steel', size: 0.5, position: [i * 0.3, 1, 0] });
        em.excite('slide', 0.5);
        far.push(em);
    }
    // Frames until every one is voiced, up to 3 s of wall time: on macOS CI's
    // slow runner one frame had voiced 4.
    const voicedBy = Date.now() + 3000;
    do advanceTime(16.67);
    while (bro.audio.stats().activeVoices < n && Date.now() < voicedBy);
    assert(bro.audio.stats().activeVoices === n, `the sliding emitters are voiced: ${bro.audio.stats().activeVoices} of ${n}`);
    for (const em of far) em.setPose([0, 1, -500]);
    advanceTime(16.67);
    const near = bro.audio.createEmitter({ material: 'steel', size: 0.5, position: [0, 1, 1] });
    near.excite('impact', 0.8);
    advanceTime(16.67);
    const st = bro.audio.stats();
    assert(st.activeVoices === 1, 'a voice went to the near emitter, got ' + st.activeVoices);
    for (const em of far) em.destroy();
    near.destroy();
    bro.audio.setBudget({ maxVoices: 48, maxDistance: 400 });
}

// 5. A burst of hits on a large floor shares contact-point emitters (one a metre cell),
// rather than making one a hit.
{
    const world = bro.dynamics.createWorld({ gravity: [0, -9.81, 0] });
    world.hitSpeed = 0.3;
    bro.audio.bindWorld(world);
    world.addBox({ position: [0, -0.5, 0], half: [20, 0.5, 20], mass: 0, material: 'concrete' });
    const n = 64;
    for (let i = 0; i < n; i++) {
        world.addSphere({ position: [(i % 8) * 0.25 - 1, 0.5 + Math.floor(i / 8) * 0.3, 0.3 * (i % 3)],
                          radius: 0.08, mass: 0.5, restitution: 0.5, material: 'stone' });
    }
    const before = bro.audio.stats().totalEmitters;
    let jsHits = 0;
    for (let f = 0; f < 90; f++) {
        world.step(1 / 60, 4);
        jsHits += world.hits().length / 9;
        advanceTime(16.67);
    }
    const made = bro.audio.stats().totalEmitters - before;
    console.log('floor burst: hits', jsHits, 'emitters made', made);
    assert(jsHits > n, 'the spheres struck the floor more than once each: ' + jsHits);
    // One a sphere, plus the floor's contact points: the burst covers a few cells.
    assert(made <= n + 24, 'floor hits share contact-point emitters: ' + made + ' made for ' + jsHits + ' hits');
    bro.audio.unbindWorld(world);
    world.destroy();
}

// 6. A slide stopped on an emitter with no voice takes none to play the silence.
{
    for (let f = 0; f < 180 && bro.audio.stats().activeVoices > 0; f++) advanceTime(16.67);
    assert(bro.audio.stats().activeVoices === 0, 'what rang before has fallen quiet');
    const em = bro.audio.createEmitter({ material: 'wood', size: 0.5, position: [0, 1, 0] });
    em.excite('slide', 0);
    advanceTime(16.67);
    const st = bro.audio.stats();
    assert(st.activeVoices === 0, 'a stop takes no voice, got ' + st.activeVoices);
    em.destroy();
}

console.log('test_physics_audio_steps: ok');
