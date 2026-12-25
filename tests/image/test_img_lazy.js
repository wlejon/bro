// loading="lazy": an <img> far from the viewport is not read until it is
// scrolled near, one in view loads as any other, and `eager`, decode() and
// being rendered again start one that waits.

const fs = require('fs');
const os = require('os');
const path = require('path');
const dir = path.join(os.tmpdir(), 'bro_lazy_' + process.pid + '_' + Date.now()).replace(/\\/g, '/');
fs.mkdirSync(dir, { recursive: true });
let made = 0;
// (A picture decoded already is shown at once, so each has its own file.)
function picture() {
    const file = `${dir}/p${made++}.png`;
    fs.writeFileSync(file, bro.image.encodePng(new Uint8Array(40 * 20 * 4).fill(255), 40, 20, 4));
    return file;
}
function lazy(top, style = '') {
    const img = document.createElement('img');
    img.loading = 'lazy';
    img.style.cssText = `position:absolute;left:0;top:${top}px;${style}`;
    img.src = picture();
    document.body.appendChild(img);
    return img;
}
document.body.style.cssText = 'margin:0;height:40000px;position:relative';

const near = lazy(10), far = lazy(30000), hidden = lazy(10, 'display:none'), asked = lazy(30000), eager = lazy(30000);
assert(near.complete === false && far.complete === false, 'neither has begun');
assert(assertable(() => near.complete), 'the one in view loads');
assert(near.naturalWidth === 40, 'and has its size');
for (const img of [far, hidden, asked, eager])
    assert(img.complete === false && img.naturalWidth === 0, 'the others wait');
assert(waitForImages() === true, 'one that waits is not work that is pending');

function assertable(pred) {
    return waitUntil(() => { waitForImages(); return pred(); });
}

const decoded = asked.decode();
waitForImages();
await decoded;
assert(asked.complete && asked.naturalWidth === 40, 'decode() does not wait for the viewport');

eager.loading = 'eager';
await Promise.resolve();
assert(assertable(() => eager.complete), 'nor does one that is not lazy any more');

hidden.style.display = 'block';
assert(assertable(() => hidden.complete), 'one that is rendered again loads');

assert(far.complete === false, 'the far one still waits');
window.scrollTo(0, 29800);
assert(assertable(() => far.complete), 'until it is scrolled near');

fs.rmSync(dir, { recursive: true, force: true });
console.log('test_img_lazy: OK');
