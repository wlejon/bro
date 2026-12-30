// A looping <video> goes from its last picture to its first as from any picture
// to the next: each is on the screen at its own moment, up to the last of a round
// and from the first of the one after it. Each picture says which it is by its grey.
// @realtime

const os = require('os');
const path = require('path');
const fs = require('fs');

const W = 160, H = 96, N = 60, FRAME = 1000 / 60;
const px = new Uint8Array(W * H * 4);
function film(sound) {
    const file = path.join(os.tmpdir(), `bro_loop_${sound ? 'sound_' : ''}${Date.now()}.webm`);
    const enc = new VideoEncoder({ path: file, width: W, height: H, fps: 60, quality: 'realtime', bitrateKbps: 8000, keyframeIntervalSec: 1,
        ...(sound ? { audioSampleRate: 48000, audioChannels: 1, audioBitrateKbps: 64 } : {}) });
    for (let i = 0; i < N; i++) {
        for (let k = 0; k < px.length; k += 4) { px[k] = px[k + 1] = px[k + 2] = 30 + i * 3; px[k + 3] = 255; }
        enc.addFrameRGBA(px);
    }
    if (sound) enc.addAudioFramesPCM(Float32Array.from({ length: 800 * N }, (_, i) => 0.2 * Math.sin(i * 0.05)), 800 * N);
    enc.finish();
    return file;
}
const src = film(false);

document.body.style.margin = '0';
const video = document.createElement('video');
video.muted = true;
video.loop = true;
video.style.cssText = `position:absolute;left:0;top:0;width:${W}px;height:${H}px`;
document.body.appendChild(video);
let ended = 0, seeking = 0;
video.addEventListener('ended', () => ended++);
video.addEventListener('seeking', () => seeking++);
video.src = src;
assert(waitUntil(() => video.readyState >= 2 && video.videoWidth === W), 'the film opens');

function shown() {
    const f = presentedImage();
    return Math.round((f.data[4 * (40 * f.width + 40)] - 30) / 3);
}
/** The pictures on the screen, and when, over `ms` of the window's own loop. */
function watch(ms, how = {}, el = video) {
    const seen = [], at = [], before = [], times = [], from = Date.now();
    while (Date.now() - from < ms) {
        before.push(Date.now() - from);
        runFrames(1, how);
        at.push(Date.now() - from);
        seen.push(shown());
        times.push(el.currentTime);
    }
    return { seen, at, before, times };
}

/**
 * A film plays in real time, and a machine busy with something else leaves pictures
 * out here and there. A player that does so at the end of a round does it in every
 * one: `look` says what was wrong, and one time with nothing wrong is enough.
 */
function once(what, look) {
    const wrong = [];
    for (let i = 0; i < 8; i++) {
        const said = look();
        if (!said) return;
        wrong.push(said);
    }
    assert(false, `${what}: never in ${wrong.length} times: ${wrong.join(' | ')}`);
}

// Three rounds and a bit, against the time that has passed: a picture may be a
// few late, but none comes early, stays, or is left out.
const ROUND = video.duration * 1000;
assert(Math.abs(ROUND - N * FRAME) < 2 * FRAME, `a round is as long as its pictures: ${ROUND} ms`);
video.play();
watch(100);
once('every picture at its moment, round the end too', () => {
    const { seen, before, times } = watch(ROUND * 3 + 200);
    if (seen.length < 3) return `only ${seen.length} frames`;
    const wrong = [];
    let wraps = 0;
    for (let i = 1; i < seen.length; i++) {
        if (seen[i] < seen[i - 1]) wraps++;
        if (i < 2) continue;
        // Draw runs near `before[k]`, before post-present sleep, and presentedImage()
        // lags by at most 1 frame when raster misses half a refresh.
        const dtLo = Math.max(0, before[i - 1] - before[1]);
        const dtHi = Math.max(dtLo, before[i] - before[0]);
        const dueLo = ((dtLo + seen[1] * FRAME) % ROUND) / FRAME;
        const span = Math.min(N, (dtHi - dtLo) / FRAME);
        const ahead = (seen[i] - dueLo + N) % N;
        const apart = ahead <= span ? 0 : Math.min(ahead - span, N - ahead);
        if (apart > 6) wrong.push(`${before[i] - before[1]} ms: ${seen[i]}, not ${dueLo.toFixed(1)}..${((dueLo + span) % N).toFixed(1)}`);
    }
    assert(times.every((t) => t >= 0 && t <= video.duration), 'currentTime stays within the film');
    assert(times.some((t, i) => i && t < times[i - 1]), 'currentTime goes back to the start');
    if (wraps < 3 || wraps > 4) return `${wraps} rounds end`;
    return wrong.length ? `${wrong.slice(0, 6).join('; ')} (${wrong.length} of ${seen.length})` : '';
});

