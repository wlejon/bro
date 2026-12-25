// What an <img> shows, chosen from srcset, sizes and <picture>
// (docs/image-api.js): the candidate, its density in the natural size, one
// load for a change made in several steps, and the rules around `complete`,
// width / height and decode().

const svg = (w, h) => `data:image/svg+xml,%3Csvg%20xmlns='http://www.w3.org/2000/svg'%20width='${w}'%20height='${h}'%3E%3C/svg%3E`;
// Pictures told apart by their size. (No commas or spaces: a srcset has those.)
const fs = require('fs');
const os = require('os');
const path = require('path');
const dir = path.join(os.tmpdir(), 'bro_srcset_' + process.pid + '_' + Date.now()).replace(/\\/g, '/');
fs.mkdirSync(dir, { recursive: true });
function picture(name, w, h) {
    const file = `${dir}/${name}.png`;
    fs.writeFileSync(file, bro.image.encodePng(new Uint8Array(w * h * 4).fill(255), w, h, 4));
    return file;
}
const small = picture('small', 100, 50), large = picture('large', 200, 100), other = picture('other', 60, 60);
const task = () => new Promise((r) => setTimeout(r, 0));
async function settled(img) { await Promise.resolve(); waitForImages(); await task(); return img; }
const shows = (img, file) => img.currentSrc.endsWith(file.slice(file.lastIndexOf('/')));

// --- density descriptors ------------------------------------------------------
const img = new Image();
let loads = 0, errors = 0;
img.onload = () => loads++;
img.onerror = () => errors++;
img.srcset = `${small} 0.25x, ${large} 9x`;
assert(img.complete === false, 'not complete while the choice is due');
assert(img.currentSrc === '', 'nothing is chosen before the checkpoint');
await settled(img);
assert(shows(img, large), 'the least density that is enough: ' + img.currentSrc);
assert(img.naturalWidth === Math.round(200 / 9) && img.naturalHeight === Math.round(100 / 9),
       `the natural size is over the density: ${img.naturalWidth}x${img.naturalHeight}`);
assert(loads === 1 && errors === 0, `one load: ${loads}, ${errors}`);

// Several changes in one go are one load, of what they come to.
img.srcset = `${small} 1x`;
img.srcset = `${other} 1x`;
img.removeAttribute('srcset');
img.src = small;
await settled(img);
assert(shows(img, small) && loads === 2, `one more load: ${loads}, ${img.currentSrc}`);
assert(img.naturalWidth === 100, 'at its own size');

// --- width descriptors and sizes ------------------------------------------------
const wide = new Image();
wide.sizes = '10px';
wide.srcset = `${small} 1w, ${large} 4000w`;
await settled(wide);
assert(shows(wide, large), 'w over the size: 0.1x is too little, 400x is enough');
wide.sizes = '(max-width: 1px) 10px, 0.5px';
wide.srcset = `${small} 100w, ${large} 4000w`;
await settled(wide);
assert(shows(wide, small), 'the entry whose condition holds: 0.5px makes 200x enough');

// --- <picture> ---------------------------------------------------------------------
const host = document.createElement('div');
document.body.appendChild(host);
host.innerHTML = `<picture>
    <source srcset="${other}" media="(max-width: 1px)">
    <source srcset="${other}" type="image/nothing-we-have">
    <source srcset="${large}" type="image/png" width="40" height="30">
    <img src="${small}"></picture>`;
const inner = host.querySelector('img');
await settled(inner);
assert(shows(inner, large), 'the first <source> that fits: ' + inner.currentSrc);
assert(inner.width === 40 && inner.height === 30, `laid out by its width and height: ${inner.width}x${inner.height}`);
host.querySelectorAll('source')[2].remove();
await settled(inner);
assert(shows(inner, small), 'without it, the <img> itself');
assert(inner.width === 100, 'at its own size again: ' + inner.width);

// --- width and height ----------------------------------------------------------------
const sized = new Image(30, 20);
assert(sized.getAttribute('width') === '30' && sized.getAttribute('height') === '20', 'Image(w, h) are attributes');
assert(sized.width === 30 && sized.naturalWidth === 0, 'the attribute, while it is not rendered');
sized.src = small;
sized.style.cssText = 'box-sizing: content-box; width: 80px; padding: 5px';
host.appendChild(sized);
await settled(sized);
assert(sized.width === 80 && sized.naturalWidth === 100, `drawn at ${sized.width}, naturally ${sized.naturalWidth}`);
sized.width = 12;
assert(sized.getAttribute('width') === '12', 'width writes the attribute');

// --- complete, decode() and no source ---------------------------------------------------
const none = new Image();
assert(none.complete === true, 'an image without a source is complete');
none.src = `${dir}/missing.png`;
assert(none.complete === false, 'a source that fails is not known to before the program goes on');
let why = null;
const failing = none.decode().catch((e) => { why = e; });
waitForImages();
await failing;
assert(why instanceof DOMException && why.name === 'EncodingError', 'decode() rejects with an EncodingError: ' + why);
assert(none.complete === true && none.naturalWidth === 0, 'and the image is broken');
let empty = 0;
const blank = new Image();
blank.onerror = () => empty++;
blank.src = '';
await settled(blank);
assert(empty === 1 && blank.complete === true, 'an empty src is an error: ' + empty);

// A drive or an absolute path is itself, read back.
const again = new Image();
again.src = small;
assert(again.src === small || again.src.endsWith(small), 'src: ' + again.src);
const vector = new Image();
vector.src = svg(32, 16);
await settled(vector);
assert(vector.naturalWidth === 32 && vector.naturalHeight === 16, 'an SVG has its size');

fs.rmSync(dir, { recursive: true, force: true });
console.log('test_img_srcset: OK');
