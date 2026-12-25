// Physical audio materials and emitters:
// 1. Built-in 9 materials + registerMaterial
// 2. Size scaling laws (0.4 m vs 4.0 m steel slab via bro.ear.measure)
// 3. Pairwise contact hardness (steel-on-steel vs plastic-on-steel in Box3D World)
// 4. Multi-knock single-voice superposition + budget / virtualization / clustering
// 5. Deterministic bit-identical offline renderReplay

const ctx = new AudioContext();
ctx.masterGain = 1.0;

// 1. Material library
const mats = bro.audio.materials();
for (const m of ['concrete', 'stone', 'steel', 'sheet_metal', 'glass', 'wood', 'asphalt', 'earth', 'plastic', 'rubber']) {
    assert(mats.includes(m), 'built-in material present: ' + m);
}
const customId = bro.audio.registerMaterial('bronze_bell', {
    base: 'steel', baseFreqHz: 620, damping: 0.12, hardness: 0.92,
});
assert(customId >= 9, 'registered custom material');
assert(bro.audio.materials().includes('bronze_bell'), 'custom material listed');

// 2. Size scaling laws via capture + renderReplay + bro.ear.measure
bro.audio.setListener([0, 1.5, 4], [0, 0, -1], [0, 1, 0]);

function measureSizeHit(material, size) {
    bro.audio.startCapture();
    const em = bro.audio.createEmitter({ material, size, shape: 'slab', position: [0, 1.5, 0] });
    em.excite('impact', 1.0, { simTime: 0.05 });
    const cap = bro.audio.stopCapture();
    em.destroy();
    const clip = bro.audio.renderReplay(cap, { duration: 1.5, sampleRate: 48000 });
    return { clip, cap, m: bro.ear.measure(clip) };
}

const smallSteel = measureSizeHit('steel', 0.4);
const largeSteel = measureSizeHit('steel', 4.0);
console.log('small steel centroid:', smallSteel.m.centroidHz.toFixed(1), 'tail:', smallSteel.m.tailTime.toFixed(3));
console.log('large steel centroid:', largeSteel.m.centroidHz.toFixed(1), 'tail:', largeSteel.m.tailTime.toFixed(3));
assert(smallSteel.m.centroidHz > largeSteel.m.centroidHz * 2.5,
    '0.4m steel centroid must be >2.5x 4.0m steel (' + smallSteel.m.centroidHz + ' vs ' + largeSteel.m.centroidHz + ')');
assert(largeSteel.m.tailTime > smallSteel.m.tailTime * 1.8,
    '4.0m steel tailTime must be >1.8x 0.4m steel (' + largeSteel.m.tailTime + ' vs ' + smallSteel.m.tailTime + ')');

// loudnessDb applies whole, past the calibration's +/-24 dB bound: 62 dB under steel
// (whose own is +2) leaves the same hit more than 50 dB quieter.
bro.audio.registerMaterial('steel_hushed', { base: 'steel', loudnessDb: -60 });
const steelHit1m = measureSizeHit('steel', 1.0);
const hushedHit1m = measureSizeHit('steel_hushed', 1.0);
console.log('steel peak', steelHit1m.m.peakDb.toFixed(1), 'hushed peak', hushedHit1m.m.peakDb.toFixed(1));
assert(hushedHit1m.m.peakDb < steelHit1m.m.peakDb - 50,
    'loudnessDb -60 must take more than 50 dB off steel (' + steelHit1m.m.peakDb + ' vs ' + hushedHit1m.m.peakDb + ')');

// The same strike on fresh emitters (each voice seeded by its emitter id) comes out at
// the same level: the modes ring from a fixed contact pulse, not a noise draw.
for (const material of ['stone', 'concrete', 'steel', 'sheet_metal', 'wood', 'glass', 'plastic']) {
    const levels = [];
    for (let k = 0; k < 8; ++k) levels.push(measureSizeHit(material, 0.68).m.loudness);
    const span = Math.max(...levels) - Math.min(...levels);
    console.log(material + ' level span over 8 seeds: ' + span.toFixed(2) + ' dB');
    assert(span < 2.5, material + ': identical strikes on fresh emitters must agree within 2.5 dB (span ' + span.toFixed(2) + ')');
}

