// A looping <video> goes from its last picture to its first as from any picture
// to the next: each is on the screen at its own moment, up to the last of a round
// and from the first of the one after it. Each picture says which it is by its grey.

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
function watch(ms, how = {}) {
    const seen = [], at = [], times = [], from = Date.now();
    while (Date.now() - from < ms) { runFrames(1, how); seen.push(shown()); at.push(Date.now() - from); times.push(video.currentTime); }
    return { seen, at, times };
}

// Three rounds and a bit, against the time that has passed: a picture may be a
// few late on a busy machine, but none comes early, stays, or is left out.
const ROUND = video.duration * 1000;
assert(Math.abs(ROUND - N * FRAME) < 2 * FRAME, `a round is as long as its pictures: ${ROUND} ms`);
video.play();
watch(100);
{
    const { seen, at, times } = watch(ROUND * 3 + 200);
    const wrong = [];
    let wraps = 0;
    for (let i = 1; i < seen.length; i++) {
        if (seen[i] < seen[i - 1]) wraps++;
        const due = ((at[i] + seen[0] * FRAME) % ROUND) / FRAME;
        const off = Math.abs(seen[i] - due), apart = Math.min(off, ROUND / FRAME - off);
        if (apart > 6) wrong.push(`${at[i]} ms: ${seen[i]}, not ${due.toFixed(1)}`);
    }
    assert(wraps === 3, `three rounds end, not ${wraps}`);
    assert(wrong.length === 0, `every picture at its moment, round the end too: ${wrong.slice(0, 12).join('; ')} (${wrong.length} of ${seen.length})`);
    assert(times.every((t) => t >= 0 && t <= video.duration), 'currentTime stays within the film');
    assert(times.some((t, i) => i && t < times[i - 1]), 'currentTime goes back to the start');
}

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
playTo(0.85);
sendTo(0.5);
{
    const { seen } = watch(80);
    assert(seen.every((s) => s >= 29 && s <= 42), `and plays on from there: ${seen}`);
}
playTo(0.85);
sendTo(0);
{
    const { seen } = watch(80);
    assert(seen.every((s) => s >= 0 && s <= 12), `plays the start: ${seen}`);
}

// loop taken away near the end: the film stops on its last picture.
playTo(0.85);
assert(ended === 0, 'a looping film does not say it ended');
video.loop = false;
{
    const { seen } = watch(600);
    assert(seen.slice(-10).every((s) => s === N - 1), `the last picture stays: ${seen}`);
    assert(ended === 1 && video.paused, `and the film has ended once: ${ended}, paused ${video.paused}`);
}
assert(seeking === 2, `only the script's own seeks are said: ${seeking}`);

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
    watch(200, how);
    const { seen, at } = watch(2300, how), jumps = [];
    let wraps = 0;
    for (let i = 1; i < seen.length; i++) {
        const passed = (at[i] - at[i - 1]) / FRAME;
        if (seen[i] < seen[i - 1]) {
            wraps++;
            if (seen[i - 1] < N - 3 - passed || seen[i] > 2 + passed) jumps.push(`${seen[i - 1]} > ${seen[i]}`);
        } else if (seen[i] - seen[i - 1] > passed + 6) jumps.push(`${seen[i - 1]} > ${seen[i]}`);
    }
    assert(wraps >= 2, `the film with sound goes round: ${wraps}`);
    assert(jumps.length === 0, `and leaves no picture out: ${jumps.join(', ')} in ${seen.join(' ')}`);
    // The film lets go of its file first: Windows deletes none that is open.
    loud.removeAttribute('src');
    loud.load();
    loud.remove();
    fs.unlinkSync(file);
}
console.log('PASS');
