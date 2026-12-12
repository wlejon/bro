// One element animating its transform (a scale and a move) and opacity is
// painted once at rest and placed by the compositor, scaled, moved and faded
// as it is composited (DrawTraversal::setPromotedComposite): the frame loop
// rasters it once per pool copy, not each frame. What a window shows then has
// to match a frame recorded with the transform and opacity painted in.
// A rotation is no scale and move: that one is painted in, frame by frame.

const sheet = document.createElement('style');
// Barely moving over the run (a test compares a presented frame with one
// recorded after it), but running: promoted.
sheet.textContent = `
body { margin: 0; background: rgb(20, 24, 30); }
.screen { position: fixed; left: 60px; top: 40px; width: 360px; height: 220px; background: rgb(40, 60, 90);
          transform-origin: 30% 40%; }
.screen i { position: absolute; display: block; }
.zoom { animation: zoom 1000s linear both; }
.spin { animation: spin 1000s linear both; }
@keyframes zoom { from { transform: translate(12px, -8px) scale(1.25, 1.1); opacity: 0.6; }
                  to { transform: translate(12.01px, -8px) scale(1.2501, 1.1); opacity: 0.6001; } }
@keyframes spin { from { transform: rotate(8deg); opacity: 0.6; } to { transform: rotate(8.001deg); opacity: 0.6; } }`;
document.head.appendChild(sheet);
const screen = document.createElement('div');
screen.className = 'screen';
screen.innerHTML =
    '<i style="left: 20px; top: 20px; width: 120px; height: 80px; background: rgb(230, 60, 40)"></i>' +
    '<i style="left: 180px; top: 30px; width: 140px; height: 150px; background: rgb(60, 220, 120); border-radius: 18px"></i>' +
    '<i style="left: 30px; top: 130px; width: 110px; height: 60px; background: linear-gradient(90deg, #fd0, #08f)"></i>';
document.body.appendChild(screen);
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

function run(cls, label) {
    screen.className = `screen ${cls}`;
    runFrames(4, { stepMs: 16 });
    const s0 = perf.stats().paint;
    runFrames(30, { stepMs: 16 });
    const s1 = perf.stats().paint;
    const placed = s1.placedLayers - s0.placedLayers, rasters = s1.placedRasters - s0.placedRasters;
    const d = diff(presentedImage(), frameImage());
    console.log(`${label}: placed ${placed} of 30 passes, ${rasters} rasters of it; ` +
                `against a frame painted in: mean difference ${d.mean.toFixed(3)}, ${d.far} pixels far off`);
    return { placed, rasters, d };
}

const zoom = run('zoom', 'scaled, moved and faded');
assert(zoom.placed >= 20, `the scaled element is placed by the compositor (${zoom.placed} passes)`);
// Once into each pool copy's surface, and not again while it only moves.
assert(zoom.rasters <= 2, `it is rastered once per pool copy (${zoom.rasters})`);
// The compositor samples the rest pixels scaled (bilinear) where the frame
// painted at the scale: the edges soften by a pixel, nothing moves.
assert(zoom.d.mean < 1.0, `it looks as the painted frame does (mean ${zoom.d.mean.toFixed(3)})`);
assert(zoom.d.far < 1500, `no part of it is out of place (${zoom.d.far} pixels far off)`);

const spin = run('spin', 'rotated');
assert(spin.placed === 0, `a rotated element is painted in, not placed (${spin.placed})`);
assert(spin.d.far === 0, `and is what the painted frame is (${spin.d.far} pixels far off)`);

console.log('test_promoted_placed: OK');
