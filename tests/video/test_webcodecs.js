// WebCodecs' data and codecs: VideoFrames of bytes, turned, copied, transferred
// and posted to a Worker; the rules of what is refused; Opus' packets; PCM and
// G.711; an animated image by a stream. Nothing is played.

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
function throws(work, name, what) {
    let got = null;
    try { work(); } catch (e) { got = e; }
    assert(got && got.name === name, `${what}: ${name}, not ${got}`);
}
async function rejects(promise, name, what) {
    let got = null;
    await promise.catch((e) => { got = e; });
    assert(got && got.name === name, `${what}: ${name}, not ${got}`);
}
const is = (got, want, what) => assert(got === want, `${what}: ${got}, not ${want}`);

// Two across, one down: red, then blue.
const RED_BLUE = [255, 0, 0, 255, 0, 0, 255, 255];
const small = (init) => new VideoFrame(new Uint8Array(RED_BLUE), Object.assign(
    { format: 'RGBA', codedWidth: 2, codedHeight: 1, timestamp: 5 }, init));
async function pixels(frame, options) {
    const o = Object.assign({ format: 'RGBA' }, options);
    const px = new Uint8Array(frame.allocationSize(o));
    await frame.copyTo(px, o);
    return Array.from(px).join();
}

// ---- VideoFrame -------------------------------------------------------------

run(async () => {
    const frame = small({ duration: 7 });
    is([frame.format, frame.codedWidth, frame.codedHeight, frame.timestamp, frame.duration].join(), 'RGBA,2,1,5,7', 'a frame of bytes');
    is(await pixels(frame), RED_BLUE.join(), 'its pixels');
    is(await pixels(frame, { format: 'BGRX' }), '0,0,255,255,255,0,0,255', 'as BGRX');
    await rejects(frame.copyTo(new Uint8Array(3)), 'TypeError', 'a buffer too small');
    await rejects(frame.copyTo(new Uint8Array(64), { format: 'I420' }), 'NotSupportedError', 'RGBA as I420');

    const turned = new VideoFrame(frame, { rotation: 90 });
    is([turned.rotation, turned.flip, turned.displayWidth, turned.displayHeight, turned.codedWidth].join(), '90,false,1,2,2', 'turned');
    const again = new VideoFrame(turned, { rotation: 90, flip: true });
    is([again.rotation, again.flip, again.displayWidth, again.displayHeight].join(), '180,true,2,1', 'and turned again');
    is(await pixels(turned), RED_BLUE.join(), 'copyTo gives it as it is stored');

    const canvas = document.createElement('canvas');
    canvas.width = canvas.height = 2;
    const ctx = canvas.getContext('2d', { willReadFrequently: true });
    ctx.drawImage(turned, 0, 0);
    is(Array.from(ctx.getImageData(0, 0, 1, 2).data).join(), RED_BLUE.join(), 'drawn, it stands: red over blue');

    const said = small({ metadata: { rtpTimestamp: 9 } });
    is(said.metadata().rtpTimestamp, 9, 'metadata');
    said.close();
    is([said.format, said.timestamp, said.codedWidth, said.colorSpace.matrix].join(), ',5,0,', 'closed, it keeps its time');
    throws(() => said.clone(), 'InvalidStateError', 'clone of a closed one');
    throws(() => said.allocationSize(), 'InvalidStateError', 'allocationSize of a closed one');

    throws(() => small({ timestamp: undefined }), 'TypeError', 'no timestamp');
    throws(() => small({ format: 'RGBB' }), 'TypeError', 'no such format');
    throws(() => small({ codedWidth: 4 }), 'TypeError', 'too few bytes');
    throws(() => small({ displayWidth: 4 }), 'TypeError', 'displayWidth alone');

    const buffer = new Uint8Array(RED_BLUE).buffer;
    const took = new VideoFrame(buffer, { format: 'RGBA', codedWidth: 2, codedHeight: 1, timestamp: 0, transfer: [buffer] });
    is(buffer.byteLength, 0, 'its buffer went');
    is(await pixels(took), RED_BLUE.join(), 'to the frame');

    // Two pictures of ten bits, 4:2:0 and 4:4:4.
    const deep = new VideoFrame(new Uint16Array([940, 940, 940, 940, 512, 512]), { format: 'I420P10', codedWidth: 2, codedHeight: 2, timestamp: 0 });
    is([deep.format, deep.allocationSize()].join(), 'I420P10,12', 'ten bits');
    for (const v of (await pixels(deep)).split(',')) assert(Number(v) > 250, `white is white: ${v}`);
    const full = new VideoFrame(new Uint8Array([235, 16, 128, 128, 128, 128]), { format: 'I444', codedWidth: 2, codedHeight: 1, timestamp: 0 });
    const px = (await pixels(full)).split(',').map(Number);
    assert(px[0] > 250 && px[4] < 5, `white, then black: ${px}`);
}, 'VideoFrame');

