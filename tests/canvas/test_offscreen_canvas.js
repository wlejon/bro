// OffscreenCanvas on the page, in a Worker, and drawing a canvas of the page
// (src/bronze_host/host_offscreen_canvas.cpp).
const until = (pred, ms = 15000) => { const end = performance.now() + ms; for (let i = 0; i < ms / 2 && !pred(); i++) { advanceTime(16); wallSleep(2); } return pred(); };
const at = (ctx, x, y) => [...ctx.getImageData(x, y, 1, 1).data].join();
const threw = (f) => { try { f(); return ''; } catch (e) { return e.name; } };

// On the page.
const oc = new OffscreenCanvas(40, 30);
assert(oc instanceof OffscreenCanvas && oc.width === 40 && oc.height === 30, 'its size');
const c = oc.getContext('2d');
assert(c && oc.getContext('2d') === c && c.canvas === oc && oc.getContext('webgl') === null, 'one 2D context');
c.fillStyle = 'rgb(255,0,0)';
c.fillRect(0, 0, 20, 30);
assert(at(c, 5, 5) === '255,0,0,255' && at(c, 30, 5) === '0,0,0,0', 'it draws: ' + at(c, 5, 5));
c.font = '20px sans-serif';
assert(c.measureText('width').width > 20, 'it has fonts');

const el = document.createElement('canvas');
el.width = 40; el.height = 30;
document.body.appendChild(el);
const ec = el.getContext('2d');
ec.drawImage(oc, 0, 0);
assert(at(ec, 5, 5) === '255,0,0,255', 'drawn into a canvas');
ec.fillStyle = ec.createPattern(oc, 'repeat');
ec.fillRect(0, 0, 40, 30);
assert(at(ec, 5, 20) === '255,0,0,255', 'as a pattern');

const bmp = oc.transferToImageBitmap();
assert(bmp.width === 40 && at(c, 5, 5) === '0,0,0,0' && c.fillStyle === '#ff0000', 'the bitmap leaves, the state stays');
ec.clearRect(0, 0, 40, 30);
ec.drawImage(bmp, 0, 0);
assert(at(ec, 5, 5) === '255,0,0,255', 'the bitmap has the picture');
oc.width = 10;
assert(oc.width === 10 && c.fillStyle === '#000000', 'a new size starts it again');

let blob = null;
oc.convertToBlob({ type: 'image/jpeg' }).then((b) => { blob = b; });
assert(until(() => blob) && blob.type === 'image/jpeg' && blob.size > 100, 'to a blob');

// In a worker, and a canvas of the page drawn from there.
const src = `
let ctx, n = 0;
onmessage = (e) => {
  if (e.data.canvas) {
    ctx = e.data.canvas.getContext('2d');
    ctx.fillStyle = 'rgb(0,0,255)'; ctx.fillRect(0, 0, 50, 50);
    const own = new OffscreenCanvas(8, 8), o = own.getContext('2d');
    o.fillStyle = 'rgb(0,128,0)'; o.fill(new Path2D('M0 0H8V8H0Z'));
    o.font = '16px sans-serif';
    const p = o.getImageData(1, 1, 1, 1).data;
    const b = own.transferToImageBitmap();
    postMessage({ p: [...p].join(), text: o.measureText('width').width, size: e.data.canvas.width, b }, [b]);
  } else if (e.data === 'animate') {
    const step = (t) => { n++; ctx.canvas.width = 60; ctx.fillStyle = 'rgb(255,255,0)'; ctx.fillRect(0, 0, n, 50); if (n < 20) requestAnimationFrame(step); else postMessage({ n, t }); };
    requestAnimationFrame(step);
  }
};`;
const w = new Worker(URL.createObjectURL(new Blob([src], { type: 'text/javascript' })));
let got = null;
w.onmessage = (e) => { got = e.data; };
w.onerror = (e) => { got = { error: e.message }; };
const shown = document.createElement('canvas');
shown.width = 50; shown.height = 50;
document.body.appendChild(shown);
const control = shown.transferControlToOffscreen();
assert(threw(() => shown.getContext('2d').fillRect(0, 0, 1, 1)) !== '' && threw(() => shown.transferControlToOffscreen()) === 'InvalidStateError', 'it is drawn from elsewhere now');
assert(threw(() => w.postMessage({ canvas: control })) === 'DataCloneError', 'transferred, never copied');
w.postMessage({ canvas: control }, [control]);
assert(control.width === 0 && threw(() => control.getContext('2d')) === 'InvalidStateError', 'gone from here');
assert(until(() => got) && !got.error, 'the worker drew: ' + JSON.stringify(got));
assert(got.p === '0,128,0,255' && got.text > 20 && got.size === 50 && got.b.width === 8, JSON.stringify(got));
const see = (x) => { ec.clearRect(0, 0, 40, 30); ec.drawImage(shown, x, 10, 1, 1, 0, 0, 1, 1); return at(ec, 0, 0); };
assert(until(() => see(10) === '0,0,255,255'), 'the page shows it: ' + see(10));
got = null;
w.postMessage('animate');
assert(until(() => got) && got.n === 20 && got.t > 0, 'frames in the worker');
assert(until(() => see(10) === '255,255,0,255' && see(30) === '0,0,0,0' && shown.width === 60), 'the last one shows, at its size: ' + see(10));
w.terminate();
console.log('offscreen canvas ok');
