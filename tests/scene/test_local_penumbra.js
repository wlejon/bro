// A spot or point light's penumbra is as wide as its radius makes it
// (docs/lighting-api.js, LightNode.radius): the light 10 m over the ground, a
// plate 5 m up whose edge lies 1 m off the light's foot, the shadow's edge
// on the ground (2 m off it) blurs over radius x (10 - 5) / 5 either side,
// twice the radius across, and with radius 0 is left to the filter. Each
// edge is read straight down through an orthographic camera under the plate,
// 128 pixels a metre: the frame divided by the same frame with the plate
// casting nothing is the shadow alone, its 10 to 90 % rise measured along
// the row through the plate's middle.

const PX = 512, SIZE = 4;   // pixels, and metres across the view
const R = 0.25;             // the light's radius (m)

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
    scene.createMesh({ mesh: Mesh.plane(60, 60), color: [0.6, 0.6, 0.6], castsShadow: false });
    // (x from -9 to 1, 5 m up.)
    const plate = scene.createMesh({ mesh: Mesh.box(5, 0.05, 5), color: [0.5, 0.5, 0.5], castsShadow: true,
                                     x: -4, y: 5, z: 0 });
    const x0 = 2;   // where the edge falls
    scene.setCamera({ mode: 'orthographic', size: SIZE, near: 0.1, far: 20,
                      eye: [x0, 4.5, 0], target: [x0, 0, 0], up: [0, 0, -1], aspect: 1 });

    const settle = () => {
        let img = null, frames = 0;
        const mid = ((PX >> 1) * PX + PX - 17) * 4;
        assert(waitUntil(() => {
            if (frames < 4) return false;
            const st = scene.cullStats();
            return img.data[mid + 1] > 0 && scene.pendingWork().length === 0 &&
                   st.shadowPagesWanted === 0 && st.shadowPagesDrawn === 0;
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
    const edgeOf = (label) => {
        const shaded = rowOf(settle());
        plate.castsShadow = false;
        const bare = rowOf(settle());
        plate.castsShadow = true;
        const ratio = shaded.map((v, i) => v / Math.max(bare[i], 1));
        const floor = ratio[16];
        assert(floor < 0.2 && ratio[PX - 17] > 0.95,
               `${label}: shadow west of the edge, light east of it (${floor.toFixed(2)}, ${ratio[PX - 17].toFixed(2)})`);
        const s = ratio.map((v) => (v - floor) / (1 - floor));
        const at = (f) => {
            for (let x = 1; x < PX; x++) {
                if (s[x] >= f) return x - 1 + (f - s[x - 1]) / Math.max(s[x] - s[x - 1], 1e-6);
            }
            return PX;
        };
        return { width: (at(0.9) - at(0.1)) * SIZE / PX, mid: (at(0.5) - PX / 2) * SIZE / PX };
    };

    const want = 2 * R * (10 - 5) / 5;
    for (const type of ['spot', 'point']) {
        const light = scene.createLight({ type, direction: [0, -1, 0], outerCone: 0.6, innerCone: 0.5,
                                          range: 40, intensity: 200, x: 0, y: 10, z: 0, radius: R });
        light.castsShadow = true;
        const soft = edgeOf(`${type}, radius ${R}`);
        console.log(`${type}, radius ${R}: the edge rises over ${soft.width.toFixed(2)} m (a disc's full width ` +
                    `${want.toFixed(2)} m), its middle ${soft.mid.toFixed(2)} m from the edge`);
        // (A disc's edge rises 10 to 90 % over about three quarters of its width.)
        assert(soft.width > 0.5 * want && soft.width < 1.2 * want,
               `${type}: the edge rises over ${soft.width.toFixed(2)} m, about ${(0.75 * want).toFixed(2)} m wanted`);
        assert(Math.abs(soft.mid) < 0.2 * want, `${type}: the penumbra is about the edge (its middle ${soft.mid.toFixed(2)} m off)`);
        light.radius = 0;
        const hard = edgeOf(`${type}, radius 0`);
        console.log(`${type}, radius 0: ${hard.width.toFixed(2)} m, its middle ${hard.mid.toFixed(2)} m from the edge`);
        assert(hard.width < 0.3 * soft.width, `${type}, radius 0: a hard edge (${hard.width.toFixed(2)} m against ${soft.width.toFixed(2)} m)`);
        light.destroy();
    }
}
