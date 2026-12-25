// video.fastSeek(t) — HTMLMediaElement's approximate seek.
//
// `currentTime = t` is exact: the pipeline seeks the source to the keyframe at
// or before t and decodes every picture from there to t before it lands. Deep
// in a long file with a long GOP that is a whole GOP decoded before anything is
// shown, which a player resuming where a file was left does not need. fastSeek
// lands on that keyframe itself: one picture decoded, and currentTime reads
// back where it landed.

const os = require('os');
const path = require('path');
const fs = require('fs');

// ── a file with a keyframe every second ───────────────────────────────────
const W = 64, H = 64, FPS = 10, N = 40;
const src = path.join(os.tmpdir(), 'bro_fastseek_' + Date.now() + '.webm');

const enc = new VideoEncoder({ path: src, width: W, height: H, fps: FPS,
                               quality: 'realtime', keyframeIntervalSec: 1 });
const px = new Uint8Array(W * H * 4);
for (let f = 0; f < N; ++f) {
    px.fill(255);
    for (let i = 0; i < W * H; ++i) px[i * 4] = (f * 6) & 0xff;
    enc.addFrameRGBA(px);
}
enc.finish();
assert(fs.existsSync(src), 'encoded a test clip');

const v = document.createElement('video');
document.body.appendChild(v);
flush();
v.src = src;
assert(v.readyState >= 1, 'metadata ready after src assignment');
assert(typeof v.fastSeek === 'function', 'video.fastSeek exists');

const near = (a, b, tol) => Math.abs(a - b) <= (tol === undefined ? 0.002 : tol);

let seeking = 0, seeked = 0;
v.addEventListener('seeking', () => { seeking++; });
v.addEventListener('seeked', () => { seeked++; });
const landed = () => assert(waitUntil(() => !v.seeking), 'the seek lands');

// ── it lands on the keyframe at or before the target ──────────────────────
v.fastSeek(2.55);
assert(near(v.currentTime, 2.55), 'until it is there it reads where it was sent');
landed();
assert(near(v.currentTime, 2.0),
       `fastSeek(2.55) lands on the keyframe at 2.0 (${v.currentTime.toFixed(3)}s)`);
assert(seeking === 1 && seeked === 1, `it fires seeking and seeked (${seeking}, ${seeked})`);

v.fastSeek(0.95);
landed();
assert(near(v.currentTime, 0.0),
       `fastSeek(0.95) lands on the first keyframe (${v.currentTime.toFixed(3)}s)`);

v.fastSeek(3.0);
landed();
assert(near(v.currentTime, 3.0),
       `on a keyframe it lands there (${v.currentTime.toFixed(3)}s)`);

// ── the exact seek is unchanged ───────────────────────────────────────────
v.currentTime = 2.55;
landed();
assert(near(v.currentTime, 2.55) && v.stepFrame(1) === 1 && near(v.currentTime, 2.6),
       `currentTime = 2.55 still shows the frame it falls inside, so the next is 2.6 (${v.currentTime.toFixed(3)}s)`);

// ── and playback carries on from where it landed ──────────────────────────
function pump(ms) { wallSleep(ms); flush(); }

v.fastSeek(1.7);
landed();
assert(near(v.currentTime, 1.0), `fastSeek(1.7) lands on 1.0 (${v.currentTime.toFixed(3)}s)`);
v.play();
pump(300);
const t = v.currentTime;
assert(t > 1.05 && t < 2.0, `playing from the landing moves on from 1.0 (${t.toFixed(3)}s)`);
v.pause();

// ── and a step from the landing is the next frame ─────────────────────────
v.fastSeek(2.95);
landed();
assert(near(v.currentTime, 2.0), `fastSeek(2.95) lands on 2.0 (${v.currentTime.toFixed(3)}s)`);
assert(v.stepFrame(1) === 1 && near(v.currentTime, 2.1),
       `stepFrame(1) from it is frame 2.1 (${v.currentTime.toFixed(3)}s)`);

// The video lets go of the file first; on Windows a file still open cannot go.
v.removeAttribute('src');
v.load();
v.remove();
flush();
try { fs.unlinkSync(src); } catch (e) {}
console.log('PASS test_fast_seek');
