// A canvas recorded by captureStream() and MediaRecorder: its Blobs joined are
// a WebM with the size, the length and the colours drawn, a pause left out.
// Then pictures, sound and an image through WebCodecs and back.

const fs = require('fs');
const os = require('os');
const path = require('path');

const dir = path.join(os.tmpdir(), `bro-recorder-${process.pid}-${Date.now()}`);
fs.mkdirSync(dir, { recursive: true });

// Encoders run on their own threads: the wall clock has to go on too.
function until(ready, what) {
    for (let i = 0; i < 1000 && !ready(); i++) { advanceTime(16); wallSleep(5); }
    assert(ready(), what);
}
function run(work, what) {
    let over = false, error = null;
    work().then(() => { over = true; }, (e) => { over = true; error = e; });
    until(() => over, `${what} came to its end`);
    assert(!error, `${what}: ${error && error.stack}`);
}
const near = (px, r, g, b, what) => assert(
    Math.abs(px[0] - r) < 40 && Math.abs(px[1] - g) < 40 && Math.abs(px[2] - b) < 40, `${what}: ${Array.from(px).join(',')}`);

const canvas = document.createElement('canvas');
canvas.width = 64;
canvas.height = 48;
document.body.appendChild(canvas);
const ctx = canvas.getContext('2d');
function paint(colour) {
    ctx.fillStyle = colour;
    ctx.fillRect(0, 0, 64, 48);
}
function play(colour, ms) {
    for (let t = 0; t < ms; t += 16) {
        paint(colour);
        advanceTime(16);
    }
}

// ---- MediaRecorder ----------------------------------------------------------

assert(MediaRecorder.isTypeSupported('video/webm;codecs="vp9,opus"') && MediaRecorder.isTypeSupported('audio/webm;codecs=opus'),
    'WebM is recorded');
assert(!MediaRecorder.isTypeSupported('video/mp4') && !MediaRecorder.isTypeSupported('audio/webm;codecs=vp8'), 'and nothing else');

for (const codec of ['vp8', 'vp9']) {
    paint('#ff0000');
    const stream = canvas.captureStream();
    assert(stream instanceof MediaStream && stream.active && stream.getVideoTracks().length === 1, 'a stream with one picture track');
    const recorder = new MediaRecorder(stream, { mimeType: `video/webm;codecs=${codec}` });
    const blobs = [], events = [];
    for (const type of ['start', 'pause', 'resume', 'stop', 'error']) recorder.addEventListener(type, () => events.push(type));
    recorder.ondataavailable = (e) => blobs.push(e.data);
    recorder.start(200);
    assert(recorder.state === 'recording', 'it records');
    play('#ff0000', 480);
    recorder.pause();
    play('#ffffff', 480);
    paint('#0000ff');   // it goes on with what the canvas shows
    recorder.resume();
    play('#0000ff', 480);
    until(() => blobs.some((b) => b.size > 0), 'a slice came while it recorded');
    const before = blobs.length;
    recorder.requestData();
    until(() => blobs.length > before, 'requestData gave one');
    stream.getTracks()[0].stop();
    assert(recorder.state === 'inactive', 'it stops with its last track');
    until(() => events.includes('stop'), 'the stop event');
    assert(events.join() === 'start,pause,resume,stop', `events: ${events}`);

    const whole = new Blob(blobs, { type: recorder.mimeType });
    const file = path.join(dir, `${codec}.webm`);
    run(async () => fs.writeFileSync(file, new Uint8Array(await whole.arrayBuffer())), 'the file');

    const v = document.createElement('video');
    v.muted = true;
    document.body.appendChild(v);
    v.src = file;
    flush();
    assert(v.readyState >= 1, `the ${codec} recording loads (${v.error && v.error.message})`);
    assert(v.videoWidth === 64 && v.videoHeight === 48, `its size: ${v.videoWidth}x${v.videoHeight}`);
    const look = document.createElement('canvas');
    look.width = 64;
    look.height = 48;
    const seen = look.getContext('2d', { willReadFrequently: true });
    const middle = () => {
        seen.drawImage(v, 0, 0);
        return seen.getImageData(32, 24, 1, 1).data;
    };
    near(middle(), 255, 0, 0, `${codec}: red first`);
    let pictures = 1, white = 0, last = middle();
    while (pictures < 1000 && v.stepFrame(1) > 0) {
        pictures++;
        last = middle();
        if (last[1] > 128) white++;
    }
    assert(pictures > 20, `${codec}: pictures: ${pictures}`);
    assert(white === 0, `${codec}: what was drawn in the pause is not in it: ${white}`);
    near(last, 0, 0, 255, `${codec}: blue at the end`);
    // 0.96 s, and what the waiting for blobs added.
    assert(v.currentTime > 0.85, `${codec}: its last picture is at ${v.currentTime}`);
    v.remove();
}

// ---- WebCodecs --------------------------------------------------------------

