// A canvas the compositor places (its quad: its box projected through its
// ancestors' transforms) is clipped by its overflow-clipping ancestor in the
// same projected space: under a scale(2), a canvas filling its clip box shows
// all of it, not the unscaled box's quarter.

document.body.style.cssText = 'margin: 0; background: rgb(0, 0, 255)';
const scaled = document.createElement('div');
scaled.style.cssText = 'position: absolute; left: 0; top: 0; transform: scale(2); transform-origin: 0 0';
scaled.innerHTML = '<div style="width: 100px; height: 50px; overflow: hidden"><canvas id="c" width="100" height="50" style="display: block"></canvas></div>';
document.body.appendChild(scaled);
const c = document.getElementById('c');
const g = c.getContext('2d');
g.fillStyle = 'rgb(255, 0, 0)';
g.fillRect(0, 0, 100, 50);
flush();
advanceTime(50);
flush();

const img = frameImage();
const px = (x, y) => {
    const i = (y * img.width + x) * 4;
    return [img.data[i], img.data[i + 1], img.data[i + 2]];
};
const red = (p) => p[0] > 200 && p[1] < 40 && p[2] < 40;
assert(red(px(20, 20)), `the canvas's top left shows (${px(20, 20)})`);
assert(red(px(180, 90)), `its bottom right, past the unscaled clip, shows too (${px(180, 90)})`);
assert(!red(px(220, 20)), `past the scaled clip it does not (${px(220, 20)})`);
console.log('test_quad_clip_transform: OK');
