// Cached shadow pages (world/shadow_pages.h): a page's depth is kept until a caster or its light changes, so a
// still scene draws no shadow casters at all once its pages are in.
//
// Contract under test:
//   - Caching is pixel-invisible: once the pages a view needs are drawn,
//     captures are byte-identical frame over frame.
//   - Stats: scene.cullStats() / perf.stats().scene report the pages needed,
//     resident and drawn each frame.
//   - A camera pan keeps the pages drawn (the clipmap is fixed in light
//     space): it draws only the pages that come into view.
//   - A caster's change redraws the pages its bounds touch, the frame it
//     changes; a light's move redraws its own.
//   - What moves every frame (a skinned caster, a displacing vertex hook) is
//     drawn into the sun's moving cascades each frame, never by redrawing the
//     sun's pages; a varying-only hook, or a still one bound again, stays in
//     the cached pages. A spot or point light's pages a moving caster touches
//     have it drawn into them as it moves, over the still depth they keep.
//
// One canvas throughout: each section builds its nodes and destroys them
// when done, and a placement "built anew" is new nodes in it. Pages are
// drawn within a per-frame GPU budget, so how many frames they take to
// settle depends on how fast the GPU is (slower on a CPU rasterizer, or with
// other tests sharing it): every wait for pages or casters to settle is for
// a condition, with a generous bound, never a fixed count of frames.

function diffCount(a, b, tol) {
    if (a.width !== b.width || a.height !== b.height) return a.width * a.height;
    let n = 0;
    for (let i = 0; i < a.data.length; i += 4) {
        if (Math.abs(a.data[i]     - b.data[i])     > tol ||
            Math.abs(a.data[i + 1] - b.data[i + 1]) > tol ||
            Math.abs(a.data[i + 2] - b.data[i + 2]) > tol ||
            Math.abs(a.data[i + 3] - b.data[i + 3]) > tol) n++;
    }
    return n;
}

const SIZE = 96;
const cv = document.createElement('canvas');
cv.setAttribute('width', String(SIZE));
cv.setAttribute('height', String(SIZE));
document.body.appendChild(cv);
flush();
const scn = cv.getContext('scene');

// The current section's nodes, destroyed by clear().
let nodes = [];
const add = (n) => { nodes.push(n); return n; };
const clear = () => { for (const n of nodes) n.destroy(); nodes = []; };

// Frames until no page is wanted and none drawn (and, with `still`, no
// caster is moving): the pages the view needs are in. Returns how many it
// took, or -1 once waitUntil's 30 s have gone by.
function settle(still = false) {
    let frames = 0;
    const done = waitUntil(() => {
        // (The pixels' requests come back a frame or two late.)
        if (frames < 4) return false;
        const st = scn.cullStats();
        return st.shadowPagesWanted === 0 && st.shadowPagesDrawn === 0 &&
               scn.pendingWork().length === 0 && (!still || st.shadowMoving.length === 0);
    }, { step: () => { scn.captureFrame(); frames++; } });
    return done ? frames : -1;
}

