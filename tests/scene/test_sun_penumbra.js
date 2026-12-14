// The sun's penumbra is as wide as its disc makes it (docs/lighting-api.js,
// ShadowQualityConfig): a plate held h metres over the ground, the sun 45
// degrees up, casts a shadow whose edge facing the sun's azimuth blurs over
// about 2 r h / sin^2(elevation) metres (r the sun's angular radius), so the
// width grows with the caster's height, and with no disc (r 0) the edge is
// left to the filter alone. Each edge is read straight down through an
// orthographic camera, 64 pixels a metre: the frame divided by the same
// frame with the plate casting no shadow is the shadow alone, and its 10 to
// 90 % rise is measured along the row through the plate's middle.

const R = 0.02;            // the sun's angular radius (radians): four times the real sun's
const PX = 512, SIZE = 8;  // pixels, and metres across the view
const HALF = 4;            // the plate's half width (x)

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
    scene.createMesh({ mesh: Mesh.plane(400, 400), color: [0.6, 0.6, 0.6], castsShadow: false });
    const sun = scene.createLight({ type: 'directional', direction: [-1, -1, 0], intensity: 3 });
    sun.castsShadow = true;
    // (Made where they stand: a node that has just moved is drawn into the
    // moving maps, which have no penumbra, until it rests. Far enough apart
    // in z that one's shadow is not in the other's view.)
    const plates = [10, 30].map((h) => ({
        h, node: scene.createMesh({ mesh: Mesh.box(HALF, 0.1, 8), color: [0.5, 0.5, 0.5], castsShadow: true,
                                     x: 0, y: h, z: h * 4 }),
    }));

    // (`nudge`: a node moved a millimetre each frame, kept in the moving maps.)
    const settle = (nudge = null) => {
        let img = null, frames = 0;
        const mid = ((PX >> 1) * PX + PX - 17) * 4;
        // (Until nothing is pending: pipelines in, pages drawn, nothing moving.)
        assert(waitUntil(() => {
            if (frames < 4) return false;
            const st = scene.cullStats();
            return img.data[mid + 1] > 0 && scene.pendingWork().length === 0 && st.shadowPagesWanted === 0 &&
                   st.shadowPagesDrawn === 0 && (nudge ? frames > 30 && st.shadowMoving.length > 0 : st.shadowMoving.length === 0);
        }, { step: () => {
            if (nudge) nudge.setPosition(0, nudge.y, nudge.z + (frames & 1 ? 0.001 : -0.001));
            img = scene.captureFrame();
            frames++;
        } }), `the shadow settles (${frames} frames: ${JSON.stringify(scene.pendingWork())})`);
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

    // The 10-90 % width (m) of the shadow's edge facing the sun: the plate's
    // east edge (x HALF) falls on the ground at x HALF - h, an eighth of the
    // view (`size` m across) east of its middle, shadow west of it.
    const edgeWidth = (plate, size = SIZE, moving = false) => {
        const x0 = HALF - plate.h - size / 8, z0 = plate.h * 4;
        scene.setCamera({ mode: 'orthographic', size, near: 1, far: 200,
                          eye: [x0, plate.h - 1, z0], target: [x0, 0, z0], up: [0, 0, -1], aspect: 1 });
        const shaded = rowOf(settle(moving ? plate.node : null));
        plate.node.castsShadow = false;
        const bare = rowOf(settle());
        plate.node.castsShadow = true;
        // (The shadow keeps the sky's light: the sun's share is the ratio's
        // rise from its floor deep in the shadow.)
        const ratio = shaded.map((v, i) => v / Math.max(bare[i], 1));
        const floor = ratio[16];
        assert(floor < 0.5 && ratio[PX - 17] > 0.95,
               `h ${plate.h}: shadow west of the edge, light east of it (${floor.toFixed(2)}, ${ratio[PX - 17].toFixed(2)})`);
        const s = ratio.map((v) => (v - floor) / (1 - floor));
        const at = (f) => {
            for (let x = 1; x < PX; x++) {
                if (s[x] >= f) return x - 1 + (f - s[x - 1]) / Math.max(s[x] - s[x - 1], 1e-6);
            }
            return PX;
        };
        const edge = (PX >> 1) + PX / 8;   // where the edge falls (pixels)
        return { width: (at(0.9) - at(0.1)) * size / PX, mid: (at(0.5) - edge) * size / PX };
    };

    const predicted = (h, r) => 2 * r * h / 0.5;   // sin^2(45 degrees) = 0.5
    scene.setAtmosphere({ sunAngularRadius: R });
    const soft = plates.map((p) => edgeWidth(p));
    plates.forEach((p, k) => console.log(`r ${R}, plate ${p.h} m up: the edge rises over ${soft[k].width.toFixed(2)} m ` +
        `(a disc's full width ${predicted(p.h, R).toFixed(2)} m), its middle ${soft[k].mid.toFixed(2)} m from the edge`));
    for (let k = 0; k < plates.length; k++) {
        const want = predicted(plates[k].h, R);
        // (A disc's edge rises 10 to 90 % over about three quarters of its width.)
        assert(soft[k].width > 0.5 * want && soft[k].width < 1.2 * want,
               `plate ${plates[k].h} m up: the edge rises over ${soft[k].width.toFixed(2)} m, about ${(0.75 * want).toFixed(2)} m wanted`);
        assert(Math.abs(soft[k].mid) < 0.2 * want,
               `plate ${plates[k].h} m up: the penumbra is about the edge (its middle ${soft[k].mid.toFixed(2)} m off)`);
    }
    const ratio = soft[1].width / soft[0].width;
    assert(ratio > 2 && ratio < 4.5, `three times the height, about three times the width (${ratio.toFixed(2)})`);

    // A caster that moves is drawn into the moving maps, cascades four times
    // coarser each: its penumbra is searched in the coarsest and filtered in
    // the finest it fits, so the 10 m plate's edge is as soft moving as resting.
    const moving = edgeWidth(plates[0], SIZE, true);
    console.log(`plate 10 m up, moving: the edge rises over ${moving.width.toFixed(2)} m, its middle ${moving.mid.toFixed(2)} m from the edge`);
    assert(moving.width > 0.6 * soft[0].width && moving.width < 1.5 * soft[0].width,
           `moving, the edge rises over ${moving.width.toFixed(2)} m, about the ${soft[0].width.toFixed(2)} m it does at rest`);
    assert(Math.abs(moving.mid - soft[0].mid) < 0.2 * predicted(plates[0].h, R),
           `moving, the penumbra stays where it is at rest (its middle ${moving.mid.toFixed(2)} m against ${soft[0].mid.toFixed(2)} m)`);

    // Close to: the real sun's disc behind the 30 m plate, 256 pixels a
    // metre. The penumbra spans some 140 pixels, so the search and the filter
    // must reach levels far coarser than the one a pixel reads.
    const SUN = 0.004675;
    scene.setAtmosphere({ sunAngularRadius: SUN });
    const close = edgeWidth(plates[1], 2);
    const wantClose = predicted(plates[1].h, SUN);
    console.log(`the real sun, plate 30 m up, seen close: the edge rises over ${close.width.toFixed(2)} m ` +
                `(a disc's full width ${wantClose.toFixed(2)} m), its middle ${close.mid.toFixed(2)} m from the edge`);
    assert(close.width > 0.5 * wantClose && close.width < 1.2 * wantClose,
           `seen close, the edge rises over ${close.width.toFixed(2)} m, about ${(0.75 * wantClose).toFixed(2)} m wanted`);

    scene.setAtmosphere({ sunAngularRadius: 0 });
    const hard = edgeWidth(plates[1]);
    console.log(`with no disc: ${hard.width.toFixed(2)} m, its middle ${hard.mid.toFixed(2)} m from the edge`);
    assert(hard.width < 0.3 * soft[1].width, `no disc, a hard edge (${hard.width.toFixed(2)} m against ${soft[1].width.toFixed(2)} m)`);
}
