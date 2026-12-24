// A scene call given something it cannot use throws and says what it takes: it
// never answers false or null, or does nothing. A destroyed node or scene is
// another thing: calls on it do nothing (test_wrapper_liveness.js). And
// setEnvironment takes its panorama as pixels as well as from a file.
document.body.innerHTML = '<canvas id="c" width="64" height="64"></canvas>';
const s = document.getElementById('c').getContext('scene');
flush();

function refuses(what, says, fn) {
    let e = null, got;
    try { got = fn(); } catch (err) { e = err; }
    assert(e, `${what} throws (it gave ${String(got)})`);
    for (const word of [].concat(says)) assert(e.message.includes(word), `${what} says '${word}': ${e.message}`);
}

const box = bro.mesh.Mesh.box(1, 1, 1);
const mesh = s.createMesh({ mesh: box, color: [1, 1, 1], roughness: 1 });
const many = s.createInstancedMesh({ mesh: box });
const light = s.createLight({ type: 'directional', intensity: 0 });
const node = s.createNode();

// ---- a method of another kind of node: named, with the kinds it is for
refuses('setInstances on a mesh', ["'mesh'", "'instancedMesh'"], () => mesh.setInstances(new Float32Array(16)));
refuses('setMaterial on a light', ["'light'", "'mesh'"], () => light.setMaterial({ roughness: 1 }));
refuses('setShaderUniform on a light', "'light'", () => light.setShaderUniform('u', 1));
refuses('setCloud on a mesh', "'gaussianSplat'", () => mesh.setCloud({}));
refuses('burst on a node', "'particles3d'", () => node.burst(3));
refuses('play on a plain mesh', "'sprite'", () => mesh.play('walk'));
refuses('setSkeleton on a plain mesh', "'skinnedMesh'", () => mesh.setSkeleton({}));

// ---- values it cannot read
refuses('setPosition(NaN)', 'finite', () => node.setPosition(NaN, 0, 0));
refuses('position = a string', '[x, y, z]', () => { node.position = 'up'; });
refuses('rotation = two numbers', 'quaternion', () => { node.rotation = [1, 2]; });
refuses('scale = NaN', 'finite', () => { node.scale = NaN; });
refuses('lookAt an object', 'target', () => node.lookAt({ x: 1 }));
refuses('ten numbers of instances', '10 numbers', () => many.setInstances(new Float32Array(10)));
refuses('a texture without a size', 'width', () => mesh.setBaseColorTexture({ data: new Uint8Array(4) }));
refuses('setCullMode(sideways)', 'sideways', () => mesh.setCullMode('sideways'));
refuses('raycast without a direction', 'no length', () => s.raycast([0, 0, 5], [0, 0, 0]));
refuses('raycast from an object', 'origin', () => s.raycast({ x: 0 }, [0, 0, -1]));
refuses('projectLocal(NaN)', 'finite', () => s.projectLocal(NaN, 0, 0));
refuses('windAt(NaN)', 'finite', () => s.windAt(NaN, 0));
refuses('setBloom(true)', 'threshold', () => s.setBloom(true));
refuses('setToneMap filmic', ['filmic', 'agx'], () => s.setToneMap({ mode: 'filmic' }));
refuses('setExposure manual', ['manual', 'auto'], () => s.setExposure({ mode: 'manual' }));
refuses('setAmbient(string)', 'color', () => s.setAmbient('red'));
refuses("an event a scene has not", "'click'", () => s.addEventListener('click', () => {}));

// ---- what means something still does
s.setBloom(null); s.setBloom(false); s.setSSR(); s.setColorLUT(null);
many.setInstances([]);
assert(many.instanceCount === 0, 'no numbers are no instances');
mesh.setDoubleSided(true);
assert(mesh.doubleSided === true, 'a mesh is double sided by the same name as an instanced one');
assert(s.raycast([0, 50, 0], [0, 1, 0]) === null, 'a ray that meets nothing is null');

// ---- the environment
for (const [what, arg] of [
    ['a number', 42],
    ['a list', { panorama: [1, 2, 3] }],
    ['pixels with no size', { panorama: { pixels: new Float32Array(12) } }],
    ['too few pixels', { panorama: { pixels: new Float32Array(10), width: 2, height: 2 } }],
    ['doubles', { panorama: { pixels: new Float64Array(12), width: 2, height: 2 } }],
]) refuses(`setEnvironment with ${what}`, 'panorama', () => s.setEnvironment(arg));
refuses('an ImageData not named panorama', '{ panorama', () => s.setEnvironment(new ImageData(4, 2)));
refuses('an option it has not', 'strength', () => s.setEnvironment({ strength: 2 }));
refuses('a panorama past the device', 'texel limit',
    () => s.setEnvironment({ panorama: { pixels: new Float32Array(65537 * 3), width: 65537, height: 1 } }));

const cam = s.createCamera({ position: [0, 0, 4], fov: 40 });
s.activeCamera = cam;
cam.lookAt(0, 0, 0);
s.setAmbient([0, 0, 0]);
s.setToneMap({ mode: 'linear' });
const at = (img, x, y) => [...img.data.slice((y * img.width + x) * 4, (y * img.width + x) * 4 + 3)];
const near = (a, b, by) => a.every((v, i) => Math.abs(v - b[i]) <= by);
const lit = (panorama) => {
    assert(s.setEnvironment({ panorama, intensity: 1 }) === true, 'the pixels are taken');
    const img = s.captureFrame();
    return { sky: at(img, 3, 32), box: at(img, 32, 32) };
};
const fill = (list, texel) => list.map((_, i) => texel[i % texel.length]);
const rgb = lit({ pixels: fill(new Float32Array(32 * 16 * 3), [0.6, 0.2, 0.05]), width: 32, height: 16 });
assert(rgb.sky[0] > rgb.sky[1] + 40 && rgb.sky[1] > rgb.sky[2] + 20, `floats draw as the sky ${rgb.sky}`);
assert(rgb.box[0] > rgb.box[2] + 40, `and light the box ${rgb.box}`);
const rgba = lit({ pixels: fill(new Float32Array(32 * 16 * 4), [0.6, 0.2, 0.05, 1]), width: 32, height: 16 });
assert(near(rgba.sky, rgb.sky, 1) && near(rgba.box, rgb.box, 1), 'four numbers a texel are the same picture');

// An ImageData shows as the colour it holds: gamma 2.2 there and back.
const picture = new ImageData(32, 16);
picture.data.set(fill(new Uint8ClampedArray(picture.data.length), [200, 120, 60, 255]));
s.setToneMap({ mode: 'linear', gamma: 2.2 });
s.setExposure({});
const im = lit(picture);
assert(near(im.sky, [200, 120, 60], 6), `an ImageData's colour is the sky's: ${im.sky}`);

console.log('PASS: wrong arguments are refused aloud');
