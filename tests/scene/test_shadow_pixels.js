// Shadows on the GPU path, read back as pixels: each light type darkens the
// ground where a caster blocks it, and the per-mesh and per-light switches
// (receivesShadow, castsShadow, shadowBias) and the global quality
// (setShadowQuality) change what is drawn.
//
// The lit/shadowed probes are mirror images about the caster, so both see
// the same light and differ only by the occluder.
// One 96x96 scene over one wide floor serves every case; each removes the
// casters and lights it made.

function patchBrightness(img, cx, cy, r) {
    let sum = 0, n = 0;
    for (let y = cy - r; y <= cy + r; y++) {
        for (let x = cx - r; x <= cx + r; x++) {
            if (x < 0 || y < 0 || x >= img.width || y >= img.height) continue;
            const i = (y * img.width + x) * 4;
            sum += (img.data[i] + img.data[i + 1] + img.data[i + 2]) / 3;
            n++;
        }
    }
    return n ? sum / n : 0;
}

function diffCount(a, b, tol) {
    let n = 0;
    for (let i = 0; i < a.data.length; i += 4) {
        if (Math.abs(a.data[i] - b.data[i]) > tol || Math.abs(a.data[i + 1] - b.data[i + 1]) > tol ||
            Math.abs(a.data[i + 2] - b.data[i + 2]) > tol) n++;
    }
    return n;
}

// Brightness of the ground at world (x, 0, z).
function ground(scn, img, x, z) {
    const p = scn.projectLocal(x, 0, z);
    assert(p && !p.behind, `ground point (${x}, ${z}) is on screen`);
    return patchBrightness(img, Math.round(p.x), Math.round(p.y), 1);
}

const SIZE = 96;
const cv = document.createElement('canvas');
cv.setAttribute('width', String(SIZE));
cv.setAttribute('height', String(SIZE));
document.body.appendChild(cv);
flush();
const scn = cv.getContext('scene');
const overview = () => scn.setCamera({ fov: 50, near: 0.1, far: 80, position: [0, 9, 9], target: [0, 0, 0] });
const drop = (...nodes) => { for (const n of nodes) scn.destroyNode(n); };
// Frames until the shadow pages asked for are drawn: they are drawn within a
// frame's GPU budget, so a loaded machine (CI's, four tests at once) takes
// more frames than a few.
const settle = () => {
    let frames = 0;
    assert(waitUntil(() => {
        if (frames < 4) return false;
        const st = scn.cullStats();
        return st.shadowPagesWanted === 0 && st.shadowPagesDrawn === 0;
    }, { step: () => { scn.captureFrame(); frames++; } }), `the shadow pages settle (${frames} frames)`);
};