// 3. Pairwise contact hardness in Box3D World (no app sound-event code!)
function runDrop(strikerMat) {
    const world = bro.dynamics.createWorld({ gravity: [0, -9.81, 0] });
    world.hitSpeed = 0.2;
    bro.audio.bindWorld(world);
    // Fixed steel slab floor
    world.addBox({ position: [0, 0, 0], half: [2.0, 0.08, 2.0], mass: 0, material: 'steel' });
    // Falling striker sphere
    world.addSphere({ position: [0, 1.6, 0], radius: 0.18, mass: 2.0, restitution: 0.2, material: strikerMat });

    bro.audio.startCapture();
    for (let i = 0; i < 45; i++) {
        world.step(1 / 60, 4);
        advanceTime(16.67);
    }
    const cap = bro.audio.stopCapture();
    bro.audio.unbindWorld(world);
    world.destroy();
    assert(cap.events.length > 0, strikerMat + ' drop produced physics excitations: ' + cap.events.length);
    const clip = bro.audio.renderReplay(cap, { duration: 1.0, sampleRate: 48000 });
    return { cap, clip, m: bro.ear.measure(clip) };
}

const steelOnSteel = runDrop('steel');
const plasticOnSteel = runDrop('plastic');
console.log('steel-on-steel centroid:', steelOnSteel.m.centroidHz.toFixed(1),
    'plastic-on-steel centroid:', plasticOnSteel.m.centroidHz.toFixed(1));
assert(steelOnSteel.m.centroidHz > plasticOnSteel.m.centroidHz * 1.35,
    'steel-on-steel must be brighter than plastic-on-steel (' +
    steelOnSteel.m.centroidHz + ' vs ' + plasticOnSteel.m.centroidHz + ')');

// 4. Multi-knock single-voice superposition
const slab = bro.audio.createEmitter({ material: 'steel', size: 1.5, shape: 'slab', position: [0, 1.5, -2] });
slab.excite('impact', 0.9);
advanceTime(16.67);
slab.excite('impact', 0.9);
advanceTime(16.67);
slab.excite('impact', 0.9);
advanceTime(16.67);
const stOne = bro.audio.stats();
console.log('single slab 3 knocks stats:', JSON.stringify(stOne));
assert(stOne.activeVoices === 1, '3 knocks on 1 slab stay on 1 persistent voice, got ' + stOne.activeVoices);
slab.destroy();
advanceTime(50);

// 5. Budget cap, virtualization & regional clustering under 120 simultaneous excitations
bro.audio.setBudget({ maxVoices: 8, maxClusters: 4, clusterDistance: 15 });
const rubble = [];
for (let i = 0; i < 120; i++) {
    const dist = 3 + (i % 40) * 1.5;
    const em = bro.audio.createEmitter({
        material: i % 2 === 0 ? 'concrete' : 'stone',
        size: 0.35,
        shape: 'box',
        position: [(i % 10) - 5, 1.0, -dist],
    });
    em.excite('impact', 0.6 + (i % 5) * 0.1);
    rubble.push(em);
}
advanceTime(16.67);
const stMany = bro.audio.stats();
console.log('120 rubble stats:', JSON.stringify(stMany));
assert(stMany.activeVoices <= 8, 'activeVoices capped by budget (<=8), got ' + stMany.activeVoices);
assert(stMany.virtualEmitters > 0, 'overflow emitters virtualized, got ' + stMany.virtualEmitters);
assert(stMany.clusteredVoices > 0 && stMany.clusteredVoices <= 4,
    'overflow rubble folded into regional cluster voices (1..4), got ' + stMany.clusteredVoices);
for (const em of rubble) em.destroy();

// 6. Deterministic bit-identical renderReplay
const replayA = bro.audio.renderReplay(steelOnSteel.cap, { duration: 0.6, sampleRate: 48000 });
const replayB = bro.audio.renderReplay(steelOnSteel.cap, { duration: 0.6, sampleRate: 48000 });
assert(replayA.samples.length === replayB.samples.length && replayA.samples.length > 0, 'replay lengths match');
let maxDiff = 0;
for (let i = 0; i < replayA.samples.length; i++) {
    const d = Math.abs(replayA.samples[i] - replayB.samples[i]);
    if (d > maxDiff) maxDiff = d;
}
assert(maxDiff === 0, 'renderReplay is bit-identical across runs, maxDiff=' + maxDiff);

