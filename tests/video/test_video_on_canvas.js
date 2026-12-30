// A <video> as an editor or a game uses it: made by a script, never in the
// page, its pictures drawn on a canvas and taken one by one.
const os = require('os'), path = require('path'), fs = require('fs');
const W = 64, H = 32, FPS = 10, N = 40, made = [];
// Left half red, right half green that brightens with each picture.
const encode = (rotation) => {
    const p = path.join(os.tmpdir(), `bro_vcanvas_${rotation}_${Date.now()}.webm`); made.push(p);
    const enc = new VideoEncoder({ path: p, width: W, height: H, fps: FPS, quality: 'good', bitrateKbps: 800, ...(rotation ? { rotation } : {}) });
    for (let n = 0; n < N; n++) {
        const px = new Uint8Array(W * H * 4);
        for (let i = 0; i < W * H; i++) { const red = i % W < W / 2; px[i * 4] = red ? 230 : 0; px[i * 4 + 1] = red ? 0 : Math.min(255, 60 + n * 8); px[i * 4 + 3] = 255; }
        enc.addFrameRGBA(px);
    }
    enc.finish(); return p;
};
const open = (src) => { const v = document.createElement('video'); v.muted = true; v.src = src; assert(waitUntil(() => v.readyState === 4), 'opens: ' + v.error?.message); return v; };
const canvas = document.createElement('canvas'); canvas.width = 128; canvas.height = 128; const g = canvas.getContext('2d', { willReadFrequently: true });
const at = (x, y) => [...g.getImageData(x, y, 1, 1).data];
const red = (p) => p[0] > 150 && p[1] < 80, green = (p) => p[0] < 80 && p[1] > 40;

const v = open(encode(0));
g.drawImage(v, 0, 0); assert(red(at(10, 16)) && green(at(50, 16)) && at(70, 16)[3] === 0, `at its own size: ${at(10, 16)} ${at(50, 16)} ${at(70, 16)}`);
g.clearRect(0, 0, 128, 128); g.drawImage(v, 32, 0, 32, 32, 0, 0, 128, 128); assert(green(at(5, 5)) && green(at(120, 120)), 'its right half alone: ' + at(5, 5));
const first = at(64, 64)[1];

// Playing, through the windowed frame: it moves though no page paints it.
let calls = [], cancelled = 0;
const each = (now, m) => { calls.push(m); if (calls.length < 5) v.requestVideoFrameCallback(each); };
v.requestVideoFrameCallback(each); v.cancelVideoFrameCallback(v.requestVideoFrameCallback(() => cancelled++));
v.play();
assert(waitUntil(() => { runFrames(1, { refreshHz: 60 }); return v.currentTime > 1 && calls.length >= 5; }, 10000), 'it moves: ' + v.currentTime + ' calls=' + calls.length);
v.pause(); g.drawImage(v, 32, 0, 32, 32, 0, 0, 128, 128);
assert(at(64, 64)[1] > first + 30, `and the canvas gets the picture it is at: ${first} then ${at(64, 64)[1]}`);

// Each picture once, in order, with its time.
assert(calls.length === 5 && cancelled === 0, `five asked for, five came, the cancelled one never: ${calls.length} ${cancelled}`);
assert(calls.every((m, i) => m.width === W && m.height === H && (!i || (m.mediaTime > calls[i - 1].mediaTime && m.presentedFrames > calls[i - 1].presentedFrames))), 'in order: ' + calls.map((m) => m.mediaTime));
runFrames(5, { refreshHz: 0 }); const n = calls.length; v.requestVideoFrameCallback((now, m) => calls.push(m)); runFrames(5, { refreshHz: 0 }); assert(calls.length === n, 'paused, nothing new comes');
v.currentTime = 0.5; waitUntil(() => { runFrames(1, { refreshHz: 0 }); return calls.length > n; }); assert(calls.length === n + 1 &&Math.abs(calls[n].mediaTime - 0.5) < 0.06, 'a seek brings one: ' + calls[n]?.mediaTime);
let bad = null; try { v.requestVideoFrameCallback(3); } catch (e) { bad = e; } assert(bad instanceof TypeError, 'not a function');

// One recorded sideways is drawn upright, whole or in part.
for (const [turn, top] of [[90, red], [270, green]]) {
    const r = open(encode(turn)); assert(r.videoWidth === H && r.videoHeight === W, 'stands');
    g.clearRect(0, 0, 128, 128); g.drawImage(r, 0, 0);
    assert(top(at(16, 10)) && !top(at(16, 54)) && at(40, 10)[3] === 0 && at(16, 70)[3] === 0, `${turn}: ${at(16, 10)} above ${at(16, 54)}`);
    g.clearRect(0, 0, 128, 128); g.drawImage(r, 0, 32, 32, 32, 20, 40, 60, 60);
    assert(!top(at(50, 45)) && at(50, 45)[3] === 255 && at(50, 95)[3] === 255 && at(15, 45)[3] === 0 && at(85, 45)[3] === 0, `${turn}, its lower half: ${at(50, 45)}`);
    const still = await createImageBitmap(r); assert(still.width === H && still.height === W, `a bitmap stands too: ${still.width}x${still.height}`);
    g.clearRect(0, 0, 128, 128); g.drawImage(still, 0, 0); assert(top(at(16, 10)) && !top(at(16, 54)), `${turn}, as a bitmap: ${at(16, 10)} above ${at(16, 54)}`);
}

// Two callbacks of one picture are told of the same one; another video counts its own.
const w = open(encode(0)), pair = [];
w.requestVideoFrameCallback((now, m) => pair.push(m.presentedFrames)); w.requestVideoFrameCallback((now, m) => pair.push(m.presentedFrames));
w.currentTime = 0.5; assert(waitUntil(() => { runFrames(1, { refreshHz: 0 }); return pair.length === 2; }), 'both come');
const quality = w.getVideoPlaybackQuality();
assert(pair[0] === pair[1] && pair[0] === quality.totalVideoFrames - quality.droppedVideoFrames, `the one picture: ${pair} ${JSON.stringify(quality)}`);
assert(quality instanceof VideoPlaybackQuality && quality.creationTime > 0 && quality.corruptedVideoFrames === 0 && quality.droppedVideoFrames === 0, 'none dropped');
assert(calls.every((m) => m.processingDuration >= 0 && m.expectedDisplayTime >= m.presentationTime), 'how long each took to decode');
assert(waitUntil(() => g.createPattern(v, 'repeat') instanceof CanvasPattern), 'a pattern of it');
for (const p of made) try { fs.unlinkSync(p); } catch (e) { /* Windows keeps a file that is open */ }
