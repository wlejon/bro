// The containers bro writes, read back: WebM, and MP4 with its header first,
// last, and in fragments. Then the same bytes in pieces through MediaSource.
// Each clip is two seconds: red, then blue from a key frame at one second on.
// Its sound is silence, and every element is muted.

const fs = require('fs');
const os = require('os');
const path = require('path');

const dir = path.join(os.tmpdir(), `bro-media-source-${process.pid}-${Date.now()}`);
fs.mkdirSync(dir, { recursive: true });
const W = 64, H = 48, FPS = 10, RATE = 48000;

// Decoders run on their own threads: the wall clock has to go on too.
function until(ready, what) {
    for (let i = 0; i < 1500 && !ready(); i++) { advanceTime(16); wallSleep(4); }
    assert(ready(), what);
}
const near = (a, b, by, what) => assert(Math.abs(a - b) <= by, `${what}: ${a}, not ${b}`);
function throwsNamed(name, work, what) {
    let error = null;
    try { work(); } catch (e) { error = e; }
    assert(error && error.name === name, `${what}: ${error}`);
}

function encode(name, options) {
    const file = path.join(dir, name);
    const enc = new VideoEncoder(Object.assign({
        path: file, width: W, height: H, fps: FPS, quality: 'realtime', keyframeIntervalSec: 1,
        audioSampleRate: RATE, audioChannels: 1,
    }, options));
    const px = new Uint8Array(W * H * 4);
    for (let f = 0; f < 2 * FPS; f++) {
        for (let i = 0; i < px.length; i += 4) {
            px[i] = f < FPS ? 255 : 0;
            px[i + 2] = f < FPS ? 0 : 255;
            px[i + 3] = 255;
        }
        enc.addFrameRGBA(px);
    }
    enc.addAudioFramesPCM(new Float32Array(2 * RATE));
    assert(enc.finish(), `${name} was written: ${enc.lastError}`);
    return file;
}

const look = document.createElement('canvas');
look.width = W;
look.height = H;
const seen = look.getContext('2d', { willReadFrequently: true });
function colourOf(v) {
    seen.clearRect(0, 0, W, H);
    seen.drawImage(v, 0, 0);
    const [r, , b] = seen.getImageData(W / 2, H / 2, 1, 1).data;
    return r > 180 && b < 80 ? 'red' : b > 180 && r < 80 ? 'blue' : `${r},${b}`;
}
function element() {
    const v = document.createElement('video');
    v.muted = true;
    document.body.appendChild(v);
    return v;
}

function placeOf(bytes, word) {
    for (let i = 0; i + 4 <= bytes.length; i++)
        if ([0, 1, 2, 3].every((k) => bytes[i + k] === word.charCodeAt(k))) return i;
    return -1;
}

// ---- files --------------------------------------------------------------------

const files = {
    webm: encode('plain.webm', {}),
    first: encode('first.mp4', {}),
    last: encode('last.mp4', { faststart: false }),
    pieces: encode('pieces.mp4', { fragmented: true }),
};
const bytesOf = (file) => new Uint8Array(fs.readFileSync(file));

