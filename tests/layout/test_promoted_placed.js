// An element animating its transform (a scale and a move) and opacity is
// painted once at rest, into a surface the size of what it paints, and placed
// by the compositor, scaled, moved and faded as it is composited
// (DrawTraversal::setPromotedPlaced): the frame loop rasters it once per pool
// copy, not each frame. What a window shows then has to match a frame
// recorded with the transform and opacity painted in. Two at once are each
// placed. A rotation is no scale and move: painted in, frame by frame, into
// a piece of its own between the placed ones, in the page's order.

const sheet = document.createElement('style');
// Barely moving over the run (a test compares a presented frame with one
// recorded after it), but running: promoted.
sheet.textContent = `
body { margin: 0; background: rgb(20, 24, 30); }
.screen { position: fixed; left: 60px; top: 40px; width: 360px; height: 220px; background: rgb(40, 60, 90);
          transform-origin: 30% 40%; }
.tag { position: fixed; left: 120px; top: 200px; padding: 6px 14px; font: 24px sans-serif; color: #fff;
       background: rgb(150, 40, 160); text-shadow: 0 0 8px #0ff; }
.screen i { position: absolute; display: block; }
.zoom { animation: zoom 1000s linear both; }
.rise { animation: rise 1000s linear both; }
.spin { animation: spin 1000s linear both; }
.gone { display: none; }
@keyframes zoom { from { transform: translate(12px, -8px) scale(1.25, 1.1); opacity: 0.6; }
                  to { transform: translate(12.01px, -8px) scale(1.2501, 1.1); opacity: 0.6001; } }
@keyframes rise { from { transform: translateY(-20px) scale(1.5); opacity: 0.8; }
                  to { transform: translateY(-20.01px) scale(1.5); opacity: 0.8; } }
@keyframes spin { from { transform: rotate(8deg); opacity: 0.6; } to { transform: rotate(8.001deg); opacity: 0.6; } }
.tilt { animation: tilt 1000s linear both; }
@keyframes tilt { from { transform: rotate(-6deg); } to { transform: rotate(-6.001deg); } }`;
document.head.appendChild(sheet);
const screen = document.createElement('div');
screen.innerHTML =
    '<i style="left: 20px; top: 20px; width: 120px; height: 80px; background: rgb(230, 60, 40)"></i>' +
    '<i style="left: 180px; top: 30px; width: 140px; height: 150px; background: rgb(60, 220, 120); border-radius: 18px"></i>' +
    '<i style="left: 30px; top: 130px; width: 110px; height: 60px; background: linear-gradient(90deg, #fd0, #08f)"></i>';
document.body.appendChild(screen);
const tag = document.createElement('div');
tag.textContent = 'Wave 12';
document.body.appendChild(tag);
flush();

function diff(a, b) {
    assert(a && b && a.width === b.width && a.height === b.height, 'two frames the same size');
    let sum = 0, far = 0;
    const n = a.width * a.height;
    for (let i = 0; i < a.data.length; i += 4) {
        const d = Math.max(Math.abs(a.data[i] - b.data[i]), Math.abs(a.data[i + 1] - b.data[i + 1]),
                           Math.abs(a.data[i + 2] - b.data[i + 2]));
        sum += d;
        if (d > 24) ++far;
    }
    return { mean: sum / n, far };
}

function run(screenCls, tagCls, label) {
    screen.className = `screen ${screenCls}`;
    tag.className = `tag ${tagCls}`;
    runFrames(4, { stepMs: 16 });
    const s0 = perf.stats().paint;
    runFrames(30, { stepMs: 16 });
    const s1 = perf.stats().paint;
    const placed = s1.placedLayers - s0.placedLayers, rasters = s1.placedRasters - s0.placedRasters;
    const d = diff(presentedImage(), frameImage());
    console.log(`${label}: ${placed} placed over 30 passes, ${rasters} rasters of them; ` +
                `against a frame painted in: mean difference ${d.mean.toFixed(3)}, ${d.far} pixels far off`);
    return { placed, rasters, d };
}

// (A promoted layer composites over the page's: the tag, over the screen,
// is gone while it is not promoted too.)
const zoom = run('zoom', 'gone', 'one scaled, moved and faded');
assert(zoom.placed >= 20, `the scaled element is placed by the compositor (${zoom.placed} passes)`);
// Once into each pool copy's surface, and not again while it only moves.
assert(zoom.rasters <= 2, `it is rastered once per pool copy (${zoom.rasters})`);
// The compositor samples the rest pixels scaled (bilinear) where the frame
// painted at the scale: the edges soften by a pixel, nothing moves.
assert(zoom.d.mean < 1.0, `it looks as the painted frame does (mean ${zoom.d.mean.toFixed(3)})`);
assert(zoom.d.far < 1500, `no part of it is out of place (${zoom.d.far} pixels far off)`);

