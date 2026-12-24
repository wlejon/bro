// An MP4 in <video>: its AAC streams from wherever it is put, canPlayType says
// what this machine decodes, and where H.264 is, the pictures come too.

const path = require('path');
const dir = path.resolve('tests/video/mp4');

const v = document.createElement('video');
document.body.appendChild(v);

assert(v.canPlayType('video/mp4') === 'maybe', 'an MP4 of who knows what');
assert(v.canPlayType('video/mp4; codecs="vp09.00.10.08, mp4a.40.2"') === 'probably', 'VP9 and AAC are decoded anywhere');
assert(v.canPlayType('video/mp4; codecs="mp4v.20.9"') === '', 'MPEG-4 part 2 is not');
const pictures = v.canPlayType('video/mp4; codecs="avc1.640028,mp4a.40.2"') === 'probably';

function open(name) {
    let loaded = false;
    v.addEventListener('loadeddata', () => { loaded = true; }, { once: true });
    v.src = path.join(dir, name);
    assert(waitUntil(() => loaded || v.error), name + ' loads');
    assert(!v.error, name + ': ' + (v.error && v.error.message));
}
function play(ms) { for (let t = 0; t < ms; t += 10) advanceTime(10); }

open('padded_he.m4a');
assert(Math.abs(v.duration - 2) < 0.001, 'the length is the sound\'s, without its padding: ' + v.duration);
v.play();
assert(waitUntil(() => { advanceTime(10); return v.currentTime > 0; }), 'it plays');
v.currentTime = 1.2;
play(300);
assert(Math.abs(v.currentTime - 1.5) < 0.05, 'and goes on from where it is put: ' + v.currentTime);
play(700);
assert(v.ended, 'to its end');

if (pictures) {
    open('whole.mp4');
    assert(v.videoWidth === 128 && v.videoHeight === 72, 'the picture has its size');
    const c = document.createElement('canvas');
    c.width = 128;
    c.height = 72;
    const ctx = c.getContext('2d');
    const colours = () => {
        ctx.drawImage(v, 0, 0);
        const d = ctx.getImageData(0, 0, 128, 72).data;
        return new Set(Array.from({ length: 128 * 72 }, (_, i) => (d[i * 4] >> 6) * 16 + (d[i * 4 + 1] >> 6) * 4 + (d[i * 4 + 2] >> 6))).size;
    };
    assert(waitUntil(() => { flush(); return colours() > 8; }), 'and is the test card, of many colours');
}

v.remove();
console.log('PASS');
