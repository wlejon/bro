// Test scene.createGaussianSplat — exercises src/scene/nodes/gaussian_splat_node.cpp
// and the createGaussianSplat/savePly/splatCount bindings in
// scene subsystem. Builds an in-memory SoA cloud (the same shape
// bro.triposplat.generate returns) rather than depending on a real .ply asset,
// then round-trips it through savePly/path-load.

const os = require('os');
const path = require('path');
const fs = require('fs');

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '128');
canvas.setAttribute('height', '128');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else if (typeof scene.createGaussianSplat !== 'function') {
    assert(false, 'scene.createGaussianSplat is missing');
} else {
    scene.setCamera({
        fov: 60, near: 0.1, far: 100,
        position: [0, 0, 5], target: [0, 0, 0], up: [0, 1, 0],
    });

    // =====================================================================
    // Build a small synthetic SoA cloud: 5 splats, degree-0 SH (flat color).
    // =====================================================================
    const N = 5;
    const positions = new Float32Array([
        0, 0, 0,
        1, 0, 0,
        -1, 0, 0,
        0, 1, 0,
        0, -1, 0,
    ]);
    const scales = new Float32Array(N * 3).fill(0.1);
    const rotations = new Float32Array(N * 4);
    for (let i = 0; i < N; i++) rotations[i * 4 + 3] = 1; // identity quat xyzw
    const opacities = new Float32Array([1, 0.8, 0.6, 0.4, 0.2]);

    // Degree-0 SH: stride 3 (RGB DC term only). rgb = clamp(0, C0*dc + 0.5).
    // Pick dc so each splat comes out close to a distinct primary color.
    const C0 = 0.28209479177387814;
    const toDc = (v) => (v - 0.5) / C0;
    const sh = new Float32Array([
        toDc(1), toDc(1), toDc(1),   // white
        toDc(1), toDc(0), toDc(0),   // red
        toDc(0), toDc(1), toDc(0),   // green
        toDc(0), toDc(0), toDc(1),   // blue
        toDc(0.5), toDc(0.5), toDc(0.5), // gray
    ]);

    const cloud = { positions, scales, rotations, opacities, sh, shDegree: 0 };

    const node = scene.createGaussianSplat({
        cloud, name: 'splats', x: 1, y: 2, z: 3, scale: 2,
    });

    assert(node !== null && node !== undefined, 'createGaussianSplat returns node');
    assert(node.type === 'gaussianSplat', 'node type is gaussianSplat');
    assert(node.splatCount === N, 'splatCount reflects cloud size, got ' + node.splatCount);
    assert(node.name === 'splats', 'name reflects opts.name');

    const pos = node.position;
    assert(Array.isArray(pos), 'position is array');
    assert(Math.abs(pos[0] - 1) < 0.01, 'position.x = 1');
    assert(Math.abs(pos[1] - 2) < 0.01, 'position.y = 2');
    assert(Math.abs(pos[2] - 3) < 0.01, 'position.z = 3');

    // Move it back to the origin so it's actually in the camera frustum, then
    // force a real frame — this exercises depth sort + SH evaluation + the
    // EWA splat shader end to end, not just bookkeeping.
    node.position = [0, 0, 0];
    flush();
    flush();

    // Non-splat nodes report splatCount 0 rather than throwing.
    const box = scene.createMesh({ mesh: 'box' });
    assert(box.splatCount === 0, 'non-splat node splatCount is 0');

    // =====================================================================
    // savePly write-back + path reload round-trip
    // =====================================================================
    assert(typeof node.savePly === 'function', 'savePly is a function');
    const plyPath = path.join(os.tmpdir(), 'bro_test_splat_' + Date.now() + '.ply');
    const saved = node.savePly(plyPath);
    assert(saved === true, 'savePly returns true');
    assert(fs.existsSync(plyPath), 'savePly writes a file');
    const stat = fs.statSync(plyPath);
    assert(stat.size > 0, 'saved ply has content');

    const reloaded = scene.createGaussianSplat({ path: plyPath, name: 'reloaded' });
    assert(reloaded !== null, 'createGaussianSplat({path}) returns node');
    assert(reloaded.type === 'gaussianSplat', 'reloaded node type is gaussianSplat');
    assert(reloaded.splatCount === N, 'reloaded splatCount matches original, got ' + reloaded.splatCount);
    flush();

    // savePly on a non-splat node throws.
    let threw = false;
    try { box.savePly(plyPath); } catch (e) { threw = true; }
    assert(threw, 'savePly throws on a non-splat node');

    // savePly on an empty splat cloud throws.
    const empty = scene.createGaussianSplat({ name: 'empty' });
    assert(empty.splatCount === 0, 'splat node with no cloud has splatCount 0');
    let emptyThrew = false;
    try { empty.savePly(path.join(os.tmpdir(), 'bro_test_splat_empty.ply')); } catch (e) { emptyThrew = true; }
    assert(emptyThrew, 'savePly throws on an empty splat cloud');

    // =====================================================================
    // Lifecycle
    // =====================================================================
    node.destroy();
    assert(node.splatCount === 0, 'splatCount is 0 after destroy');
    assert(node.type === undefined, 'type is undefined after destroy');

    reloaded.destroy();
    box.destroy();
    empty.destroy();

    fs.unlinkSync(plyPath);

    // =====================================================================
    // Node transform: position / rotation / uniform scale apply to the
    // cloud (splat centers are node-local; the pipeline applies the node's
    // world matrix). Analytic screen positions: camera at (0,0,5) looking
    // at the origin, fov 60, 128 px -> world (x,0,0) lands at
    // px = 64 + (x / 5) * (64 / tan(30 deg)) = 64 + 22.17 * x.
    // =====================================================================
    const diffCount = (a, b, tol) => {
        if (a.width !== b.width || a.height !== b.height) return a.width * a.height;
        let n = 0;
        for (let i = 0; i < a.data.length; i += 4) {
            if (Math.abs(a.data[i]     - b.data[i])     > tol ||
                Math.abs(a.data[i + 1] - b.data[i + 1]) > tol ||
                Math.abs(a.data[i + 2] - b.data[i + 2]) > tol ||
                Math.abs(a.data[i + 3] - b.data[i + 3]) > tol) n++;
        }
        return n;
    };
    const patchMaxAlpha = (img, cx, cy, r) => {
        let m = 0;
        for (let y = cy - r; y <= cy + r; y++) {
            for (let x = cx - r; x <= cx + r; x++) {
                if (x < 0 || y < 0 || x >= img.width || y >= img.height) continue;
                m = Math.max(m, img.data[(y * img.width + x) * 4 + 3]);
            }
        }
        return m;
    };
    const oneSplat = (x, y, z) => {
        const positions = new Float32Array([x, y, z]);
        const scales = new Float32Array(3).fill(0.1);
        const rotations = new Float32Array([0, 0, 0, 1]);
        const opacities = new Float32Array([1]);
        const sh = new Float32Array(3).fill((1 - 0.5) / C0); // white
        return { positions, scales, rotations, opacities, sh, shDegree: 0 };
    };

    scene.setToneMap({ mode: 'linear', gamma: 1.0 });

    // Golden: a world-space cloud at (2,0,0) with an identity node transform
    // (the pre-fix common case, e.g. PLY-loaded clouds).
    const baked = scene.createGaussianSplat({ cloud: oneSplat(2, 0, 0) });
    const imgBaked = scene.captureFrame();
    assert(patchMaxAlpha(imgBaked, 108, 64, 5) > 128,
        'baked world-space splat renders at the analytic position (108,64)');
    baked.destroy();

    // Same cloud at the local origin, moved by the NODE transform: must land
    // in the same place and vacate the origin.
    const moved = scene.createGaussianSplat({ cloud: oneSplat(0, 0, 0) });
    const imgAtOrigin = scene.captureFrame();
    assert(patchMaxAlpha(imgAtOrigin, 64, 64, 5) > 128, 'splat visible at origin before move');
    assert(patchMaxAlpha(imgAtOrigin, 108, 64, 5) === 0, 'target region empty before move');

    moved.position = [2, 0, 0];
    const imgMoved = scene.captureFrame();
    assert(patchMaxAlpha(imgMoved, 108, 64, 5) > 128,
        'node position moves the splat to the analytic position (108,64)');
    assert(patchMaxAlpha(imgMoved, 64, 64, 5) === 0, 'splat vacated the origin');
    const ndEquiv = diffCount(imgBaked, imgMoved, 2);
    assert(ndEquiv === 0,
        `node-transformed splat matches the world-space golden (diff pixels ${ndEquiv})`);
    moved.destroy();

    // Rotation: local (1.5,0,0) spun 180 deg about Z lands at world (-1.5,0,0)
    // -> screen x mirrors 97 -> 31 (both on the y=64 row, so no dependence on
    // capture row order).
    const rot = scene.createGaussianSplat({ cloud: oneSplat(1.5, 0, 0) });
    const imgPreRot = scene.captureFrame();
    assert(patchMaxAlpha(imgPreRot, 97, 64, 5) > 128, 'splat right of center before rotation');
    rot.rotation = Math.PI;
    const imgRot = scene.captureFrame();
    assert(patchMaxAlpha(imgRot, 31, 64, 5) > 128,
        'node rotation carries the splat to the mirrored position (31,64)');
    assert(patchMaxAlpha(imgRot, 97, 64, 5) === 0, 'splat vacated the pre-rotation position');
    rot.destroy();

    // Uniform scale: local (1,0,0) at node scale 2 lands at world (2,0,0).
    const scaled = scene.createGaussianSplat({ cloud: oneSplat(1, 0, 0), scale: 2 });
    const imgScaled = scene.captureFrame();
    assert(patchMaxAlpha(imgScaled, 108, 64, 5) > 128,
        'uniform node scale scales splat positions (1 * 2 -> 108,64)');
    assert(patchMaxAlpha(imgScaled, 86, 64, 3) === 0,
        'nothing left at the unscaled position (86,64)');
    scaled.destroy();

    // Orientation: a splat stretched along local X and turned 45 degrees
    // about Z lies along the world (1,1) diagonal, so on screen it runs from
    // lower left to upper right (image rows count down from the top).
    const diag = oneSplat(0, 0, 0);
    diag.scales = new Float32Array([0.6, 0.04, 0.04]);
    diag.rotations = new Float32Array([0, 0, Math.sin(Math.PI / 8), Math.cos(Math.PI / 8)]);
    const tilted = scene.createGaussianSplat({ cloud: diag });
    const imgTilted = scene.captureFrame();
    const alphaAt = (x, y) => imgTilted.data[(y * imgTilted.width + x) * 4 + 3];
    const along = Math.min(alphaAt(72, 56), alphaAt(56, 72));
    const across = Math.max(alphaAt(56, 56), alphaAt(72, 72));
    assert(along > 100 && across < along / 4,
        `a splat along world (1,1) runs up-right on screen (along ${along}, across ${across})`);
    tilted.destroy();

    // Depth testing against opaque geometry without writing depth between splats:
    // Camera is at (0, 0, 5) looking at the origin.
    const redCloud = oneSplat(0, 0, 0);
    redCloud.sh = new Float32Array([(1 - 0.5) / C0, (0 - 0.5) / C0, (0 - 0.5) / C0]);
    const depthSplat = scene.createGaussianSplat({ cloud: redCloud });
    const occluder = scene.createMesh({
        mesh: 'box',
        halfW: 1,
        halfH: 1,
        halfD: 0.1,
        z: -2, // behind splat
        color: [0, 1, 0, 1],
        emissive: 1,
    });
    const imgSplatFront = scene.captureFrame();
    const centerIdx = (64 * imgSplatFront.width + 64) * 4;
    assert(imgSplatFront.data[centerIdx] > imgSplatFront.data[centerIdx + 1],
        'splat in front of opaque mesh remains visible');

    occluder.position = [0, 0, 2]; // in front of splat
    const imgMeshFront = scene.captureFrame();
    assert(imgMeshFront.data[centerIdx + 1] > imgMeshFront.data[centerIdx] &&
           imgMeshFront.data[centerIdx + 1] > 100,
        'opaque mesh in front of splat depth-occludes it');
    occluder.destroy();
    depthSplat.destroy();

    // A splat covers its own area however small it is on screen: the alpha it
    // leaves, summed over the pixels, is 2 pi sigma^2 px^2 above and below a
    // pixel alike (64 / tan 30 deg / 5 = 22.17 px a unit here).
    const sumAlpha = () => {
        const img = scene.captureFrame();
        let sum = 0;
        for (let i = 3; i < img.data.length; i += 4) sum += img.data[i];
        return sum / 255;
    };
    for (const sigmaPx of [4, 1, 0.4]) {
        const small = oneSplat(0, 0, 0);
        small.scales = new Float32Array(3).fill(sigmaPx / 22.17);
        const node = scene.createGaussianSplat({ cloud: small });
        const got = sumAlpha(), want = 2 * Math.PI * sigmaPx * sigmaPx;
        assert(Math.abs(got - want) < 0.12 * want,
            `a splat of sigma ${sigmaPx} px covers ${got.toFixed(2)} px of ${want.toFixed(2)}`);
        node.destroy();
    }

    // Many faint splats add up: 400 at one point, each of a tenth of a
    // percent, cover a third of the pixel there. (Less a little on a GPU that
    // rounds each blend into the half-float target down, as Apple's do: half
    // a unit of 2^-12 a layer past a quarter, 0.04 in all at the most.)
    {
        const M = 400;
        const faint = scene.createGaussianSplat({ cloud: {
            positions: new Float32Array(M * 3),
            scales: new Float32Array(M * 3).fill(0.3),
            rotations: new Float32Array(M * 4).map((_, i) => (i % 4 === 3 ? 1 : 0)),
            opacities: new Float32Array(M).fill(0.001),
            sh: new Float32Array(M * 3).fill(0.5 / C0),
            shDegree: 0,
        } });
        const a = patchMaxAlpha(scene.captureFrame(), 64, 64, 1) / 255;
        const off = a - (1 - Math.pow(0.999, M));
        assert(off < 0.03 && off > -0.04, `faint splats add up (${a.toFixed(3)})`);
        faint.destroy();
    }

    // Order: 3000 opaque discs in a stack, given shuffled, show the nearest's
    // colour from the front and the farthest's from behind.
    const setEye = (z) => scene.setCamera({ fov: 60, near: 0.1, far: 100, position: [0, 0, z], target: [0, 0, 0], up: [0, 1, 0] });
    const stackRows = (M) => {
        const rows = new Float32Array(M * 16);
        for (let i = 0; i < M; i++) {
            const k = (i * 1237) % M, o = i * 16;   // k: its place in the stack
            rows.set([0, 0, (k / (M - 1) - 0.5) * 2, 1, 0.5, 0.5, 0.0001, 0, 0, 0, 0, 1,
                      k === M - 1 ? 1 : 0, k === 0 ? 1 : 0, 0, 0], o);
        }
        return rows;
    };
    const centre = () => { const img = scene.captureFrame(); return Array.from(img.data.slice(centerIdx, centerIdx + 3)); };
    {
        const M = 3000;
        const buf = bro.kernel.createBuffer(stackRows(M));
        const node = scene.createGaussianSplat({ name: 'stack' });
        node.setSplatBuffer(buf, M, { min: [-1, -1, -1], max: [1, 1, 1], maxSigma: 0.5 });
        const front = centre();
        assert(front[0] > 200 && front[1] < 20, `the nearest of the stack shows from the front (${front})`);
        setEye(-5);
        const back = centre();
        assert(back[1] > 200 && back[0] < 20, `the other end shows from behind (${back})`);
        setEye(5);

        // A kernel's write to the bound buffer shows with nothing else moved.
        centre();
        const paint = bro.kernel.compile(`
            @kernel @grid(1) pub fn paint(g: grid<1>, rows: rw_store<f32, 1>) {
                let o = g.x() * 16;
                rows[o + 12] = 0.0; rows[o + 13] = 0.0; rows[o + 14] = 1.0;
            }`);
        paint.kernel('paint').dispatch([M], buf);
        const blue = centre();
        assert(blue[2] > 200 && blue[0] < 20, `a kernel's write to the splats shows (${blue})`);
        node.destroy();
    }

    // View-dependent colour: a degree-1 cloud whose red follows z in the
    // direction of sight (1 looking down +z, 0 looking down -z).
    {
        const cloud = oneSplat(0, 0, 0);
        cloud.scales = new Float32Array(3).fill(0.5);
        cloud.shDegree = 1;
        cloud.sh = new Float32Array(12);
        cloud.sh[6] = 0.5 / 0.4886025119029199;
        const node = scene.createGaussianSplat({ cloud });
        const towardMinus = centre();
        setEye(-5);
        const towardPlus = centre();
        setEye(5);
        assert(towardMinus[0] < 12 && towardPlus[0] > 240 && Math.abs(towardPlus[1] - towardMinus[1]) < 4,
            `colour follows the direction of sight (${towardMinus} and ${towardPlus})`);
        node.destroy();
    }

    // Table rows through syncToGaussianSplat: a row's scale and rotation are
    // the splat's own (the same tilted splat as above).
    {
        const tbl = bro.table.create({ px: 'f32', py: 'f32', pz: 'f32', qx: 'f32', qy: 'f32', qz: 'f32', qw: 'f32',
                                       sx: 'f32', sy: 'f32', sz: 'f32' });
        tbl.insert({ px: 0, py: 0, pz: 0, qx: 0, qy: 0, qz: Math.sin(Math.PI / 8), qw: Math.cos(Math.PI / 8),
                     sx: 0.6, sy: 0.04, sz: 0.04 });
        const node = scene.createGaussianSplat({ name: 'from_table' });
        const res = tbl.syncToGaussianSplat(node);
        assert(res.count === 1, 'syncToGaussianSplat count');
        const img = scene.captureFrame();
        const at = (x, y) => img.data[(y * img.width + x) * 4 + 3];
        const on = Math.min(at(72, 56), at(56, 72)), off = Math.max(at(56, 56), at(72, 72));
        assert(on > 100 && off < on / 4, `a table row's scale and rotation are the splat's (along ${on}, across ${off})`);
        node.destroy();
    }
    flush();
}

document.body.removeChild(canvas);
