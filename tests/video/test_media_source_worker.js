// A MediaSource in a dedicated Worker, played by an element of the page that has
// its handle; and srcObject of a MediaSource and a Blob of the page's own. The
// clip is one second of red without sound, and every element is muted.

const fs = require('fs'), os = require('os'), path = require('path');

const dir = path.join(os.tmpdir(), `bro-media-worker-${process.pid}-${Date.now()}`);
fs.mkdirSync(dir, { recursive: true });
const W = 64, H = 48, FPS = 10, TYPE = 'video/webm; codecs="vp9"';
const until = (ready, what) => assert(waitUntil(ready), what);
const near = (a, b, by, what) => assert(Math.abs(a - b) <= by, `${what}: ${a}, not ${b}`);
function throwsNamed(name, work, what) {
    let error = null;
    try { work(); } catch (e) { error = e; }
    assert(error && error.name === name, `${what}: ${error}`);
}
function element() {
    const v = document.createElement('video');
    v.muted = true;
    v.heard = [];
    for (const type of ['loadstart', 'loadedmetadata', 'durationchange', 'canplay', 'ended', 'error', 'seeking', 'seeked']) {
        v.addEventListener(type, () => v.heard.push(type));
    }
    document.body.appendChild(v);
    return v;
}

const file = path.join(dir, 'clip.webm');
{
    const enc = new VideoEncoder({ path: file, width: W, height: H, fps: FPS, quality: 'realtime', keyframeIntervalSec: 0.2 });
    const px = new Uint8Array(W * H * 4).fill(255);
    for (let i = 0; i < px.length; i += 4) px[i + 1] = px[i + 2] = 0;
    for (let f = 0; f < FPS; f++) enc.addFrameRGBA(px);
    assert(enc.finish(), `written: ${enc.lastError}`);
}
const clip = new Uint8Array(fs.readFileSync(file));

assert(MediaSource.canConstructInDedicatedWorker === true, 'the page is told that there is one');
assert(!('handle' in MediaSource.prototype), 'the page has its source itself');
throwsNamed('TypeError', () => new MediaSourceHandle(), 'made by a source only');

// What the worker does with its source, and what it says of it.
const work = `
const source = new MediaSource(), handle = source.handle;
const nameOf = (work) => { try { work(); return ''; } catch (e) { return e.name; } };
const said = {
    shown: handle instanceof MediaSourceHandle && source.handle === handle && new MediaSource().handle !== handle,
    copied: nameOf(() => postMessage(handle)),
    twice: nameOf(() => postMessage(handle, [handle, handle])),
    cloned: nameOf(() => structuredClone(handle)),
    state: source.readyState,
    url: URL.createObjectURL(new MediaSource()),
};
let buffer = null;
source.onsourceopen = () => { if (!buffer) postMessage({ open: nameOf(() => postMessage(handle, [handle])) }); };
source.onsourceclose = () => postMessage({ closed: source.sourceBuffers.length });
onmessage = ({ data }) => {
    if (!data) return;
    if (data.length) source.duration = data.length;
    if (!data.bytes) return postMessage({ length: source.duration });
    buffer = buffer || source.addSourceBuffer(data.type);
    buffer.onupdateend = () => {
        source.endOfStream();
        postMessage({ end: source.duration, tracks: buffer.videoTracks.length });
    };
    buffer.appendBuffer(data.bytes);
};
postMessage({ handle, said }, [handle]);
`;
function worker() {
    const w = new Worker(URL.createObjectURL(new Blob([work], { type: 'text/javascript' })));
    const got = {};
    w.onmessage = (e) => Object.assign(got, e.data);
    w.onerror = (e) => { got.error = e.message; };
    until(() => got.handle || got.error, 'the handle comes');
    assert(!got.error, `the worker runs: ${got.error}`);
    return { w, got, handle: got.handle };
}