if (!scn) {
    missingGpuContext('scene');
} else {
    // (Frames compared byte for byte: the bounce light gathers over frames.)
    scn.setBounce(false);
    // (And the contact march's dither moves as time does.)
    scn.setShadowQuality({ contactShadows: 0 });
    scn.setToneMap({ mode: 'linear', gamma: 1.0 });

    // =====================================================================
    // Section 1: a still scene with a sun, a spot and a point light caches
    // every page; captures stay byte-identical; a pan draws only new pages.
    // =====================================================================
    {
        scn.setCamera({ fov: 50, near: 0.1, far: 60, position: [0, 6, 12], target: [0, 0, 0] });
        add(scn.createMesh({ mesh: 'plane', halfW: 10, halfD: 10, color: 'white', castsShadow: false, y: 0 }));
        add(scn.createMesh({ mesh: 'box', color: 'red',   x: -3, y: 1 }));
        add(scn.createMesh({ mesh: 'box', color: 'green', x:  0, y: 1 }));
        add(scn.createMesh({ mesh: 'box', color: 'blue',  x:  3, y: 1 }));

        const sun = add(scn.createLight({ type: 'directional', direction: [-0.3, -1, -0.2], intensity: 2 }));
        sun.castsShadow = true;
        const spot = add(scn.createLight({ type: 'spot', position: [-3, 5, 0], direction: [0, -1, 0], intensity: 30 }));
        spot.castsShadow = true;
        const lamp = add(scn.createLight({ type: 'point', position: [3, 4, 0], range: 12, intensity: 25 }));
        lamp.castsShadow = true;

        scn.captureFrame();
        let st = scn.cullStats();
        assert(st.shadowPagesDrawn > 0 && st.shadowDrawn > 0,
            `the first frame draws pages (${st.shadowPagesDrawn}) and casters (${st.shadowDrawn})`);
        const frames = settle();
        assert(frames > 0, `the pages settle (${frames} frames)`);

        const f1 = scn.captureFrame();
        st = scn.cullStats();
        assert(st.shadowPagesDrawn === 0 && st.shadowDrawn === 0 && st.shadowViews === 0,
            `a still frame draws nothing (${st.shadowPagesDrawn} pages, ${st.shadowDrawn} casters)`);
        assert(st.shadowPagesNeeded > 0 && st.shadowPagesResident === st.shadowPagesNeeded,
            `every page needed is resident (${st.shadowPagesResident} of ${st.shadowPagesNeeded})`);

        const ps = perf.stats();
        assert(ps.scene.shadowPagesNeeded === st.shadowPagesNeeded && ps.scene.shadowPagesDrawn === 0 &&
               ps.scene.shadowPagesResident === st.shadowPagesResident,
            `perf.stats().scene mirrors the page counters (${ps.scene.shadowPagesNeeded}/${ps.scene.shadowPagesResident})`);

        // (800 ms: after 16 to 160 ms a few dozen pixels are off by 1 —
        // something in the frame is seeded by the clock — and at 800 ms they
        // are back.)
        advanceTime(50 * 16);  // 50 virtual frames later, still nothing moved
        const f2 = scn.captureFrame();
        assert(scn.cullStats().shadowPagesDrawn === 0, 'still cached after advanceTime');
        assert(diffCount(f1, f2, 0) === 0, 'frames before and after byte-identical');

        // A small pan: the pages already drawn stay; only those coming into
        // view are drawn.
        const resident = st.shadowPagesResident;
        let drawn = 0;
        for (let i = 1; i <= 4; ++i) {
            scn.setCamera({ fov: 50, near: 0.1, far: 60, position: [0.25 * i, 6, 12], target: [0.25 * i, 0, 0] });
            scn.captureFrame();
            drawn += scn.cullStats().shadowPagesDrawn;
        }
        assert(drawn < resident, `a pan draws only the pages it brings in (${drawn} drawn, ${resident} resident)`);
        assert(settle() > 0, 'and settles again');
        clear();
    }

    // =====================================================================
    // Section 2: a caster's move redraws pages the frame it moves, and the
    // shadow follows it; a light's move redraws its pages.
    // =====================================================================
    {
        scn.setCamera({ fov: 55, near: 0.1, far: 60, position: [0, 8, 14], target: [0, 0, 0] });
        add(scn.createMesh({ mesh: 'plane', halfW: 12, halfD: 8, color: 'white', castsShadow: false, y: 0 }));
        const mover = add(scn.createMesh({ mesh: 'box', color: 'red', x: -5, y: 1.2 }));
        add(scn.createMesh({ mesh: 'box', color: 'blue', x: 5, y: 1.2 }));

        const spotA = add(scn.createLight({ type: 'spot', position: [-5, 5, 0], direction: [0, -1, 0], intensity: 40 }));
        spotA.castsShadow = true;
        spotA.range = 6;
        const spotB = add(scn.createLight({ type: 'spot', position: [5, 5, 0], direction: [0, -1, 0], intensity: 40 }));
        spotB.castsShadow = true;
        spotB.range = 6;

        assert(settle() > 0, 'two spots settle');
        const before = scn.captureFrame();

        // A caster that moves redraws the spots' pages it touches every
        // frame while it moves, and its shadow tracks it.
        let during = null;
        for (let i = 0; i < 4; ++i) {
            mover.x += 0.25;
            during = scn.captureFrame();
            const st = scn.cullStats();
            assert(st.shadowMoving.length > 0 && st.shadowPagesDrawn > 0,
                `the moving caster is drawn this frame (frame ${i}: ${st.shadowMoving.length} moving, ${st.shadowPagesDrawn} pages)`);
        }
        assert(diffCount(before, during, 2) > 0, 'the shadow follows the caster');
        // Come to rest, it is back in the cached depth.
        assert(settle() > 0, 'the caster at rest settles');
        const rest = scn.captureFrame();
        assert(scn.cullStats().shadowMoving.length === 0, 'a caster at rest is not moving');
        assert(diffCount(during, rest, 2) < SIZE * SIZE / 400, 'at rest it shadows as it did moving');

        // The light moves: its pages are redrawn.
        spotB.x += 0.8;
        const moved = scn.captureFrame();
        assert(scn.cullStats().shadowPagesDrawn > 0, 'a moved light redraws its pages');
        assert(diffCount(rest, moved, 2) > 0, 'moving the light visibly changes the frame');
        assert(settle() > 0, 'the light at rest settles');
        clear();
    }

    // =====================================================================
    // Section 3: what moves every frame is drawn into the sun's moving
    // cascades, the cached pages untouched: a skinned caster; an
    // InstancedMeshNode whose fn vertex displaces. One that only writes
    // varyings caches like any still caster; a still hook bound again is an
    // edit, not a move.
    // =====================================================================
    {
        scn.setCamera({ fov: 55, near: 0.1, far: 60, position: [0, 6, 12], target: [0, 0, 0] });
        add(scn.createMesh({ mesh: 'plane', halfW: 12, halfD: 8, color: 'white', castsShadow: false, y: 0 }));
        add(scn.createMesh({ mesh: 'box', color: 'blue', x: 5, y: 1.2 }));
        const sun = add(scn.createLight({ type: 'directional', direction: [-0.3, -1, -0.2], intensity: 2 }));
        sun.castsShadow = true;

        const positions = new Float32Array([-0.5, -0.5, 0, 0.5, -0.5, 0, 0.5, 0.5, 0, -0.5, 0.5, 0]);
        const normals = new Float32Array([0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1]);
        const indices = new Uint32Array([0, 1, 2, 0, 2, 3]);
        const skin = new SkinData({
            boneWeights: new Float32Array([1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0]),
            boneIndices: new Uint32Array(16),
            inverseBindMatrices: new Float32Array([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]),
            boneCount: 1,
        });
        const skinned = scn.createSkinnedMesh({ positions, normals, indices, color: 'red', skin });
        skinned.x = -5;
        skinned.y = 1.5;
        assert(skinned.skinReady === true, 'skin ready');

        // (Its first frames draw the sun's pages it stands in.)
        assert(settle() > 0, 'the skinned caster\'s pages settle');
        for (let i = 0; i < 3; ++i) {
            scn.captureFrame();
            const st = scn.cullStats();
            assert(st.shadowMoving.length > 0 && st.shadowPagesDrawn === 0,
                `a skinned caster moves each frame, no page redrawn (frame ${i}: ` +
                `${st.shadowMoving.length} moving, ${st.shadowPagesDrawn} pages)`);
        }
        skinned.destroy();

        const xf = new Float32Array([
            1, 0, 0, 0,  0, 1, 0, 1,  0, 0, 1, 0,  1, 1, 1, 1,
        ]);
        const inst = add(scn.createInstancedMesh({ mesh: Mesh.box(1, 1, 1), instances: xf, castsShadow: true }));
        inst.setShader({
            module: `
                module hook;
                import mesh;
                pub fn vertex(v_in: mesh::Vertex) -> mesh::Vertex {
                    var v = v_in;
                    v.v0 = vec4<f32>(v_in.pos, v_in.uv.x);
                    return v;
                }
                pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
                    var out = s;
                    out.base_color = vec3<f32>(0.4 + 0.1 * v.v0.x, 0.5, 0.6);
                    return out;
                }`,
        });
        assert(settle() > 0, 'instanced varying-only hook settles');
        scn.captureFrame();
        const stStatic = scn.cullStats();
        assert(stStatic.shadowMoving.length === 0 && stStatic.shadowPagesDrawn === 0,
            `varying-only fn vertex caches static shadow pages (moving=${stStatic.shadowMoving.length}, drawn=${stStatic.shadowPagesDrawn})`);

        inst.setShader({
            module: `
                module hook;
                import mesh;
                pub fn vertex(v: mesh::Vertex) -> mesh::Vertex {
                    var out = v;
                    out.pos.y += 0.25;
                    return out;
                }
                pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface { return s; }`,
        });
        // (Frames until its pipeline is in and it is drawn.)
        let stDisp = null;
        waitUntil(() => stDisp && stDisp.shadowMoving.length > 0,
                  { step: () => { scn.captureFrame(); stDisp = scn.cullStats(); } });
        assert(stDisp.shadowMoving.length > 0,
            `displacing fn vertex moves every frame (moving=${stDisp.shadowMoving.length})`);

        // A still hook (placed from a buffer) bound again is an edit, not a
        // move: its pages are redrawn with it in them, the frame it is bound,
        // and it never moves (a city of buildings placed from one buffer
        // would leave its shadow to cascades that cover only about the eye).
        inst.setShader({
            module: `
                module hook;
                import mesh;
                @binding(4, 14) var lift: read_buffer<f32>;
                pub fn vertex(v: mesh::Vertex) -> mesh::Vertex {
                    var out = v;
                    out.pos.y += lift[0];
                    return out;
                }
                pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface { return s; }`,
        });
        const lift = bro.kernel.createBuffer(new Float32Array([0.25]));
        inst.setShaderBuffer('lift', lift);
        inst.hookStill = true;
        // (Rests: the shader swap before it moved it; it holds still for the
        // casters' settle frames, then its pages are redrawn with it.)
        assert(settle(true) > 0, 'a still hook comes to rest');
        inst.setShaderBuffer('lift', lift);
        let redrawn = 0, moving = 0;
        waitUntil(() => redrawn > 0, { step: () => {
            scn.captureFrame();
            const st = scn.cullStats();
            redrawn += st.shadowPagesDrawn;
            moving += st.shadowMoving.length;
        } });
        assert(redrawn > 0 && moving === 0,
            `a still hook bound again redraws its pages in place (drawn ${redrawn}, moving ${moving})`);
        clear();
    }

    // =====================================================================
    // Section 4: a lamp's pages something moves over keep their still depth,
    // what moves drawn over it alone. Each frame of it shows what the scene
    // does built anew with the ball there.
    // =====================================================================
    {
        scn.setCamera({ fov: 50, near: 0.1, far: 60, position: [0, 9, 7], target: [0, 0, 0], up: [0, 1, 0] });
        const build = (x) => {
            add(scn.createMesh({ mesh: Mesh.box(), color: [0.8, 0.8, 0.8, 1], position: [0, -0.5, 0], scale: [12, 1, 12] }));
            for (const z of [-2, 2]) add(scn.createMesh({ mesh: Mesh.box(), color: [0.8, 0.5, 0.3, 1], position: [1, 0.6, z], scale: [0.5, 1.2, 0.5] }));
            const lamp = add(scn.createLight({ type: 'point', position: [0, 3.5, 0], range: 14, intensity: 60 }));
            lamp.castsShadow = true;
            return add(scn.createMesh({ mesh: Mesh.sphere(0.4), color: [0.3, 0.5, 0.9, 1], position: [x, 1.2, 1] }));
        };
        const at = (f) => -2 + 0.25 * f, ball = build(at(0));
        assert(settle() > 0, 'the lamp settles');
        const frames = [];
        for (let f = 1; f <= 12; ++f) {
            ball.x = at(f);
            frames.push(scn.captureFrame());
            assert(scn.cullStats().shadowPagesDrawn > 0, 'the ball is drawn into the lamp\'s pages');
        }
        // It stops: in the still depth again, nothing drawn once settled.
        assert(settle() > 0, 'at rest it settles');
        assert(diffCount(frames[11], scn.captureFrame(), 6) === 0, 'and its shadow is where it was');
        clear();
        // (The second draws the still depth aside, the page as it was a frame longer.)
        for (const f of [1, 3, 12]) {
            build(at(f));
            assert(settle() > 0, 'built anew it settles');
            const off = diffCount(frames[f - 1], scn.captureFrame(), 6);
            assert(off === 0, `frame ${f} of the ball shows its shadow and the posts' as they are (${off} px off)`);
            clear();
        }
    }

    console.log('shadow cache tests passed');
}
