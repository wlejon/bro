// Splats drawn as a surface (GaussianSplatNode `opaque`): a ball of them is
// lit as the same ball's mesh is, near (quads), at a middle distance and far
// (thinned); it and a mesh hide one another; a bound buffer draws alike; and
// the node goes back to a blended cloud.

const S = 256;
const canvas = document.createElement('canvas');
canvas.setAttribute('width', String(S));
canvas.setAttribute('height', String(S));
document.body.appendChild(canvas);
flush();

// They are drawn so with 64-bit atomics in buffers (Metal, through MoltenVK,
// has none): without, the node stays a blended cloud.
const atomics64 = () => {
    try {
        bro.kernel.compile(`
            @kernel @grid(1)
            fn k_most(g: grid<1>, words: rw_store<u64, 1>) { words.atomic_max(0, 1u64); }
        `).kernel('k_most').dispatch(1, bro.kernel.createBuffer(8));
        return true;
    } catch (e) {
        if (!/atomic/i.test(e.message)) throw e;
        return false;
    }
};

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else if (!atomics64()) {
    skipTest('test_opaque_splat: no 64-bit buffer atomics');
} else {
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    scene.createLight({ type: 'directional', direction: [-0.5, -1, -0.6], intensity: 2, castsShadow: false });
    const C0 = 0.28209479177387814, COLOR = [0.6, 0.35, 0.2];
    const N = 40000;
    const cloud = {
        positions: new Float32Array(N * 3), scales: new Float32Array(N * 3), rotations: new Float32Array(N * 4),
        opacities: new Float32Array(N).fill(1), sh: new Float32Array(N * 3), shDegree: 0,
    };
    const rows = new Float32Array(N * 16);
    const s = 0.66 * Math.sqrt(4 * Math.PI / N);
    for (let i = 0; i < N; i++) {
        const y = 1 - 2 * (i + 0.5) / N, t = i * 2.399963229728653, r = Math.sqrt(1 - y * y);
        const n = [Math.cos(t) * r, y, Math.sin(t) * r];
        const l = Math.hypot(n[1], n[0], 1 + n[2]) || 1;
        const q = [-n[1] / l, n[0] / l, 0, (1 + n[2]) / l];   // turns z to n
        cloud.positions.set(n, i * 3);
        cloud.scales.set([s, s, s * 0.1], i * 3);
        cloud.rotations.set(q, i * 4);
        cloud.sh.set(COLOR.map((c) => (c - 0.5) / C0), i * 3);
        rows.set([...n, 1, s, s, s * 0.1, 0, ...q, ...COLOR, 0], i * 16);
    }
    const ball = scene.createMesh({ mesh: Mesh.sphere(1, 128, 96), color: [...COLOR, 1], roughness: 0.6 });
    const splats = scene.createGaussianSplat({ cloud, opaque: { roughness: 0.6, oriented: true } });
    const look = (d) => scene.setCamera({
        fov: 40, near: 0.05, far: 500, position: [0, 0.25 * d, d], target: [0, 0, 0], up: [0, 1, 0],
    });
    const shot = () => {
        assert(perf.settle() !== false, 'the scene settles');
        return new Uint8ClampedArray(scene.captureFrame().data);
    };
    const only = (node) => { ball.visible = node === ball; splats.visible = node === splats; };
    // Over the pixels `a` covers with its neighbours four away.
    const compare = (a, b) => {
        let sum = 0, n = 0, specks = 0, holes = 0;
        for (let y = 4; y < S - 4; y++) for (let x = 4; x < S - 4; x++) {
            const p = (y * S + x) * 4;
            if ([0, -4, 4, -4 * S, 4 * S].some((o) => a[p + o * 4 + 3] < 255)) continue;
            n++;
            if (b[p + 3] < 255) { holes++; continue; }
            const e = (Math.abs(a[p] - b[p]) + Math.abs(a[p + 1] - b[p + 1]) + Math.abs(a[p + 2] - b[p + 2])) / 3;
            sum += e;
            if (e > 24) specks++;
        }
        return { mean: sum / n, n, specks, holes };
    };

    const props = splats.opaque;
    assert(Math.abs(props.roughness - 0.6) < 1e-6 && props.metallic === 0 && props.oriented === true,
        'opaque reads back, got ' + JSON.stringify(props));

    for (const d of [1.3, 5, 20]) {
        look(d);
        only(ball);
        const mesh = shot();
        only(splats);
        const c = compare(mesh, shot());
        assert(c.n > 100, 'the ball shows at ' + d + ', got ' + c.n);
        assert(c.holes === 0, 'the splats are closed at ' + d + ', got ' + c.holes + ' holes of ' + c.n);
        assert(c.mean < 2, 'lit as the mesh at ' + d + ', got ' + c.mean.toFixed(2));
        assert(c.specks <= c.n * 0.005, 'few pixels stand out at ' + d + ', got ' + c.specks + ' of ' + c.n);
    }

    // A mesh through the middle hides the ball's far half, and the near half hides it.
    look(5);
    only(splats);
    const centre = (S / 2 * S + S / 2) * 4;
    const bar = scene.createMesh({ mesh: Mesh.box(0.1, 0.1, 4), color: [0, 0, 1, 1], unlit: true });
    bar.position = [0, 0, -2.2];
    let px = shot();
    assert(px[centre] > px[centre + 2], 'a mesh behind the splats is hidden, got ' + px.slice(centre, centre + 3));
    bar.position = [0, 0.5, 2];   // on the line of sight, which comes down from above
    px = shot();
    assert(px[centre + 2] > px[centre] + 50, 'a mesh in front hides them, got ' + px.slice(centre, centre + 3));
    bar.destroy();

    const held = shot();
    const buffer = bro.kernel.createBuffer(rows);
    splats.setSplatBuffer(buffer, N, { min: [-1, -1, -1], max: [1, 1, 1], maxSigma: s });
    const c = compare(held, shot());
    assert(c.holes === 0 && c.mean < 1, 'a bound buffer draws as the cloud does, got ' + JSON.stringify(c));

    // A disc the eye is nearly on keeps its outline: each pixel's ray against it.
    {
        const R = 1, sigma = R / Math.sqrt(2 * Math.log(2));
        const disc = scene.createGaussianSplat({ opaque: true, cloud: {
            positions: new Float32Array(3), scales: new Float32Array([sigma, sigma, sigma * 0.001]),
            rotations: new Float32Array([0, 0, 0, 1]), opacities: new Float32Array([1]), sh: new Float32Array(3), shDegree: 0 } });
        ball.visible = splats.visible = false;
        const eye = [0, 0.9, 0.5], to = [0, -0.6, 0], half = Math.tan(45 * Math.PI / 180);
        scene.setCamera({ fov: 90, near: 0.05, far: 50, position: eye, target: to, up: [0, 1, 0] });
        const image = shot();
        const l = Math.hypot(to[1] - eye[1], to[2] - eye[2]), f = [0, (to[1] - eye[1]) / l, (to[2] - eye[2]) / l];
        const up = [0, -f[2], f[1]];
        let wrong = 0, inside = 0;
        for (let y = 0; y < S; y++) for (let x = 0; x < S; x++) {
            const a = (2 * (x + 0.5) / S - 1) * half, b = (1 - 2 * (y + 0.5) / S) * half;
            const ray = [a, f[1] + up[1] * b, f[2] + up[2] * b], t = -eye[2] / ray[2];
            const r = t > 0.02 ? Math.hypot(ray[0] * t, eye[1] + ray[1] * t) : Infinity;
            if (r < R) inside++;
            if (Math.abs(r - R) > 0.03 && (r < R) !== (image[(y * S + x) * 4 + 3] > 127)) wrong++;
        }
        assert(inside > 1000 && wrong < 40, 'a splat at the eye is the disc it is, got ' + wrong + ' wrong of ' + inside);
        disc.destroy();
        splats.visible = true;
        look(5);
    }

    splats.opaque = false;
    assert(splats.opaque === false, 'opaque reads false');
    px = shot();
    assert(Math.abs(px[centre] - 255 * COLOR[0]) < 12, 'blended, its own colour shows, got ' + px[centre]);
}
