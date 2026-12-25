// getContext('2d', settings) and what a context makes of its canvas's style:
// the settings read back, colour spaces of ImageData, relative font sizes,
// the parts drawImage leaves out, and drawFocusIfNeeded.

function canvas(w, h) {
    const c = document.createElement('canvas');
    c.width = w; c.height = h;
    document.body.appendChild(c);
    return c;
}
function near(px, want, what) {
    const got = Array.from(px).slice(0, 4);
    assert(got.every((v, i) => Math.abs(v - want[i]) <= 3), what + ': got ' + got + ', want ' + want);
}

// --- settings ---------------------------------------------------------------
{
    const said = canvas(8, 8).getContext('2d').getContextAttributes();
    assert(said.alpha === true && said.desynchronized === false && said.willReadFrequently === false &&
           said.colorSpace === 'srgb', 'the usual settings: ' + JSON.stringify(said));
    const other = canvas(8, 8).getContext('2d', { alpha: false, willReadFrequently: true, colorSpace: 'display-p3' })
        .getContextAttributes();
    assert(other.alpha === false && other.willReadFrequently === true && other.colorSpace === 'display-p3',
           'as asked: ' + JSON.stringify(other));

    const c = canvas(8, 8);
    let threw = null;
    try { c.getContext('2d', { get alpha() { throw new RangeError('mine'); } }); } catch (e) { threw = e; }
    assert(threw instanceof RangeError, 'a getter\'s error comes through: ' + threw);
    threw = null;
    try { c.getContext('2d', { colorSpace: 'nonsense' }); } catch (e) { threw = e; }
    assert(threw instanceof TypeError, 'an unknown colour space is a TypeError: ' + threw);
    let reads = 0;
    const ctx = c.getContext('2d', { get alpha() { ++reads; return false; } });
    assert(ctx && reads === 1, 'the errors left the canvas without a context, and alpha is read once: ' + reads);

    const again = canvas(8, 8);
    let inner = null;
    const outer = again.getContext('2d', { get alpha() { inner = again.getContext('2d'); return true; } });
    assert(inner && inner === outer, 'a context made by a getter is the one');
    assert(again.getContext('no such thing') === null, 'an unknown type is null');

    const given = canvas(8, 8);
    given.transferControlToOffscreen();
    threw = null;
    try { given.getContext('2d'); } catch (e) { threw = e; }
    assert(threw && threw.name === 'InvalidStateError', 'a transferred canvas gives no context: ' + threw);
}

// --- alpha: false -----------------------------------------------------------
for (const c of [canvas(20, 20), new OffscreenCanvas(20, 20)]) {
    const ctx = c.getContext('2d', { alpha: false });
    const at = (x, y) => ctx.getImageData(x, y, 1, 1).data;
    const black = [0, 0, 0, 255];
    near(at(5, 5), black, 'opaque black before anything is drawn');
    ctx.fillStyle = 'rgba(255, 0, 0, 0.5)';
    ctx.fillRect(0, 0, 20, 20);
    near(at(5, 5), [128, 0, 0, 255], 'half red over black');
    ctx.clearRect(0, 0, 10, 20);
    near(at(5, 5), black, 'cleared to black');
    near(at(15, 5), [128, 0, 0, 255], 'and only there');
    ctx.fillStyle = '#00f';
    ctx.globalCompositeOperation = 'destination-out';
    ctx.fillRect(10, 0, 10, 10);
    near(at(15, 5), black, 'erased to black');
    ctx.globalCompositeOperation = 'copy';
    ctx.fillStyle = 'rgba(0, 0, 255, 0.5)';
    ctx.fillRect(0, 0, 20, 20);
    near(at(5, 5), [0, 0, 128, 255], 'a copy of half blue is over black');
    ctx.globalCompositeOperation = 'source-over';
    ctx.save();
    ctx.beginPath();
    ctx.rect(0, 0, 5, 5);
    ctx.clip();
    ctx.putImageData(new ImageData(new Uint8ClampedArray([0, 255, 0, 128]), 1, 1), 12, 12);
    near(at(12, 12), [0, 128, 0, 255], 'pixels put are over black, whatever the clip');
    ctx.restore();
    ctx.reset();
    near(at(12, 12), black, 'a reset is to black');
    c.width = 30;
    near(at(25, 5), black, 'and so is a new size');
    const to = canvas(4, 4).getContext('2d');
    to.fillStyle = '#fff';
    to.fillRect(0, 0, 4, 4);
    to.drawImage(c, 0, 0);
    near(to.getImageData(2, 2, 1, 1).data, black, 'drawn as opaque');
}

