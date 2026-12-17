// bro.media.openVideo(): a video's pictures by time, for an editor. frameAt(t)
// is the picture t falls inside (the last at or before it), exact, whichever
// way the reads go: forward one frame at a time, back, and a jump far ahead.
// Each picture of the test clip carries its own index in its red channel.

const os = require('os');
const path = require('path');
const fs = require('fs');

const W = 64, H = 48, FPS = 10, N = 60;     // six seconds: a jump past the 2 s resume gap seeks
const src = path.join(os.tmpdir(), 'bro_reader_' + Date.now() + '.webm');
const enc = new VideoEncoder({ path: src, width: W, height: H, fps: FPS, quality: 'realtime', keyframeIntervalSec: 1 });
const px = new Uint8Array(W * H * 4);
for (let f = 0; f < N; ++f) {
    for (let i = 0; i < W * H; ++i) { px[i * 4] = f * 4; px[i * 4 + 1] = 128; px[i * 4 + 2] = 64; px[i * 4 + 3] = 255; }
    enc.addFrameRGBA(px);
}
enc.finish();

assert(typeof bro.media.openVideo === 'function', 'bro.media.openVideo exists');
const clip = bro.media.openVideo(src);
assert(clip.width === W && clip.height === H, `the size (${clip.width}x${clip.height})`);
assert(Math.abs(clip.duration - N / FPS) < 0.15, `the duration (${clip.duration})`);
assert(clip.rotation === 0, 'upright');

// The picture's index from its red channel (VP9 is lossy: the nearest step of 4).
const indexOf = (f) => {
    let r = 0;
    for (let i = 0; i < 16; i++) r += f.data[(i * 97 % (W * H)) * 4];
    return Math.round(r / 16 / 4);
};
const at = (t, opts) => {
    const f = clip.frameAt(t, opts);
    assert(f, `a picture at ${t}`);
    return f;
};

// Forward, frame by frame, mid-frame and on the boundaries.
for (let k = 0; k < 20; k++) {
    const f = at(k / FPS + 0.04);
    assert(indexOf(f) === k, `mid-frame ${k}: index ${indexOf(f)}`);
    assert(Math.abs(f.time - k / FPS) < 0.002, `its time ${f.time}`);
    const g = at(k / FPS);
    assert(indexOf(g) === k, `on the boundary of ${k}: index ${indexOf(g)}`);
}
// Back, and a jump far ahead (a seek each).
assert(indexOf(at(0.55)) === 5, 'back to 5');
assert(indexOf(at(5.05)) === 50, 'ahead to 50');
assert(indexOf(at(1.25)) === 12, 'back to 12');
// Before the start is the first picture; past the end, the last.
assert(indexOf(at(0)) === 0, 'the start');
assert(indexOf(at(99)) === N - 1, 'past the end is the last');

// A size asked for: one side keeps the aspect; `into` is filled in place.
const half = at(1.0, { width: 32 });
assert(half.width === 32 && half.height === 24 && half.data.length === 32 * 24 * 4, `scaled to ${half.width}x${half.height}`);
const buf = new Uint8Array(32 * 24 * 4);
const filled = at(2.0, { width: 32, height: 24, into: buf });
assert(filled.data === buf && Math.round(buf[0] / 4) === 20, `into is the array returned, filled (${buf[0]})`);

// What cannot be read says why.
let err = null;
try { bro.media.openVideo(path.join(os.tmpdir(), 'bro_reader_missing.webm')); } catch (e) { err = e; }
assert(err && /openVideo/.test(err.message), `a missing file throws: ${err && err.message}`);

fs.rmSync(src, { force: true });

// bro.media.decodeAudio: a video's own sound, which broaudio's file decoders do not read.
{
    const av = path.join(os.tmpdir(), 'bro_reader_av_' + Date.now() + '.webm');
    const e = new VideoEncoder({ path: av, width: 64, height: 48, fps: 10, quality: 'realtime', audioSampleRate: 48000, audioChannels: 1 });
    const tone = new Float32Array(4800);
    for (let i = 0; i < tone.length; i++) tone[i] = Math.sin(i * 2 * Math.PI * 440 / 48000) * 0.5;
    const pic = new Uint8Array(64 * 48 * 4).fill(200);
    for (let f = 0; f < 20; f++) { e.addFrameRGBA(pic); e.addAudioFramesPCM(tone); }
    e.finish();
    const pcm = bro.media.decodeAudio(av);
    assert(pcm && pcm.sampleRate === 48000 && pcm.channels === 1, `a webm's sound decodes (${pcm && pcm.sampleRate}/${pcm && pcm.channels})`);
    assert(Math.abs(pcm.duration - 2) < 0.1, `its duration (${pcm.duration})`);
    let e2 = 0;
    for (let i = 24000; i < 72000; i++) e2 += pcm.samples[i] * pcm.samples[i];
    const rms = Math.sqrt(e2 / 48000);
    assert(Math.abs(rms - 0.354) < 0.05, `the tone's level comes back (${rms.toFixed(3)})`);
    assert(bro.media.decodeAudio(path.join(os.tmpdir(), 'bro_reader_none.webm')) === null, 'no file is null');
    fs.rmSync(av, { force: true });
}
console.log('test_video_reader OK');