for (const [name, file] of Object.entries(files)) {
    const info = bro.media.probe(file);
    assert(info && info.container === (name === 'webm' ? 'webm' : 'mp4'), `${name}: read by ${info && info.container}`);
    near(info.duration, 2, 0.1, `${name}: its length`);
    const picture = info.tracks.find((t) => t.kind === 'video'), sound = info.tracks.find((t) => t.kind === 'audio');
    assert(picture && picture.codec === 'vp9' && picture.width === W && picture.height === H, `${name}: ${JSON.stringify(picture)}`);
    assert(sound && sound.codec === 'opus' && sound.channels === 1, `${name}: ${JSON.stringify(sound)}`);

    const v = element();
    v.src = file;
    flush();
    assert(v.readyState >= 1, `${name} loads (${v.error && v.error.message})`);
    assert(colourOf(v) === 'red', `${name} begins red: ${colourOf(v)}`);
    v.currentTime = 1.55;
    assert(waitUntil(() => !v.seeking), `${name}: the seek lands`);
    near(v.currentTime, 1.55, 0.001, `${name}: where it was sent`);
    assert(colourOf(v) === 'blue', `${name} is blue there: ${colourOf(v)}`);
    v.currentTime = 0.35;
    assert(waitUntil(() => !v.seeking), `${name}: and back`);
    assert(colourOf(v) === 'red', `${name} is red again: ${colourOf(v)}`);
    v.remove();
}
{
    const first = bytesOf(files.first), last = bytesOf(files.last);
    assert(placeOf(first, 'moov') < placeOf(first, 'mdat'), 'faststart: the header comes first');
    assert(placeOf(last, 'moov') > placeOf(last, 'mdat'), 'and without it last');
    assert(placeOf(bytesOf(files.pieces), 'moof') > 0, 'fragments');
}
fs.writeFileSync(path.join(dir, 'cut.webm'), bytesOf(files.webm).slice(0, 700));
fs.writeFileSync(path.join(dir, 'cut.mp4'), bytesOf(files.first).slice(0, 300));
for (const name of ['cut.webm', 'cut.mp4']) bro.media.probe(path.join(dir, name));   // whatever it says, it comes back

// ---- MediaSource --------------------------------------------------------------

const WEBM = 'video/webm; codecs="vp9,opus"', MP4 = 'video/mp4; codecs="vp09.00.10.08,opus"';
assert(MediaSource.isTypeSupported(WEBM) && MediaSource.isTypeSupported(MP4), 'both containers');
assert(!MediaSource.isTypeSupported('') && !MediaSource.isTypeSupported('video/webm; codecs="nope"') &&
    !MediaSource.isTypeSupported('video/x-other'), 'and not what is not played');

function open() {
    const v = element(), source = new MediaSource(), events = [];
    for (const type of ['loadedmetadata', 'canplay', 'waiting', 'ended', 'error']) v.addEventListener(type, () => events.push(type));
    assert(source.readyState === 'closed' && Number.isNaN(source.duration), 'closed at first');
    v.src = URL.createObjectURL(source);
    URL.revokeObjectURL(v.src);
    until(() => source.readyState === 'open', 'sourceopen');
    return { v, source, events };
}
function append(buffer, bytes) {
    buffer.appendBuffer(bytes);
    assert(buffer.updating, 'updating');
    until(() => !buffer.updating, 'updateend');
}

for (const [type, file] of [[WEBM, files.webm], [MP4, files.pieces]]) {
    const { v, source, events } = open();
    const buffer = source.addSourceBuffer(type);
    assert(source.sourceBuffers.length === 1 && source.sourceBuffers[0] === buffer, 'it is in the list');
    v.play();

    const bytes = bytesOf(file), cut = Math.ceil(bytes.length / 7);
    for (let at = 0; at < bytes.length; at += cut) append(buffer, bytes.subarray(at, at + cut));
    until(() => events.includes('canplay'), `${type}: it can play`);
    assert(source.activeSourceBuffers.length === 1, 'its tracks are known');
    assert(v.videoWidth === W && v.videoHeight === H, `its size: ${v.videoWidth}x${v.videoHeight}`);
    assert(buffer.buffered.length === 1 && v.buffered.length === 1, `one stretch: ${buffer.buffered.length}`);
    near(buffer.buffered.start(0), 0, 0.05, 'from the start');
    near(buffer.buffered.end(0), 2, 0.1, 'to the end');

    source.endOfStream();
    assert(source.readyState === 'ended', 'ended');
    near(source.duration, 2, 0.1, 'as long as what is in it');
    until(() => events.includes('ended'), `${type}: it plays to its end (at ${v.currentTime}; ${events})`);
    assert(colourOf(v) === 'blue', `blue at the end: ${colourOf(v)}`);
    v.currentTime = 0.5;
    until(() => colourOf(v) === 'red', 'back in the red');

    // Again further on, which opens it once more.
    buffer.timestampOffset = 3;
    append(buffer, bytes);
    assert(source.readyState === 'open', 'open again');
    assert(buffer.buffered.length === 2, `two stretches: ${buffer.buffered.length}`);
    near(buffer.buffered.start(1), 3, 0.05, 'the second one');
    buffer.remove(0, 1);
    throwsNamed('InvalidStateError', () => buffer.appendBuffer(bytes), 'one thing at a time');
    until(() => !buffer.updating, 'removed');
    near(buffer.buffered.start(0), 1, 0.05, 'the red is gone');

    v.src = '';
    v.removeAttribute('src');
    v.load();
    until(() => source.readyState === 'closed', 'sourceclose');
    assert(source.sourceBuffers.length === 0, 'its buffers are gone');
    v.remove();
}