// 7. Multi-archetype perceptual verification via bro.ear.measure:
//    - Masonry (concrete) has dry rocky crunch (ringScore < 0.42) vs Modal steel (ringScore > 0.50)
//    - Brittle (glass) fracture produces sparkling high-freq shard cascade (centroidHz > 2200)
//    - Sheet (sheet_metal) wave-folding brightens on hard vs soft strikes
function measureExcite(material, kind, mag, size = 1.0) {
    bro.audio.startCapture();
    const em = bro.audio.createEmitter({ material, size, shape: 'slab', position: [0, 1.5, 0] });
    em.excite(kind, mag, { simTime: 0.05 });
    const cap = bro.audio.stopCapture();
    em.destroy();
    const clip = bro.audio.renderReplay(cap, { duration: 1.0, sampleRate: 48000 });
    return bro.ear.measure(clip);
}

const concreteHit = measureExcite('concrete', 'impact', 1.0, 1.0);
const steelHit = measureExcite('steel', 'impact', 1.0, 1.0);
const glassFrac = measureExcite('glass', 'fracture', 1.0, 0.8);
const concreteFrac = measureExcite('concrete', 'fracture', 1.0, 0.8);
const sheetSoft = measureExcite('sheet_metal', 'impact', 0.12, 1.0);
const sheetHard = measureExcite('sheet_metal', 'impact', 1.4, 1.0);

console.log('archetypes ear:', JSON.stringify({
    concreteRing: concreteHit.ringing.ringScore,
    steelRing: steelHit.ringing.ringScore,
    glassFracCentroid: glassFrac.centroidHz,
    concreteFracCentroid: concreteFrac.centroidHz,
    sheetSoftCentroid: sheetSoft.centroidHz,
    sheetHardCentroid: sheetHard.centroidHz,
}));

assert(concreteHit.ringing.ringScore < 0.42, 'concrete masonry impact must stay dry/non-ringing, ringScore=' + concreteHit.ringing.ringScore);
assert(steelHit.ringing.ringScore > 0.50, 'steel modal impact must ring cleanly, ringScore=' + steelHit.ringing.ringScore);
assert(glassFrac.centroidHz > 2200 && glassFrac.centroidHz > concreteFrac.centroidHz * 1.4,
    'glass fracture shard cascade must have high spectral centroid (' +
    glassFrac.centroidHz.toFixed(0) + ' vs concrete ' + concreteFrac.centroidHz.toFixed(0) + ')');
assert(sheetHard.centroidHz > sheetSoft.centroidHz * 1.12,
    'sheet_metal hard strike must fold/brighten vs soft (' +
    sheetHard.centroidHz.toFixed(0) + ' vs ' + sheetSoft.centroidHz.toFixed(0) + ')');

// A moving stone is heard stopping: dropped as 14 kg and 1.2 kg spheres, it stays near
// bro.ear.reference's physical drops in shape (the summed severity of bro.ear.check's
// findings, which weighs levels against the event's own: 46 and 99 without the stop,
// 27 and 29-38 with it), nearer than the same stone heard as a static body (mass 0, no
// stop). Its level is checked below.
function stoneDrop(size, mass, material = 'stone') {
    bro.audio.startCapture();
    const em = bro.audio.createEmitter({ material, size, mass, shape: 'sphere', position: [0, 1.5, 0] });
    em.excite('impact', 1.0, { simTime: 0.05 });
    const cap = bro.audio.stopCapture();
    em.destroy();
    const raw = bro.audio.renderReplay(cap, { duration: 1.0, sampleRate: 48000 });
    const samples = new Float32Array(raw.samples.length + 480); // the reference's silence before its hit
    samples.set(raw.samples, 480);
    return { samples, sampleRate: 48000, channels: 1 };
}
const severity = (chk) => chk.findings.reduce((s, f) => s + Math.abs(f.severity), 0);
for (const [size, mass, height, limit] of [[0.68, 14, 2.11, 36], [0.16, 1.2, 1.0, 45]]) {
    const ref = bro.ear.reference({ material: 'stone', floor: 'concrete', radius: size / 2, mass, dropHeight: height,
        maxImpacts: 1, duration: 1.0 });
    const chk = bro.ear.check(stoneDrop(size, mass), ref);
    const total = severity(chk);
    const asStatic = severity(bro.ear.check(stoneDrop(size, 0), ref));
    console.log('stone drop ' + size + ' m, ' + mass + ' kg: check severity ' + total.toFixed(1) +
        ' (as a static body ' + asStatic.toFixed(1) + ')');
    assert(total < limit, size + ' m stone drop must stay near the physical reference (severity ' + total.toFixed(1) +
        ' >= ' + limit + '):\n' + chk.text);
    assert(asStatic > total + 10, size + ' m stone drop must be nearer the reference moving than static (' +
        total.toFixed(1) + ' vs ' + asStatic.toFixed(1) + ')');
}

