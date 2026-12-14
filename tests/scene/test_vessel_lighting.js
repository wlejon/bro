// Vessel lighting & 6-DOF interiors:
// 1. Frame-anchored voxel GI (scene.setBounce({ intensity, voxel, frame })) stays warm
//    and bounces red light onto an adjacent white wall while the vessel moves at 7,800 m/s
//    (125 m/frame) and rotates in 6-DOF (yaw + roll).
// 2. InteriorVolumeNode shapes ('box', 'cylinder', 'ellipsoid'), nested priority breach,
//    6-DOF localUp deck-hemisphere shading on an inverted deck, and > 120 spatially culled
//    volumes exceeding the legacy 64-volume cap.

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
    scene.setAmbient({ color: [0.05, 0.05, 0.05] });

    // ------------------------------------------------------------------
    // 1. 6-DOF Frame-Anchored Voxel GI at 7,800 m/s orbital velocity
    // ------------------------------------------------------------------
    const BASE_ORIG = [6800000.0, 400000.0, 0.0];
    scene.cameraOrigin = BASE_ORIG;

    const ship = scene.createNode({ name: 'orbitalShip', origin: BASE_ORIG });
    const floor = scene.createMesh({ mesh: 'box', color: [0.85, 0.85, 0.85, 1], scale: [12, 0.2, 12], position: [0, -0.1, 0] });
    const redWall = scene.createMesh({ mesh: 'box', color: [0.95, 0.08, 0.05, 1], emissive: 0.6, scale: [0.2, 4, 6], position: [-2.8, 2, 0] });
    const whiteWall = scene.createMesh({ mesh: 'box', color: [0.9, 0.9, 0.9, 1], scale: [6, 4, 0.2], position: [0, 2, -2.8] });
    const roof = scene.createMesh({ mesh: 'box', color: [0.5, 0.5, 0.5, 1], scale: [12, 0.2, 12], position: [0, 4.1, 0] });
    const roomCam = scene.createCamera({ name: 'bridgeCam', fov: 55, near: 0.1, far: 200, position: [2.2, 2.0, 4.5], target: [-0.2, 1.8, -2.5], up: [0, 1, 0] });
    ship.addChild(floor);
    ship.addChild(redWall);
    ship.addChild(whiteWall);
    ship.addChild(roof);
    ship.addChild(roomCam);
    scene.setActiveCamera(roomCam);

    // Reference dim directional light so the white wall is visible even with bounce off
    const sun = scene.createLight({ type: 'directional', direction: [-0.2, -0.8, -0.5], intensity: 0.4, castShadow: false });
    const roomLamp = scene.createLight({ type: 'point', position: [1.5, 3.0, 1.0], color: [1, 1, 1], intensity: 0.8, range: 14, castShadow: false });
    ship.addChild(roomLamp);

    const stepOrbit = (frameIdx) => {
        const x = BASE_ORIG[0] + frameIdx * 125.0; // ~7,500 m/s at 60 Hz
        const y = BASE_ORIG[1] + Math.sin(frameIdx * 0.05) * 40.0;
        const z = BASE_ORIG[2] + frameIdx * 35.0;
        ship.origin = [x, y, z];
        ship.rotation = [frameIdx * 0.03, frameIdx * 0.05, frameIdx * 0.04]; // continuous 6-DOF tumble
        scene.cameraOrigin = [x, y, z];
        advanceTime(16);
        flush();
    };

    scene.setBounce(false);
    assert(scene.bounceFrame === null, 'setBounce(false) clears bounceFrame');
    for (let i = 0; i < 15; i++) stepOrbit(i);
    const imgNoBounce = scene.captureFrame();

    scene.setBounce({ intensity: 1.0, voxel: 0.4, frame: ship });
    assert(scene.bounceFrame === ship, 'scene.bounceFrame returns anchored ship node');
    for (let i = 15; i < 65; i++) stepOrbit(i);
    const imgAnchoredBounce = scene.captureFrame();

    let greyPx = 0, reddenedPx = 0, brokenPx = 0;
    for (let i = 0; i < imgNoBounce.data.length; i += 4) {
        const r0 = imgNoBounce.data[i], g0 = imgNoBounce.data[i + 1];
        const r1 = imgAnchoredBounce.data[i], g1 = imgAnchoredBounce.data[i + 1];
        if (r0 > 6 && Math.abs(r0 - g0) <= 5) {
            greyPx++;
            if ((r1 - g1) - (r0 - g0) >= 6) reddenedPx++;
        }
        if ((r1 === 0 && r0 > 40) || (r1 === 255 && r0 < 200)) brokenPx++;
    }
    console.log(`6-DOF orbital bounce: grey=${greyPx}, reddened=${reddenedPx}, broken=${brokenPx}`);
    assert(greyPx > 1500, `white surfaces visible in moving 6-DOF cabin (${greyPx} px)`);
    assert(reddenedPx > greyPx * 0.08, `frame-anchored GI bounces red light at 7,800 m/s + tumble (${reddenedPx}/${greyPx})`);
    assert(brokenPx === 0, `no NaN/broken pixels in 6-DOF bounce (${brokenPx})`);

    // Clean up part 1
    scene.setBounce(false);
    scene.setActiveCamera(null);
    ship.destroy();

    // ------------------------------------------------------------------
    // 2. InteriorVolumeNode: cylinder/ellipsoid shapes, nested breach,
    //    localUp on an inverted 180-deg deck, and > 120 active volumes
    // ------------------------------------------------------------------
    scene.cameraOrigin = [0, 0, 0];
    const settled = (what) => {
        const s = perf.settle();
        assert(s.settled, `${what} settles: ${JSON.stringify(s.pending)}`);
    };
    scene.setAmbient({ color: [0.55, 0.55, 0.55] });
    sun.direction = [0, -1, 0];
    sun.intensity = 1.5;

    const avgLumaAt = (img, cx, cy, half = 3) => {
        let sum = 0, n = 0;
        for (let y = cy - half; y <= cy + half; y++) {
            for (let x = cx - half; x <= cx + half; x++) {
                const idx = (y * img.width + x) * 4;
                sum += 0.2126 * img.data[idx] + 0.7152 * img.data[idx + 1] + 0.0722 * img.data[idx + 2];
                n++;
            }
        }
        return sum / Math.max(n, 1);
    };

    // Cylinder shape check: unit box corner (4.5, 0, 4.5) is outside a 10x10x10 cylinder
    // (radius = 5, corner dist = sqrt(4.5^2 + 4.5^2) = 6.36 > 5), while center (0, 0, 0) is inside!
    const cyl = scene.createInteriorVolume({
        name: 'cylVol',
        shape: 'cylinder',
        position: [0, 0, 0],
        scale: [10, 10, 10],
        skyVisibility: 0.0,
        sunVisibility: 0.0,
        ambientIntensity: 0.0,
        blendDistance: 0.0,
    });
    assert(cyl.shape === 'cylinder', `cylinder shape roundtrips (${cyl.shape})`);

    const slab = scene.createMesh({ mesh: 'box', color: [0.85, 0.85, 0.85, 1], scale: [12, 0.2, 12], position: [0, -0.1, 0] });
    scene.setCamera({ fov: 60, near: 0.1, far: 100, eye: [0, 13, 0.01], target: [0, 0, 0], up: [0, 0, -1] });
    settled('the cylinder');
    const cylImg = scene.captureFrame();
    const cylCenter = avgLumaAt(cylImg, 120, 80, 4);
    // Corner at ~4.5m in X,Z projects near (120 + 50, 80 + 50)
    const cylCorner = avgLumaAt(cylImg, 172, 132, 3);
    console.log(`cylinder enclosure: center=${cylCenter.toFixed(1)}, corner=${cylCorner.toFixed(1)}`);
    assert(cylCenter < 12, `cylinder center is dark inside enclosure (${cylCenter.toFixed(1)})`);
    assert(cylCorner > 80, `cylinder box-corner outside radius stays sunlit (${cylCorner.toFixed(1)})`);

    // Nested higher-priority breach inside cylinder restores daylight at center
    const breach = scene.createInteriorVolume({
        name: 'breach',
        shape: 'ellipsoid',
        position: [0, 0, 0],
        scale: [3, 6, 3],
        priority: 10,
        skyVisibility: 1.0,
        sunVisibility: 1.0,
        blendDistance: 0.0,
    });
    assert(breach.shape === 'ellipsoid', `ellipsoid shape roundtrips (${breach.shape})`);
    settled('the breach');
    const breachImg = scene.captureFrame();
    const breachCenter = avgLumaAt(breachImg, 120, 80, 3);
    console.log(`ellipsoid breach center=${breachCenter.toFixed(1)}`);
    assert(breachCenter > 80, `higher-priority ellipsoid breach restores sun+sky at center (${breachCenter.toFixed(1)})`);

    cyl.destroy();
    breach.destroy();
    slab.destroy();

    // localUp check on an inverted (180-deg rolled) ship deck:
    // Surface A faces world -Y (= deck localUp -> should get 1.35x fill)
    // Surface B faces world +Y (= deck -localUp -> should get 0.65x fill)
    sun.intensity = 0;
    scene.setAmbient({ color: [0, 0, 0] });
    const invDeck = scene.createNode({ name: 'invDeck', rotation: [0, 0, Math.PI] });
    const invVol = scene.createInteriorVolume({
        name: 'invVol',
        position: [0, 0, 0],
        scale: [20, 20, 20],
        skyVisibility: 0.0,
        sunVisibility: 0.0,
        ambientColor: [1, 1, 1],
        ambientIntensity: 0.5,
        blendDistance: 0.0,
        localUp: [0, 1, 0],
    });
    assert(Math.abs(invVol.localUp[1] - 1.0) < 1e-5, 'localUp getter returns [0,1,0]');
    invDeck.addChild(invVol);

    // Two opposing faces inside the inverted volume viewed from the side/front:
    // Left box top face has world normal (0, +1, 0) -> dot(n, worldUp=(0,-1,0)) = -1 -> 0.65x
    // Right box bottom face has world normal (0, -1, 0) -> dot(n, worldUp=(0,-1,0)) = +1 -> 1.35x
    const boxDown = scene.createMesh({ mesh: 'box', color: [1, 1, 1, 1], scale: [3, 0.2, 3], position: [-2.2, 2.5, 0] });
    const boxUp = scene.createMesh({ mesh: 'box', color: [1, 1, 1, 1], scale: [3, 0.2, 3], position: [2.2, -2.5, 0] });
    scene.setCamera({ fov: 60, near: 0.1, far: 100, eye: [0, 0, 7.5], target: [0, 0, 0], up: [0, 1, 0] });
    settled('the inverted deck');
    const invImg = scene.captureFrame();
    // Left-top surface (world normal -Y, deck-up) is in upper-left quadrant; right-bottom (world normal +Y, deck-down) in lower-right
    const deckUpLuma = avgLumaAt(invImg, 78, 42, 4);
    const deckDownLuma = avgLumaAt(invImg, 162, 118, 4);
    console.log(`inverted deck localUp: deckUp(world -Y)=${deckUpLuma.toFixed(1)}, deckDown(world +Y)=${deckDownLuma.toFixed(1)}`);
    assert(deckUpLuma > deckDownLuma * 1.4, `inverted deck lights localUp face brighter than -localUp (${deckUpLuma.toFixed(1)} vs ${deckDownLuma.toFixed(1)})`);

    invDeck.destroy();
    boxDown.destroy();
    boxUp.destroy();

    // > 120 interior volumes check (exceeding old 64-volume limit) + frustum culling
    scene.setAmbient({ color: [0.6, 0.6, 0.6] });
    sun.intensity = 1.5;
    const vols = [];
    for (let i = 0; i < 140; i++) {
        const behind = i < 40;
        const pos = behind ? [0, 0, 30 + i * 2] : [(i - 90) * 0.5, 0, -10 - (i % 10)];
        vols.push(scene.createInteriorVolume({
            position: pos,
            scale: [1.5, 1.5, 1.5],
            skyVisibility: 0.0,
            sunVisibility: 0.0,
            ambientIntensity: 0.0,
            blendDistance: 0.0,
            priority: 1,
        }));
    }
    // Volume #141 at origin with lower priority 0 — would be dropped if cap were 64!
    const targetVol = scene.createInteriorVolume({
        position: [0, 0, -5],
        scale: [4, 4, 4],
        skyVisibility: 0.0,
        sunVisibility: 0.0,
        ambientIntensity: 0.0,
        blendDistance: 0.0,
        priority: 0,
    });
    const targetBox = scene.createMesh({ mesh: 'box', color: [1, 1, 1, 1], scale: [1.5, 1.5, 1.5], position: [0, 0, -5] });
    scene.setCamera({ fov: 60, near: 0.1, far: 100, eye: [0, 0, 0], target: [0, 0, -5], up: [0, 1, 0] });
    settled('the many volumes');
    const manyImg = scene.captureFrame();
    const manyCenter = avgLumaAt(manyImg, 120, 80, 4);
    console.log(`>120 interior volumes target luma=${manyCenter.toFixed(1)}`);
    assert(manyCenter < 15, `volume #141 past legacy 64-volume cap encloses target (${manyCenter.toFixed(1)})`);

    targetBox.destroy();
    targetVol.destroy();
    for (const v of vols) v.destroy();

    console.log('PASS: test_vessel_lighting');
}
