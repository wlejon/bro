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

    const gather = (n = 16) => { let img; for (let i = 0; i < n; i++) img = scene.captureFrame(); return img; };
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

    for (const scale of [1, 0.5]) {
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
    for (const scale of [0.5, 0.75]) {
        scene.setTemporalAA({ scale, sharpness: 0 });
        const red = gather(24).data[(80 * 160 + 20) * 4];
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
    const front = leaf(1), one = share(gather(32)), back = leaf(0.6), two = share(gather(32));
    console.log(`covered: one ${one.toFixed(3)}, two ${two.toFixed(3)}`);
    assert(one > 0.35 && one < 0.6, `alpha 0.5 covers half the renders (${one.toFixed(3)})`);
    assert(two > one + 0.12, `one behind another hides more (${two.toFixed(3)})`);
    front.visible = back.visible = false;

    // A hook's alpha is its own: what its mesh keeps in a vertex colour's w
    // takes none of it away.
    const quad = new Mesh({
        positions: new Float32Array([-2.5, -2.5, 0, 2.5, -2.5, 0, 2.5, 2.5, 0, -2.5, 2.5, 0]), normals: new Float32Array([0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1]),
        colors: new Float32Array(16).fill(0.1), uvs: new Float32Array(8), indices: new Uint32Array([0, 1, 2, 0, 2, 3]),
    });
    const whole = scene.createMesh({ mesh: quad, z: 1, alphaCutoff: 0.5, alphaToCoverage: true });
    whole.setShader({ module: `
module hook;
import mesh;
pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
    var out = s;
    out.base_color = vec3<f32>(0.0);
    out.emissive = vec3<f32>(0.9);
    out.alpha = 1.0;
    return out;
}`, file: 'temporal_whole.bk' });
    const solid = share(gather(16));
    assert(solid > 0.97, `a hook that says 1 is solid whatever its vertices' w (${solid.toFixed(3)})`);
    whole.visible = false;

    // A vertex hook that moves its vertex by v.time is followed: lines five
    // pixels apart keep their contrast as they go. By the camera block's time
    // they are found where they were not, and wash out.
    const plain = () => scene.createMesh({ mesh: Mesh.box(7, 7, 0.02), color: 'white', z: 1 });
    const contrast = (time, make = plain, move = () => {}, from = 0) => {
        const sheet = make();
        sheet.setShader({ module: `
module hook;
import mesh;
import scene;
pub fn vertex(v_in: mesh::Vertex) -> mesh::Vertex {
    var v = v_in;
    v.pos.x += 0.6 * sin(${time} * 5.0);
    return v;
}
pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
    var out = s;
    out.base_color = vec3<f32>(0.0);
    out.emissive = vec3<f32>(0.5 + 0.45 * sin(v.uv.x * 7.0 * 6.2832 / 0.18));
    return out;
}`, file: 'temporal_lines.bk' });
        // Run to frame 40, read over the last 24. What the hook moves by time
        // runs from 0; what `move` places can start its swing later (`from`),
        // with a few frames of history before the reading.
        let least = 1e9;
        for (let i = from; i < 40; i++) {
            advanceTime(16);
            move(sheet, 0.6 * Math.sin(i / 60 * 5));
            const img = scene.captureFrame();
            if (i < 16) continue;
            let lo = 255, hi = 0;
            for (let x = 50; x < 110; x++) { const l = img.data[(120 * 160 + x) * 4]; lo = Math.min(lo, l); hi = Math.max(hi, l); }
            least = Math.min(least, hi - lo);
        }
        sheet.visible = false;
        return least;
    };
    const followed = contrast('v_in.time'), lost = contrast('scene::camera.wind_params.x');
    console.log(`moving lines: ${followed} of 255 apart followed, ${lost} not`);
    assert(followed > lost + 30, `what a hook moves by v.time is followed (${followed} against ${lost})`);

    // So is a node that is moved, and a skinned one whose bone is.
    const still = '0.0 * v_in.time';
    const node = contrast(still, plain, (sheet, x) => { sheet.position = [x, 0, 1]; }, 10);
    const bone = contrast(still, () => {
        const mesh = Mesh.box(7, 7, 0.02), n = mesh.vertexCount;
        const boneWeights = new Float32Array(n * 4);
        for (let i = 0; i < n; i++) boneWeights[i * 4] = 1;
        const skin = new bro.rigging.SkinData({
            boneWeights, boneIndices: new Uint32Array(n * 4), boneCount: 1,
            inverseBindMatrices: new Float32Array([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]),
        });
        const sheet = scene.createSkinnedMesh({ mesh, skin, color: 'white' });
        sheet.position = [0, 0, 1];
        return sheet;
    }, (sheet, x) => sheet.setSkinningMatrices(new Float32Array([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, x, 0, 0, 1])), 10);
    console.log(`moving lines: ${node} apart on a moved node, ${bone} on a moved bone`);
    assert(node > lost + 30 && bone > lost + 30, `what a node or its bones move is followed (${node}, ${bone} against ${lost})`);

    // And one a hook places from a buffer that is written over each frame,
    // read as it was through `x_then`; without it, it is not.
    const streamed = (then) => {
        const at = bro.kernel.createBuffer(new Float32Array(4));
        const sheet = scene.createMesh({ mesh: Mesh.box(7, 7, 0.02), color: 'white', z: 1 });
        const make = () => sheet, set = sheet.setShader.bind(sheet);
        sheet.setShader = () => set({ module: `
module hook;
import mesh;
@binding(4, 14) var place: read_buffer<vec4<f32>>;
${then ? '@binding(4, 15) var place_then: read_buffer<vec4<f32>>;' : ''}
pub fn vertex(v_in: mesh::Vertex) -> mesh::Vertex {
    var v = v_in;
    var by = place[0].xyz;
    ${then ? 'if (v_in.before && place_then.len() > 0) { by = place_then[0].xyz; }' : ''}
    v.pos += by;
    return v;
}
pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
    var out = s;
    out.base_color = vec3<f32>(0.0);
    out.emissive = vec3<f32>(0.5 + 0.45 * sin(v.uv.x * 7.0 * 6.2832 / 0.18));
    return out;
}`, file: 'temporal_streamed.bk' });
        sheet.setShaderBuffer('place', at);
        return contrast(still, make, (_, x) => at.write(new Float32Array([x, 0, 0, 0])), 10);
    };
    const carried = streamed(true), dropped = streamed(false);
    console.log(`moving lines: ${carried} apart placed from a buffer written over, ${dropped} with nothing said of where it was`);
    assert(carried > lost + 30 && carried > dropped + 20, `what a kernel's buffer moves is followed (${carried} against ${dropped})`);

    // And what it uncovers keeps nothing of it, however motley and near the
    // ground behind: a dark bar over a board of checks.
    const board = scene.createMesh({ mesh: Mesh.box(7, 7, 0.02), color: 'white', z: 1 });
    board.setShader({ module: `
module hook;
import mesh;
pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
    var out = s;
    let c = floor(v.uv.x * 180.0) + floor(v.uv.y * 180.0);
    out.base_color = vec3<f32>(0.0);
    out.emissive = vec3<f32>(fract(c * 0.5) > 0.25 ? 0.9 : 0.05);
    return out;
}`, file: 'temporal_checks.bk' });
    const bar = scene.createMesh({ mesh: Mesh.box(0.5, 7, 0.02), color: [0.05, 0.05, 0.05, 1], emissive: 1, z: 1.05 });
    const lightness = (img) => { let s = 0; for (let y = 20; y < 140; y++) for (let x = 40; x < 70; x++) s += img.data[(y * 160 + x) * 4]; return s / 3600; };
    let after;
    for (let i = 0; i <= 24; i++) { bar.position = [-1.6 + i * 0.1, 0, 1.05]; after = scene.captureFrame(); }
    bar.visible = false;
    const bare = lightness(gather(16)), left = lightness(after);
    console.log(`checks: ${bare.toFixed(1)} light bare, ${left.toFixed(1)} where a bar has just been`);
    assert(Math.abs(left - bare) < 0.05 * bare, `a moving thing leaves no trail on what is near behind it (${left.toFixed(1)} against ${bare.toFixed(1)})`);
    board.visible = false;

    // A blended surface that is most of what is seen is followed too, over
    // what stands still behind it; and an instance, if it is said to be the
    // same one.
    const glass = () => scene.createMesh({ mesh: Mesh.box(7, 7, 0.02), color: [1, 1, 1, 0.95], z: 1 });
    const blended = contrast(still, glass, (sheet, x) => { sheet.position = [x, 0, 1]; }, 10);
    const rows = (x) => new Float32Array([1, 0, 0, x, 0, 1, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1]);
    const instance = (followInstances) => () => scene.createInstancedMesh({ mesh: Mesh.box(7, 7, 0.02), instances: rows(0), followInstances });
    const place = (sheet, x) => sheet.setInstances(rows(x));
    const kept = contrast(still, instance(true), place, 10), loose = contrast(still, instance(false), place, 10);
    // Moved by its hook from its colour record.
    const posed = contrast('0.0 * v_in.time) + v_in.instance_color.x - 0.6 * sin(0.0', instance(true), (sheet, x) => {
        const r = rows(0);
        r[12] = x;
        sheet.setInstances(r);
    }, 10);
    console.log(`moving lines: ${blended} apart on a blended sheet, ${kept} on an instance followed, ${loose} not, ${posed} on one its hook poses`);
    assert(blended > lost + 30, `a blended sheet is followed (${blended} against ${lost})`);
    assert(kept > loose + 30 && posed > loose + 30, `so is an instance, if asked (${kept}, ${posed} against ${loose})`);
    // One with distance levels is followed as well, posed by its hook or not.
    const levelled = () => scene.createInstancedMesh({ instances: rows(0), followInstances: true, lods: [{ mesh: Mesh.box(7, 7, 0.02), minDistance: 0, maxDistance: 200 }] });
    const levels = contrast(still, levelled, place, 10);
    console.log(`moving lines: ${levels} apart on an instance with levels`);
    assert(levels > loose + 30, `one with levels too (${levels} against ${loose})`);
    // Rows in a kernel's buffers, two by turns.
    const held = [0, 1].map(() => bro.kernel.createBuffer(64));
    let turn = 0;
    const written = contrast(still, instance(true), (sheet, x) => {
        turn ^= 1;
        held[turn].write(rows(x));
        sheet.setInstanceRows(held[turn], 1);
        sheet.setCullBounds([-20, -20, -20], [20, 20, 20]);
    });
    console.log(`moving lines: ${written} apart on an instance followed from buffer to buffer`);
    assert(written > loose + 30, `and one whose rows are in kernels' buffers (${written} against ${loose})`);
    const one_ = instance(true)();
    assert(one_.followInstances === true, 'it reads back');
    one_.visible = false;

    scene.setTemporalAA(false);
    const again = scene.captureFrame();
    assert(apart(off, again) === 0, 'off is as never on');
    flush();
}

document.body.removeChild(canvas);
