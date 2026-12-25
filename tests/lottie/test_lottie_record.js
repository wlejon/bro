// Drawings and elements written as Lottie, read back and drawn.

const eq = (got, want, what) => assert(got === want, `${what}: ${got}, not ${want}`);

const canvas = document.createElement('canvas');
canvas.width = canvas.height = 100;
const ctx = canvas.getContext('2d');
let seen = null;
const show = (animation, frame) => {
    ctx.clearRect(0, 0, 100, 100);
    animation.draw(ctx, frame);
    seen = ctx.getImageData(0, 0, 100, 100).data;
};
const is = (x, y, want, what, by = 4) => {
    const got = [...seen.slice((y * 100 + x) * 4, (y * 100 + x) * 4 + 4)];
    const none = want[3] === 0 && got[3] <= by;
    assert(none || got.every((v, i) => Math.abs(v - want[i]) <= by), `${what}: ${got} at ${x},${y}, not ${want}`);
};
const red = [255, 0, 0, 255], green = [0, 255, 0, 255], blue = [0, 0, 255, 255], none = [0, 0, 0, 0];

// ---- a drawing

const drawn = bro.lottie.fromDrawing((c, seconds) => {
    c.fillStyle = '#ff0000';
    c.fillRect(seconds * 80, 0, 20, 20);
    c.save();
    c.beginPath();
    c.rect(0, 50, 50, 50);
    c.clip();
    c.fillStyle = 'rgb(0, 0, 255)';
    c.beginPath();
    c.arc(50, 75, 20, 0, Math.PI * 2);
    c.fill();
    c.restore();
}, { width: 100, height: 100, duration: 1, frameRate: 20, name: 'Drawn' });
eq(drawn.unsupported.join(), '', 'nothing left out of a drawing');
const a = drawn.open();
eq(a.name, 'Drawn', 'name');
eq(a.totalFrames, 20, 'frames');
eq(a.width, 100, 'width');
eq(a.layers.length, 2, 'one layer for each thing drawn');
show(a, 0);
is(10, 10, red, 'where it starts');
is(40, 75, blue, 'what is in the clip');
is(60, 75, none, 'what is not');
show(a, 10);
is(50, 10, red, 'halfway');
is(10, 10, none, 'gone from the start');
// What moves evenly needs no key between its ends.
const position = drawn.data.layers.find((l) => JSON.stringify(l).includes('"a":1')) || null;
assert(position !== null, 'a layer that moves');
assert(drawn.toString().length < 6000, `a small file: ${drawn.toString().length}`);

const noted = bro.lottie.fromDrawing((c) => {
    c.shadowBlur = 4;
    c.shadowColor = 'black';
    c.fillRect(0, 0, 10, 10);
}, { width: 10, height: 10, duration: 0.1 });
assert(noted.unsupported.includes('shadows'), `what is left out is said: ${noted.unsupported}`);

// ---- an element with a Web Animation

const box = document.createElement('div');
box.style.cssText = 'position: absolute; left: 30px; top: 40px; width: 100px; height: 100px;';
box.innerHTML = '<div style="position: absolute; left: 10px; top: 10px; width: 20px; height: 20px; background: #ff0000"></div>';
document.body.appendChild(box);
const moving = box.firstChild.animate([{ transform: 'translateX(0px)' }, { transform: 'translateX(60px)' }], { duration: 1000, fill: 'forwards' });
moving.pause();
moving.currentTime = 250;
flush();
const element = bro.lottie.fromElement(box, { frameRate: 20 });
eq(moving.currentTime, 250, 'its animation is back where it was');
const b = element.open();
eq(b.totalFrames, 20, 'as long as its animation');
show(b, 0);
is(20, 20, red, 'an element');
is(5, 20, none, 'beside it');
show(b, 10);
is(50, 20, red, 'moved');
is(15, 20, none, 'gone from the start');

// One whose parents are not positioned.
const flow = document.createElement('div');
flow.style.cssText = 'width: 100px; height: 100px; padding: 10px; box-sizing: border-box;';
flow.innerHTML = '<div style="padding: 5px"><div style="width: 20px; height: 20px; background: #0000ff"></div></div>';
document.body.appendChild(flow);
flush();
show(bro.lottie.fromElement(flow, { duration: 0.1 }).open(), 0);
is(25, 25, blue, 'in the flow');
is(10, 10, none, 'its padding');

// ---- an <svg> with SMIL

const holder = document.createElement('div');
holder.innerHTML = '<svg width="100" height="100" viewBox="0 0 50 50"><g transform="translate(0 10)">'
    + '<rect width="10" height="10" fill="#00ff00"><animate attributeName="x" from="0" to="40" dur="1s"/></rect></g></svg>';
document.body.appendChild(holder);
flush();
const svg = bro.lottie.fromElement(holder.firstChild, { duration: 1, frameRate: 20 }).open();
show(svg, 0);
is(10, 30, green, 'a shape of an svg');
is(10, 10, none, 'above it');
show(svg, 10);
is(50, 30, green, 'animated');
is(10, 30, none, 'gone from the start');

let threw = false;
try { bro.lottie.fromElement(document.createElement('div')); } catch (e) { threw = true; }
assert(threw, 'an element outside the document is refused');
