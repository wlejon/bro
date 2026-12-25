// A 2D context with a colorSpace and a colorType of its own: colours outside
// sRGB and brighter than white, in and out of the canvas, from canvas to
// canvas, and through a file.

const F16 = { pixelFormat: 'rgba-float16' };

function canvas(settings, size = 8) {
    const c = document.createElement('canvas');
    c.width = c.height = size;
    return c.getContext('2d', settings);
}
function near(got, want, by, what) {
    got = Array.from(got).slice(0, 4);
    assert(got.every((v, i) => Math.abs(v - want[i]) <= by), what + ': got ' + got + ', want ' + want);
}
function filled(settings, color) {
    const ctx = canvas(settings);
    ctx.fillStyle = color;
    ctx.fillRect(0, 0, 8, 8);
    return ctx;
}
const at = (ctx, settings) => ctx.getImageData(2, 2, 1, 1, settings).data;

const probe = canvas().getImageData(0, 0, 1, 1, F16);
assert(probe.data instanceof Float16Array, 'half floats of a plain canvas, when asked');

// --- ImageData --------------------------------------------------------------
{
    assert(probe.pixelFormat === 'rgba-float16' && probe.data.length === 4, 'it says its format');
    assert(new ImageData(2, 2).pixelFormat === 'rgba-unorm8', 'bytes unless asked');
    const held = new ImageData(new Float16Array(16), 2, 2, F16);
    assert(held.data.length === 16 && held.pixelFormat === 'rgba-float16', 'with its own array');
    const copy = structuredClone(held);
    assert(copy.data instanceof Float16Array && copy.pixelFormat === 'rgba-float16', 'and cloned');
}

// --- 8 bits of Display P3 ---------------------------------------------------
{
    const p3 = { colorSpace: 'display-p3' };
    near(at(filled(p3, '#f00')), [234, 51, 35, 255], 2, 'sRGB red, in the canvas\'s space unless asked');
    near(at(filled(p3, '#f00'), { colorSpace: 'srgb' }), [255, 0, 0, 255], 3, 'and as sRGB');
    const red = filled(p3, 'color(display-p3 1 0 0)');
    near(at(red), [255, 0, 0, 255], 1, 'Display P3\'s own red');
    near(at(red, { colorSpace: 'srgb' }), [255, 0, 0, 255], 1, 'the nearest sRGB has');

    const to = canvas(p3);
    to.drawImage(red.canvas, 0, 0);
    near(at(to), [255, 0, 0, 255], 1, 'from canvas to canvas');
    const pattern = canvas(p3);
    pattern.fillStyle = pattern.createPattern(red.canvas, 'repeat');
    pattern.fillRect(0, 0, 8, 8);
    near(at(pattern), [255, 0, 0, 255], 1, 'as a pattern');
    const plain = canvas();
    plain.drawImage(filled(p3, 'color(display-p3 0.7333 0 0)').canvas, 0, 0);
    near(at(plain), [205, 0, 0, 255], 2, 'onto sRGB');
}

// --- Half floats ------------------------------------------------------------
for (const colorSpace of ['srgb', 'display-p3', 'srgb-linear', 'display-p3-linear']) {
    const wide = { colorSpace, colorType: 'float16' };
    const linear = { colorSpace: 'srgb-linear', ...F16 };
    const ctx = filled(wide, 'color(srgb-linear 16 0.5 0)');
    near(at(ctx, linear), [16, 0.5, 0, 1], 0.1, colorSpace + ': brighter than white');
    near(at(ctx, { colorSpace: 'srgb', pixelFormat: 'rgba-unorm8' }), [255, 188, 0, 255], 2, colorSpace + ': as bytes');

    const px = new ImageData(new Float16Array([0.25, -0.5, 3, 1]), 1, 1, { colorSpace, ...F16 });
    ctx.putImageData(px, 2, 2);
    near(at(ctx, { colorSpace, ...F16 }), [0.25, -0.5, 3, 1], 0.005, colorSpace + ': what is put comes back');

    // A step 8 bits do not have.
    const fine = new ImageData(new Float16Array([0.5005, 0.5, 0.5, 1]), 1, 1, { colorSpace, ...F16 });
    ctx.putImageData(fine, 2, 2);
    const got = at(ctx, { colorSpace, ...F16 });
    assert(got[0] > got[1], colorSpace + ': finer than 8 bits: ' + got);

    const sum = filled(wide, 'color(srgb-linear 1 1 1)');
    sum.globalCompositeOperation = 'lighter';
    sum.fillRect(0, 0, 8, 8);
    assert(at(sum, linear)[0] > 1.5, colorSpace + ': two whites are more than one: ' + at(sum, linear));

    const slope = canvas(wide);
    const g = slope.createLinearGradient(0, 0, 8, 0);
    g.addColorStop(0, 'color(srgb-linear 4 4 4)');
    g.addColorStop(1, 'color(srgb-linear 4 4 4)');
    slope.fillStyle = g;
    slope.filter = 'blur(1px)';
    slope.fillRect(-20, -20, 48, 48);
    near(at(slope, linear), [4, 4, 4, 1], 0.1, colorSpace + ': a gradient through a filter');
}

// --- Bitmaps and files ------------------------------------------------------
async function through(toneMapping, decode) {
    const ctx = filled({ colorSpace: 'srgb-linear', colorType: 'float16', toneMapping: { mode: toneMapping } },
                       'color(srgb-linear 16 16 16)');
    const to = canvas({ colorSpace: 'srgb-linear', colorType: 'float16' });
    to.drawImage(await decode(ctx.canvas), 0, 0);
    return at(to, { colorSpace: 'srgb-linear', ...F16 });
}
const blobOf = (c) => new Promise((done) => c.toBlob(done, 'image/png'));

(async () => {
    near(await through('extended', (c) => createImageBitmap(c)), [16, 16, 16, 1], 0.05, 'an ImageBitmap');
    const file = async (c) => createImageBitmap(await blobOf(c));
    near(await through('extended', file), [16, 16, 16, 1], 1, 'a PNG with extended tone mapping');
    near(await through('standard', file), [1, 1, 1, 1], 0.05, 'and with standard');

    const p3 = filled({ colorSpace: 'display-p3' }, 'color(display-p3 1 0 0)');
    const bytes = new Uint8Array(await (await blobOf(p3.canvas)).arrayBuffer());
    const text = String.fromCharCode(...bytes);
    assert(text.includes('iCCP') && text.includes('cICP') && bytes[24] === 8, 'a Display P3 PNG says so');
    const deep = filled({ colorSpace: 'display-p3', colorType: 'float16' }, 'color(display-p3 1 0 0)');
    assert(new Uint8Array(await (await blobOf(deep.canvas)).arrayBuffer())[24] === 16, 'and of half floats has 16 bits');
    const back = canvas({ colorSpace: 'display-p3' });
    back.drawImage(await createImageBitmap(await blobOf(p3.canvas)), 0, 0);
    near(at(back), [255, 0, 0, 255], 2, 'and is read as Display P3');
})().then(() => { globalThis.wideDone = true; }, (e) => { globalThis.wideDone = e; });

assert(waitUntil(() => globalThis.wideDone !== undefined), 'the bitmaps settle');
assert(globalThis.wideDone === true, 'bitmaps and files: ' + (globalThis.wideDone && globalThis.wideDone.message));

console.log('wide canvas OK');
