// The scene's blended splats against an exact picture of them, and how
// steadily they follow a moving eye.
//
// DiffTape.splatRender draws the same rows through the same camera by another
// path: each pixel over all the splats at it, in floats, none thinned or left
// out. The scene's are that picture near and far, where its cloud is thinned
// (gaussian_splat_project.bk); and as the eye backs away a little at a time
// the difference between the two changes no faster than it should: a splat
// that went or came at once would show as a step in it (a pop).

const S = 256;
const canvas = document.createElement('canvas');
canvas.setAttribute('width', String(S));
canvas.setAttribute('height', String(S));
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else if (!bro?.tensor?.createTape) {
    console.log('SKIP: bro.tensor.createTape unavailable');
} else if (bro.tensor.init(), String(bro.tensor.defaultDevice()).toLowerCase() === 'cpu') {
    skipTest('31 exact pictures of 150000 splats take a GPU: each is minutes on a 4-core CPU');
} else {
    let seed = 11;
    const rnd = () => { seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0; return seed / 4294967296; };
    const N = 150000, rows = new Float32Array(N * 16), s = 2.2 / Math.sqrt(N);
    for (let i = 0; i < N; i++) {
        // A patterned shell of flat splats, every size and turn.
        const y = 1 - 2 * (i + 0.5) / N, t = i * 2.399963229728653, r = Math.sqrt(1 - y * y);
        const p = [Math.cos(t) * r, y, Math.sin(t) * r], band = Math.sin(9 * p[0]) * Math.sin(9 * y) > 0 ? 0.8 : 0.1;
        rows.set([...p, 0.2 + 0.7 * rnd(), s * (0.3 + rnd()), s * (0.3 + rnd()), s * (0.3 + rnd()), 0,
            rnd() - 0.5, rnd() - 0.5, rnd() - 0.5, rnd(), band, 0.5 + 0.4 * y, 0.9 - band, 0], i * 16);
    }
    const splats = bro.tensor.createTensor(N, 16);
    splats.upload(rows);
    const node = scene.createGaussianSplat({ name: 'shell' });
    node.setSplatBuffer(bro.kernel.createBuffer(rows), N, { min: [-1, -1, -1], max: [1, 1, 1], maxSigma: 2 * s });
    const tape = bro.tensor.createTape();

    // The scene's picture less the exact one, rgb, and the pixels either has.
    const error = (d) => {
        scene.setCamera({ fov: 50, near: 0.05, far: 500, position: [0, 0.3 * d, d], target: [0, 0, 0], up: [0, 1, 0] });
        const ours = scene.captureTensor({ dtype: 'f32', target: 'hdr', width: S, height: S }).tensor.download();
        tape.begin();
        const exact = tape.splatRender(splats, scene, S, S).download();
        const diff = new Float32Array(S * S * 3);
        let seen = 0, sum = 0, square = 0, bias = 0;
        for (let i = 0, j = 0; i < S * S * 4; i += 4) {
            const has = exact[i + 3] > 0.02;
            if (has) seen++;
            for (let c = 0; c < 3; c++, j++) {
                diff[j] = ours[i + c] - exact[i + c];
                if (has) { sum += Math.abs(diff[j]); square += diff[j] * diff[j]; bias += diff[j]; }
            }
        }
        return { diff, seen, mean: sum / (3 * seen), rms: Math.sqrt(square / (3 * seen)), bias: bias / (3 * seen) };
    };
    error(3);
    assert(perf.settle() !== false, 'the scene settles');

    // Of 255. Whole to a distance of 3, then ever fewer of the splats.
    // (Darker by more than brighter: some GPUs, Apple's and AMD's, round every
    // blend in half floats down, which over many faint layers adds up.)
    for (const [d, mean, rms, bias, darker] of [[1.2, 0.5, 1, 0.3, 0.5], [3, 0.8, 1, 0.3, 0.9], [8, 4.5, 7, 1.5, 2.9],
        [16, 7.5, 11, 2.5, 3.4], [40, 8.5, 12, 2.5, 3]]) {
        const e = error(d), got = [e.mean, e.rms, e.bias].map((x) => (255 * x).toFixed(2));
        console.log('at ' + d + ': mean ' + got[0] + ', rms ' + got[1] + ', bias ' + got[2] + ' of 255, ' + e.seen + ' pixels');
        assert(255 * e.mean < mean && 255 * e.rms < rms && 255 * e.bias < bias && 255 * e.bias > -darker,
            'at ' + d + ' the scene draws the splats as they are, off by ' + got.join(', '));
    }
    for (const from of [6, 12]) {
        let last = error(from), most = 0;
        for (let k = 1; k <= 12; k++) {
            const e = error(from * (1 + 0.002 * k));
            for (let j = 0; j < e.diff.length; j++) most = Math.max(most, Math.abs(e.diff[j] - last.diff[j]));
            last = e;
        }
        console.log('from ' + from + ': at most ' + (255 * most).toFixed(1) + ' of 255 a step');
        assert(255 * most < 8, 'no splat pops as the eye backs away from ' + from + ', got ' + 255 * most);
    }
    console.log('PASS: the scene draws the splats an exact renderer does');
}
