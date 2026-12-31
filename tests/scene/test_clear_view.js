// scene.setClearView: what stands between the eye and a place is seen through,
// and a building the eye is in (`boxes`) goes as a whole, turned as it is, down
// to the floor, while what stands beside it stays.

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '128');
canvas.setAttribute('height', '128');
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) missingGpuContext('scene');
else runWithScene();

function runWithScene() {
scene.setToneMap({ mode: 'linear', gamma: 1.0 });
scene.setCamera({ fov: 90, near: 0.05, far: 100, position: [0, 0, 0], target: [0, 0, -1], up: [0, 1, 0] });
const plain = (o) => scene.createMesh({ unlit: true, twoSided: true, castsShadow: false, ...o });
// The red one looked at, a green wall far behind, a blue house turned by 0.6 about the eye.
const hero = plain({ mesh: Mesh.box(0.5, 0.5, 0.5), color: [1, 0, 0] }); hero.setPosition(0, 0, -6); hero.clears = false;
const back = plain({ mesh: Mesh.box(40, 40, 0.1), color: [0, 1, 0] }); back.setPosition(0, 0, -20);
const house = plain({ mesh: Mesh.box(2, 1.5, 3), color: [0, 0, 1] }); house.rotationY = 0.6;

const at = (img, x, y) => { const i = (y * img.width + x) * 4, [r, g, b] = [img.data[i], img.data[i + 1], img.data[i + 2]]; return r > 2 * g && r > 2 * b ? 'red' : g > 2 * r && g > 2 * b ? 'green' : b > 2 * r && b > 2 * g ? 'blue' : 'none'; };
const see = (o) => { scene.setClearView(o); scene.captureFrame(); const img = scene.captureFrame(); return { mid: at(img, 64, 64), left: at(img, 6, 64), right: at(img, 122, 64), foot: at(img, 64, 124) }; };
const same = (a, b, what) => assert(JSON.stringify(a) === JSON.stringify(b), what + ': ' + JSON.stringify(a));

same(see(null), { mid: 'blue', left: 'blue', right: 'blue', foot: 'blue' }, 'inside the house one sees its walls');
const cone = { at: [0, 0, -6], radius: 1.5, floor: -1.4, left: 0 };
same(see(cone), { mid: 'red', left: 'blue', right: 'blue', foot: 'blue' }, 'the cone opens the middle alone');
const box = { at: [0, 0, 0], half: [2.05, 1.55, 3.05], yaw: 0.6 };
same(see({ ...cone, boxes: [box] }), { mid: 'red', left: 'green', right: 'green', foot: 'blue' }, 'the box takes the whole house but its floor');
same(see({ ...cone, boxes: [{ ...box, gone: 0 }] }), { mid: 'red', left: 'blue', right: 'blue', foot: 'blue' }, 'and nothing of it while gone is 0');
// Turned the other way its corners stick out of the box, and are there.
const off = see({ ...cone, boxes: [{ ...box, yaw: -0.6 }] });
assert(off.left === 'blue' || off.right === 'blue', 'a box turned otherwise leaves what is outside it: ' + JSON.stringify(off));
same(see({ ...cone, boxes: [{ ...box, gone: 0 }, { ...box, at: [30, 0, 0] }, box] }), { mid: 'red', left: 'green', right: 'green', foot: 'blue' }, 'several boxes, each for itself');
same(see(null), { mid: 'blue', left: 'blue', right: 'blue', foot: 'blue' }, 'null puts it all back');
}
