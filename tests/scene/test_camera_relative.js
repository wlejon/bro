// Camera-relative rendering (scene/vulkan/frame/scene_view.h): the GPU sees every
// position with the eye subtracted on the CPU, where the large values cancel,
// so a scene far from the world origin renders exactly as the same scene at
// the origin. Drawn in absolute world space instead, fp32 positions near
// 4e6 m are quantised to 0.25-0.5 m and the frame visibly tears apart.
//
// The same small scene — a ground, boxes, a point light and a spot casting
// shadows, a sun, a decal, an unlit marker — is rendered at the origin and
// shifted by a large offset with the camera moved along. Every coordinate is
// a multiple of 0.25, exact in fp32 at every offset, so any difference is the
// renderer's own rounding. The sun casts no shadow here: its clipmap's pages
// snap to a grid anchored in light space (deliberately, so they do not
// shimmer under a pan), which a shift that is not a whole number of texels
// moves by design. The bounce light is off for the same reason: its voxels
// lie on a world grid, and it gathers over frames.
//
// Each placement is built anew in the one scene (and taken down after): a
// light moved again and again is held back from its cache for longer each
// time (8, 16, 32, 64 frames), while a new one settles in a few.

const SIZE = 96;
const cv = document.createElement('canvas');
cv.setAttribute('width', String(SIZE));
cv.setAttribute('height', String(SIZE));
document.body.appendChild(cv);
flush();
const scn = cv.getContext('scene');

function compare(a, b) {
    let maxDiff = 0, over = 0;
    for (let i = 0; i < a.data.length; i += 4) {
        let d = 0;
        for (let k = 0; k < 3; k++) d = Math.max(d, Math.abs(a.data[i + k] - b.data[i + k]));
        maxDiff = Math.max(maxDiff, d);
        if (d > 3) over++;
    }
    return { maxDiff, over };
}

if (!scn) {
    missingGpuContext('scene');
} else {
    scn.setBounce(false);
    scn.setToneMap({ mode: 'linear', gamma: 1.0 });
    scn.setAmbient({ color: [0.1, 0.1, 0.1] });

    // The scene placed relative to (O, 0, O), its frame once settled, and
    // its stats then.
    function frameAt(O) {
        const nodes = [
            scn.createMesh({ mesh: 'plane', halfW: 6, halfD: 6, color: [0.7, 0.7, 0.7, 1], castsShadow: false,
                             position: [O, 0, O] }),
            scn.createMesh({ mesh: Mesh.box(0.5, 0.5, 0.5), color: [0.9, 0.3, 0.2, 1], roughness: 0.5,
                             position: [O - 1, 0.5, O] }),
            scn.createMesh({ mesh: Mesh.box(0.25, 0.75, 0.25), color: [0.2, 0.5, 0.9, 1], roughness: 0.3,
                             position: [O + 1, 0.75, O - 0.5] }),
            scn.createMesh({ mesh: Mesh.box(0.125, 0.125, 0.125), color: [1, 1, 0, 1], unlit: true,
                             position: [O, 1.5, O + 1] }),
            scn.createLight({ type: 'directional', direction: [-0.25, -1, -0.5], intensity: 0.5 }),
            scn.createLight({ type: 'point', range: 10, intensity: 20, position: [O - 0.25, 2.5, O + 1.5] }),
            scn.createLight({ type: 'spot', direction: [0, -1, 0], range: 12, intensity: 25, position: [O + 1.5, 4, O - 0.25] }),
            scn.createDecal({ modulate: [0.1, 0.9, 0.2, 1], size: [1.5, 1, 1.5] }),
        ];
        nodes[5].castsShadow = true;
        nodes[6].castsShadow = true;
        const decal = nodes[7];
        decal.x = O + 0.5; decal.y = 0; decal.z = O + 1.75;
        scn.setCamera({ fov: 55, near: 0.1, far: 60,
                        position: [O + 2.5, 4, O + 6], target: [O, 0.5, O], up: [0, 1, 0] });
        flush();
        // The shadow pages the frame's pixels ask for are drawn over the
        // next frames, and the scene's own pending work clears: frames until
        // both have settled (a bound generous enough for Lavapipe).
        let frames = 0;
        for (; frames < 200; frames++) {
            scn.captureFrame();
            const st = scn.cullStats();
            // (The pixels' requests come back a frame or two late.)
            if (frames >= 3 && scn.pendingWork().length === 0 &&
                st.shadowPagesWanted === 0 && st.shadowPagesDrawn === 0) break;
        }
        const img = scn.captureFrame();
        const st = scn.cullStats();
        for (const n of nodes) n.destroy();
        return { img, st, frames };
    }

    const origin = frameAt(0);
    assert(origin.img.width === SIZE && origin.img.height === SIZE, 'frame captured');
    // The scene is really there: lit ground, a shadow, the decal.
    let lit = 0;
    for (let i = 0; i < origin.img.data.length; i += 4) if (origin.img.data[i] > 40) lit++;
    assert(lit > SIZE * SIZE / 4, `the scene covers the frame (${lit} lit px)`);
    assert(origin.st.shadowPagesResident > 0 && origin.st.shadowPagesWanted === 0,
           `the point and spot lights' pages are drawn (${origin.st.shadowPagesResident}, ${origin.st.shadowPagesWanted} wanted)`);
    assert(origin.st.decalsDrawn === 1, 'the decal draws');

    for (const O of [100000, 4000000]) {
        const shifted = frameAt(O);
        const c = compare(origin.img, shifted.img);
        console.log(`camera-relative: offset ${O}: max diff ${c.maxDiff}, ${c.over} px over 3 (settled in ${shifted.frames} frames)`);
        assert(c.over <= 2 && c.maxDiff <= 8,
            `offset ${O} renders as at the origin (${c.over} px differ by more than 3, max ${c.maxDiff})`);
    }

    cv.remove();
    flush();
}
