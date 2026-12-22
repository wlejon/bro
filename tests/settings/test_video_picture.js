// The viewer's picture (engine/video_output.cpp, the presenter's picture
// pass): graphics.picture.* and graphics.colorVision.* change every pixel
// put on screen, a neutral picture leaves them exact, and an app that turns
// a part off (bro.video.output.allow) shows its own colours again.

document.body.style.margin = '0';
document.body.style.background = 'rgb(200, 100, 50)';
flush();

function px() { advanceTime(16); return getPixel(40, 40); }
function near(p, r, g, b, tol) {
    tol = tol || 3;
    return Math.abs(p.r - r) <= tol && Math.abs(p.g - g) <= tol && Math.abs(p.b - b) <= tol;
}
const fmt = (p) => `${p.r},${p.g},${p.b}`;

bro.settings.reset('graphics');
let p = px();
assert(near(p, 200, 100, 50, 0), 'a neutral picture is exact: ' + fmt(p));

bro.settings.set('graphics.picture.invert', true);
p = px();
assert(near(p, 55, 155, 205), 'inverted: ' + fmt(p));
bro.settings.reset('graphics.picture');

bro.settings.set('graphics.picture.brightness', 0.2);
p = px();
assert(near(p, 251, 151, 101), 'brighter by a fifth of the signal: ' + fmt(p));
bro.settings.reset('graphics.picture');

bro.settings.set('graphics.picture.saturation', 0);
p = px();
assert(p.r === p.g && p.g === p.b && p.r > 50 && p.r < 200, 'no saturation is grey: ' + fmt(p));
bro.settings.reset('graphics.picture');

bro.settings.set('graphics.picture.gamma', 2);
p = px();
assert(p.r > 200 && p.g > 100 && p.b > 50, 'a gamma above 1 lifts: ' + fmt(p));
bro.settings.reset('graphics.picture');

// Colour vision: a red/green correction moves red's difference into green
// and blue; a simulation of no colour at all is grey.
bro.settings.set('graphics.colorVision.mode', 'protan');
p = px();
assert(!near(p, 200, 100, 50, 4), 'protan correction changes the colour: ' + fmt(p));
bro.settings.set('graphics.colorVision.mode', 'mono');
p = px();
assert(p.r === p.g && p.g === p.b, 'mono is grey: ' + fmt(p));

// The app turns colour vision off: its own colours, the setting kept.
assert(bro.video.output.parts.join() === 'picture,colorVision,quality,comfort', 'the parts');
const pol = bro.video.output.allow({ colorVision: false });
assert(pol.colorVision === false && pol.picture === true, 'allow merges: ' + JSON.stringify(pol));
p = px();
assert(near(p, 200, 100, 50, 0), 'colour vision off for the app: ' + fmt(p));
assert(bro.settings.get('graphics.colorVision.mode') === 'mono', 'the viewer keeps the setting');
bro.video.output.allow(true);
p = px();
assert(p.r === p.g && p.g === p.b, 'allowed again: ' + fmt(p));

// "exact": picture off, colour vision stays.
bro.settings.set('graphics.picture.invert', true);
bro.video.output.allow('exact');
p = px();
assert(p.r === p.g && p.g === p.b && p.r > 60, 'exact keeps colour vision, drops the inversion: ' + fmt(p));
bro.video.output.allow(true);

let threw = false;
try { bro.video.output.allow({ sharpness: true }); } catch (e) { threw = e instanceof TypeError; }
assert(threw, 'an unknown part is a TypeError');

bro.settings.reset('graphics');
p = px();
assert(near(p, 200, 100, 50, 0), 'reset is exact again: ' + fmt(p));
const info = bro.video.output.info();
assert(typeof info.rayTracing === 'boolean' && typeof info.hdr === 'boolean', 'info: ' + JSON.stringify(info));

// The presenter's GPU time: a present costs something, the picture pass
// nothing while neutral and something while on. Nothing is the GPU's floor
// between two timestamps written back to back (0.0065 ms on an M-series
// Mac): a small part of the present, and well under the pass when it runs.
// A GPU whose timestamps do not advance (macOS CI's paravirtual one writes
// the same value for all three) times every present at 0: nothing to hold.
// Other programs' work on the GPU stretches a present now and then: the
// quickest of several is the present's own time.
const quickest = () => {
    let best = null;
    for (let i = 0; i < 12; i++) {
        px();
        const now = perf.presentMs();
        if (!best || now.picture < best.picture) best = now;
    }
    return best;
};
px();
let t = quickest();
if (info.gpu && t.total === 0) console.log('SKIP timing: the GPU\'s timestamps do not advance');
else if (info.gpu) {
    const neutral = t.picture;
    assert(t.total > 0 && t.picture >= 0 && t.picture < Math.max(0.005, t.total / 4),
           'a neutral present, no picture pass: ' + JSON.stringify(t));
    bro.settings.set('graphics.picture.contrast', 1.3);
    px(); px();
    t = quickest();
    assert(t.picture > 2 * neutral && t.total >= t.picture, 'the picture pass timed: ' + JSON.stringify(t) +
           ' (neutral ' + neutral + ')');
    assert(__bro.perf.present > 0, 'and in __bro.perf: ' + __bro.perf.present);
    bro.settings.reset('graphics');
}
console.log('PASS video picture');
