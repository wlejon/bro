// Hardware Ray-Query GI, Zero 4 cm Thin-Wall Leak, Behind-Camera RT Reflections,
// and <= 4-Frame Noon->Midnight Relighting (Pillar 1 acceptance test).
//
// Runs both with hardware VK_KHR_ray_query active (default) and with BRO_RAY_QUERY=0
// (Tier-0 fallback parity).

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '256');
canvas.setAttribute('height', '192');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    // Tier 0 too on a device without ray queries (MoltenVK): known after the first render.
    let isTier0 = (typeof bro !== 'undefined' && bro.env && typeof bro.env.get === 'function' &&
                     bro.env.get('BRO_RAY_QUERY') === '0') ||
                    (typeof process !== 'undefined' && process.env && process.env.BRO_RAY_QUERY === '0');

    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    scene.setAmbient({ color: [0, 0, 0], intensity: 0 });
    scene.setBounce({ intensity: 1 });
    scene.setShadowQuality({ contactShadows: 16 });

    const sun = scene.createLight({
        type: 'directional',
        direction: [0.6, -0.7, -0.35],
        color: [1, 0.96, 0.9],
        intensity: 10,
        castShadow: true,
    });

    // Camera inside a 4m x 3m x 4m room with 0.04m (4 cm) thin walls, looking at the sunlit exterior corner (+X, -Z).
    scene.setCamera({
        fov: 60, near: 0.05, far: 200,
        position: [-1.1, 1.25, 1.1],
        target: [1.6, 1.25, -1.6],
        up: [0, 1, 0],
    });

    const T = 0.04; // 4 cm thin walls
    const W = 4.0, H = 3.0, D = 4.0;
    const white = [0.85, 0.85, 0.85, 1];
    const mk = (opts) => scene.createMesh(Object.assign({ color: white, roughness: 0.85, metallic: 0, castsShadow: true }, opts));

    // Sealed 4 cm box room (overlap corners slightly by T so seams are watertight).
    mk({ mesh: Mesh.box(W + 2 * T, T, D + 2 * T), x: 0, y: -T * 0.5, z: 0 });           // floor
    mk({ mesh: Mesh.box(W + 2 * T, T, D + 2 * T), x: 0, y: H + T * 0.5, z: 0 });       // ceiling
    mk({ mesh: Mesh.box(T, H + 2 * T, D + 2 * T), x: -W * 0.5 - T * 0.5, y: H * 0.5, z: 0 }); // -X wall
    const eastWall = mk({ mesh: Mesh.box(T, H + 2 * T, D + 2 * T), x: W * 0.5 + T * 0.5, y: H * 0.5, z: 0 }); // +X wall
    mk({ mesh: Mesh.box(W + 2 * T, H + 2 * T, T), x: 0, y: H * 0.5, z: -D * 0.5 - T * 0.5 }); // -Z wall
    mk({ mesh: Mesh.box(W + 2 * T, H + 2 * T, T), x: 0, y: H * 0.5, z: D * 0.5 + T * 0.5 });  // +Z wall

    // Bright exterior sunlit ground & warm orange-red bounce wall outside +X (beyond the room's roof shadow).
    mk({ mesh: Mesh.box(40, 0.2, 40), x: 10, y: -0.25, z: 0, color: [0.9, 0.65, 0.35, 1] });
    mk({ mesh: Mesh.box(0.2, 6, 12), x: 5.5, y: 3.0, z: 0, color: [0.95, 0.45, 0.18, 1] });

    const settle = (n) => {
        let img = null;
        for (let i = 0; i < n; i++) {
            advanceTime(16);
            flush();
            img = scene.captureFrame();
        }
        return img;
    };

    const statsOf = (img, x0, y0, x1, y1) => {
        let sumR = 0, sumG = 0, sumB = 0, maxLum = 0, count = 0, nonFinite = 0;
        for (let y = y0; y < y1; y++) {
            for (let x = x0; x < x1; x++) {
                const i = (y * img.width + x) * 4;
                const r = img.data[i], g = img.data[i + 1], b = img.data[i + 2];
                if (Number.isNaN(r) || Number.isNaN(g) || Number.isNaN(b)) nonFinite++;
                const lum = (0.2126 * r + 0.7152 * g + 0.0722 * b) / 255.0;
                if (lum > maxLum) maxLum = lum;
                sumR += r; sumG += g; sumB += b; count++;
            }
        }
        const meanR = sumR / Math.max(count, 1);
        const meanG = sumG / Math.max(count, 1);
        const meanB = sumB / Math.max(count, 1);
        const meanLum = (0.2126 * meanR + 0.7152 * meanG + 0.0722 * meanB) / 255.0;
        return { meanR, meanG, meanB, meanLum, maxLum, nonFinite };
    };

    // ---------------------------------------------------------------------
    // Test 1: Sealed 4 cm thin-wall dark room under intensity-10 noon sun.
    // ---------------------------------------------------------------------
    const sealedImg = settle(32);
    isTier0 = isTier0 || !scene.rayQuery;
    const sealed = statsOf(sealedImg, 32, 32, 224, 160);
    console.log(`[Test 1] sealed 4cm room: meanLum=${sealed.meanLum.toFixed(5)} maxLum=${sealed.maxLum.toFixed(5)} (tier0=${isTier0})`);
    assert(sealed.nonFinite === 0, 'sealed room has no NaN pixels');
    if (!isTier0) {
        assert(sealed.maxLum < 0.005,
            `sealed 4cm thin-wall room must have zero light leak (maxLum=${sealed.maxLum.toFixed(5)})`);
    }

    // ---------------------------------------------------------------------
    // Test 2: Open +X wall -> sunlight + red/orange bounce floods interior.
    // ---------------------------------------------------------------------
    eastWall.visible = false;
    const openImg = settle(32);
    // Sample left/back interior region (in shadow of direct sun or lit by multi-bounce).
    const openAll = statsOf(openImg, 32, 32, 224, 160);
    console.log(`[Test 2] open doorway GI: meanLum=${openAll.meanLum.toFixed(4)} rgb=(${openAll.meanR.toFixed(1)},${openAll.meanG.toFixed(1)},${openAll.meanB.toFixed(1)})`);
    assert(openAll.meanLum > (isTier0 ? 0.01 : 0.03),
        `opening doorway must flood interior with indirect light (meanLum=${openAll.meanLum.toFixed(4)})`);
    if (!isTier0) {
        assert(openAll.meanR > openAll.meanB * 2.0,
            `open doorway GI must carry warm bounce tint (r=${openAll.meanR.toFixed(1)}, b=${openAll.meanB.toFixed(1)})`);
    }

    // ---------------------------------------------------------------------
    // Test 4 (before mirror): Noon -> Midnight jump drops indirect > 95% in <= 4 frames.
    // ---------------------------------------------------------------------
    sun.intensity = 0;
    const nightImg = settle(4);
    const night = statsOf(nightImg, 32, 32, 224, 160);
    const dropPct = 100.0 * (1.0 - night.meanLum / Math.max(openAll.meanLum, 1e-6));
    console.log(`[Test 4] noon->midnight after 4 frames: nightLum=${night.meanLum.toFixed(5)} drop=${dropPct.toFixed(2)}%`);
    if (!isTier0) {
        assert(night.meanLum < openAll.meanLum * 0.05,
            `noon->midnight must drop >95% within 4 frames (was=${openAll.meanLum.toFixed(4)}, now=${night.meanLum.toFixed(5)})`);
    }

    // ---------------------------------------------------------------------
    // Test 3: Off-screen behind-camera reflection in a floor-to-ceiling mirror.
    // ---------------------------------------------------------------------
    eastWall.visible = true;
    scene.setSSR({ enabled: true, intensity: 1.0 });
    scene.setCamera({
        fov: 60, near: 0.05, far: 200,
        position: [0, 1.3, 0.4],
        target: [0, 1.3, -1.8],
        up: [0, 1, 0],
    });
    // Floor-to-ceiling mirror at z = -1.7 in front of camera.
    scene.createMesh({
        mesh: Mesh.box(3.4, 2.6, 0.04),
        x: 0, y: 1.3, z: -1.7,
        color: [1, 1, 1, 1], metallic: 1.0, roughness: 0.03,
        castsShadow: false,
    });
    // Bright emissive red wall BEHIND the camera (z = +1.7, 100% off-screen!).
    const redBackWall = scene.createMesh({
        mesh: Mesh.box(3.6, 2.8, 0.08),
        x: 0, y: 1.3, z: 1.7,
        color: [1, 0.05, 0.05, 1], emissive: 2.5,
        castsShadow: false,
    });

    const mirrorImg = settle(8);
    const mirrorCenter = statsOf(mirrorImg, 96, 64, 160, 128);
    console.log(`[Test 3] off-screen behind-camera mirror: rgb=(${mirrorCenter.meanR.toFixed(1)},${mirrorCenter.meanG.toFixed(1)},${mirrorCenter.meanB.toFixed(1)})`);
    if (!isTier0) {
        assert(mirrorCenter.meanR > 80 && mirrorCenter.meanR > mirrorCenter.meanG * 3 && mirrorCenter.meanR > mirrorCenter.meanB * 3,
            `mirror must reflect off-screen red wall behind camera (rgb=${mirrorCenter.meanR.toFixed(1)},${mirrorCenter.meanG.toFixed(1)},${mirrorCenter.meanB.toFixed(1)})`);
    }

    // ---------------------------------------------------------------------
    // Test 5: Dynamic GPU-skinned mesh (rt_bake_skinned + dynamic BLAS)
    // posed behind the camera into the mirror's reflection cone.
    // ---------------------------------------------------------------------
    redBackWall.visible = false;
    const skinMesh = Mesh.box(2.4, 2.2, 0.12);
    const vn = skinMesh.vertexCount;
    const boneWeights = new Float32Array(vn * 4);
    for (let i = 0; i < vn; i++) boneWeights[i * 4] = 1;
    const skin = new bro.rigging.SkinData({
        boneWeights,
        boneIndices: new Uint32Array(vn * 4),
        boneCount: 1,
        inverseBindMatrices: new Float32Array([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]),
    });
    const skinnedWall = scene.createSkinnedMesh({
        mesh: skinMesh,
        skin,
        x: 0, y: 1.3, z: 1.5,
        color: [0.05, 1.0, 0.1, 1],
        emissive: 2.5,
        castsShadow: false,
    });
    // Start posed far off to +X = +20 via bone matrix, then move into the mirror via bone palette update!
    skinnedWall.setSkinningMatrices(new Float32Array([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 20, 0, 0, 1]));
    settle(3);
    skinnedWall.setSkinningMatrices(new Float32Array([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]));
    const skinImg = settle(6);
    const skinCenter = statsOf(skinImg, 96, 64, 160, 128);
    console.log(`[Test 5] behind-camera skinned mesh reflection: rgb=(${skinCenter.meanR.toFixed(1)},${skinCenter.meanG.toFixed(1)},${skinCenter.meanB.toFixed(1)})`);
    if (!isTier0) {
        assert(skinCenter.meanG > 60 && skinCenter.meanG > skinCenter.meanR * 2 && skinCenter.meanG > skinCenter.meanB * 2,
            `mirror must reflect posed behind-camera skinned mesh (rgb=${skinCenter.meanR.toFixed(1)},${skinCenter.meanG.toFixed(1)},${skinCenter.meanB.toFixed(1)})`);
    }

    console.log(`PASS test_scene_rt_gi_leaks (tier0=${isTier0})`);
}
