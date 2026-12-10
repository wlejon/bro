// Temporal antialiasing (scene.setTemporalAA): renders through a camera moved
// by a part of a pixel, gathered at the output's size. A shallow diagonal
// edge, a staircase with no antialiasing, gets the blend of a many-sampled
// one over a few renders; a smaller render fills the same picture; the edge
// stays where it was; a thing taken away leaves no trail; a moved camera's
// picture is the new place's; and off is as never on.

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '160');
canvas.setAttribute('height', '160');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    scene.setBounce(false);
    scene.setToneMap({ mode: 'linear', gamma: 1.0 });
    scene.setDither(false);
    const stand = (x) => scene.setCamera({
        fov: 60, near: 0.1, far: 100, position: [x, 0, 6], target: [x, 0, 0], up: [0, 1, 0],
    });
    stand(0);
    scene.createLight({ type: 'directional', intensity: 0 });
    const box = scene.createMesh({ mesh: Mesh.box(1.4, 1.4, 0.05), color: [0.9, 0.9, 0.9, 1], emissive: 1, rz: 10 });
    scene.createMesh({ mesh: Mesh.box(8, 8, 0.05), color: [0.05, 0.05, 0.05, 1], emissive: 1, z: -0.5 });

    const gather = (n = 48) => { let img; for (let i = 0; i < n; i++) img = scene.captureFrame(); return img; };
    const between = (img) => { let n = 0; for (let i = 0; i < img.data.length; i += 4) if (img.data[i] > 40 && img.data[i] < 200) n++; return n; };
    const apart = (a, b) => { let s = 0; for (let i = 0; i < a.data.length; i += 4) s += Math.abs(a.data[i] - b.data[i]); return s / (a.data.length / 4); };
    // How much of the picture is the bright box, in pixels.
    const bright = (img) => { let s = 0; for (let i = 0; i < img.data.length; i += 4) s += Math.max(0, img.data[i] - 13) / (230 - 13); return s; };

    const middle = (img) => {
        let s = 0, sx = 0, sy = 0;
        for (let i = 0; i < img.data.length / 4; i++) {
            const v = Math.max(0, img.data[i * 4] - 13);
            s += v; sx += v * (i % img.width); sy += v * Math.floor(i / img.width);
        }
        return [sx / s, sy / s];
    };

    const off = scene.captureFrame();
    scene.setMSAA(8);
    const many = scene.captureFrame();
    scene.setMSAA(0);

    for (const scale of [1, 0.67, 0.5]) {
        scene.setTemporalAA({ scale, sharpness: 0 });
        const on = gather();
        console.log(`scale ${scale}: ${on.width}x${on.height}, blended ${between(off)} -> ${between(on)} (8 samples ${between(many)}), apart from 8 samples ${apart(on, many).toFixed(3)} (off ${apart(off, many).toFixed(3)}), area ${bright(on).toFixed(0)} of ${bright(many).toFixed(0)}`);
        assert(on.width === 160 && on.height === 160, 'the output keeps its size');
        assert(between(on) > 2 * between(off) + 20, `the edge is blended at scale ${scale}`);
        // (A smaller render's edge is wider, so it is the middle that is compared.)
        const [x, y] = middle(on), [mx, my] = middle(many);
        assert(Math.hypot(x - mx, y - my) < 0.1, `the box is where 8 samples put it at scale ${scale} (${(x - mx).toFixed(3)}, ${(y - my).toFixed(3)} px off)`);
        assert(Math.abs(bright(on) - bright(many)) < 0.02 * bright(many), `nothing shifts or grows at scale ${scale}`);
        assert(on.data[(80 * 160 + 80) * 4] === off.data[(80 * 160 + 80) * 4], 'a flat inside is as it was');
    }

    // Gone, with no trail.
    scene.setTemporalAA({ scale: 1, sharpness: 0 });
    gather();
    box.visible = false;
    const gone = gather(3);
    assert(gone.data[(80 * 160 + 80) * 4] < 20, `a thing taken away leaves no trail (${gone.data[(80 * 160 + 80) * 4]})`);
    box.visible = true;

    // A camera that stepped aside shows what one that stood there does.
    for (let i = 0; i <= 10; i++) { stand(i * 0.03); scene.captureFrame(); }
    const moved = gather(2);
    const stood = gather();
    assert(apart(moved, stood) < 2, `a moved view is the new place's (${apart(moved, stood).toFixed(3)} apart)`);
    stand(0);

    // Blended surfaces stay, whatever sizes the renders before were.
    const pane = scene.createMesh({ mesh: Mesh.box(5, 5, 0.02), color: [0.9, 0.1, 0.1, 0.5], emissive: 1, z: 1 });
    scene.setTemporalAA(false);
    const through = scene.captureFrame().data[(80 * 160 + 20) * 4];
    for (const scale of [1, 0.5, 0.75]) {
        scene.setTemporalAA({ scale, sharpness: 0 });
        const red = gather(60).data[(80 * 160 + 20) * 4];
        assert(through > 60 && Math.abs(red - through) <= 3, `a pane is blended at scale ${scale} (${red}, ${through} without)`);
    }
    pane.visible = false;

    // Alpha to coverage with a sample a pixel: the share of the renders its
    // alpha says; and two behind one another each hide their own.
    const leaf = (z) => {
        const node = scene.createMesh({ mesh: Mesh.box(5, 5, 0.02), color: [0.9, 0.9, 0.9], emissive: 1, z, alphaCutoff: 0.25, alphaToCoverage: true });
        node.setShader({ module: `
module hook;
import mesh;
pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
    var out = s;
    out.alpha = 0.5;
    return out;
}`, file: 'temporal_leaf.bk' });
        return node;
    };
    const share = (img) => {
        let s = 0, n = 0;
        for (let y = 100; y < 130; y++) for (let x = 10; x < 40; x++) { s += (img.data[(y * 160 + x) * 4] - 13) / (230 - 13); n++; }
        return s / n;
    };
    scene.setTemporalAA({ scale: 1, sharpness: 0 });
    const front = leaf(1), one = share(gather(64)), back = leaf(0.6), two = share(gather(64));
    console.log(`covered: one ${one.toFixed(3)}, two ${two.toFixed(3)}`);
    assert(one > 0.35 && one < 0.6, `alpha 0.5 covers half the renders (${one.toFixed(3)})`);
    assert(two > one + 0.12, `one behind another hides more (${two.toFixed(3)})`);
    front.visible = back.visible = false;

    scene.setTemporalAA(false);
    const again = scene.captureFrame();
    assert(apart(off, again) === 0, 'off is as never on');
    flush();
}

document.body.removeChild(canvas);
