// Reflection probes, beyond capture and box projection
// (test_reflection_probe.js):
//   - faces are captured LIT: white walls in a room with no light reflect
//     nothing, and a red lamp in the room turns the reflection red (an unlit
//     capture would show the walls' white base colour either way); a capture
//     spread over frames shows the previous one until its last face is in;
//   - a mesh that is not `probed` is in no capture;
//   - overlapping probes: a mesh takes the highest-priority probe whose box
//     holds it, ties going to the smaller box;
//   - the floor is captured: a plane under a lone sphere shows in the
//     sphere's lower half once the probe captures it.
// The mirror sphere is metallic with no IBL environment and no ambient, so
// without a probe it is black and any colour it shows comes from a probe.
// One 64x64 scene serves every case; each removes what it made.

const SIZE = 64, RES = 32;
const cv = document.createElement('canvas');
cv.setAttribute('width', String(SIZE));
cv.setAttribute('height', String(SIZE));
document.body.appendChild(cv);
flush();
const sc = cv.getContext('scene');

// A closed 10-unit room, every wall made with `opts`, and the mirror sphere
// in it; returns the walls and every node made.
function room(opts) {
    const walls = [];
    const wall = (x, y, z, sx, sy, sz) => walls.push(sc.createMesh(Object.assign({
        mesh: Mesh.box(sx, sy, sz), x, y, z,
    }, opts)));
    wall(0, -5, 0, 10.4, 0.2, 10.4);
    wall(0, 5, 0, 10.4, 0.2, 10.4);
    wall(-5, 0, 0, 0.2, 10.4, 10.4);
    wall(5, 0, 0, 0.2, 10.4, 10.4);
    wall(0, 0, -5, 10.4, 10.4, 0.2);
    wall(0, 0, 5, 10.4, 10.4, 0.2);
    const sphere = sc.createMesh({ mesh: Mesh.sphere(1), x: 0.8, y: 0, z: 0, color: [1, 1, 1, 1], metallic: 1, roughness: 0.05 });
    return { walls, all: walls.concat([sphere]) };
}
const drop = (nodes) => { for (const n of nodes) sc.destroyNode(n); };

function regionRGB(img, x0, y0, x1, y1) {
    let r = 0, g = 0, b = 0, n = 0;
    for (let y = y0; y < y1; y++) {
        for (let x = x0; x < x1; x++) {
            const i = (y * img.width + x) * 4;
            r += img.data[i]; g += img.data[i + 1]; b += img.data[i + 2]; n++;
        }
    }
    return { r: r / n, g: g / n, b: b / n };
}
const center = (img) => regionRGB(img, 30, 30, 34, 34);
const fmt = (c) => `(${c.r.toFixed(0)},${c.g.toFixed(0)},${c.b.toFixed(0)})`;