// A script's own seek, made when the next round may already be decoded.
function playTo(from) {
    assert(waitUntil(() => { runFrames(1); return video.currentTime >= from && video.currentTime < 0.97; }), `the film comes to ${from}`);
}
function sendTo(t) {
    video.currentTime = t;
    assert(video.currentTime === t, `it reads where it was sent: ${video.currentTime}`);
    assert(waitUntil(() => { runFrames(1); return !video.seeking; }), 'and gets there');
    runFrames(1);
}
// Every picture after it is as far on from there as time has passed, at most.
function playsFrom(t, picture, early) {
    const since = Date.now();
    sendTo(t);
    const before = Date.now() - since, { seen, at } = watch(80);
    const wrong = seen.filter((s, i) => {
        const on = (s - picture + N) % N;
        return on > (before + at[i]) / FRAME + 4 && !(on >= N - early);
    });
    return wrong.length ? `${seen}` : '';
}
let sent = 0;
for (const [t, picture, early] of [[0.5, 30, 1], [0, 0, 0]]) {
    once(`it plays on from ${t}`, () => {
        playTo(0.85);
        sent++;
        return playsFrom(t, picture, early);
    });
}

// loop taken away near the end: the film stops on its last picture.
playTo(0.85);
assert(ended === 0, 'a looping film does not say it ended');
video.loop = false;
{
    assert(waitUntil(() => { runFrames(1); return ended > 0 && shown() === N - 1; }), `the film stops on its last picture: ${shown()}`);
    const { seen } = watch(200);
    assert(seen.every((s) => s === N - 1), `the last picture stays: ${seen}`);
    assert(ended === 1 && video.paused, `and the film has ended once: ${ended}, paused ${video.paused}`);
}
// So does one whose page stood still as it ended: the last picture and the end
// come in one step.
video.currentTime = 0.5;
video.play();
assert(waitUntil(() => { runFrames(1); return !video.seeking; }), 'reaches mid-film before standing still');
wallSleep(600);
assert(waitUntil(() => { runFrames(1); return ended === 2; }), 'the film ends behind a page that stood still');
runFrames(3);
assert(shown() === N - 1, `it stands on its last picture: ${shown()}`);
sent++;
assert(seeking === sent, `only the script's own seeks are said: ${seeking}, not ${sent}`);

// The film lets go of its file first: Windows deletes none that is open.
video.removeAttribute('src');
video.load();
video.remove();
fs.unlinkSync(src);

// With sound that is heard, the sound's clock leads, and it stops with the sound:
// the last pictures still have their time, and the next round begins at its start.
{
    const how = { realAudio: true }, file = film(true);
    runFrames(1, how);   // opens the audio engine the film is to play in
    const loud = document.createElement('video');
    loud.loop = true;
    loud.volume = 0.01;
    loud.style.cssText = video.style.cssText;
    document.body.appendChild(loud);
    loud.src = file;
    assert(waitUntil(() => loud.readyState >= 2 && loud.videoWidth === W), 'the film with sound opens');
    loud.play();
    watch(200, how, loud);
    once('the film with sound goes round and leaves no picture out', () => {
        const { seen, before } = watch(2300, how, loud), jumps = [];
        let wraps = 0;
        for (let i = 1; i < seen.length; i++) {
            const passed = (before[i] - before[Math.max(0, i - 2)]) / FRAME;
            if (seen[i] < seen[i - 1]) {
                wraps++;
                if (seen[i - 1] < N - 3 - passed || seen[i] > 2 + passed) jumps.push(`${seen[i - 1]} > ${seen[i]}`);
            } else if (seen[i] - seen[i - 1] > passed + 6) jumps.push(`${seen[i - 1]} > ${seen[i]}`);
        }
        if (wraps < 2) return `${wraps} rounds end`;
        return jumps.length ? `${jumps.join(', ')} in ${seen.join(' ')}` : '';
    });
    // The film lets go of its file first: Windows deletes none that is open.
    loud.removeAttribute('src');
    loud.load();
    loud.remove();
    fs.unlinkSync(file);
}
console.log('PASS');