// Solid steel, glass and oak spheres stop too (summed severity of 0.2 and 0.6 m drops,
// without the stop / with it: steel 235 / 75, glass 217 / 53, wood 156 / 80).
for (const [material, refMaterial, limit] of [['steel', 'steel', 100], ['glass', 'glass', 75], ['wood', 'oak', 105]]) {
    let total = 0, asStatic = 0;
    for (const [r, h] of [[0.1, 1.0], [0.3, 1.5]]) {
        const ref = bro.ear.reference({ material: refMaterial, floor: 'concrete', radius: r, dropHeight: h, maxImpacts: 1, duration: 1.0 });
        total += severity(bro.ear.check(stoneDrop(2 * r, ref.massUsed, material), ref));
        asStatic += severity(bro.ear.check(stoneDrop(2 * r, 0, material), ref));
    }
    console.log(material + ' sphere drops: check severity ' + total.toFixed(1) + ' (as static bodies ' + asStatic.toFixed(1) + ')');
    assert(total < limit && asStatic > total + 30, material + ' sphere drops must stay near the physical reference (' +
        total.toFixed(1) + ', static ' + asStatic.toFixed(1) + ')');
}

// A body heard stopping is levelled to its static voice (the make-up measured over sizes
// and masses from the material's first stop): never peaking more than 3 dB over it, nor falling far
// under it in loudness. Unlevelled, a moving compact body hit 25-80 dB under (peak).
// (Steel and glass stops, peakier than their ringing, sit up to 14 dB under in LUFS
// at the static peak.)
function boxHit(material, size, mass) {
    bro.audio.startCapture();
    const em = bro.audio.createEmitter({ material, size, mass, shape: 'box', position: [0, 1.5, 0] });
    em.excite('impact', 1.0, { simTime: 0.05 });
    const cap = bro.audio.stopCapture();
    em.destroy();
    const c = bro.audio.renderReplay(cap, { duration: 1.0, sampleRate: 48000 });
    let pk = 0;
    for (const s of c.samples) pk = Math.max(pk, Math.abs(s));
    const m = bro.ear.measure(c);
    return { lufs: m.loudness == null ? -99 : m.loudness, peak: 20 * Math.log10(pk + 1e-12) };
}
for (const [material, density] of [['stone', 2650], ['concrete', 2400], ['steel', 7850], ['glass', 2500], ['wood', 700]]) {
    for (const size of [0.1, 1.0]) {
        const st = boxHit(material, size, 0);
        for (const factor of [0.03, 1]) {
            const mv = boxHit(material, size, factor * density * size * size * size);
            const dL = mv.lufs - st.lufs, dP = mv.peak - st.peak;
            assert(dP < 3 && dP > -9 && dL > -17, material + ' ' + size + ' m box at ' + factor + 'x solid mass must sound ' +
                'about as loud moving as static (dLUFS ' + dL.toFixed(1) + ', dPeak ' + dP.toFixed(1) + ')');
        }
    }
}

// 8. Multi-event explicit-simTime continuous slide & splintering wood fracture after clock advance
{
    bro.audio.startCapture();
    const em = bro.audio.createEmitter({ material: 'wood', size: 0.5, mass: 3.0, shape: 'box', position: [0, 1.5, 0] });
    em.excite('slide', 0.9, { simTime: 0.03 });
    em.excite('slide', 1.1, { simTime: 0.30 });
    em.excite('slide', 0.0, { simTime: 0.65 });
    const capSlide = bro.audio.stopCapture();
    em.destroy();
    const clipSlide = bro.audio.renderReplay(capSlide, { duration: 0.85, sampleRate: 48000 });
    const mSlide = bro.ear.measure(clipSlide);
    assert(mSlide.rmsDb > -65 && mSlide.centroidHz > 400 && mSlide.tonality > 0.05 && mSlide.tonality < 0.80,
        'explicit-simTime wood slide must render audible resonant friction (rms=' + mSlide.rmsDb +
        ', centroid=' + mSlide.centroidHz + ', tonality=' + mSlide.tonality + ')');

    const mWoodFrac = measureExcite('wood', 'fracture', 1.0, 0.6);
    assert(mWoodFrac.tonality > 0.04 && mWoodFrac.tonality < 0.65,
        'wood fracture must combine splinter modal snaps with broadband crackle, tonality=' + mWoodFrac.tonality);
}

