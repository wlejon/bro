// CanvasRenderingContext2D fast-call bindings & HTML5 non-finite guards:
//   - Context has sole own property 'canvas'; all methods/accessors live on
//     CanvasRenderingContext2D.prototype.
//   - Illegal constructor / Illegal invocation throw TypeError.
//   - >= 2500-iteration Tier-2 hot loop exercises fast scalar props and
//     noexcept leaf methods (draw, path, transform, save/restore).
//   - Non-finite (NaN / Infinity) arguments are ignored per HTML5 spec
//     without corrupting the CTM or drawing pixels.

function expectTypeError(fn, what) {
    let err = null;
    try { fn(); } catch (e) { err = e; }
    assert(err instanceof TypeError, what + ' throws TypeError, got ' + err);
}

const canvas = document.createElement('canvas');
canvas.width = 32;
canvas.height = 32;
document.body.appendChild(canvas);
flush();

const ctx = canvas.getContext('2d');
assert(ctx instanceof CanvasRenderingContext2D, 'ctx instanceof CanvasRenderingContext2D');
assert(Object.getPrototypeOf(ctx) === CanvasRenderingContext2D.prototype,
       'ctx born on CanvasRenderingContext2D.prototype');

// Sole own property is 'canvas'
const own = Object.getOwnPropertyNames(ctx);
assert(own.length === 1 && own[0] === 'canvas', 'own properties: ' + own.join(','));
assert(ctx.canvas === canvas, 'ctx.canvas matches element');

// Prototype layout and Illegal invocation checks
const proto = CanvasRenderingContext2D.prototype;
for (const name of [
    'save', 'restore', 'translate', 'scale', 'rotate', 'transform', 'resetTransform',
    'beginPath', 'closePath', 'reset', 'fillRect', 'strokeRect', 'clearRect',
    'moveTo', 'lineTo', 'rect', 'arcTo', 'bezierCurveTo', 'quadraticCurveTo', 'arc', 'ellipse',
    'polyline',
]) {
    assert(!Object.prototype.hasOwnProperty.call(ctx, name), name + ' is not own on ctx');
    assert(typeof proto[name] === 'function', name + ' is on CanvasRenderingContext2D.prototype');
}
assert(proto.polyline.length === 1, 'polyline.length === 1');
for (const prop of [
    'lineWidth', 'miterLimit', 'globalAlpha', 'shadowBlur', 'shadowOffsetX', 'shadowOffsetY',
    'lineDashOffset', 'imageSmoothingEnabled', 'canvasWidth', 'canvasHeight',
]) {
    const desc = Object.getOwnPropertyDescriptor(proto, prop);
    assert(desc && typeof desc.get === 'function', prop + ' getter on prototype');
}

expectTypeError(() => new CanvasRenderingContext2D(), 'new CanvasRenderingContext2D()');
expectTypeError(() => proto.fillRect.call({}, 0, 0, 10, 10), 'fillRect on plain object');
expectTypeError(() => proto.translate.call(canvas, 1, 2), 'translate on canvas');
expectTypeError(() => Object.getOwnPropertyDescriptor(proto, 'lineWidth').get.call({}),
                'lineWidth getter on plain object');
expectTypeError(() => Object.getOwnPropertyDescriptor(proto, 'lineWidth').set.call({}, 2),
                'lineWidth setter on plain object');

// Tier-2 hot loop (>= 2500 iterations) exercising fast scalar props & leaf methods
function runHotLoop(c, iters) {
    let acc = 0;
    const polyPts = new Float32Array([0, 0, 4, 0, 4, 4, 0, 4]);
    for (let i = 0; i < iters; i++) {
        c.lineWidth = 2;
        c.miterLimit = 8;
        c.globalAlpha = 0.5;
        c.shadowBlur = 0;
        c.shadowOffsetX = 0;
        c.shadowOffsetY = 0;
        c.lineDashOffset = 1;
        c.imageSmoothingEnabled = (i & 1) === 0;

        acc += c.lineWidth + c.miterLimit + c.globalAlpha + c.shadowBlur +
               c.shadowOffsetX + c.shadowOffsetY + c.lineDashOffset +
               (c.imageSmoothingEnabled ? 1 : 0) + c.canvasWidth + c.canvasHeight;

        c.save();
        c.translate(1, 2);
        c.scale(1, 1);
        c.rotate(0);
        c.transform(1, 0, 0, 1, 0, 0);
        c.resetTransform();
        c.beginPath();
        c.moveTo(0, 0);
        c.lineTo(4, 0);
        c.rect(0, 0, 4, 4);
        c.arc(2, 2, 1, 0, Math.PI, false);
        c.ellipse(2, 2, 1, 1, 0, 0, Math.PI, true);
        c.bezierCurveTo(1, 1, 2, 2, 3, 3);
        c.quadraticCurveTo(1, 2, 3, 4);
        c.arcTo(1, 1, 2, 2, 1);
        c.polyline(polyPts);
        c.closePath();
        c.clearRect(0, 0, 32, 32);
        c.fillRect(0, 0, 2, 2);
        c.strokeRect(0, 0, 2, 2);
        c.restore();
    }
    return acc;
}