// ---- AudioData and the chunks -----------------------------------------------

run(async () => {
    const sound = new AudioData({
        format: 's16', sampleRate: 8000, numberOfFrames: 2, numberOfChannels: 2, timestamp: 3, data: new Int16Array([0, 16384, -16384, 32767]),
    });
    const right = new Float32Array(2);
    sound.copyTo(right, { planeIndex: 1, format: 'f32-planar' });
    is(right[0], 0.5, 'the right channel');
    is(sound.duration, 250, 'how long it is');
    throws(() => sound.copyTo(right, { planeIndex: 2, format: 'f32-planar' }), 'RangeError', 'no such plane');
    const copy = structuredClone(sound);
    sound.close();
    is([sound.format, copy.format, copy.numberOfFrames].join(), ',s16,2', 'a clone stays');
    throws(() => structuredClone(sound), 'DataCloneError', 'a closed one is not cloned');
    throws(() => new EncodedVideoChunk({ type: 'key', timestamp: 0 }), 'TypeError', 'a chunk of nothing');
}, 'AudioData');

// ---- to a Worker and back ---------------------------------------------------

{
    const worker = new Worker('../video/worker_webcodecs.js');
    const got = [];
    worker.onmessage = (e) => got.push(e.data);
    const frame = small({ duration: 7, rotation: 90 });
    const sound = new AudioData({ format: 'f32', sampleRate: 8000, numberOfFrames: 2, numberOfChannels: 1, timestamp: 3, data: new Float32Array(2) });
    const chunk = new EncodedVideoChunk({ type: 'delta', timestamp: 1, duration: 2, data: new Uint8Array([1, 2, 3]) });
    worker.postMessage({ frame, sound, chunk }, [frame]);
    is([frame.format, sound.format].join(), ',f32', 'the frame went, the sound was copied');
    throws(() => worker.postMessage(frame), 'DataCloneError', 'a closed one is not posted');
    until(() => got.length > 1, 'the worker answered');
    const { said, frame: back, sound: heard } = got[0];
    assert(!said.error, `in the worker: ${said.error}`);
    is(said.frame, 'true,RGBA,5,7,90,1', 'the frame there');
    is(said.pixel, '255,0,0,255', 'its first pixel');
    is(said.sound, 'true,f32,2,3', 'the sound there');
    is(said.chunk, 'true,delta,2,1-2-3', 'the chunk there');
    is(got[1].after, ',', 'both went from the worker');
    assert(back instanceof VideoFrame && back.rotation === 90 && heard instanceof AudioData, 'and are here');
    back.close();
    worker.terminate();
}

// ---- the codecs -------------------------------------------------------------

run(async () => {
    const nothing = { output() {}, error() {} };
    for (const codec of ['vp9', 'vp08', 'avc1.42001', 'VP8', 'av01.0.04M.09']) {
        is((await VideoDecoder.isConfigSupported({ codec })).supported, false, `${codec} names nothing`);
    }
    await rejects(VideoDecoder.isConfigSupported({ codec: '' }), 'TypeError', 'an empty name');
    const decoder = new VideoDecoder(nothing);
    throws(() => decoder.decode(new EncodedVideoChunk({ type: 'key', timestamp: 0, data: new Uint8Array(1) })), 'InvalidStateError', 'not configured');
    decoder.configure({ codec: 'vp8' });
    throws(() => decoder.decode(new EncodedVideoChunk({ type: 'delta', timestamp: 0, data: new Uint8Array(1) })), 'DataError', 'delta first');
    decoder.close();
    throws(() => decoder.close(), 'InvalidStateError', 'closed twice');

    let failed = null;
    const other = new VideoDecoder({ output() {}, error: (e) => { failed = e; } });
    other.configure({ codec: 'vp9' });
    until(() => failed, 'an unknown codec is refused');
    is([failed.name, other.state].join(), 'NotSupportedError,closed', 'by the error callback');

    // The encoder says how the pictures are turned; the decoder turns them so.
    const chunks = [], frames = [];
    let config = null;
    const encoder = new VideoEncoder({ output: (c, m) => { chunks.push(c); config = m.decoderConfig || config; }, error: (e) => { throw e; } });
    encoder.configure({ codec: 'vp8', width: 32, height: 16 });
    const canvas = new OffscreenCanvas(32, 16);
    canvas.getContext('2d').fillRect(0, 0, 32, 16);
    encoder.encode(new VideoFrame(canvas, { timestamp: 0, rotation: 90 }));
    throws(() => encoder.encode(new VideoFrame(canvas, { timestamp: 1 })), 'DataError', 'one turned otherwise');
    await encoder.flush();
    is([config.rotation, config.flip, chunks.length, chunks[0].duration].join(), '90,false,1,', 'what the encoder gave');
    const back = new VideoDecoder({ output: (f) => frames.push(f), error: (e) => { throw e; } });
    back.configure(config);
    back.decode(chunks[0]);
    await back.flush();
    is([frames[0].rotation, frames[0].displayWidth, frames[0].displayHeight, frames[0].duration].join(), '90,16,32,', 'and the decoder');
}, 'video codecs');