const both = run('zoom', 'rise', 'two placed at once');
assert(both.placed >= 50, `both are placed (${both.placed} over 30 passes)`);
assert(both.rasters <= 4, `each rastered once per pool copy (${both.rasters})`);
assert(both.d.mean < 1.0, `they look as the painted frame does (mean ${both.d.mean.toFixed(3)})`);
assert(both.d.far < 2500, `no part of them is out of place (${both.d.far} pixels far off)`);

const spin = run('spin', 'gone', 'rotated');
assert(spin.placed === 0, `a rotated element is painted in, not placed (${spin.placed})`);
assert(spin.d.far === 0, `and is what the painted frame is (${spin.d.far} pixels far off)`);

// The tag is over the screen in the page: each order of one placed and one
// painted in composites as the page stacks them.
const under = run('spin', 'rise', 'rotated, a placed one over it');
assert(under.placed >= 25, `the one over a rotated one is placed (${under.placed})`);
assert(under.d.far < 1500, `and stacks as the painted frame does (${under.d.far} pixels far off)`);
const over = run('zoom', 'spin', 'placed, a rotated one over it');
assert(over.placed >= 25, `the one under a rotated one is placed (${over.placed})`);
assert(over.d.far < 1500, `and stacks as the painted frame does (${over.d.far} pixels far off)`);
// Opaque, the one painted in after the placed one is a piece the size of
// what it paints (an opacity layer cannot be bounded: the page's size).
const tilted = run('zoom', 'tilt', 'placed, an opaque rotated one over it');
assert(tilted.placed >= 25, `the one under it is placed (${tilted.placed})`);
assert(tilted.d.far < 1500, `and the one over it is where the painted frame has it (${tilted.d.far} pixels far off)`);

// A bar's fill animating inside a panel centred by a transform: the panel's
// transform still holds the fill where its track is.
const panel = document.createElement('div');
panel.innerHTML = '<div class="track"><div class="fill"></div></div>';
panel.className = 'panel';
const sheet2 = document.createElement('style');
sheet2.textContent = `
.panel { position: fixed; left: 50%; top: 290px; width: 300px; padding: 8px; transform: translateX(-50%); background: #223; }
.track { height: 14px; border-radius: 7px; overflow: hidden; background: #445; }
.fill { height: 100%; background: rgb(60, 220, 120); transform-origin: 0 50%; animation: fill 1000s linear both; }
@keyframes fill { from { transform: scaleX(0.6); } to { transform: scaleX(0.6001); } }`;
document.head.appendChild(sheet2);
document.body.appendChild(panel);
const bar = run('', 'gone', 'a fill in a transformed panel');
assert(bar.d.far < 200, `the fill is in its track (${bar.d.far} pixels far off)`);

// One inside a scroller, scaled past its edge: the scroller's clip, a rect,
// is the compositor's and cuts it there.
panel.remove();
const scroller = document.createElement('div');
scroller.style.cssText = 'position: fixed; left: 40px; top: 40px; width: 260px; height: 160px; overflow: hidden; background: #234';
scroller.innerHTML = '<div class="inner" style="margin: 20px; width: 200px; height: 100px; background: linear-gradient(90deg, #f60, #0cf)"></div>';
document.body.appendChild(scroller);
const s1 = document.createElement('style');
s1.textContent = `.inner { animation: grow 1000s linear both; }
@keyframes grow { from { transform: scale(1.6); opacity: 0.9; } to { transform: scale(1.6001); opacity: 0.9; } }`;
document.head.appendChild(s1);
const cut = run('gone', 'gone', 'scaled past a scroller edge');
assert(cut.placed >= 25, `the one in the scroller is placed (${cut.placed})`);
assert(cut.d.far < 400, `and cut at the scroller's edge (${cut.d.far} pixels far off)`);
scroller.remove();
document.body.appendChild(panel);

// A label the page lays over the bar (after it): a layer over the page would
// cover it, so the fill is painted in with the page.
const label = document.createElement('span');
label.textContent = '1400 / 1400';
label.style.cssText = 'position: absolute; left: 14px; top: 6px; font: bold 14px sans-serif; color: #fff';
panel.appendChild(label);
const s0 = perf.stats().paint;
const labelled = run('', 'gone', 'a fill under a label');
assert(labelled.d.far < 50, `the label shows over the fill (${labelled.d.far} pixels far off)`);
assert(perf.stats().paint.placedLayers === s0.placedLayers, 'the fill under the label is not placed');

console.log('test_promoted_placed: OK');