{
    // One container after the other, each where the last ended.
    const { v, source, events } = open();
    const buffer = source.addSourceBuffer(WEBM);
    buffer.mode = 'sequence';
    append(buffer, bytesOf(files.webm));
    buffer.changeType(MP4);
    append(buffer, bytesOf(files.pieces));
    assert(buffer.buffered.length === 1, `no gap between them: ${buffer.buffered.length}`);
    near(buffer.buffered.end(0), 4, 0.2, 'both are there');
    until(() => events.includes('canplay'), 'it can play');
    v.currentTime = 2.55;
    until(() => colourOf(v) === 'red', 'red again in the second');
    v.currentTime = 3.55;
    until(() => colourOf(v) === 'blue', 'and blue');

    // What is no media fails the element.
    append(buffer, new Uint8Array(64).fill(1));
    until(() => v.error, 'an error');
    assert(v.error.code === 3 && source.readyState === 'ended', `a decode error: ${v.error.code}`);
    v.remove();
}

{
    // An MP4 that is not in fragments is refused.
    const { v, source } = open();
    throwsNamed('NotSupportedError', () => source.addSourceBuffer('video/x-other'), 'another type');
    const buffer = source.addSourceBuffer(MP4);
    append(buffer, bytesOf(files.first));
    until(() => v.error, 'refused');
    v.remove();
}

// ---- types ----------------------------------------------------------------------

for (const type of ['video/webm', 'video/webm;', 'video/webm;codecs', 'video/webm;codecs=', 'video/webm;codecs=""', 'video/webm;codecs=","',
    'audio/webm;aaacodecsbbb=opus', 'audio/webm;codecs="vp8"', 'video/mp4;codecs="vp8"', 'video/webm;codecs="mp4a.40.2"',
    'audio/mp4;codecs="mp4a.40"', 'audio/aac;codecs="aac"', null]) {
    assert(!MediaSource.isTypeSupported(type), `not supported: ${type}`);
}
for (const type of ['VIDEO/WEBM;CODECS="vp8"', 'video/webm; codecs="opus, vp9"', 'audio/webm;codecs=opus;test="6"', 'video/mp4',
    'audio/mp4;codecs="mp4a.40.2"', 'audio/mp4;codecs="Opus"', 'audio/aac']) {
    assert(MediaSource.isTypeSupported(type), `supported: ${type}`);
}

{
    // The order of events, and what is refused.
    const { v, source, events } = open();
    const buffer = source.addSourceBuffer(WEBM), bytes = bytesOf(files.webm), heard = [];
    for (const type of ['updatestart', 'update', 'updateend', 'abort']) {
        buffer.addEventListener(type, (e) => heard.push(e.isTrusted ? type : 'untrusted ' + type));
    }
    throwsNamed('TypeError', () => buffer.appendBuffer(null), 'no bytes');
    throwsNamed('TypeError', () => buffer.appendBuffer(new Uint8Array(new SharedArrayBuffer(4))), 'shared bytes');
    throwsNamed('TypeError', () => source.endOfStream(null), 'null is no error');
    throwsNamed('TypeError', () => source.removeSourceBuffer(null), 'nor a buffer');
    throwsNamed('TypeError', () => { source.duration = NaN; }, 'nor NaN a duration');
    throwsNamed('TypeError', () => source.setLiveSeekableRange(2, 1), 'a range that ends before it starts');

    buffer.appendBuffer(bytes);
    buffer.abort();
    assert(!buffer.updating && source.activeSourceBuffers.length === 0, 'called off');
    until(() => heard.length >= 3, 'its events');
    assert(heard.join() === 'updatestart,abort,updateend', `in order: ${heard}`);

    let metadataFirst = false;
    buffer.addEventListener('update', () => { metadataFirst = events.includes('loadedmetadata'); }, { once: true });
    append(buffer, bytes.subarray(0, bytes.length >> 1));
    assert(metadataFirst, 'loadedmetadata comes before update');
    throwsNamed('InvalidStateError', () => { buffer.mode = 'sequence'; }, 'within a cluster');
    throwsNamed('InvalidStateError', () => { buffer.timestampOffset = 1; }, 'within a cluster');
    buffer.abort();
    buffer.mode = 'sequence';
    assert(buffer.mode === 'sequence' && buffer.buffered instanceof TimeRanges, 'and after it');

    // The source has one element at a time, whatever URL it goes by.
    const second = URL.createObjectURL(source), other = element();
    assert(second !== URL.createObjectURL(source), 'each URL is another');
    other.src = second;
    until(() => other.error, 'the second element fails');
    assert(other.error.code === 4 && source.readyState === 'open', `as a source it cannot have: ${other.error.code}`);

    v.removeAttribute('src');
    v.load();
    assert(source.readyState === 'closed' && source.sourceBuffers.length === 0, 'closed at once');
    v.remove();
    other.remove();
}