run(async () => {
    const fail = (e) => { throw e; };
    const silence = () => new AudioData({
        format: 'f32', sampleRate: 48000, numberOfFrames: 9600, numberOfChannels: 1, timestamp: 0, data: new Float32Array(9600),
    });
    for (const frameDuration of [2500, 10000, 20000, 60000, 7500, 25000, 120000]) {
        const chunks = [];
        let config = null, heard = 0;
        const encoder = new AudioEncoder({ output: (c, m) => { chunks.push(c); config = m.decoderConfig || config; }, error: fail });
        encoder.configure({ codec: 'opus', sampleRate: 48000, numberOfChannels: 1, opus: { frameDuration } });
        encoder.encode(silence());
        await encoder.flush();
        assert(chunks.every((c) => c.duration === frameDuration), `packets of ${frameDuration}: ${chunks.map((c) => c.duration)}`);
        const decoder = new AudioDecoder({ output: (d) => { heard += d.numberOfFrames; }, error: fail });
        decoder.configure(config);
        for (const c of chunks) decoder.decode(c);
        await decoder.flush();
        is(heard, chunks.length * frameDuration * 48 / 1000, `what came back of ${frameDuration}`);
    }
    await rejects(AudioEncoder.isConfigSupported({ codec: 'opus', sampleRate: 48000, numberOfChannels: 1, opus: { frameDuration: 3000 } }),
        'TypeError', 'no such packets');

    const plain = async (codec, data) => {
        const got = [];
        const decoder = new AudioDecoder({
            output: (d) => {
                const s = new Float32Array(d.numberOfFrames);
                d.copyTo(s, { planeIndex: 0 });
                got.push(...s);
            },
            error: fail,
        });
        decoder.configure({ codec, sampleRate: 8000, numberOfChannels: 1 });
        decoder.decode(new EncodedAudioChunk({ type: 'key', timestamp: 0, data }));
        await decoder.flush();
        return got;
    };
    is((await plain('pcm-s16', new Int16Array([0, 16384, -32768]))).join(), '0,0.5,-1', 'pcm-s16');
    is((await plain('pcm-u8', new Uint8Array([128, 192, 0]))).join(), '0,0.5,-1', 'pcm-u8');
    is((await plain('pcm-f32', new Float32Array([0.25, -0.5]))).join(), '0.25,-0.5', 'pcm-f32');
    const mu = await plain('ulaw', new Uint8Array([0xff, 0x80, 0x00]));
    assert(mu[0] === 0 && mu[1] > 0.97 && mu[2] < -0.97, `ulaw: ${mu}`);
    const a = await plain('alaw', new Uint8Array([0xd5, 0xaa, 0x2a]));
    assert(Math.abs(a[0]) < 0.001 && a[1] > 0.97 && a[2] < -0.97, `alaw: ${a}`);
}, 'audio codecs');

