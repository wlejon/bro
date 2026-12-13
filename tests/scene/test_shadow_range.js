// shadowRange, read back as pixels and page draws: a 2 x 2 m card 2 m up
// under a sun straight above, 3 m from the eye. 'all' and 'near'
// shadow the ground under it; 'far' (the cached pages past the sway level
// alone) leaves the ground near the eye lit. A card that comes and goes
// casting 'all' redraws cached pages; casting 'near' it redraws none.
// The option and accessor read back, on meshes and instanced meshes.
// One scene throughout; each card is destroyed when its case is done.

function patch(img, cx, cy, r) {
    const s = [0, 0, 0];
    let n = 0;
    for (let y = cy - r; y <= cy + r; y++) {
        for (let x = cx - r; x <= cx + r; x++) {
            if (x < 0 || y < 0 || x >= img.width || y >= img.height) continue;
            const i = (y * img.width + x) * 4;
            for (let c = 0; c < 3; c++) s[c] += img.data[i + c];
            n++;
        }
    }
    return (s[0] + s[1] + s[2]) / (3 * Math.max(1, n));
}

function card() {
    return new Mesh({
        positions: new Float32Array([-1, 0, -1, 1, 0, -1, 1, 0, 1, -1, 0, 1]),
        indices: new Uint32Array([0, 2, 1, 0, 3, 2]),
        normals: new Float32Array([0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0]),
    });
}

// The ground's pixels must read the sway level or finer (a few millimetres
// a pixel), where a near caster's shadow lies: a narrow view of just the two
// patches read, rather than a wide view on a large canvas. (Measured: this
// view through a 50° fov stops reading that level below about 160 px; 20°
// on 128 px is as fine as 50° on about 340.)
const SIZE = 128;
const cv = document.createElement('canvas');
cv.setAttribute('width', String(SIZE));
cv.setAttribute('height', String(SIZE));
document.body.appendChild(cv);
flush();
const scn = cv.getContext('scene');

// Frames until the cached pages are all drawn (none wanted or drawn three
// frames running).
function settle() {
    let quiet = 0;
    for (let i = 0; i < 300 && quiet < 3; i++) {
        scn.captureFrame();
        const st = scn.cullStats();
        quiet = st.shadowPagesDrawn === 0 && st.shadowPagesWanted === 0 ? quiet + 1 : 0;
    }
    assert(quiet >= 3, 'the shadow pages settle');
}

// The ground under the card (past its +z edge, seen from above it) and open
// ground beside it.
function look() {
    const img = scn.captureFrame();
    const bias = scn.cullStats().shadowFootprintBias;
    assert(!bias, `the sun's shadow is read at the pixels' own level (footprint bias ${bias})`);
    const at = (x, y, z) => {
        const p = scn.projectLocal(x, y, z);
        assert(p && !p.behind && p.x >= 2 && p.y >= 2 && p.x < SIZE - 2 && p.y < SIZE - 2,
               `(${x}, ${y}, ${z}) is on screen`);
        return patch(img, Math.round(p.x), Math.round(p.y), 2);
    };
    return { under: at(0, 0, 0.6), open: at(0, 0, 1.6) };
}

const GREY = { color: [0.5, 0.5, 0.5], doubleSided: true, y: 2 };

if (!scn) {
    missingGpuContext('scene');
} else {
    scn.setCamera({ fov: 20, near: 0.1, far: 80, position: [0, 3.5, 3], target: [0, 0, 1.1] });
    scn.setToneMap({ mode: 'linear', gamma: 1.0 });
    scn.setAmbient([0.02, 0.02, 0.02]);
    scn.createMesh({ mesh: 'plane', halfW: 12, halfD: 12, color: [0.8, 0.8, 0.8], roughness: 1, castsShadow: false });
    const sun = scn.createLight({ type: 'directional', direction: [0, -1, 0], intensity: 3 });
    sun.castsShadow = true;

    for (const range of ['all', 'near', 'far']) {
        const m = scn.createMesh(Object.assign({ mesh: card(), shadowRange: range }, GREY));
        assert(m.shadowRange === range, `${range}: the option reads back (${m.shadowRange})`);
        settle();
        const v = look();
        console.log(`${range}: under ${v.under.toFixed(1)}, open ${v.open.toFixed(1)}`);
        assert(v.open > 60, `${range}: the open ground is sunlit (${v.open.toFixed(1)})`);
        if (range === 'far') {
            assert(v.under > v.open * 0.8, `far: the ground near the eye is lit under the card (${v.under.toFixed(1)} vs ${v.open.toFixed(1)})`);
        } else {
            assert(v.under < v.open * 0.35, `${range}: the ground under the card is shadowed (${v.under.toFixed(1)} vs ${v.open.toFixed(1)})`);
        }
        m.destroy();
    }

    // Coming and going: the cached pages a card's arrival redraws (a still
    // caster taller than it already there, as the scene's depth range).
    scn.createMesh(Object.assign({ mesh: card() }, GREY, { x: -6, y: 4 }));
    for (const range of ['all', 'near']) {
        settle();
        // (The first arrival is not counted: the overlay it is drawn into
        // makes pages needed that were not, and they are drawn once.)
        let drawn = 0;
        for (let i = 0; i < 4; i++) {
            // (shadowOnly: its own surface would need pages of its own, which
            // are not what the test is after.)
            const m = scn.createMesh(Object.assign({ mesh: card(), shadowRange: range, shadowOnly: true }, GREY));
            scn.captureFrame();
            const a = scn.cullStats();
            m.destroy();
            scn.captureFrame();
            const b = scn.cullStats();
            if (i > 0) drawn += a.shadowPagesDrawn + b.shadowPagesDrawn;
        }
        if (range === 'all') assert(drawn > 0, `all: a card coming and going redraws cached pages (${drawn})`);
        else assert(drawn === 0, `near: a card coming and going redraws no cached page (${drawn})`);
    }

    {
        const m = scn.createMesh(Object.assign({ mesh: card() }, GREY));
        assert(m.shadowRange === 'all', `the default range is all (${m.shadowRange})`);
        m.shadowRange = 'near';
        assert(m.shadowRange === 'near', 'the accessor sets it');
        const inst = scn.createInstancedMesh({ mesh: card(), shadowRange: 'far',
            instances: new Float32Array([1, 0, 0, 0, 0, 1, 0, 2, 0, 0, 1, 0, 1, 1, 1, 1]) });
        assert(inst.shadowRange === 'far', `instanced: the option reads back (${inst.shadowRange})`);
    }
}
