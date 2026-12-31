// A base colour picture is painted for a screen: an unlit mesh shows it with the colours it has.
const c = document.createElement('canvas');
c.width = c.height = 64;
c.style.cssText = 'position:absolute;left:0;top:0;width:64px;height:64px';
document.body.appendChild(c);
flush();
const scene = c.getContext('scene');
if (!scene) missingGpuContext('scene');
const want = [188, 124, 60], data = new Uint8Array(4 * 4 * 4);
for (let k = 0; k < 16; k++) data.set([...want, 255], 4 * k);
scene.createMesh({ mesh: Mesh.box(4, 4, 0.1), color: [1, 1, 1, 1], unlit: true, texture: { width: 4, height: 4, data } });
scene.setCamera({ eye: [0, 0, 3], target: [0, 0, 0], fov: 40, near: 0.1, far: 10 });
flush();
const d = scene.toImageData().data, o = 4 * (32 * 64 + 32), got = [d[o], d[o + 1], d[o + 2]];
assert(got.every((v, i) => Math.abs(v - want[i]) <= 3), `the picture's ${want} is drawn as ${got}`);
