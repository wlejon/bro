// Instances of a small mesh are drawn many at a time (a quad's 256 to one of
// the hardware's, and what is left over by itself). A hook cannot tell: each
// has its own row, its own number and its mesh's vertices, however many there
// are, and whichever of them the GPU has culled.

const SIZE = 320, SIDE = 32, STEP = SIZE / SIDE;
const canvas = document.createElement('canvas');
canvas.setAttribute('width', String(SIZE));
canvas.setAttribute('height', String(SIZE));
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    scene.setAmbient({ color: [0, 0, 0] });
    const fov = 40;
    scene.setCamera({ fov, near: 0.1, far: 100, position: [0, 0, SIDE / 2 / Math.tan(fov * Math.PI / 360)], target: [0, 0, 0] });

    // One quad in the middle of each cell of the picture; green where the
    // hook's own numbers are the ones its row was written with.
    const quad = new Mesh({ positions: new Float32Array([-0.4, -0.4, 0, 0.4, -0.4, 0, 0.4, 0.4, 0, -0.4, 0.4, 0]), normals: new Float32Array([0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1]), indices: new Uint32Array([0, 1, 2, 0, 2, 3]) });
    const module = `
        module hook;
        import mesh;
        pub fn vertex(v_in: mesh::Vertex) -> mesh::Vertex {
            var v = v_in;
            let k = v.vertex_index;
            let x = select(k == 1 || k == 2, 0.4, -0.4);
            let y = select(k >= 2, 0.4, -0.4);
            let mine = k >= 0 && k < 4 && abs(v.pos.x - x) < 0.001 && abs(v.pos.y - y) < 0.001;
            v.color = vec4<f32>(v.instance_color.x, select(mine, 1.0, 0.0), select((v.instance_index as f32) == v.instance_color.w, 1.0, 0.0), 1.0);
            return v;
        }
        pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
            var out = s;
            out.base_color = vec3<f32>(0.0);
            out.roughness = 1.0;
            out.emissive = v.color.xyz;
            return out;
        }`;
    const check = (count, gone) => {
        const rows = new Float32Array(16 * count), spheres = new Float32Array(4 * count), tint = (k) => ((k * 7) % 13) / 13;
        for (let k = 0; k < count; k++) {
            const x = k % SIDE + 0.5 - SIDE / 2, y = SIDE / 2 - Math.floor(k / SIDE) - 0.5;
            rows.set([1, 0, 0, x, 0, 1, 0, y, 0, 0, 1, 0, tint(k), 0, 0, k], 16 * k);
            spheres.set([x, y, 0, gone(k) ? -1 : 0.6], 4 * k);
        }
        const node = scene.createInstancedMesh({ mesh: quad, instances: rows });
        node.setShader({ module });
        node.setCullBounds([-SIDE, -SIDE, -1], [SIDE, SIDE, 1]);
        const culled = bro.kernel.available && bro.kernel.gpu;
        if (culled) node.setInstanceCullSpheres(bro.kernel.createBuffer(spheres));
        const s = perf.settle();
        assert(s.settled, `${count} instances settle: ${JSON.stringify(s.pending)}`);
        const img = scene.captureFrame();
        const wrong = [];
        for (let k = 0; k < SIDE * SIDE; k++) {
            const at = 4 * (Math.floor((Math.floor(k / SIDE) + 0.5) * STEP) * SIZE + Math.floor((k % SIDE + 0.5) * STEP));
            const got = [...img.data.slice(at, at + 3)], there = k < count && !(culled && gone(k));
            const want = there ? [255 * tint(k), 255, 255] : [0, 0, 0];
            if (got.some((c, i) => Math.abs(c - want[i]) > 6)) wrong.push(`${k}: ${got} for ${want.map(Math.round)}`);
        }
        assert(wrong.length === 0, `${count} quads, each as its row has it; ${wrong.length} wrong, ${wrong.slice(0, 4).join('; ')}`);
        scene.destroyNode(node);
    };
    const none = () => false;
    check(1, none);
    check(255, none);
    check(256, none);
    check(257, none);
    check(1000, none);
    check(1000, (k) => k % 3 === 0);
    check(1000, (k) => k !== 700);
}