const sum = runHotLoop(ctx, 2500);
assert(Number.isFinite(sum) && sum > 0, 'hot loop completed with finite sum: ' + sum);

// Non-finite guards: NaN and Infinity must not corrupt CTM or paint pixels
ctx.reset();
ctx.fillStyle = '#000000';
ctx.clearRect(0, 0, 32, 32);
ctx.translate(4, 6);
ctx.translate(NaN, 10);
ctx.translate(10, Infinity);
ctx.scale(NaN, 2);
ctx.scale(2, -Infinity);
ctx.rotate(NaN);
ctx.rotate(Infinity);
ctx.transform(1, 0, 0, 1, NaN, 0);
ctx.transform(Infinity, 0, 0, 1, 0, 0);

const m = ctx.getTransform();
assert(m.a === 1 && m.b === 0 && m.c === 0 && m.d === 1 && m.e === 4 && m.f === 6,
       'CTM untouched by non-finite transform args: ' + [m.a, m.b, m.c, m.d, m.e, m.f].join(','));

ctx.fillStyle = '#00ff00';
ctx.fillRect(NaN, 0, 10, 10);
ctx.fillRect(0, Infinity, 10, 10);
ctx.fillRect(0, 0, NaN, 10);
ctx.fillRect(0, 0, 10, -Infinity);
// Omitted args arrive as NaN in fast-call path -> ignored
ctx.fillRect(0, 0);

// Draw a valid green 8x8 rect at translated origin (4, 6)
ctx.fillRect(0, 0, 8, 8);
const pxIn = ctx.getImageData(6, 8, 1, 1).data;
assert(pxIn[0] === 0 && pxIn[1] === 255 && pxIn[2] === 0 && pxIn[3] === 255,
       'valid fillRect rendered green pixel at (6,8): ' + Array.from(pxIn).join(','));
const pxOut = ctx.getImageData(0, 0, 1, 1).data;
assert(pxOut[3] === 0, 'pixel outside valid rect stayed transparent: ' + Array.from(pxOut).join(','));

// Polyline fast-call (Float32Array) + plain JS Array fallback pixel check
ctx.reset();
ctx.clearRect(0, 0, 32, 32);
ctx.fillStyle = '#0000ff';
ctx.beginPath();
ctx.polyline([2, 2, 14, 2, 14, 14, 2, 14]);
ctx.closePath();
ctx.fill();
const pxPolyArr = ctx.getImageData(8, 8, 1, 1).data;
assert(pxPolyArr[0] === 0 && pxPolyArr[1] === 0 && pxPolyArr[2] === 255 && pxPolyArr[3] === 255,
       'polyline plain JS array fallback rendered blue pixel: ' + Array.from(pxPolyArr).join(','));

ctx.clearRect(0, 0, 32, 32);
ctx.fillStyle = '#ff0000';
ctx.beginPath();
ctx.polyline(new Float32Array([16, 16, 28, 16, 28, 28, 16, 28]));
ctx.closePath();
ctx.fill();
const pxPolyTa = ctx.getImageData(22, 22, 1, 1).data;
assert(pxPolyTa[0] === 255 && pxPolyTa[1] === 0 && pxPolyTa[2] === 0 && pxPolyTa[3] === 255,
       'polyline Float32Array fast-call rendered red pixel: ' + Array.from(pxPolyTa).join(','));

console.log('PASS: test_canvas2d_fast_calls');
