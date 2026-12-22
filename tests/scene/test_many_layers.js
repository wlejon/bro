// Clear surfaces many deep in one pixel (smoke of puffs, a stack of panes): the
// nearest 8 are blended in order, and the farther ones are laid under them
// together, not left out.

const SIZE = 48, C = SIZE / 2;
const cv = document.createElement('canvas');
cv.setAttribute('width', String(SIZE));
cv.setAttribute('height', String(SIZE));
document.body.appendChild(cv);
flush();
const scn = cv.getContext('scene');

// The middle pixel with `far` clear red panes (of `alpha`) under `near` clear blue ones.
function look(far, near, alpha = 0.5) {
    const panes = [];
    for (let k = 0; k < far + near; k++) {
        panes.push(scn.createMesh({
            positions: new Float32Array([-1, 0, -1, -1, 0, 1, 1, 0, 1, 1, 0, -1]),
            normals: new Float32Array([0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0]),
            indices: new Uint32Array([0, 1, 2, 0, 2, 3]),
            position: [0, (far + near > 40 ? 0.01 : 0.05) * k, 0],
            color: k < far ? [0.8, 0, 0, alpha] : [0, 0, 0.8, 0.1],
            unlit: true,
        }));
    }
    const img = scn.captureFrame(), i = (C * img.width + C) * 4;
    const c = [img.data[i], img.data[i + 1], img.data[i + 2]];
    for (const p of panes) p.destroy();
    return c;
}

if (!scn) {
    missingGpuContext('scene');
} else {
    scn.setToneMap({ mode: 'linear', gamma: 1.0 });
    scn.setCamera({ fov: 40, near: 0.1, far: 20, position: [0, 4, 0.001], target: [0, 0, 0] });
    scn.setAmbient([0, 0, 0]);

    // Eight panes in all: every one is sorted, so this is what is right.
    const few = look(4, 4);
    assert(few[0] > 100 && few[2] > 60, `red shows through four blue panes (rgb ${few})`);

    // Eight blue panes let 0.9^8 = 43% through; twelve red ones cover all but nothing.
    // (An unlit colour is blended as it is displayed.)
    const many = look(12, 8), want = look(12, 0)[0] * Math.pow(0.9, 8);
    assert(Math.abs(many[0] - want) < 8, `red shows through eight blue panes (rgb ${many}, want ${want.toFixed(0)} of red)`);

    // One more far pane, past the eighth, changes little: nothing pops as the count passes it.
    const nine = look(9, 8), ten = look(10, 8);
    assert(Math.abs(nine[0] - ten[0]) < 4, `a tenth red pane is no jump (rgb ${nine} and ${ten})`);

    // Panes that cover nothing (the clear edges of puffs) take no room from what
    // does: more of them than there is room for, and what lies over them is there.
    const bare = look(0, 8), over = look(120, 8, 0);
    assert(bare[2] > 60 && Math.abs(over[2] - bare[2]) < 4, `blue panes over 120 that cover nothing (rgb ${over}, without them ${bare})`);
}
