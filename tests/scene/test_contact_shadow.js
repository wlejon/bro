// The sun's contact shadows (docs/lighting-api.js, ShadowQualityConfig
// contactShadows): a slab lying on the ground, the sun 30 degrees up, casts
// a shadow reaching h / tan(30 degrees) metres from its foot. Read straight
// down through an orthographic camera (with the default march, 16 pixels),
// the ground's light beside the foot divided by the same ground with the
// slab hidden is the shadow (hidden, not casting nothing: the contact
// shadows come from the depth, which a node's castsShadow does not change).

const PX = 512;
const H = 0.04;                       // the slab's height (m)
const REACH = H / Math.tan(Math.PI / 6);

const cv = document.createElement('canvas');
cv.setAttribute('width', String(PX));
cv.setAttribute('height', String(PX));
document.body.appendChild(cv);
flush();
const scene = cv.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    scene.setBounce(false);
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    scene.setAtmosphere({ sunAngularRadius: 0 });
    scene.createMesh({ mesh: Mesh.plane(400, 400), color: [0.6, 0.6, 0.6], castsShadow: false });
    const sun = scene.createLight({ type: 'directional', direction: [-Math.cos(Math.PI / 6), -0.5, 0], intensity: 3 });
    sun.castsShadow = true;
    sun.shadowNormalBias = 0.03;    // so that the maps alone leave light at the foot
    // The slab's west edge at x 0; its shadow falls west of it.
    const slab = scene.createMesh({ mesh: Mesh.box(1, H / 2, 1), color: [0.5, 0.5, 0.5], castsShadow: true,
                                   x: 1, y: H / 2, z: 0 });

    // Frames until nothing is pending and the shadow is in its pages (the
    // pixels' requests come back a frame or two late, so four at least).
    const settle = () => {
        let img = null, frames = 0;
        assert(waitUntil(() => {
            if (frames < 4) return false;
            const st = scene.cullStats();
            return scene.pendingWork().length === 0 && st.shadowPagesWanted === 0 &&
                   st.shadowPagesDrawn === 0 && st.shadowMoving.length === 0;
        }, { step: () => { img = scene.captureFrame(); frames++; } }),
               `the shadow settles (${frames} frames: ${JSON.stringify(scene.pendingWork())})`);
        return img;
    };
    const rowOf = (img) => {
        const row = [];
        for (let x = 0; x < PX; x++) {
            let s = 0;
            for (let dy = -2; dy <= 2; dy++) {
                const i = (((PX >> 1) + dy) * PX + x) * 4;
                s += img.data[i] + img.data[i + 1] + img.data[i + 2];
            }
            row.push(s);
        }
        return row;
    };

    // The shadow's light (1 lit, 0 dark) along the ground west of the foot,
    // seen `size` m across with the foot at the view's middle.
    const profile = (size, contact) => {
        scene.setShadowQuality({ contactShadows: contact });
        scene.setCamera({ mode: 'orthographic', size, near: 0.5, far: 50,
                          eye: [0, 10, 0], target: [0, 0, 0], up: [0, 0, -1], aspect: 1 });
        const shaded = rowOf(settle());
        slab.visible = false;
        const bare = rowOf(settle());
        slab.visible = true;
        return shaded.map((v, i) => v / Math.max(bare[i], 1));
    };
    // The mean light over the shadow's inner half (from the foot to half its
    // reach), how far from the foot it stays under 50 %, and the least light
    // on the open ground west of the shadow (its west half of the view).
    const measure = (size, contact) => {
        const p = profile(size, contact);
        const m = size / PX;
        const foot = (PX >> 1) - 2;   // the last ground pixel west of x 0
        let sum = 0, n = 0;
        for (let x = foot; x > foot - REACH / 2 / m; x--) { sum += p[x]; n++; }
        let len = 0;
        for (let x = foot; x >= 0 && p[x] < 0.5; x--) len = (foot - x + 1) * m;
        return { inner: sum / n, len, open: Math.min(...p.slice(16, foot - 2 * REACH / m)) };
    };

    // Seen 1 and 4 m across (2 and 8 mm a pixel): the shadow maps' lookups,
    // 3 cm off the ground along its normal, lose most of a 4 cm caster.
    // The contact shadow is dark from the foot to past half its reach, easing
    // off where a march meets the caster with a step or two, and the open
    // ground is not shaded by itself.
    for (const size of [1, 4]) {
        const off = measure(size, 0), on = measure(size, 16);
        console.log(`${size} m across: without, the inner half's light ${off.inner.toFixed(2)}; with, ` +
                    `${on.inner.toFixed(2)}, dark ${on.len.toFixed(3)} m of ${REACH.toFixed(3)}, open ground ${on.open.toFixed(2)}`);
        assert(on.inner < 0.3, `${size} m across: dark at the foot (${on.inner.toFixed(2)})`);
        assert(on.len > 0.5 * REACH && on.len < 1.1 * REACH,
               `${size} m across: dark ${on.len.toFixed(3)} m from the foot, ${REACH.toFixed(3)} m wanted`);
        assert(on.open > 0.98, `${size} m across: the open ground unshaded (${on.open.toFixed(2)})`);
    }
    // contactShadows 0 turns them off.
    const none = measure(1, 0).inner;
    assert(none > 0.4, `contactShadows 0: the shadow maps' light alone at the foot (${none.toFixed(2)})`);
}
