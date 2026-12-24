// A script that makes a film: one loop, a mesh remade and a picture taken each
// time round, never back to a frame of the engine's. What a picture's GPU work
// held (the uploads, the buffers updateMesh replaced, its rays' geometry) goes
// as the next ones are taken. It was all held until the loop ended: 3.6 MB a
// picture here, and the GPU's device lost some 500 pictures into a real film.
document.body.innerHTML = '<canvas id="v" width="320" height="180"></canvas>';
const scene = document.getElementById('v').getContext('scene');
if (!scene) missingGpuContext('scene');
else run();

function run() {
scene.setCamera({ eye: [0, 0, 5], target: [0, 0, 0], fov: 40 });

const n = 20000;
const positions = new Float32Array(n * 3), normals = new Float32Array(n * 3), indices = new Uint32Array(n * 3);
for (let i = 0; i < n; i++) {
  positions[3 * i] = Math.sin(i); positions[3 * i + 1] = Math.cos(i);
  normals[3 * i + 2] = 1;
  indices[3 * i] = i; indices[3 * i + 1] = (i + 1) % n; indices[3 * i + 2] = (i + 2) % n;
}
const mesh = { positions, normals, indices };
const node = scene.createMesh(mesh);

const MB = 1024 * 1024;
function grownBy(times, draw) {
  for (let i = 0; i < 40; i++) { node.updateMesh(mesh); draw(); }   // the arenas reach their size
  const before = perf.stats().processBytes;
  for (let i = 0; i < times; i++) { node.updateMesh(mesh); draw(); }
  return (perf.stats().processBytes - before) / MB;
}

const captured = grownBy(200, () => { if (scene.captureFrame(320, 180).width !== 320) throw new Error('no picture'); });
const flushed = grownBy(200, () => flush());
console.log(`grown by ${captured.toFixed(0)} MB over 200 captures, ${flushed.toFixed(0)} MB over 200 flushes`);
assert(captured < 250, `200 captures of a remade mesh held ${captured.toFixed(0)} MB`);
assert(flushed < 250, `200 flushes of a remade mesh held ${flushed.toFixed(0)} MB`);
}