{
    // Bytes that are none, before there are any tracks: nothing to play at all.
    const { v, source } = open();
    append(source.addSourceBuffer(WEBM), new Uint8Array(64).fill(1));
    until(() => v.error && source.readyState === 'closed', 'closed after the error');
    assert(v.error.code === 4, `a source that cannot be played: ${v.error.code}`);
    v.remove();
}

{
    // AAC in ADTS frames: one frame of silence, over and over, behind an ID3 tag.
    const payload = [0x01, 0x18, 0x20, 0x07], size = 7 + payload.length;
    const frame = [0xff, 0xf1, 0x4c, 0x40, size >> 3, (size & 7) << 5 | 0x1f, 0xfc, ...payload];
    const { v, source } = open(), buffer = source.addSourceBuffer('audio/aac');
    assert(buffer.mode === 'sequence', 'one after another');
    throwsNamed('TypeError', () => { buffer.mode = 'segments'; }, 'it says no times');
    const bytes = new Uint8Array([0x49, 0x44, 0x33, 4, 0, 0, 0, 0, 0, 2, 0, 0].concat(...Array.from({ length: 94 }, () => frame)));
    append(buffer, bytes.subarray(0, 500));
    append(buffer, bytes.subarray(500));
    assert(buffer.buffered.length === 1, `one stretch: ${buffer.buffered.length}`);
    near(buffer.buffered.end(0), 94 * 1024 / 48000, 0.001, 'as many frames as were given');
    v.remove();
}

{
    // A managed source says when it wants more, and what changed.
    const v = element(), source = new ManagedMediaSource(), heard = [];
    assert(source instanceof MediaSource && source.streaming === false && source.onstartstreaming === null, 'a MediaSource');
    source.onstartstreaming = () => heard.push('start');
    source.onendstreaming = () => heard.push('end');
    v.src = URL.createObjectURL(source);
    until(() => source.streaming, 'it wants something');
    const buffer = source.addSourceBuffer(WEBM), changes = [];
    assert(buffer instanceof ManagedSourceBuffer, 'its buffers are managed');
    buffer.onbufferedchange = (e) => changes.push(e);
    append(buffer, bytesOf(files.webm));
    until(() => changes.length === 1, 'the page hears what came');
    assert(changes[0].addedRanges.length === 1 && changes[0].removedRanges.length === 0, 'one stretch');
    source.endOfStream();
    until(() => !source.streaming, 'it has all there is');
    changes.length = 0;
    buffer.remove(0, Infinity);
    until(() => changes.length > 0 && source.streaming, 'and wants more once it is gone');
    assert(changes[0].addedRanges.length === 0 && changes[0].removedRanges.length === 1, 'what went');
    assert(heard.join() === 'start,end,start', `in order: ${heard}`);
    throwsNamed('TypeError', () => new BufferedChangeEvent('x', { addedRanges: {} }), 'no TimeRanges');
    v.remove();
}

fs.rmSync(dir, { recursive: true, force: true });
console.log('test_media_source PASSED');
