// A picture with more pixels on a side than any GPU's texture has is drawn all the same, in parts that meet.
const W = 18532, H = 46;
const data = new ImageData(W, H);
for (let y = 0; y < H; y++) {
    for (let x = 0; x < W; x++) {
        const i = (y * W + x) * 4;
        data.data[i] = Math.floor(x / 100) % 256;
        data.data[i + 1] = y * 5;
        data.data[i + 2] = 200;
        data.data[i + 3] = 255;
    }
}
let picture = null;
createImageBitmap(data).then((b) => { picture = b; });
assert(waitUntil(() => picture !== null), 'made');

const c = document.createElement('canvas');
c.width = 400;
c.height = 100;
document.body.appendChild(c);
const g = c.getContext('2d');
g.imageSmoothingEnabled = false;

const at = (x, y) => Array.from(g.getImageData(x, y, 1, 1).data);
const near = (a, b, by) => a.every((v, i) => Math.abs(v - b[i]) <= by);

// One to one, across the place where two parts meet and at both ends.
for (const from of [0, 8092, 16284, W - 400]) {
    g.clearRect(0, 0, 400, 100);
    g.drawImage(picture, from, 0, 400, H, 0, 0, 400, H);
    for (const x of [0, 99, 100, 101, 399]) {
        const want = [Math.floor((from + x) / 100) % 256, 50, 200, 255];
        assert(near(at(x, 10), want, 1), `from ${from} at ${x}: ${at(x, 10)}, not ${want}`);
    }
}

// All of it, made small: no line where the parts meet.
g.imageSmoothingEnabled = true;
g.clearRect(0, 0, 400, 100);
g.drawImage(picture, 0.3, 0, 399.5, 46);
for (let x = 2; x < 398; x++) {
    const p = at(x, 20);
    assert(p[3] === 255 && Math.abs(p[2] - 200) <= 2, `a seam at ${x}: ${p}`);
}
console.log('PASS: a picture wider than a texture');
