// Driven by tests/layout/test_page_partial_verify.js (in a child
// bro-headless): the page's own partial raster in the
// frame loop, each pass checked against the same recording rastered whole
// (setScrollLayerVerify), on a page of rounded cells with a rounded clip over
// a gradient and text every twenty rows, one cell toggled a frame.

setScrollLayerVerify(true);
const style = document.createElement('style');
style.textContent = `body { margin: 0; background: #fff }
.cell { display: inline-block; width: 6.5px; height: 6px; margin: 1px 1.25px; border-radius: 2px; background: rgb(200,200,200); }
.cell.on { background-color: rgb(9, 9, 9); }
.cell.dim { opacity: 0.8; }
.vignette { position: fixed; inset: 0; pointer-events: none; opacity: 0.4; background: radial-gradient(ellipse at center, rgba(0, 0, 0, 0) 55%, rgba(200, 20, 10, 0.55) 100%); }
.box { margin: 3.5px; padding: 2px; border-radius: 9px; overflow: hidden; background: linear-gradient(90deg, #f80, #80f); }
.box span { display: block; height: 30px; background: #036; color: #fff }`;
document.head.appendChild(style);
const cells = [];
for (let r = 0; r < 200; r++) {
    const row = document.createElement('div');
    if (r % 20 === 0) {
        const b = document.createElement('div');
        b.className = 'box';
        const s = document.createElement('span');
        s.textContent = 'rounded ' + r;
        b.append(s);
        row.append(b);
    }
    // No strut: a row is its cells' 8 px whatever the platform's font
    // (Arial's line-height normal made it ~18, most rows below the fold).
    row.style.fontSize = '0';
    for (let c = 0; c < 19; c++) {
        const s = document.createElement('span');
        // Every fifth cell faded: a layer of alpha around its one fill,
        // which the recording folds into the fill's colour.
        s.className = c % 5 === 0 ? 'cell dim' : 'cell';
        row.append(s);
        cells.push(s);
    }
    document.body.append(row);
}
// Over it all, a faded vignette: a layer over every damage, until its
// gradient's stops take the alpha.
const vignette = document.createElement('div');
vignette.className = 'vignette';
document.body.append(vignette);
flush();
// Only cells in view change the page, and one toggled every fourth frame has
// a pass of its own however long the platform's raster thread takes (toggles
// a frame apart merged into a few passes on Windows).
const shown = cells.filter((c) => c.getBoundingClientRect().bottom < innerHeight);
assert(shown.length > 200, `cells in view: ${shown.length}`);
let i = 0, frame = 0;
function tick() {
    if (frame++ % 4 === 0) shown[(i++ * 37) % shown.length].classList.toggle('on');
    requestAnimationFrame(tick);
}
requestAnimationFrame(tick);
runFrames(30, { stepMs: 16 });
const p0 = perf.stats().paint;
runFrames(200, { stepMs: 16 });
const p1 = perf.stats().paint;
const partial = p1.pagePartialRasters - p0.pagePartialRasters;
const apart = p1.pagePartialMismatch - p0.pagePartialMismatch;
const whole = (k) => p1[k] - p0[k];
console.log(`PAGE_PARTIAL partial=${partial} apart=${apart} of ${p1.rasterPasses - p0.rasterPasses} passes; ` +
            `whole: history=${whole('pageWholeHistory')} cover=${whole('pageWholeCover')} area=${whole('pageWholeArea')}`);
assert(partial >= 20, `a cell toggled draws only what reaches it (${partial} partial passes)`);
assert(apart === 0, `every partial pass of the page is its whole raster, pixel for pixel (${apart} apart)`);
// A faded cell is its fill at the faded alpha, and the faded vignette its
// gradient at it, no layer: a toggle under them is bounded like any other (a
// layer's device is the clip it opens under, and a damage reaching into one
// made the pass whole).
assert(whole('pageWholeCover') === 0, `a toggle under faded fills is a partial pass (${whole('pageWholeCover')} whole for a layer)`);
