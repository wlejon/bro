// An instanced batch whose instances are set again every frame (traffic: a
// worker's poses each frame) casts its sun shadow, as a still one does: with
// cull bounds the size of a world (set so the batch is never culled whole)
// and with a custom hook, as a city's cars have.

const cv = document.createElement('canvas');
cv.setAttribute('width', '256');
cv.setAttribute('height', '256');
cv.style.cssText = 'position:absolute;left:0;top:0';
document.body.appendChild(cv);
flush();

const scn = cv.getContext('scene');
if (!scn) {
    missingGpuContext('scene');
} else {
    scn.setToneMap({ mode: 'linear', gamma: 1.0 });
    scn.setDither(false);
    scn.setCamera({ fov: 50, near: 0.5, far: 2000, position: [0, 18, 14], target: [0, 0, 0] });
    // The light travels toward -x: a box's shadow falls on its -x side.
    const sun = scn.createLight({ type: 'directional', direction: [-0.6, -1.0, 0.0], color: [1, 1, 1], intensity: 3.0 });
    sun.castsShadow = true;
    scn.createMesh({ mesh: Mesh.plane(4000, 4000), color: [0.6, 0.6, 0.6], castsShadow: false, receivesShadow: true });

    const pose = (x) => {
        // A 2 x 4 x 2 box standing at (x, 0, 0): a row-major 3x4 affine
        // (translation in floats 3, 7, 11), then its colour (white).
        const r = new Float32Array(16);
        r[0] = 2; r[5] = 4; r[10] = 2;
        r[3] = x; r[7] = 2; r[11] = 0;
        r[12] = r[13] = r[14] = r[15] = 1;
        return r;
    };
    const lum = (img, p) => {
        const x = Math.round(p.x * img.width / 256), y = Math.round(p.y * img.height / 256);
        const o = (y * img.width + x) * 4;
        return (img.data[o] + img.data[o + 1] + img.data[o + 2]) / 3;
    };
    const hook = `module hook;
import mesh;
pub fn vertex(v_in: mesh::Vertex) -> mesh::Vertex {
    var v = v_in;
    v.v0 = vec4<f32>(v.pos, 0.0);
    return v;
}
pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface { return s; }
`;

    const cases = [
        { name: 'still', moving: false },
        { name: 'moving', moving: true },
        { name: 'moving, world cull bounds', moving: true, bounds: true },
        { name: 'moving, world cull bounds, hook', moving: true, bounds: true, hook: true },
    ];
    for (const c of cases) {
        const node = scn.createInstancedMesh({ mesh: Mesh.box(1, 1, 1), color: [0.8, 0.8, 0.8], capacity: 4, castsShadow: true, receivesShadow: true });
        if (c.bounds) node.setCullBounds([-20000, -1000, -20000], [20000, 2000, 20000]);
        if (c.hook) node.setShader({ module: hook, file: 'test_hook.bk' });
        node.setInstances(pose(0));
        // Frames (a moving batch set again each, forty at least) until nothing
        // is pending and no page is wanted: its pipelines in, the sun's pages
        // drawn.
        let img = null, x = 0, f = 0;
        const least = c.moving ? 40 : 4;
        assert(waitUntil(() => f >= least && scn.pendingWork().length === 0 && scn.cullStats().shadowPagesWanted === 0, {
            step: () => {
                if (c.moving) { x = 0.01 * (f % 2); node.setInstances(pose(x)); }
                img = scn.captureFrame();
                f++;
            },
        }), `${c.name}: the shadow settles (${f} frames: ${JSON.stringify(scn.pendingWork())})`);
        // The shadow: the ground 1.5 m past the box's -x face; the sunlit
        // ground as far past its +x face.
        const shade = lum(img, scn.projectLocal(-2.5, 0, 0));
        const lit = lum(img, scn.projectLocal(2.5, 0, 0));
        const st = scn.cullStats();
        console.log(`${c.name}: shade ${shade.toFixed(1)} lit ${lit.toFixed(1)} (moving ${st.shadowMoving.length})`);
        assert(shade < lit * 0.6, `${c.name}: the batch casts its shadow (shade ${shade.toFixed(1)}, lit ${lit.toFixed(1)})`);
        scn.destroyNode(node);
    }
}
