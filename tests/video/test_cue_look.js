// @realtime
// A cue's outline, its lines of one length, the slide of a region that
// scrolls (seen on its way, while the film plays), and cues that make room
// for the controls.

const os = require('os');
const path = require('path');
const fs = require('fs');

const src = path.join(os.tmpdir(), `bro_cue_look_${Date.now()}.webm`);
const enc = new VideoEncoder({ path: src, width: 64, height: 48, fps: 30, quality: 'realtime' });
const px = new Uint8Array(64 * 48 * 4).fill(255);
for (let f = 0; f < 90; f++) enc.addFrameRGBA(px);
enc.finish();

const PLAIN = `
    #v::cue { background: rgb(0, 0, 200); color: rgb(0, 0, 200); font-size: 40px; line-height: 40px }
    #v::cue(.g) { background: rgb(0, 160, 0); color: rgb(0, 160, 0) }`;
const style = document.createElement('style');
style.textContent = PLAIN;
document.head.appendChild(style);
document.body.style.margin = '0';
const v = document.createElement('video');
v.id = 'v';
v.muted = true;
v.style.cssText = 'position:absolute;left:0;top:0;display:block;width:400px;height:300px';
document.body.appendChild(v);
v.src = src;
const track = v.addTextTrack('subtitles');
track.mode = 'showing';
assert(waitUntil(() => v.readyState >= 2), 'the film opens');
v.currentTime = 0.2;
assert(waitUntil(() => !v.seeking), 'it is sought');

const is = (p, want) => Math.abs(p.r - want[0]) < 12 && Math.abs(p.g - want[1]) < 12 && Math.abs(p.b - want[2]) < 12;
const WHITE = [255, 255, 255], BLUE = [0, 0, 200], GREEN = [0, 160, 0], RED = [200, 0, 0];
function at(x, y, want, what) {
    assert(waitUntil(() => { flush(); return is(getPixel(x, y), want); }),
        `${what}: ${want} at ${x},${y}, not ${JSON.stringify(getPixel(x, y))}`);
}

// Six words are more than one line has: three and three, not five and one.
const long = new VTTCue(0, 10, 'MM MM MM MM MM MM');
track.addCue(long);
at(120, 280, BLUE, 'the last line is as long');
at(20, 240, WHITE, 'as the first');
style.textContent = PLAIN + ' #v::cue { text-wrap: wrap }';
at(20, 240, BLUE, 'unless it is told to fill them');
at(120, 280, WHITE, 'and leave the rest');
track.removeCue(long);

// An outline is outside the ground.
style.textContent = PLAIN + ' #v::cue { outline: 4px solid rgb(200, 0, 0) }';
const one = new VTTCue(0, 10, 'MM');
track.addCue(one);
at(200, 258, RED, 'above it');
at(200, 280, BLUE, 'it is what it was');
at(200, 250, WHITE, 'and no thicker');
style.textContent = PLAIN;
at(200, 258, WHITE, 'none');

// The controls come: it goes above them, and back.
v.controls = true;
at(200, 240, BLUE, 'above the bar');
v.controls = false;
at(200, 280, BLUE, 'down again');
track.removeCue(one);

// A line that comes into a region slides up, and takes the one before along.
const region = new VTTRegion();
region.lines = 2;
region.scroll = 'up';
const first = new VTTCue(0, 10, '<c.g>MM</c>'), second = new VTTCue(1, 10, 'MM');
first.region = second.region = region;
track.addCue(first);
track.addCue(second);
at(200, 264, GREEN, 'the first, at the bottom, at once while it is paused');
v.play();
let between = false;
assert(waitUntil(() => {
    flush();
    const p = getPixel(200, 264);
    if (track.activeCues.length === 2 && is(p, GREEN)) between = true;
    return is(p, BLUE);
}), 'the second is where the first was');
assert(between, 'it came there by and by');
at(200, 240, GREEN, 'and the first above it');

v.pause();
v.removeAttribute('src');
v.load();
v.remove();
try { fs.unlinkSync(src); } catch (e) { /* still open */ }
console.log('PASS');
