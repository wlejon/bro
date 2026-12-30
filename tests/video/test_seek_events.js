// Setting currentTime returns at once: the element is `seeking`, the old picture stays, and
// 'seeking', 'timeupdate' and 'seeked' come in order when the new one is there. In a step of
// advanceTime it is there by the step's end; at the display's rate the page goes on meanwhile.
const fs = require('fs'), path = require('path'), dir = path.join(require('os').tmpdir(), `bro seek-${process.pid}`);
fs.mkdirSync(dir, { recursive: true });

// Four seconds of grey that says the time: 40 and one more each frame.
const W = 320, H = 180, FPS = 30, N = 120, file = `${dir}/grey.webm`;
const enc = new VideoEncoder({ path: file, width: W, height: H, fps: FPS, quality: 'good', bitrateKbps: 3000 }), px = new Uint8Array(W * H * 4).fill(255);
for (let f = 0; f < N; f++) {
    for (let i = 0; i < px.length; i += 4) px[i] = px[i + 1] = px[i + 2] = 40 + f;
    enc.addFrameRGBA(px);
}
assert(enc.finish(), 'the test film is written');

const page = document.createElement('canvas'), g = page.getContext('2d', { willReadFrequently: true });
page.width = page.height = 8;
const shows = (v) => { g.drawImage(v, 0, 0, 8, 8); return g.getImageData(4, 4, 1, 1).data[0] - 40; };
const near = (a, b, by = 4) => Math.abs(a - b) <= by;
const TOLD = 'seeking,timeupdate,seeked';
const open = (src) => {
    const v = document.createElement('video'), log = [];
    v.muted = true;
    v.src = src;
    assert(waitUntil(() => v.readyState >= 2, 5000), `opens: ${src}`);
    advanceTime(32);
    for (const type of ['seeking', 'seeked', 'timeupdate', 'ended']) v.addEventListener(type, () => log.push(type));
    return { v, log };
};

{   // Paused.
    const { v, log } = open(file);
    assert(near(shows(v), 0), `begins at its first picture: ${shows(v)}`);
    v.currentTime = 2;
    assert(v.seeking === true, 'seeking on the next line');
    assert(v.currentTime === 2, `and where it was asked to be: ${v.currentTime}`);
    assert(log.length === 0, `nothing is told inside the assignment: ${log}`);
    assert(near(shows(v), 0), `the old picture is still there: ${shows(v)}`);
    advanceTime(16);
    assert(log.join() === TOLD, `told in order: ${log}`);
    assert(v.seeking === false && near(v.currentTime, 2, 0.04), `there: ${v.currentTime}`);
    assert(near(shows(v), 60), `its picture: ${shows(v)}`);

    // Between two pictures it stays where it was sent, and what the picture's own time is a frame callback says.
    let own = -1;
    v.requestVideoFrameCallback((now, meta) => { own = meta.mediaTime; });
    v.currentTime = 2.52;
    advanceTime(16);
    advanceTime(16);
    assert(v.currentTime === 2.52 && Math.abs(own - 2.5) < 0.002, `sent to 2.52: at ${v.currentTime}, its picture from ${own}`);
    v.play();
    assert(v.currentTime === 2.52, `and does not go back when it plays: ${v.currentTime}`);
    v.pause();

    // Back, and several before the page has a frame: the last is where it goes, told once.
    log.length = 0;
    for (const t of [3, 0.2, 3.5, 1]) v.currentTime = t;
    assert(v.currentTime === 1, 'the last one asked for');
    advanceTime(16);
    assert(log.filter((t) => t === 'seeked').length === 1, `one 'seeked': ${log}`);
    assert(near(shows(v), 30) && near(v.currentTime, 1, 0.04), `at the last: ${shows(v)}, ${v.currentTime}`);
    v.currentTime = 99;
    advanceTime(16);
    assert(near(shows(v), N - 1), `past the end is the end: ${shows(v)}`);
}

{   // At the display's rate, playing and not.
    const { v, log } = open(file);
    v.currentTime = 2.5;
    assert(waitUntil(() => { runFrames(1, { refreshHz: 60 }); return log.includes('seeked'); }, 5000), 'seeked comes');
    assert(log.join() === TOLD && near(shows(v), 75), `${log}: ${shows(v)}`);
    v.play();
    runFrames(6, { refreshHz: 60 });
    log.length = 0;
    v.currentTime = 1;
    assert(waitUntil(() => { runFrames(1, { refreshHz: 60 }); return !v.seeking; }, 5000), 'arrives while it plays');
    assert(waitUntil(() => v.currentTime > 1.15, { timeoutMs: 5000, step: () => runFrames(1, { refreshHz: 60 }), wallMs: 0 }), `advances after seek: ${v.currentTime}`);
    assert(v.currentTime > 1.15 && v.currentTime < 2.4 && near(shows(v), v.currentTime * FPS), `goes on from there: ${v.currentTime}, ${shows(v)}`);
    assert(log.slice(0, 3).join() === TOLD, `${log}`);

    // A playhead dragged along: a seek a frame, and pictures all the way.
    v.pause();
    const seen = new Set();
    for (let i = 0; i < 90; i++) {
        v.currentTime = i / 30;
        runFrames(1, { refreshHz: 60 });
        seen.add(shows(v));
    }
    assert(seen.size > 8, `pictures while it is dragged: ${seen.size}`);
    assert(waitUntil(() => { runFrames(1, { refreshHz: 60 }); return !v.seeking; }, 5000) && near(shows(v), 89), `and the last at the end: ${shows(v)}`);
}

{   // Played again from its end, it starts over.
    const { v, log } = open(file);
    v.currentTime = 3.8;
    v.play();
    assert(waitUntil(() => { advanceTime(16); return log.includes('ended'); }, 5000), 'ends');
    v.play();
    advanceTime(100);
    assert(!v.ended && v.currentTime < 0.5, `from the start: ${v.currentTime}`);
}

{   // Said before there is anything to play, it is where the film begins.
    const v = document.createElement('video');
    v.currentTime = 1;
    v.src = file;
    assert(waitUntil(() => v.readyState >= 2 && near(shows(v), 30), 5000), `begins there: ${v.currentTime}, ${shows(v)}`);
}

{   // A file: URL names the same file, a space in it written %20.
    const { v } = open('file://' + (file.startsWith('/') ? '' : '/') + encodeURI(file.replaceAll('\\', '/')));
    assert(v.videoWidth === W, `a file: URL: ${v.videoWidth}`);
}
fs.rmSync(dir, { recursive: true, force: true });
