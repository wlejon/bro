// bro.camera (docs/camera-api.js) through a virtual camera: what is fed comes
// back, whole or cropped, with when it was taken. No camera is opened.
const near = (a, b, tol, what) => assert(Math.abs(a - b) <= tol, `${what}: ${a} vs ${b}`);

// Four quarters of flat colour, so a crop's place shows in its colour.
const W = 64, H = 48;
const COLOURS = [[220, 40, 30], [30, 200, 60], [40, 60, 210], [235, 235, 235]];
function picture() {
    const px = new Uint8Array(W * H * 4);
    for (let y = 0; y < H; y++)
        for (let x = 0; x < W; x++) px.set([...COLOURS[(x >= W / 2 ? 1 : 0) + (y >= H / 2 ? 2 : 0)], 255], (y * W + x) * 4);
    return px;
}

const seen = [];
const cam = bro.camera.virtual({ onFrame: (f) => seen.push(f) });
assert(cam.active && cam.name === 'virtual' && cam.mode === null && cam.stats() === null, 'a virtual camera');
assert(cam.frame === null && cam.read() === null, 'nothing before the first picture');

cam.feed(picture(), W, H);
assert(seen.length === 1 && seen[0].index === 0 && seen[0].width === W && seen[0].height === H, 'onFrame is told');
assert(seen[0].ageMs >= 0 && seen[0].ageMs < 1000, 'and how old it is: ' + seen[0].ageMs);

const whole = cam.read();
assert(whole.width === W && whole.height === H && whole.data.length === W * H * 4, 'the whole picture');
[[5, 5], [W - 5, 5], [5, H - 5], [W - 5, H - 5]].forEach(([x, y], q) => {
    for (let c = 0; c < 3; c++) near(whole.data[(y * W + x) * 4 + c], COLOURS[q][c], 3, `quarter ${q} channel ${c}`);
    assert(whole.data[(y * W + x) * 4 + 3] === 255, 'opaque');
});

const crop = cam.read({ x: W - 7, y: 3, width: 50, height: 5 });
assert(crop.x === W - 7 && crop.width === 7 && crop.height === 5, `clipped to the picture: ${crop.x} ${crop.width}`);
for (let c = 0; c < 3; c++) near(crop.data[c], COLOURS[1][c], 3, 'the crop is the top right');

// Odd sizes, and the time the program says it was taken.
const at = cam.frame.takenMs + 25;
cam.feed(new Uint8Array(5 * 3 * 4).fill(255), 5, 3, at);
near(cam.frame.takenMs, at, 1e-3, 'takenMs');
assert(cam.frame.index === 1 && cam.read().data[4 * 14] === 255, 'an odd picture');

const throws = (fn) => { try { fn(); return false; } catch (e) { return true; } };
assert(throws(() => cam.feed(new Uint8Array(10), W, H)), 'too few bytes');
assert(throws(() => cam.feed([1, 2, 3], 1, 1)), 'not bytes');

cam.close();
assert(!cam.active && cam.read() === null && throws(() => cam.feed(picture(), W, H)), 'closed');

// The machine's cameras are listed; opening one is this app's to ask for, which
// it does not declare (tests/permissions has the grant).
let list = null, why = null;
bro.camera.devices().then((d) => { list = d; });
bro.camera.open({ id: 'no such camera' }).then(() => { why = 'opened'; }, (e) => { why = String(e.message); });
assert(waitUntil(() => list && why), 'both answer');
assert(Array.isArray(list) && list.every((d) => d.id && typeof d.name === 'string'), 'devices: ' + JSON.stringify(list));
assert(why.indexOf('(camera)') >= 0, 'refused: ' + why);
console.log('camera ok');
