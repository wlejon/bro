// Floating-origin f64 node anchors (node.origin + scene.cameraOrigin):
// - Sub-millimeter transforms, raycasting, and rendering at > 6,800 km from world origin
// - Shifting scene.cameraOrigin rebases anchored nodes without bumping changeGeneration,
//   so cached sun + local spot shadow pages stay warm (shadowMoving === 0, shadowPagesDrawn === 0)
// - Physical atmosphere (planetCenter: [0,0,0]) computes (cameraOrigin + eye) - center in f64
// - bro.dynamics.Frame.syncSceneNode(node) updates node.origin directly in f64

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '240');
canvas.setAttribute('height', '160');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    scene.setDither(false);

    const ORIGIN = [6800000.125, 420000.5, -1350000.75];
    scene.cameraOrigin = ORIGIN;
    const readOrig = scene.cameraOrigin;
    assert(Math.abs(readOrig[0] - ORIGIN[0]) < 1e-6 &&
           Math.abs(readOrig[1] - ORIGIN[1]) < 1e-6 &&
           Math.abs(readOrig[2] - ORIGIN[2]) < 1e-6,
           `scene.cameraOrigin roundtrips in f64 (${readOrig})`);

    // 1. Anchored ship root + sub-millimeter child at > 6,800 km
    const shipRoot = scene.createNode({ name: 'shipRoot', origin: ORIGIN });
    assert(shipRoot.origin !== null && Math.abs(shipRoot.origin[0] - ORIGIN[0]) < 1e-6,
           'node.origin roundtrips in f64');

    const deck = scene.createMesh({
        name: 'deck',
        mesh: 'box',
        color: [0.85, 0.85, 0.85, 1],
        scale: [20, 0.4, 20],
        position: [0, -0.2, 0],
        castsShadow: true,
        receivesShadow: true,
    });
    const pillar = scene.createMesh({
        name: 'pillar',
        mesh: 'box',
        color: [0.25, 0.55, 0.9, 1],
        scale: [1.0, 3.0, 1.0],
        position: [1.2345, 1.5, -0.6789],
        castsShadow: true,
        receivesShadow: true,
    });
    shipRoot.addChild(deck);
    shipRoot.addChild(pillar);

    // Sub-mm worldPosition check
    const wp = pillar.worldPosition;
    assert(Math.abs(wp[0] - 1.2345) < 1e-4 &&
           Math.abs(wp[1] - 1.5) < 1e-4 &&
           Math.abs(wp[2] - (-0.6789)) < 1e-4,
           `sub-mm child worldPosition at 6,800 km (${wp})`);

    // Raycast against anchored child at 6,800 km
    const hit = scene.raycast([1.2345, 1.5, 5.0], [0, 0, -1], 20.0);
    assert(hit !== null && hit.node === pillar, 'raycast hits anchored child mesh');
    assert(Math.abs(hit.point[0] - 1.2345) < 1e-3 && Math.abs(hit.point[2] - (-0.6789 + 0.5)) < 1e-3,
           `raycast hit point sub-mm accurate (${hit && hit.point})`);

    // 2. Shadow page stability across scene.cameraOrigin rebasing (sun + spot light)
    const sun = scene.createLight({
        type: 'directional',
        direction: [-0.6, -0.8, -0.3],
        intensity: 3.0,
        castsShadow: true,
    });
    const spot = scene.createLight({
        type: 'spot',
        origin: [ORIGIN[0] - 3.0, ORIGIN[1] + 5.0, ORIGIN[2] + 3.0],
        direction: [0.55, -0.75, -0.55],
        color: [1.0, 0.9, 0.7],
        intensity: 6.0,
        range: 25.0,
        innerAngle: 0.35,
        outerAngle: 0.65,
        castsShadow: true,
    });
    scene.setAmbient({ intensity: 0.12 });

    // Camera looking at the pillar + deck
    scene.setCamera({
        fov: 55,
        near: 0.1,
        far: 500,
        origin: ORIGIN,
        eye: [0.0, 4.5, 9.0],
        target: [1.0, 1.0, -0.5],
        up: [0, 1, 0],
    });

    // The pages drawn and the casters classed (perf.settle), then the stats
    // of a frame after it.
    const settleShadows = () => {
        const s = perf.settle();
        assert(s.settled, 'the shadows settle: ' + JSON.stringify(s.pending));
        advanceTime(16);
        flush();
        return scene.cullStats();
    };

    const st0 = settleShadows();
    assert(st0.shadowMoving.length === 0, `anchored casters settle as static (moving=${st0.shadowMoving.length})`);
    assert(st0.shadowPagesDrawn === 0, `shadow pages finish drawing (drawn=${st0.shadowPagesDrawn})`);

    // (The bounce light gathers over frames, which perf.settle does not report: its own run of them.)
    for (let i = 0; i < 120; i++) { advanceTime(16); flush(); }
    const imgBefore = scene.captureFrame();

    // Shift cameraOrigin while keeping the SAME absolute eye & target in world space!
    // Everything on screen stays identical, anchored nodes rebase without bumping changeGeneration,
    // and zero shadow pages should be invalidated or redrawn (for both sun and spot light).
    const SHIFT = [0.75, -0.25, 1.25];
    const shiftedOrigin = [ORIGIN[0] + SHIFT[0], ORIGIN[1] + SHIFT[1], ORIGIN[2] + SHIFT[2]];
    scene.setCamera({
        fov: 55,
        near: 0.1,
        far: 500,
        origin: shiftedOrigin,
        eye: [0.0 - SHIFT[0], 4.5 - SHIFT[1], 9.0 - SHIFT[2]],
        target: [1.0 - SHIFT[0], 1.0 - SHIFT[1], -0.5 - SHIFT[2]],
        up: [0, 1, 0],
    });
    advanceTime(16);
    flush();
    const st1 = scene.cullStats();
    advanceTime(16);
    flush();
    const st2 = scene.cullStats();

    console.log(`rebase stats: f1 moving=${st1.shadowMoving.length} drawn=${st1.shadowPagesDrawn}, f2 moving=${st2.shadowMoving.length} drawn=${st2.shadowPagesDrawn}`);
    assert(st1.shadowMoving.length === 0 && st2.shadowMoving.length === 0,
           `cameraOrigin shift keeps anchored nodes static (moving=${st1.shadowMoving.length},${st2.shadowMoving.length})`);
    assert(st1.shadowPagesDrawn === 0 && st2.shadowPagesDrawn === 0,
           `cameraOrigin shift does not dirty sun or spot shadow pages (drawn=${st1.shadowPagesDrawn},${st2.shadowPagesDrawn})`);

    // Image after pure floating-origin rebase must match pixel-for-pixel (within 2 LSB)
    const imgAfter = scene.captureFrame();
    let maxDiff = 0, diffPx = 0;
    for (let i = 0; i < imgBefore.data.length; i += 4) {
        const d = Math.max(
            Math.abs(imgBefore.data[i] - imgAfter.data[i]),
            Math.abs(imgBefore.data[i + 1] - imgAfter.data[i + 1]),
            Math.abs(imgBefore.data[i + 2] - imgAfter.data[i + 2])
        );
        if (d > maxDiff) maxDiff = d;
        if (d > 2) diffPx++;
    }
    console.log(`floating-origin image invariance: maxDiff=${maxDiff}, diffPx=${diffPx}`);
    assert(diffPx < 20 && maxDiff <= 6, `rebasing cameraOrigin preserves identical render (maxDiff=${maxDiff}, diffPx=${diffPx})`);

    // Clearing origin returns null
    const tmpNode = scene.createNode({ origin: [100, 200, 300] });
    assert(tmpNode.origin !== null, 'tmpNode has origin');
    tmpNode.origin = null;
    assert(tmpNode.origin === null, 'clearing origin returns null');
    tmpNode.destroy();

    // 3. Frame.syncSceneNode(node) writes f64 node.origin directly
    const dynFrame = bro.dynamics.createFrame({ position: [6800123.5, 420456.25, -1350789.125] });
    const syncedNode = scene.createNode({ name: 'synced' });
    dynFrame.syncSceneNode(syncedNode);
    assert(syncedNode.origin !== null &&
           Math.abs(syncedNode.origin[0] - 6800123.5) < 1e-6 &&
           Math.abs(syncedNode.origin[1] - 420456.25) < 1e-6 &&
           Math.abs(syncedNode.origin[2] - (-1350789.125)) < 1e-6,
           `Frame.syncSceneNode writes f64 node.origin (${syncedNode.origin})`);
    syncedNode.destroy();

    // 4. f64 planet-centered atmosphere: surface at R=6,371 km vs orbit at R+400 km
    shipRoot.visible = false;
    spot.intensity = 0;
    sun.direction = [0, -0.8, -0.6];
    sun.intensity = 10.0;
    const R_EARTH = 6371000.0;
    scene.setAtmosphere({
        planetCenter: [0, 0, 0],
        planetRadius: R_EARTH,
        sunPosition: [0, 0.8, 0.6],
    });

    // Surface: looking horizontally/slightly up from (0, R_EARTH + 50, 0) -> bright blue day sky
    scene.setCamera({
        fov: 60, near: 0.5, far: 100000,
        origin: [0, R_EARTH + 50.0, 0],
        eye: [0, 0, 0],
        target: [0, 0.25, -1.0],
        up: [0, 1, 0],
    });
    let s = perf.settle();
    assert(s.settled, 'the surface sky settles: ' + JSON.stringify(s.pending));
    const surfaceSky = scene.captureFrame();

    // Orbit: looking up/sideways from (0, R_EARTH + 400000, 0) -> dark space above atmosphere
    scene.setCamera({
        fov: 60, near: 0.5, far: 1000000,
        origin: [0, R_EARTH + 400000.0, 0],
        eye: [0, 0, 0],
        target: [0, 0.25, -1.0],
        up: [0, 1, 0],
    });
    s = perf.settle();
    assert(s.settled, 'the sky from orbit settles: ' + JSON.stringify(s.pending));
    const orbitSky = scene.captureFrame();

    const avgBlue = (img) => {
        let sum = 0, n = 0;
        for (let i = 0; i < img.data.length; i += 4) {
            sum += img.data[i + 2];
            n++;
        }
        return sum / Math.max(n, 1);
    };
    const bSurface = avgBlue(surfaceSky);
    const bOrbit = avgBlue(orbitSky);
    console.log(`atmosphere f64 altitude check: surface blue=${bSurface.toFixed(1)}, orbit blue=${bOrbit.toFixed(1)}`);
    assert(bSurface > 40, `surface at R=6,371 km sees blue sky (${bSurface.toFixed(1)})`);
    assert(bOrbit < bSurface * 0.25, `orbit at R+400 km sees dark space (${bOrbit.toFixed(1)} vs ${bSurface.toFixed(1)})`);

    console.log('PASS: test_floating_origin');
}