if (!sc) {
    missingGpuContext('scene');
} else {
    sc.setToneMap({ mode: 'linear', gamma: 1.0 });
    sc.setCamera({ fov: 60, near: 0.1, far: 100, position: [0.8, 0, 3.5], target: [0.8, 0, 0] });
    sc.createLight({ type: 'directional', intensity: 0 });
    sc.setAmbient({ color: [0, 0, 0] });

    // =====================================================================
    // Lit capture.
    // =====================================================================
    {
        const r = room({ color: [1, 1, 1, 1], roughness: 1 });
        const p = sc.createReflectionProbe({ size: 10, resolution: RES, updateMode: 'manual' });
        p.capture();
        const dark = center(sc.captureFrame());
        assert(dark.r < 25 && dark.g < 25 && dark.b < 25,
            `an unlit room reflects nothing: ${fmt(dark)}`);

        const redLamp = sc.createLight({ type: 'point', position: [0, 0, 3], color: [1, 0, 0], intensity: 30, range: 20 });
        p.capture();
        const red = center(sc.captureFrame());
        assert(red.r > dark.r + 30 && red.r > red.g + 25,
            `a red lamp in the room reflects red: ${fmt(red)}`);

        // Spread over frames, it shows the last one until it is done.
        const greenLamp = sc.createLight({ type: 'point', position: [0, 0, 3], color: [0, 1, 0], intensity: 300, range: 20 });
        p.capture({ spread: true });
        for (let f = 0; f < 5; f++) {
            const still = center(sc.captureFrame());
            assert(still.r > still.g + 25, `face ${f} taken, and the red one yet shown: ${fmt(still)}`);
        }
        sc.captureFrame();
        const green = center(sc.captureFrame());
        assert(green.g > red.g + 100, `then the green over it: ${fmt(green)}`);
        drop(r.all.concat([p, redLamp, greenLamp]));
    }

    // =====================================================================
    // What is not `probed` is in no capture.
    // =====================================================================
    {
        const r = room({ color: [1, 0.1, 0.1, 1], emissive: 2 });
        const p = sc.createReflectionProbe({ size: 10, resolution: RES, updateMode: 'manual' });
        p.capture();
        const lit = center(sc.captureFrame());
        assert(r.walls.every((w) => w.probed === true), 'probed by default');
        for (const w of r.walls) w.probed = false;
        p.capture();
        const none = center(sc.captureFrame());
        assert(lit.r > none.r + 30, `the walls left out are not reflected: ${fmt(lit)} -> ${fmt(none)}`);
        drop(r.all.concat([p]));
    }

    // =====================================================================
    // Priority: probe A captures the room red, probe B after it turns green.
    // =====================================================================
    {
        const r = room({ color: [1, 0.1, 0.1, 1], emissive: 2 });
        const a = sc.createReflectionProbe({ size: 8, resolution: RES, updateMode: 'manual' });
        a.capture();
        flush();
        for (const w of r.walls) w.color = [0.1, 1, 0.1, 1];
        const b = sc.createReflectionProbe({ size: 10, resolution: RES, updateMode: 'manual' });
        b.capture();
        flush();

        const isRed = (c) => c.r > c.g + 30;
        const isGreen = (c) => c.g > c.r + 30;
        const tie = center(sc.captureFrame());
        assert(isRed(tie), `equal priority: the smaller box (red) wins ${fmt(tie)}`);
        b.priority = 1;
        const bWins = center(sc.captureFrame());
        assert(isGreen(bWins), `the higher priority (green) wins over the smaller box ${fmt(bWins)}`);
        a.priority = 2;
        const aWins = center(sc.captureFrame());
        assert(isRed(aWins), `raising the other probe's priority takes it back ${fmt(aWins)}`);
        assert(a.priority === 2 && b.priority === 1, 'priority reads back');
        drop(r.all.concat([a, b]));
    }

    // =====================================================================
    // The floor in the capture: a lit plane and nothing else.
    // =====================================================================
    {
        sc.createLight({ type: 'directional', direction: [0, -1, 0], intensity: 3 });
        sc.createMesh({ mesh: Mesh.sphere(1), x: 0.8, y: 0, z: 0, color: [1, 1, 1, 1], metallic: 1, roughness: 0.05 });
        const lower = (img) => regionRGB(img, 30, 42, 34, 45);
        const p = sc.createReflectionProbe({ size: 10, resolution: RES, updateMode: 'manual' });
        p.capture();
        const bare = lower(sc.captureFrame());

        sc.createMesh({ mesh: 'plane', halfW: 32, halfD: 32, y: -2, color: [0.6, 0.6, 0.6, 1] });
        flush();
        p.capture();
        const floor = lower(sc.captureFrame());
        const sum = (c) => c.r + c.g + c.b;
        assert(sum(bare) < 30, `no floor: the sphere's lower half reflects nothing ${fmt(bare)}`);
        assert(sum(floor) > sum(bare) + 60, `the probe captures the floor: ${fmt(bare)} -> ${fmt(floor)}`);
    }

    console.log('test_reflection_probe_lighting: OK');
}