{   // Played by its handle.
    const { w, got, handle } = worker();
    assert(handle instanceof MediaSourceHandle, 'a handle here too');
    const { said } = got;
    assert(said.shown && said.state === 'closed', 'the one handle of a closed source');
    for (const what of ['copied', 'twice', 'cloned']) assert(said[what] === 'DataCloneError', `${what}: ${said[what]}`);

    const v = element();
    v.srcObject = handle;
    assert(v.srcObject === handle && v.currentSrc === '' && v.networkState === v.NETWORK_NO_SOURCE, `taken up in a while: ${v.networkState} ${v.currentSrc} ${v.srcObject === handle}`);
    throwsNamed('DataCloneError', () => w.postMessage(handle, [handle]), 'it is in use');
    until(() => 'open' in got, 'the source opens');
    assert(got.open === 'DataCloneError', `the worker gave it away before: ${got.open}`);

    assert(Number.isNaN(v.duration), 'nobody knows how long it is');
    w.postMessage({ length: 5 });
    until(() => got.length === 5 && v.duration === 5 && v.heard.includes('durationchange'), 'the length the worker says');
    assert(v.readyState === 0, 'and nothing else yet');

    v.play();
    w.postMessage({ type: TYPE, bytes: clip });
    until(() => v.heard.includes('ended'), `it plays to its end (${v.heard}, ${JSON.stringify(got)})`);
    assert(got.tracks === 1 && v.videoTracks.length === 1 && v.videoWidth === W, 'its track, in both places');
    near(got.end, 1, 0.1, 'its end');
    near(v.duration, got.end, 0.001, 'the same here');
    assert(v.heard.indexOf('loadstart') < v.heard.indexOf('loadedmetadata'), `in order: ${v.heard}`);

    v.srcObject = null;
    until(() => got.closed === 0, 'the source closes');
    assert(v.srcObject === null && v.readyState === 0, 'and the element is empty');
    throwsNamed('DataCloneError', () => w.postMessage(handle, [handle]), 'used up');
    w.terminate();
    v.remove();
}

{   // One of several elements has it; one that was given away is nobody's.
    const { w, got, handle } = worker(), all = [element(), element(), element()];
    for (const v of all) v.srcObject = handle;
    until(() => all.filter((v) => v.error).length === 2 && 'open' in got, 'the first has it alone');
    assert(!all[0].error && all[1].error.code === 4 && all[1].networkState === 3, `the others fail: ${all[1].error.code}`);
    // A worker's URL is none of the page's.
    const v = element();
    v.src = got.said.url;
    until(() => v.error, 'nor is its URL of use');
    w.terminate();

    const other = worker(), late = element();
    other.w.postMessage(null, [other.handle]);
    throwsNamed('DataCloneError', () => other.w.postMessage(null, [other.handle]), 'given away');
    late.srcObject = other.handle;
    until(() => late.error, 'it plays no more');
    assert(late.error.code === 4 && late.srcObject === other.handle, `unsupported: ${late.error.code}`);
    other.w.terminate();
    for (const one of [...all, v, late]) one.remove();
}

{   // The page's own source, without a URL.
    const v = element(), source = new MediaSource();
    v.srcObject = source;
    until(() => source.readyState === 'open', 'open');
    const buffer = source.addSourceBuffer(TYPE);
    buffer.appendBuffer(clip);
    until(() => !buffer.updating && v.readyState >= 2, 'it can play');
    assert(v.videoTracks[0] === buffer.videoTracks[0], 'the same track');

    // Made shorter than where it is, it goes to its end, and waits there for more.
    v.currentTime = 0.85;
    until(() => !v.seeking, 'sent on');
    // And within the last picture, of which nobody knows yet that it is the last.
    v.currentTime = buffer.buffered.end(0) - 0.02;
    until(() => !v.seeking, 'to the last picture there is so far');
    throwsNamed('InvalidStateError', () => { source.duration = 0.3; }, 'there is something after that');
    buffer.remove(0.4, Infinity);
    until(() => !buffer.updating, 'removed');
    const end = buffer.buffered.end(0);
    near(end, 0.4, 0.11, 'what is left');
    source.duration = end;
    assert(v.seeking, 'it is seeking at once');
    v.heard.length = 0;
    until(() => v.heard.includes('seeking'), 'and says so');
    assert(v.seeking && v.currentTime === source.duration && v.duration === source.duration, `at the end: ${v.currentTime}, ${source.duration}`);
    source.endOfStream();
    until(() => v.heard.includes('seeked'), 'there it is, with no more to come');

    // Something else, and back to nothing.
    v.srcObject = new Blob([clip], { type: 'video/webm' });
    assert(source.readyState === 'closed', 'closed at once');
    until(() => v.readyState >= 2, 'a Blob plays');
    near(v.duration, 1, 0.1, 'its length');
    v.srcObject = null;
    assert(v.readyState === 0 && v.srcObject === null, 'nothing');
    throwsNamed('TypeError', () => { v.srcObject = {}; }, 'not anything');
    v.remove();
}

fs.rmSync(dir, { recursive: true, force: true });
console.log('test_media_source_worker PASSED');
