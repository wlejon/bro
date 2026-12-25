// Where the cues of a showing track are drawn, and in what colours: each has a
// ground of its own, so a pixel says which it is.

const os = require('os');
const path = require('path');
const fs = require('fs');

const src = path.join(os.tmpdir(), `bro_cues_${Date.now()}.webm`);
const W = 64, H = 48;
const enc = new VideoEncoder({ path: src, width: W, height: H, fps: 10, quality: 'realtime' });
const px = new Uint8Array(W * H * 4).fill(255);
for (let f = 0; f < 10; f++) enc.addFrameRGBA(px);
enc.finish();

const style = document.createElement('style');
style.textContent = `
    #v::cue { background: rgb(0, 0, 200); color: rgb(0, 0, 200); font-size: 40px; line-height: 40px }
    #v::cue(.g) { background: rgb(0, 160, 0); color: rgb(0, 160, 0) }
    #other::cue { background: rgb(200, 0, 0) }`;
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

const near = (p, want) => Math.abs(p.r - want[0]) < 12 && Math.abs(p.g - want[1]) < 12 && Math.abs(p.b - want[2]) < 12;
const WHITE = [255, 255, 255], BLUE = [0, 0, 200], GREEN = [0, 160, 0];
function at(x, y, want, what) {
    assert(waitUntil(() => { flush(); return near(getPixel(x, y), want); }),
        `${what}: ${want} at ${x},${y}, not ${JSON.stringify(getPixel(x, y))}`);
}

// The film is white, and nothing is shown before it has played or been sought.
const last = new VTTCue(0, 10, 'MMMM');
track.addCue(last);
flush();
at(200, 280, WHITE, 'no cue yet');
v.currentTime = 0.25;
at(200, 280, BLUE, 'the last line');
at(200, 240, WHITE, 'and no other');
at(20, 280, WHITE, 'as long as the text');

// Another goes above it, one with a line is there, and a class has its style.
const second = new VTTCue(0, 10, 'MM<c.g>MM</c>');
track.addCue(second);
at(180, 240, BLUE, 'the line above');
at(225, 240, GREEN, "a class's");
at(200, 280, BLUE, 'the first stays');
const top = new VTTCue(0, 10, 'MM');
top.line = 0;
top.align = 'left';
track.addCue(top);
at(10, 20, BLUE, 'the first line, from the left');
at(390, 20, WHITE, 'no more of it');

// The first goes, the second keeps its place.
track.removeCue(last);
at(200, 280, WHITE, 'gone');
at(180, 240, BLUE, 'it does not move');

const down = new VTTCue(0, 10, 'MMM');
down.vertical = 'rl';
down.line = 0;
down.align = 'start';
track.removeCue(top);
track.addCue(down);
at(380, 60, BLUE, 'a line down, at the right');
at(340, 60, WHITE, 'one line');

track.mode = 'hidden';
at(180, 240, WHITE, 'hidden');
at(380, 60, WHITE, 'all of them');

v.removeAttribute('src');
v.load();
v.remove();
try { fs.unlinkSync(src); } catch (e) { /* still open */ }
console.log('PASS');