// --- colour spaces ----------------------------------------------------------
{
    assert(new ImageData(2, 2).colorSpace === 'srgb', 'ImageData is sRGB');
    assert(new ImageData(2, 2, { colorSpace: 'display-p3' }).colorSpace === 'display-p3', 'or as asked');
    const held = new ImageData(new Uint8ClampedArray(16), 2, 2, { colorSpace: 'display-p3' });
    assert(held.colorSpace === 'display-p3' && held.height === 2, 'also with its own data');

    const ctx = canvas(8, 8).getContext('2d');
    ctx.fillStyle = '#f00';
    ctx.fillRect(0, 0, 8, 8);
    near(ctx.getImageData(1, 1, 1, 1).data, [255, 0, 0, 255], 'red as sRGB');
    const p3 = ctx.getImageData(1, 1, 1, 1, { colorSpace: 'display-p3' });
    assert(p3.colorSpace === 'display-p3', 'it says its space: ' + p3.colorSpace);
    near(p3.data, [234, 51, 35, 255], 'red as Display P3');
    ctx.clearRect(0, 0, 8, 8);
    ctx.putImageData(p3, 3, 3);
    near(ctx.getImageData(3, 3, 1, 1).data, [255, 0, 0, 255], 'and put back');
}

// --- a font's relative sizes ------------------------------------------------
{
    const c = canvas(8, 8);
    c.style.fontSize = '20px';
    c.style.lineHeight = '30px';
    const ctx = c.getContext('2d');
    ctx.font = '2em sans-serif';
    assert(/^40px /.test(ctx.font), '2em: ' + ctx.font);
    ctx.font = '1lh sans-serif';
    assert(/^30px /.test(ctx.font), '1lh: ' + ctx.font);
    ctx.font = 'italic 150% sans-serif';
    assert(/30px /.test(ctx.font) && /italic/.test(ctx.font), '150%: ' + ctx.font);
    const root = parseFloat(getComputedStyle(document.documentElement).fontSize);
    ctx.font = '2rem sans-serif';
    assert(parseFloat(ctx.font) === root * 2, '2rem: ' + ctx.font);
}

// --- drawImage --------------------------------------------------------------
{
    const src = canvas(10, 10), s = src.getContext('2d');
    s.fillStyle = '#0f0';
    s.fillRect(0, 0, 10, 10);
    const ctx = canvas(40, 40).getContext('2d');
    const at = (x, y) => ctx.getImageData(x, y, 1, 1).data;

    // Half of the part is left of the picture: that half of the place is empty.
    ctx.drawImage(src, -10, 0, 20, 10, 0, 0, 40, 40);
    near(at(10, 20), [0, 0, 0, 0], 'beyond the picture');
    near(at(30, 20), [0, 255, 0, 255], 'inside it');

    ctx.clearRect(0, 0, 40, 40);
    ctx.drawImage(src, 10, 10, -10, -10, 30, 30, -20, -20);
    near(at(20, 20), [0, 255, 0, 255], 'negative sizes name the same place');
    near(at(5, 5), [0, 0, 0, 0], 'and no more');

    ctx.clearRect(0, 0, 40, 40);
    ctx.drawImage(src, 0, 0, 0, 10, 0, 0, 40, 40);
    ctx.drawImage(src, 0, 0, NaN, 10);
    near(at(20, 20), [0, 0, 0, 0], 'an empty part draws nothing');
}

// --- drawFocusIfNeeded ------------------------------------------------------
{
    const c = canvas(40, 40);
    const button = document.createElement('button');
    c.appendChild(button);
    const outside = document.createElement('button');
    document.body.appendChild(outside);
    flush();
    const ctx = c.getContext('2d');
    const drawn = () => ctx.getImageData(0, 0, 40, 40).data.some(v => v !== 0);
    ctx.beginPath();
    ctx.rect(10, 10, 20, 20);
    ctx.drawFocusIfNeeded(button);
    assert(!drawn(), 'not focused, no ring');
    outside.focus();
    ctx.drawFocusIfNeeded(outside);
    assert(!drawn(), 'not inside the canvas, no ring');
    button.focus();
    if (document.activeElement === button) {
        ctx.globalAlpha = 0;
        ctx.drawFocusIfNeeded(button);
        assert(drawn(), 'the focused one has a ring, whatever globalAlpha');
        assert(ctx.globalAlpha === 0, 'and the state stays');
        ctx.clearRect(0, 0, 40, 40);
        const path = new Path2D();
        path.rect(5, 5, 10, 10);
        ctx.drawFocusIfNeeded(path, button);
        assert(ctx.getImageData(5, 8, 1, 1).data[3] > 0, 'along a path');
    }
}

console.log('canvas context settings OK');