run(async () => {
    const chunks = [], frames = [];
    let config = null;
    const fail = (e) => { throw e; };
    const encoder = new VideoEncoder({
        output: (chunk, metadata) => { chunks.push(chunk); if (metadata.decoderConfig) config = metadata.decoderConfig; }, error: fail,
    });
    assert(encoder instanceof VideoEncoder && encoder.state === 'unconfigured', 'a VideoEncoder with an output callback');
    const settings = { codec: 'vp09.00.10.08', width: 64, height: 48, bitrate: 500000, latencyMode: 'realtime' };
    assert((await VideoEncoder.isConfigSupported(settings)).supported, 'VP9 is encoded');
    assert(!(await VideoEncoder.isConfigSupported(Object.assign({}, settings, { codec: 'avc1.42001e' }))).supported, 'H.264 is not');
    encoder.configure(settings);
    for (let i = 0; i < 5; i++) {
        paint(i < 3 ? '#00ff00' : '#ff0000');
        const frame = new VideoFrame(canvas, { timestamp: i * 40000, duration: 40000 });
        assert(frame.codedWidth === 64 && frame.format === 'RGBA', 'a frame of the canvas');
        encoder.encode(frame, { keyFrame: i === 3 });
        frame.close();
        assert(frame.format === null, 'it is closed');
    }
    await encoder.flush();
    encoder.close();
    assert(chunks.map((c) => c.type).join() === 'key,delta,delta,key,delta', `chunks: ${chunks.map((c) => c.type)}`);

    const decoder = new VideoDecoder({ output: (f) => frames.push(f), error: fail });
    decoder.configure(config);
    for (const c of chunks) decoder.decode(c);
    await decoder.flush();
    decoder.close();
    assert(frames.map((f) => f.timestamp).join() === '0,40000,80000,120000,160000', `frames: ${frames.map((f) => f.timestamp)}`);
    const px = new Uint8Array(frames[4].allocationSize({ format: 'RGBA' }));
    await frames[4].copyTo(px, { format: 'RGBA' });
    near(px.subarray(0, 3), 255, 0, 0, 'the last frame is red');
    paint('#000000');
    ctx.drawImage(frames[0], 0, 0);
    near(ctx.getImageData(32, 24, 1, 1).data, 0, 255, 0, 'and the first, drawn, is green');
    for (const f of frames) f.close();
}, 'pictures');

run(async () => {
    const RATE = 48000, N = RATE / 5;
    const tone = Float32Array.from({ length: N }, (_, i) => 0.5 * Math.sin(2 * Math.PI * 440 * i / RATE));
    const chunks = [];
    let config = null, loudest = 0, heard = 0;
    const fail = (e) => { throw e; };
    const encoder = new AudioEncoder({
        output: (chunk, metadata) => { chunks.push(chunk); if (metadata.decoderConfig) config = metadata.decoderConfig; }, error: fail,
    });
    encoder.configure({ codec: 'opus', sampleRate: RATE, numberOfChannels: 1, bitrate: 64000 });
    const data = new AudioData({ format: 'f32-planar', sampleRate: RATE, numberOfFrames: N, numberOfChannels: 1, timestamp: 0, data: tone });
    assert(data.duration === 200000 && data.allocationSize({ planeIndex: 0, format: 's16' }) === N * 2, 'an AudioData');
    encoder.encode(data);
    await encoder.flush();
    const decoder = new AudioDecoder({
        output: (d) => {
            const samples = new Float32Array(d.numberOfFrames);
            d.copyTo(samples, { planeIndex: 0, format: 'f32-planar' });
            for (const s of samples) loudest = Math.max(loudest, Math.abs(s));
            heard += d.numberOfFrames;
        },
        error: fail,
    });
    decoder.configure(config);
    for (const c of chunks) decoder.decode(c);
    await decoder.flush();
    assert(heard >= N && heard < N + 4800, `samples back: ${heard}`);
    assert(loudest > 0.4 && loudest < 0.65, `as loud as it was: ${loudest}`);
}, 'sound');

run(async () => {
    paint('#ff00ff');
    const png = Uint8Array.from(atob(canvas.toDataURL('image/png').split(',')[1]), (c) => c.charCodeAt(0));
    const decoder = new ImageDecoder({ type: 'image/png', data: png });
    await decoder.tracks.ready;
    assert(decoder.tracks.selectedTrack.frameCount === 1 && !decoder.tracks.selectedTrack.animated, 'one still');
    const { image, complete } = await decoder.decode();
    assert(complete && image.codedWidth === 64 && image.codedHeight === 48, 'its size');
    const px = new Uint8Array(image.allocationSize());
    await image.copyTo(px);
    near(px.subarray(0, 3), 255, 0, 255, 'its colour');
    let why = null;
    await decoder.decode({ frameIndex: 1 }).catch((e) => { why = e; });
    assert(why instanceof RangeError, `there is no second frame: ${why}`);
    decoder.close();
}, 'an image');

canvas.remove();
fs.rmSync(dir, { recursive: true, force: true });
console.log('test_media_recorder PASSED');