if (!scn) {
    missingGpuContext('scene');
} else {
    scn.setToneMap({ mode: 'linear', gamma: 1.0 });
    scn.setAmbient([0.02, 0.02, 0.02]);
    // The shadow maps alone: the sun's contact shadows march a number of
    // pixels over the depth (castsShadow does not reach them), and at this
    // size their reach would cover the probes. test_contact_shadow.js has them.
    scn.setShadowQuality({ contactShadows: 0 });
    const floor = scn.createMesh({ mesh: 'plane', halfW: 60, halfD: 60, color: [0.8, 0.8, 0.8],
                                   roughness: 1, castsShadow: false });

    // ---- Directional: shadow, receivesShadow, castsShadow, shadowBias ------
    {
        overview();
        // A 2 m column; the sun falls at 45 degrees toward +x, so the shadow
        // runs from x = 0.3 to x = 2.3 along z = 0.
        const box = scn.createMesh({ mesh: 'box', halfW: 0.3, halfH: 1, halfD: 0.3, color: 'white', y: 1 });
        const sun = scn.createLight({ type: 'directional', direction: [1, -1, 0], intensity: 3 });
        sun.castsShadow = true;

        let f = scn.captureFrame();
        const lit = ground(scn, f, -1.4, 0);
        const shaded = ground(scn, f, 1.4, 0);
        assert(lit > 60, `the sunlit ground is bright (${lit.toFixed(1)})`);
        assert(shaded < lit * 0.35, `the column shadows the ground (${shaded.toFixed(1)} vs ${lit.toFixed(1)})`);

        floor.receivesShadow = false;
        f = scn.captureFrame();
        assert(ground(scn, f, 1.4, 0) > lit * 0.9, 'receivesShadow=false ignores the shadow');
        floor.receivesShadow = true;

        box.castsShadow = false;
        f = scn.captureFrame();
        assert(ground(scn, f, 1.4, 0) > lit * 0.9, `castsShadow=false casts nothing (${ground(scn, f, 1.4, 0).toFixed(1)} vs ${lit.toFixed(1)})`);
        box.castsShadow = true;

        // A constant bias past the whole depth range compares every
        // receiver in front of its caster.
        sun.shadowBias = 1.0;
        f = scn.captureFrame();
        assert(ground(scn, f, 1.4, 0) > lit * 0.9, 'a huge shadowBias removes the shadow');
        sun.shadowBias = 0;

        sun.castsShadow = false;
        f = scn.captureFrame();
        assert(ground(scn, f, 1.4, 0) > lit * 0.9, 'an unshadowed light lights everything');
        drop(box, sun);
    }

    // ---- Directional: a caster near its receiver, beside a node whose cull
    // margin says "anywhere" (a vertex hook placing its vertices) ----------
    // The margin is culling's: the sun's depth range follows the casters'
    // bounds without it, so a ball 2 cm off the ground still shadows it.
    // With the margin in the range, its precision spread over hundreds of
    // kilometres and the ball cast nothing.
    {
        scn.setCamera({ fov: 40, near: 0.05, far: 50, position: [0, 1.2, 1.2], target: [0, 0, 0] });
        // The sun at 45 degrees toward +x: the ball (centre 7 cm up) shadows x 0 to 0.14.
        const ball = scn.createMesh({ mesh: 'sphere', radius: 0.05, color: 'white', y: 0.07 });
        const sun = scn.createLight({ type: 'directional', direction: [1, -1, 0], intensity: 3 });
        sun.castsShadow = true;
        const far = scn.createMesh({ mesh: 'box', halfW: 0.1, halfH: 0.1, halfD: 0.1, color: 'white', x: -3, y: 0.1 });
        far.cullMargin = 1e5;
        // (The margin widens where shadows can fall, so the first frame's
        // pages are a coarse level's; the fine ones follow, as in a window.)
        settle();
        const f = scn.captureFrame();
        const lit = ground(scn, f, -0.3, 0.3);
        const shaded = ground(scn, f, 0.09, 0);
        assert(lit > 60, `the sunlit ground is bright (${lit.toFixed(1)})`);
        assert(shaded < lit * 0.4, `a ball 2 cm off the ground shadows it beside a node of margin 1e5 (${shaded.toFixed(1)} vs ${lit.toFixed(1)})`);
        drop(ball, sun, far);
    }

    // ---- Directional: a small ball standing on the ground shades it right up
    // to where they touch (no slit of light between them) -------------------
    {
        scn.setCamera({ fov: 10, near: 0.05, far: 50, position: [0, 0.3, 1], target: [0, 0, 0] });
        const ball = scn.createMesh({ mesh: 'sphere', radius: 0.05, color: 'white', y: 0.05 });
        const sun = scn.createLight({ type: 'directional', direction: [1, -1, 0], intensity: 3 });
        sun.castsShadow = true;
        settle();
        const f = scn.captureFrame();
        const lit = ground(scn, f, -0.06, 0.05);
        const under = ground(scn, f, 0.02, 0.025);
        assert(lit > 60, `the sunlit ground is bright (${lit.toFixed(1)})`);
        assert(under < lit * 0.4, `the ground is dark beside where the ball touches it (${under.toFixed(1)} vs ${lit.toFixed(1)})`);
        drop(ball, sun);
    }

    // ---- Spot: the cone, and a spot shadow ---------------------------------
    {
        overview();
        const spot = scn.createLight({ type: 'spot', position: [0, 6, 0], direction: [0, -1, 0],
                                       range: 20, intensity: 60, innerAngle: 0.45, outerAngle: 0.55 });
        let f = scn.captureFrame();
        const inside = ground(scn, f, 1.0, 0);
        const outside = ground(scn, f, 5.0, 0);
        assert(inside > 50, `inside the cone is lit (${inside.toFixed(1)})`);
        assert(outside < inside * 0.1, `outside the cone is dark (${outside.toFixed(1)} vs ${inside.toFixed(1)})`);

        // A block at x = 1, 2 m below the light, throws its shadow to x = 1.33
        // on the ground; x = -1.33 is the same distance into the cone.
        const block = scn.createMesh({ mesh: 'box', halfW: 0.25, halfH: 0.25, halfD: 0.25, color: 'white', x: 1, y: 1.5 });
        spot.castsShadow = true;
        f = scn.captureFrame();
        const litSide = ground(scn, f, -1.33, 0);
        const shadowSide = ground(scn, f, 1.33, 0);
        assert(shadowSide < litSide * 0.35,
            `the spot shadow darkens the ground (${shadowSide.toFixed(1)} vs ${litSide.toFixed(1)})`);
        drop(spot, block);
    }

    // ---- Point: a cube-face shadow on each side ----------------------------
    {
        const lamp = scn.createLight({ type: 'point', position: [0, 4, 0], range: 30, intensity: 40 });
        lamp.castsShadow = true;
        // Two blockers on different cube faces (+x and -z); shadows at 2.4 m.
        const bx = scn.createMesh({ mesh: 'box', halfW: 0.25, halfH: 0.25, halfD: 0.25, color: 'white', x: 1.5, y: 1.5 });
        const bz = scn.createMesh({ mesh: 'box', halfW: 0.25, halfH: 0.25, halfD: 0.25, color: 'white', z: -1.5, y: 1.5 });
        const f = scn.captureFrame();
        const litX = ground(scn, f, -2.4, 0), shadowX = ground(scn, f, 2.4, 0);
        const shadowZ = ground(scn, f, 0, -2.4);
        assert(litX > 40, `the lamp lights the ground (${litX.toFixed(1)})`);
        assert(shadowX < litX * 0.35, `+x face shadow (${shadowX.toFixed(1)} vs ${litX.toFixed(1)})`);
        assert(shadowZ < litX * 0.35, `-z face shadow (${shadowZ.toFixed(1)} vs ${litX.toFixed(1)})`);
        drop(lamp, bx, bz);
    }

    // ---- Levels: a near and a far caster each shadow their own spot -------
    // (the sun's clipmap: the far one at a coarser level than the near)
    {
        scn.setCamera({ fov: 50, near: 0.1, far: 120, position: [0, 14, 10], target: [0, 0, -16] });
        const nearBox = scn.createMesh({ mesh: 'box', halfW: 0.4, halfH: 1, halfD: 0.4, color: 'white', y: 1, z: -4 });
        const farBox = scn.createMesh({ mesh: 'box', halfW: 1, halfH: 2.5, halfD: 3, color: 'white', y: 2.5, z: -36 });
        const sun = scn.createLight({ type: 'directional', direction: [1, -1, 0], intensity: 3 });
        sun.castsShadow = true;
        const first = scn.captureFrame();
        settle();
        const f = scn.captureFrame();
        for (const [img, when] of [[first, 'first frame'], [f, 'settled']]) {
            const nearLit = ground(scn, img, -1.5, -4), nearShadow = ground(scn, img, 1.5, -4);
            const farLit = ground(scn, img, -3.5, -36), farShadow = ground(scn, img, 3.5, -36);
            assert(nearShadow < nearLit * 0.35,
                `near shadow, ${when} (${nearShadow.toFixed(1)} vs ${nearLit.toFixed(1)})`);
            assert(farShadow < farLit * 0.35, `far shadow, ${when} (${farShadow.toFixed(1)} vs ${farLit.toFixed(1)})`);
        }
        drop(nearBox, farBox, sun);
    }

    // ---- A point light's faces: one shadow across the edge of two -----------
    // The lamp is 1 m up, so its face downwards ends at x = 1 on the floor. A
    // slab beside it shades the floor on both sides of that.
    {
        scn.setShadowQuality({ pcfTaps: 1, contactShadows: 0 });
        scn.setCamera({ fov: 40, near: 0.05, far: 80, position: [1.2, 1.2, 0.5], target: [1.1, 0, 0] });
        const slab = scn.createMesh({ mesh: 'box', halfW: 0.2, halfH: 0.02, halfD: 0.6, color: 'white', x: 0.6, y: 0.5 });
        const lamp = scn.createLight({ type: 'point', position: [0, 1, 0], range: 30, intensity: 6 });
        lamp.castsShadow = true;
        settle();
        const img = scn.captureFrame(), lit = (() => { slab.castsShadow = false; settle(); return scn.captureFrame(); })();
        let bright = 0, seen = 0;
        for (let x = 0.94; x <= 1.1; x += 0.004) for (let z = -0.3; z <= 0.3; z += 0.05) {
            const p = scn.projectLocal(x, 0, z);
            const px = Math.round(p.x), py = Math.round(p.y);
            if (p.behind || px < 0 || py < 0 || px >= SIZE || py >= SIZE) continue;
            seen++;
            if (patchBrightness(img, px, py, 0) > patchBrightness(lit, px, py, 0) * 0.35) bright++;
        }
        assert(seen > 300 && bright === 0, `a shadow across two faces of a point light is whole (${bright} of ${seen} places lit)`);
        drop(slab, lamp);
    }

    // ---- Quality: the PCF grid changes the edges ----------------------------
    {
        overview();
        scn.createMesh({ mesh: 'sphere', radius: 0.8, color: 'white', y: 1.2 });
        const sun = scn.createLight({ type: 'directional', direction: [0.4, -1, 0.2], intensity: 3 });
        sun.castsShadow = true;
        scn.setShadowQuality({ pcfTaps: 1, contactShadows: 0 });
        settle();
        const hard = scn.captureFrame();
        scn.setShadowQuality({ pcfTaps: 5, contactShadows: 0 });
        const soft = scn.captureFrame();
        assert(diffCount(hard, soft, 2) > 10, `PCF 5x5 softens the edge (${diffCount(hard, soft, 2)} px)`);
        // A shadow either way.
        const under = scn.projectLocal(0.48, 0, 0.24);
        const open = scn.projectLocal(-3, 0, 0);
        assert(patchBrightness(soft, Math.round(under.x), Math.round(under.y), 1) <
               patchBrightness(soft, Math.round(open.x), Math.round(open.y), 1) * 0.5,
            'the soft edge still shadows the core');
    }
}
