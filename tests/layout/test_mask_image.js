// mask-image: a gradient's alpha is its element's coverage. A box masked
// from opaque at the top to transparent at the bottom shows its colour at the
// top and the page under it at the bottom, half of each between; what is
// inside it (a child, a positioned one) is masked with it; a mask
// transparent across the whole box hides it.

document.body.style.cssText = 'margin: 0; background: rgb(0, 0, 255)';
const box = document.createElement('div');
box.style.cssText = 'position: absolute; left: 20px; top: 20px; width: 200px; height: 200px; background: rgb(255, 0, 0);' +
    'mask-image: linear-gradient(to bottom, black, transparent)';
box.innerHTML = '<div style="position: absolute; left: 120px; top: 0; width: 80px; height: 200px; background: rgb(0, 255, 0)"></div>';
document.body.appendChild(box);
const hidden = document.createElement('div');
hidden.style.cssText = 'position: absolute; left: 300px; top: 20px; width: 100px; height: 100px; background: rgb(255, 0, 0);' +
    'mask-image: linear-gradient(transparent, transparent)';
document.body.appendChild(hidden);
// The same through the shorthands pages write: -webkit-mask, and mask with a
// size and no repeat (a mask image half the box wide: its right half unmasked
// by nothing, so hidden).
const prefixed = document.createElement('div');
prefixed.style.cssText = 'position: absolute; left: 300px; top: 140px; width: 100px; height: 40px; background: rgb(255, 0, 0);' +
    '-webkit-mask: linear-gradient(transparent, transparent)';
document.body.appendChild(prefixed);
const half = document.createElement('div');
half.style.cssText = 'position: absolute; left: 300px; top: 200px; width: 100px; height: 40px; background: rgb(255, 0, 0);' +
    'mask: linear-gradient(black, black) no-repeat 0 0 / 50% 100%';
document.body.appendChild(half);
flush();

const img = frameImage();
const px = (x, y) => {
    const s = (window.devicePixelRatio || 1);
    const i = (Math.round(y * s) * img.width + Math.round(x * s)) * 4;
    return [img.data[i], img.data[i + 1], img.data[i + 2]];
};
const near = (a, b, tol) => a.every((v, i) => Math.abs(v - b[i]) <= tol);
const show = (p) => `rgb(${p.join(", ")})`;

const top = px(60, 22), mid = px(60, 120), bottom = px(60, 218);
console.log(`masked box: top ${show(top)} middle ${show(mid)} bottom ${show(bottom)}`);
assert(near(top, [255, 0, 0], 12), `its top shows its colour (${show(top)})`);
assert(near(bottom, [0, 0, 255], 12), `its bottom shows the page (${show(bottom)})`);
assert(near(mid, [128, 0, 128], 30), `its middle half of each (${show(mid)})`);

const childTop = px(180, 22), childMid = px(180, 120), childBottom = px(180, 218);
console.log(`its child: top ${show(childTop)} middle ${show(childMid)} bottom ${show(childBottom)}`);
assert(near(childTop, [0, 255, 0], 12), `the child's top shows (${show(childTop)})`);
assert(near(childBottom, [0, 0, 255], 12), `the child is masked with it (${show(childBottom)})`);

const gone = px(350, 70);
assert(near(gone, [0, 0, 255], 4), `a mask transparent everywhere hides its box (${show(gone)})`);
const prefixedPx = px(350, 160);
assert(near(prefixedPx, [0, 0, 255], 4), `-webkit-mask masks too (${show(prefixedPx)})`);
const halfLeft = px(320, 220), halfRight = px(380, 220);
assert(near(halfLeft, [255, 0, 0], 4) && near(halfRight, [0, 0, 255], 4),
       `mask's size and repeat: its left half shows, its right not (${show(halfLeft)} | ${show(halfRight)})`);
console.log('test_mask_image: OK');
