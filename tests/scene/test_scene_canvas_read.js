// A 3D scene's canvas read as any other canvas: toDataURL, toBlob, a VideoFrame
// and captureStream() give the scene's picture, not the empty 2D one over it.

const cv = document.createElement('canvas');
cv.width = cv.height = 64;
document.body.appendChild(cv);
flush();
const scene = cv.getContext('scene');
scene.setCamera({ fov: 50, near: 0.1, far: 50, position: [0, 0, 3], target: [0, 0, 0] });
const h = 0.5;
const quad = scene.createMesh({
    data: new Mesh({
        positions: new Float32Array([-h, -h, 0, h, -h, 0, h, h, 0, -h, h, 0]),
        indices: new Uint32Array([0, 1, 2, 0, 2, 3]),
        normals: new Float32Array([0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1]),
    }),
    color: [1, 1, 1], emissiveColor: [1, 1, 1], emissive: 1, castsShadow: false,
});
flush();

const out = document.createElement('canvas');
out.width = out.height = 64;
const ctx = out.getContext('2d', { willReadFrequently: true });
function middleOf(source) {
    ctx.clearRect(0, 0, 64, 64);
    ctx.drawImage(source, 0, 0, 64, 64);
    return Array.from(ctx.getImageData(32, 32, 1, 1).data);
}
const shown = (p) => p[3] > 250 && p[0] > 20;

async function load(url) {
    const img = new Image();
    img.src = url;
    await img.decode();
    return img;
}

const url = cv.toDataURL();
assert(url.startsWith('data:image/png;base64,'), `a PNG: ${url.slice(0, 40)}`);
assert(shown(middleOf(await load(url))), `toDataURL has the quad: ${middleOf(await load(url))}`);

let blob = null;
cv.toBlob((b) => { blob = b; }, 'image/png');
assert(waitUntil(() => blob), 'toBlob calls back');
const bitmap = await createImageBitmap(blob);
assert(shown(middleOf(bitmap)), `toBlob has it: ${middleOf(bitmap)}`);

const frame = new VideoFrame(cv, { timestamp: 5 });
assert(frame.format === 'RGBA' && shown(middleOf(frame)), `a VideoFrame of it: ${middleOf(frame)}`);
frame.close();

// Recorded: a file with pictures in it.
const recorder = new MediaRecorder(cv.captureStream(), { mimeType: 'video/webm;codecs=vp8' });
const parts = [];
let error = null, stopped = false;
recorder.ondataavailable = (e) => parts.push(e.data);
recorder.onerror = (e) => { error = e.error; };
recorder.onstop = () => { stopped = true; };
recorder.start();
for (let i = 0; i < 20; i++) {
    quad.position = [i * 0.01, 0, 0];
    advanceTime(16);
    wallSleep(2);
}
recorder.stop();
for (let i = 0; i < 1000 && !stopped; i++) {
    advanceTime(16);
    wallSleep(5);
}
assert(stopped && !error, `it stops, with no error: ${error}`);
assert(new Blob(parts).size > 200, `and gives a file: ${new Blob(parts).size} bytes`);
console.log('test_scene_canvas_read: OK');