// A file of a silent second, then one of a tone of 440 Hz at 0.6, taken apart here.
run(async () => {
    const file = (ext) => new Uint8Array(require('fs').readFileSync(require('path').resolve('tests/audio/fixtures/quiet_loud.' + ext)));
    const decode = async (config, chunks) => {
        const got = [];
        let rate = 0;
        const decoder = new AudioDecoder({
            output: (d) => {
                const s = new Float32Array(d.numberOfFrames);
                d.copyTo(s, { planeIndex: 0, format: 'f32-planar' });
                got.push(s);
                rate = d.sampleRate;
            },
            error: (e) => { throw e; },
        });
        decoder.configure(config);
        chunks.forEach((data, i) => decoder.decode(new EncodedAudioChunk({ type: 'key', timestamp: i, data })));
        await decoder.flush();
        const loud = (from, to) => {
            let sum = 0, at = 0, n = 0;
            for (const s of got) for (const v of s) { if (at >= from * rate && at < to * rate) { sum += v * v; n++; } at++; }
            return Math.sqrt(sum / n);
        };
        is(rate, config.sampleRate, `${config.codec}: its rate`);
        const length = got.reduce((n, s) => n + s.length, 0) / rate;
        assert(length > 1.95 && length < 2.1, `${config.codec}: two seconds, not ${length}`);
        assert(loud(0.1, 0.9) < 0.01 && Math.abs(loud(1.2, 1.8) - 0.6 * Math.SQRT1_2) < 0.03, `${config.codec}: ${loud(0.1, 0.9)}, ${loud(1.2, 1.8)}`);
        return got.length;
    };

    const mp3 = file('mp3'), frames = [];
    const BITRATES = [0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320];
    let at = mp3[0] === 0x49 ? 10 + (mp3[6] << 21 | mp3[7] << 14 | mp3[8] << 7 | mp3[9]) : 0;
    while (at + 4 < mp3.length && mp3[at] === 0xff && (mp3[at + 1] & 0xfe) === 0xfa) {   // MPEG-1, layer III
        const size = Math.floor(144000 * BITRATES[mp3[at + 2] >> 4] / 44100) + (mp3[at + 2] >> 1 & 1);
        frames.push(mp3.slice(at, at + size));
        at += size;
    }
    is(await decode({ codec: 'mp3', sampleRate: 44100, numberOfChannels: 1 }, frames), frames.length, 'mp3: as many as went in');

    const flac = file('flac');
    for (at = 4; ; ) {
        const last = flac[at] & 0x80;
        at += 4 + (flac[at + 1] << 16 | flac[at + 2] << 8 | flac[at + 3]);
        if (last) break;
    }
    await decode({ codec: 'flac', sampleRate: 22050, numberOfChannels: 1, description: flac.slice(0, at) }, [flac.slice(at)]);

    let refused = null;
    const bare = new AudioDecoder({ output() {}, error: (e) => { refused = e; } });
    bare.configure({ codec: 'flac', sampleRate: 22050, numberOfChannels: 1 });
    await rejects(bare.flush(), 'NotSupportedError', 'flac that is not described');
    is(refused && refused.name, 'NotSupportedError', 'and the callback hears it');
}, 'mp3 and flac');

// ---- an animated image by a stream ------------------------------------------

run(async () => {
    // Two frames of one pixel: red, then blue.
    const gif = new Uint8Array([
        0x47, 0x49, 0x46, 0x38, 0x39, 0x61, 1, 0, 1, 0, 0x80, 0, 0, 255, 0, 0, 0, 0, 255,
        0x21, 0xf9, 4, 0, 10, 0, 0, 0, 0x2c, 0, 0, 0, 0, 1, 0, 1, 0, 0, 2, 2, 0x44, 1, 0,
        0x21, 0xf9, 4, 0, 10, 0, 0, 0, 0x2c, 0, 0, 0, 0, 1, 0, 1, 0, 0, 2, 2, 0x4c, 1, 0, 0x3b]);
    let give = null;
    const data = new ReadableStream({ start(c) { give = c; } });
    const decoder = new ImageDecoder({ type: 'image/gif', data });
    give.enqueue(gif.slice(0, 43));
    const first = await decoder.decode({ frameIndex: 0 });
    is(await pixels(first.image), '255,0,0,255', 'the first, before the rest is here');
    is(decoder.complete, false, 'which it is not');
    const second = decoder.decode({ frameIndex: 1 });
    give.enqueue(gif.slice(43));
    give.close();
    is(await pixels((await second).image), '0,0,255,255', 'the second, once it is');
    await decoder.completed;
    is([decoder.tracks.length, decoder.tracks.selectedTrack.frameCount, decoder.tracks.selectedTrack.repetitionCount].join(), '1,2,0', 'its track');
    await rejects(decoder.decode({ frameIndex: 2 }), 'RangeError', 'no third');
    decoder.close();
    await rejects(decoder.decode(), 'InvalidStateError', 'closed');
}, 'ImageDecoder');

console.log('test_webcodecs PASSED');
