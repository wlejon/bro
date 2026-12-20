// A large blended cloud leaves out, before its sort, the splats the surfaces
// hide. The picture is the one with all of them, the first render of a view
// as the next (which sorts them all), and what hid them moving away under a
// still view shows them.

const S = 256;
const canvas = document.createElement('canvas');
canvas.setAttribute('width', String(S));
canvas.setAttribute('height', String(S));
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    const N = 80000;
    let seed = 5;
    const rnd = () => { seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0; return seed / 4294967296; };
    const cloud = {
        positions: new Float32Array(N * 3), scales: new Float32Array(N * 3), rotations: new Float32Array(N * 4),
        opacities: new Float32Array(N), sh: new Float32Array(N * 3), shDegree: 0,
    };
    for (let i = 0; i < N; i++) {
        const large = i % 50 === 0 ? 6 : 1;
        cloud.positions.set([rnd() * 2 - 1, rnd() * 2 - 1, rnd() * 2 - 1], i * 3);
        cloud.scales.set([0.02 * large * rnd(), 0.02 * large * rnd(), 0.02 * large * rnd()], i * 3);
        cloud.rotations.set([rnd() - 0.5, rnd() - 0.5, rnd() - 0.5, rnd()], i * 4);
        cloud.opacities[i] = 0.1 + 0.8 * rnd();
        cloud.sh.set([rnd() * 3 - 1.5, rnd() * 3 - 1.5, rnd() * 3 - 1.5], i * 3);
    }
    scene.createGaussianSplat({ cloud });
    // Walls through the cloud and before it, with edges for splats to reach
    // past; black, as light gathered over frames is not the same in any two
    // (and what is unlit is blended, and hides nothing from the sort).
    const bars = [];
    for (let i = 0; i < 5; i++) {
        bars.push(scene.createMesh({ mesh: Mesh.box(0.25, 3, 0.02), color: [0, 0, 0, 1], metallic: 1,
            position: [-1 + i * 0.5, 0, i % 2 ? 1.2 : 0.2] }));
    }
    const look = (a, d) => scene.setCamera({ fov: 45, near: 0.05, far: 100,
        position: [Math.sin(a) * d, 0.3, Math.cos(a) * d], target: [0, 0, 0], up: [0, 1, 0] });
    const shot = () => new Uint8ClampedArray(scene.captureFrame().data);
    const differ = (a, b, by) => {
        let n = 0;
        for (let i = 0; i < a.length; i++) if (Math.abs(a[i] - b[i]) > by) n++;
        return n;
    };
    look(0, 5);
    assert(perf.settle() !== false, 'the scene settles');

    for (const [a, d] of [[0.1, 4], [-0.5, 3], [0.3, 9], [0.05, 1.6]]) {
        look(a, d);
        const first = shot(), next = shot();
        assert(differ(first, next, 1) === 0, 'at ' + a + ', ' + d + ' the first render is as the next, ' +
            differ(first, next, 1) + ' values differ');
    }

    // Before all of it, then away, the view the same.
    const wall = scene.createMesh({ mesh: Mesh.box(6, 6, 0.05), color: [0, 0, 0, 1], metallic: 1, position: [0, 0, 1.5] });
    look(0, 3);
    const hidden = shot();
    wall.visible = false;
    const shown = shot(), whole = shot();
    assert(differ(hidden, shown, 8) > S * S / 2, 'the cloud shows once the wall is gone');
    assert(differ(shown, whole, 1) === 0, 'all of it');
    console.log('PASS: splats the surfaces hide are left out, and come back');
}