// 9. Film-quality cached 3D continuum/FEM pairwise interactions, rubber bounce & 3D rod/box accuracy
{
    function pairHit(bodyMat, shape, size, mass, strikerMaterial) {
        bro.audio.startCapture();
        const em = bro.audio.createEmitter({ material: bodyMat, shape, size, mass, position: [0, 1.5, 0] });
        em.excite('impact', 1.0, { simTime: 0.02, strikerMaterial, speed: 2.8 });
        const cap = bro.audio.stopCapture();
        em.destroy();
        return bro.audio.renderReplay(cap, { duration: 1.0, sampleRate: 48000, quality: 'film' });
    }

    const mSteelOnSteel = bro.ear.measure(pairHit('steel', 'sphere', 0.14, 5.8, 'steel'));
    const mSteelOnWood  = bro.ear.measure(pairHit('steel', 'sphere', 0.14, 5.8, 'wood'));
    const mOakOnStone   = bro.ear.measure(pairHit('wood',  'rod',    0.48, 2.2, 'stone'));
    const mOakOnEarth   = bro.ear.measure(pairHit('wood',  'rod',    0.48, 2.2, 'earth'));
    console.log('pairwise film centroids:', JSON.stringify({
        steelOnSteel: mSteelOnSteel.centroidHz,
        steelOnWood: mSteelOnWood.centroidHz,
        oakOnStone: mOakOnStone.centroidHz,
        oakOnEarth: mOakOnEarth.centroidHz,
    }));
    assert(mSteelOnSteel.centroidHz > 1400 && mSteelOnSteel.centroidHz > mSteelOnWood.centroidHz * 2.0,
        'steel ball on steel must ring much brighter than steel ball on wood (' +
        mSteelOnSteel.centroidHz + ' vs ' + mSteelOnWood.centroidHz + ')');
    assert(mOakOnStone.centroidHz > mOakOnEarth.centroidHz * 1.6,
        'oak beam on stone must be brighter than oak beam on earth (' +
        mOakOnStone.centroidHz + ' vs ' + mOakOnEarth.centroidHz + ')');

    // Rubber sphere continuum reference accuracy
    const refRubber = bro.ear.reference({ material: 'rubber', floor: 'concrete', radius: 0.10, dropHeight: 1.0,
        maxImpacts: 1, maxModes: 48, duration: 1.0 });
    const sevRubber = severity(bro.ear.check(stoneDrop(0.20, refRubber.massUsed, 'rubber'), refRubber));
    console.log('rubber sphere drop severity:', sevRubber.toFixed(1));
    assert(sevRubber < 22, 'rubber sphere drop must match continuum reference (<22), got ' + sevRubber);

    // 3D FEM rectangular solid & slender rod accuracy
    const refWoodBox = bro.ear.reference({ shape: 'box', material: 'oak', floor: 'concrete',
        size: [0.35, 0.18, 0.06], dropHeight: 0.6, rotationDeg: [12, 7, 0], maxImpacts: 1, maxModes: 32, duration: 1.0 });
    bro.audio.startCapture();
    const emBox = bro.audio.createEmitter({ material: 'wood', shape: 'box', size: 0.35, mass: refWoodBox.massUsed, position: [0, 1.5, 0] });
    emBox.excite('impact', 1.0, { simTime: 0.02 });
    const capBox = bro.audio.stopCapture();
    emBox.destroy();
    const sevWoodBox = severity(bro.ear.check(bro.audio.renderReplay(capBox, { duration: 1.0, sampleRate: 48000 }), refWoodBox));
    console.log('wood box 3D FEM check severity:', sevWoodBox.toFixed(1));
    assert(sevWoodBox < 20, 'wood box drop must match 3D FEM reference (<20), got ' + sevWoodBox);
}

console.log('PASS: test_physical_materials');
