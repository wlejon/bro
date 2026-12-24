// A scene.create* option the method does not take is an error that names it, never a node that
// quietly lacks what was asked for, and no node is left behind; and createNode takes what every
// node does.

const canvas = document.createElement('canvas');
document.body.appendChild(canvas);
flush();
const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    const module = 'module hook; import volume;\npub fn volume(ray: volume::Ray) -> volume::Light { return volume::light(vec3<f32>(0.0, 0.0, 0.0), 1.0, 1.0); }';
    const skin = new Error('unused');
    const wrong = [
        ['createNode', 'pos', { pos: [1, 0, 0] }],
        ['createMesh', 'colour', { mesh: 'box', colour: 'red' }],
        ['createSkinnedMesh', 'castShadows', { skin, castShadows: true }],
        ['createInstancedMesh', 'transforms', { mesh: Mesh.box(1, 1, 1), transforms: new Float32Array(16) }],
        ['createVolume', 'position', { module, position: [0, 1, 0] }],
        ['createShape', 'corner', { shape: 'roundrect', corner: 4 }],
        ['createSprite', 'image', { image: 'a.png' }],
        ['createParticles', 'max', { max: 10 }],
        ['createParticles3D', 'count', { count: 10 }],
        ['createGaussianSplat', 'url', { url: 'a.ply' }],
        ['createHtmlNode', 'text', { text: 'hi' }],
        ['createLight', 'distance', { type: 'point', distance: 4 }],
        ['createDecal', 'opacity', { opacity: 0.5 }],
        ['createReflectionProbe', 'extent', { extent: [1, 1, 1] }],
        ['createInteriorVolume', 'ambient', { ambient: 1 }],
        ['createCamera', 'fovY', { fovY: 60 }],
    ];
    for (const [fn, key, opts] of wrong) {
        const before = scene.root.children.length;
        let msg = 'did not throw';
        try { scene[fn](opts); } catch (e) { msg = e instanceof TypeError ? e.message : `not a TypeError: ${e}`; }
        assert(msg.startsWith(`${fn}: no option '${key}' (it takes `), `${fn}: ${msg}`);
        assert(scene.root.children.length === before, `${fn} left a node behind`);
    }

    for (const key of ['twoSided', 'doubleSided']) {
        const leaves = scene.createInstancedMesh({ mesh: Mesh.box(1, 1, 1), instances: new Float32Array([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]), [key]: true });
        assert(leaves.doubleSided === true, `an instanced mesh takes ${key}`);
        leaves.destroy();
    }

    const n = scene.createNode({ name: 'pivot', x: 1, y: 2, z: 3, ry: 0.5, scale: 2, visible: false });
    assert(n.name === 'pivot' && n.x === 1 && n.y === 2 && n.z === 3, `createNode at ${n.x}, ${n.y}, ${n.z}`);
    assert(Math.abs(n.ry - 0.5) < 1e-5, `createNode turned ${n.ry}`);
    assert(n.scaleX === 2 && n.scaleZ === 2 && n.visible === false, `createNode scaled ${n.scaleX}`);
    assert(scene.createNode('named').name === 'named', 'createNode takes a name');
    const cam = scene.createCamera({ name: 'eye', eye: [1, 2, 3], rotation: [-0.25, 0.5, 0] });
    assert(cam.name === 'eye' && cam.z === 3 && Math.abs(cam.rx + 0.25) < 1e-5 && Math.abs(cam.ry - 0.5) < 1e-5,
           `createCamera is turned as any node: ${cam.rx}, ${cam.ry}`);

    const size = (opts) => {
        const b = scene.createMesh({ ...opts, position: [50, 50, 50] });
        const across = [0, 1, 2].map((i) => {
            const from = [50, 50, 50], dir = [0, 0, 0];
            from[i] += 20; dir[i] = -1;
            return 2 * (20 - scene.raycast(from, dir, 40).distance);
        });
        b.destroy();
        return across;
    };
    const near = (a, b) => a.every((v, i) => Math.abs(v - b[i]) < 1e-5);
    assert(near(size({ mesh: 'box', width: 6, height: 0.5, depth: 4 }), [6, 0.5, 4]), 'a box by its whole sizes');
    assert(near(size({ mesh: 'box', halfW: 3, halfH: 0.25, halfD: 2 }), [6, 0.5, 4]), 'and by half of them');

    // Streams given as the mesh are drawn; what is no mesh is said, not drawn as a box.
    const corner = { positions: new Float32Array([0, 0, 0, 3, 0, 0, 0, 4, 0]), indices: new Uint32Array([0, 1, 2]) };
    const tri = scene.createMesh({ mesh: corner, doubleSided: true, position: [80, 80, 80] });
    assert(scene.raycast([80.5, 80.5, 90], [0, 0, -1], 40) && !scene.raycast([82.9, 83.9, 90], [0, 0, -1], 40), 'a triangle given as { positions, indices }');
    tri.destroy();
    const count = scene.root.children.length;
    for (const [opts, says] of [[{ mesh: { positions: corner.positions } }, 'positions, indices'], [{ mesh: 'cube' }, "no primitive 'cube'"],
                                [{ mesh: 3 }, 'is a Mesh'], [{ data: {} }, "'data'"], [{ positions: corner.positions }, "needs 'indices'"]]) {
        let e = null;
        try { scene.createMesh(opts); } catch (err) { e = err; }
        assert(e instanceof TypeError && e.message.includes(says), `createMesh(${JSON.stringify(opts).slice(0, 40)}) says: ${e && e.message}`);
    }
    assert(scene.root.children.length === count, 'and leaves nothing in the scene');

    const im = scene.createInstancedMesh({ mesh: Mesh.box(1, 1, 1), capacity: 500, instances: new Float32Array(0) });
    assert(im.instanceCount === 0, `capacity draws nothing: ${im.instanceCount}`);
    im.setInstanceCount(500);
    assert(im.instanceCount === 500, `grown to its capacity: ${im.instanceCount}`);

    console.log('[OK] test_scene_option_names');
}
