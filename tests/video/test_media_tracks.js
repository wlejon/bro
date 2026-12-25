// audioTracks and videoTracks: of a file, of a MediaSource whose sound and
// pictures come in a buffer each, of one with two sounds, and of a MediaStream.
// The two sounds go into a Web Audio graph that ends in a gain of nothing;
// every other element is muted.

const fs = require('fs'), os = require('os'), path = require('path');

const dir = path.join(os.tmpdir(), `bro-media-tracks-${process.pid}-${Date.now()}`);
fs.mkdirSync(dir, { recursive: true });
const W = 64, H = 48, FPS = 10, RATE = 48000;
const eq = (got, want, what) => assert(Object.is(got, want), `${what}: ${JSON.stringify(got)}, not ${JSON.stringify(want)}`);
const until = (ready, what) => assert(waitUntil(ready), what);

// `hz`: a tone of that, silence for 0, no sound when it is left out.
function encode(name, hz, seconds = 2) {
    const file = path.join(dir, name), sound = hz !== undefined;
    const enc = new VideoEncoder(Object.assign({ path: file, width: W, height: H, fps: FPS, quality: 'realtime' },
        sound ? { audioSampleRate: RATE, audioChannels: 1 } : {}));
    const px = new Uint8Array(W * H * 4).fill(255);
    for (let i = 0; i < px.length; i += 4) px[i + 1] = px[i + 2] = 0;
    for (let f = 0; f < seconds * FPS; f++) enc.addFrameRGBA(px);
    if (sound) enc.addAudioFramesPCM(Float32Array.from({ length: seconds * RATE }, (_, i) => 0.25 * Math.sin(2 * Math.PI * hz * i / RATE)));
    assert(enc.finish(), `${name} was written: ${enc.lastError}`);
    return file;
}
function element() {
    const v = document.createElement('video');
    v.muted = true;
    document.body.appendChild(v);
    return v;
}
const look = document.createElement('canvas').getContext('2d', { willReadFrequently: true });
function red(v) {
    look.clearRect(0, 0, 8, 8);
    look.drawImage(v, 0, 0, 8, 8);
    return look.getImageData(4, 4, 1, 1).data[0] > 180;
}
function listen(list, name, log) {
    for (const type of ['change', 'addtrack', 'removetrack']) list['on' + type] = (e) => log.push(`${name} ${type}${e.isTrusted ? '' : ' untrusted'}`);
}
const both = encode('both.webm', 0), still = encode('still.webm');

{   // A file.
    const v = element(), log = [];
    const sounds = v.audioTracks, pictures = v.videoTracks;
    assert(sounds instanceof AudioTrackList && sounds === v.audioTracks && sounds.length === 0, 'empty at first');
    eq(pictures.selectedIndex, -1, 'none shown');
    listen(sounds, 'sound', log);
    listen(pictures, 'picture', log);
    v.src = both;
    until(() => v.readyState >= 2 && log.length === 2, 'it loads');
    eq(log.splice(0).sort().join(), 'picture addtrack,sound addtrack', 'the page hears of them');

    const sound = sounds[0], picture = pictures[0];
    assert(sound instanceof AudioTrack && picture instanceof VideoTrack, 'one of each');
    eq([sound.kind, sound.label, sound.enabled, picture.kind, picture.selected, sound.sourceBuffer].join(), 'main,,true,main,true,', 'what they say');
    assert(sound.id !== picture.id && sounds.getTrackById(sound.id) === sound && sounds.getTrackById('none') === null, 'by their ids');
    eq(pictures.selectedIndex, 0, 'the first is shown');
    eq(Array.from(pictures).length, 1, 'iterable');

    picture.selected = false;
    sound.enabled = false;
    sound.enabled = true;
    until(() => log.length === 2, 'the changes are told');
    eq(log.splice(0).sort().join(), 'picture change,sound change', 'once for each list');
    eq([v.videoWidth, red(v), pictures.selectedIndex].join(), '0,false,-1', 'no picture');
    picture.selected = true;
    eq([v.videoWidth, red(v)].join(), `${W},true`, 'and there again');

    // Turned off and on while it plays, it goes on to its end.
    let ended = false;
    v.onended = () => { ended = true; };
    v.play();
    until(() => v.currentTime > 0.2, 'it plays');
    sound.enabled = false;
    const at = v.currentTime;
    until(() => v.currentTime > at + 0.2, 'without its sound');
    sound.enabled = true;
    assert(v.currentTime >= at, `from where it was: ${v.currentTime}, ${at}`);
    until(() => ended, 'to its end');

    log.length = 0;
    v.src = still;
    until(() => v.readyState >= 2 && log.includes('picture addtrack'), 'another file');
    assert(sounds.length === 0 && pictures.length === 1 && pictures[0] !== picture, 'has other tracks');
    v.remove();
}

{   // Two buffers.
    const v = element(), source = new MediaSource(), log = [];
    listen(v.audioTracks, 'sound', log);
    listen(v.videoTracks, 'picture', log);
    v.src = URL.createObjectURL(source);
    URL.revokeObjectURL(v.src);
    until(() => source.readyState === 'open', 'open');
    const type = 'video/webm; codecs="vp9,opus"', mixed = source.addSourceBuffer(type), plain = source.addSourceBuffer(type);
    for (const [buffer, file] of [[mixed, both], [plain, still]]) {
        buffer.appendBuffer(new Uint8Array(fs.readFileSync(file)));
        until(() => !buffer.updating, 'appended');
    }
    until(() => v.readyState >= 2 && v.videoTracks.length === 2, 'it can play');
    const [first, second] = v.videoTracks, sound = v.audioTracks[0];
    assert(first === mixed.videoTracks[0] && second === plain.videoTracks[0] && first.sourceBuffer === mixed, 'the same objects');
    eq([first.selected, second.selected, sound.enabled].join(), 'true,false,true', 'the first plays');
    eq(source.activeSourceBuffers.length, 1, 'the other buffer is not active');

    second.selected = true;
    assert(!first.selected && v.videoTracks.selectedIndex === 1, 'one at a time');
    eq(source.activeSourceBuffers.length, 2, 'one for its sound, one for its pictures');
    sound.enabled = false;
    eq(source.activeSourceBuffers.length === 1 && source.activeSourceBuffers[0] === plain, true, 'only the pictures');
    until(() => v.videoWidth === W && red(v), 'its picture comes');

    // (What was changed above is told in tasks of its own.)
    until(() => log.includes('picture change') && log.includes('sound change'), 'the page hears of both');
    log.length = 0;
    source.removeSourceBuffer(plain);
    eq([plain.videoTracks.length, v.videoTracks.length, second.sourceBuffer].join(), '0,1,', 'gone with its buffer');
    until(() => log.length === 2, 'the page hears it');
    eq(log.sort().join(), 'picture change,picture removetrack', 'and that what was shown is gone');
    v.remove();
}

{   // Two sounds at once.
    const v = element(), source = new MediaSource(), context = new AudioContext();
    v.muted = false;
    const look = context.createAnalyser(), nothing = context.createGain(), wave = new Float32Array(look.fftSize = 2048);
    nothing.gain.value = 0;
    context.createMediaElementSource(v).connect(look).connect(nothing).connect(context.destination);
    // How much of a tone there is in what is heard.
    const level = (hz) => {
        let re = 0, im = 0;
        wave.forEach((s, i) => {
            const at = 2 * Math.PI * hz * i / context.sampleRate, window = 1 - Math.cos(2 * Math.PI * i / wave.length);
            re += s * window * Math.cos(at);
            im += s * window * Math.sin(at);
        });
        return 2 * Math.hypot(re, im) / wave.length;
    };
    const LOW = 500, HIGH = 3000;
    const heard = () => {
        look.getFloatTimeDomainData(wave);
        return [LOW, HIGH].map((hz) => level(hz) > 0.1).join();
    };
    v.src = URL.createObjectURL(source);
    until(() => source.readyState === 'open', 'open');
    // (Both are there before the first is read: none is added once the element has its tracks.)
    const added = [LOW, HIGH].map((hz) => [hz, source.addSourceBuffer('video/webm; codecs="vp9,opus"')]);
    for (const [hz, buffer] of added) {
        buffer.appendBuffer(new Uint8Array(fs.readFileSync(encode(`${hz}.webm`, hz, 20))));
        until(() => !buffer.updating, 'appended');
    }
    until(() => v.readyState >= 2 && v.audioTracks.length === 2, 'it can play');
    const [low, high] = v.audioTracks;
    v.play();
    until(() => heard() === 'true,false', `the first alone: ${heard()}`);
    high.enabled = true;
    until(() => heard() === 'true,true', 'then both');
    const at = v.currentTime;
    until(() => v.currentTime > at + 0.2, 'and it goes on');
    low.enabled = false;
    until(() => heard() === 'false,true', 'the second alone');
    high.enabled = false;
    until(() => heard() === 'false,false', 'none');
    v.pause();
    v.remove();
}

{   // A MediaStream.
    const paint = (colour) => {
        const canvas = document.createElement('canvas');
        canvas.width = W;
        canvas.height = H;
        document.body.appendChild(canvas);
        const ctx = canvas.getContext('2d');
        ctx.fillStyle = colour;
        ctx.fillRect(0, 0, W, H);
        return canvas.captureStream().getVideoTracks()[0];
    };
    const sound = new AudioContext().createMediaStreamDestination().stream.getAudioTracks()[0];
    const one = paint('#f00'), two = paint('#00f'), stream = new MediaStream([one, two, sound]);
    const v = element(), log = [];
    v.srcObject = stream;
    v.play();
    until(() => v.videoWidth === W && red(v), 'the first is shown');
    const [first, second] = v.videoTracks;
    eq([v.videoTracks.length, v.audioTracks.length].join(), '2,1', 'one for each of its tracks');
    eq([first.id === one.id, first.label === one.label, first.kind, first.selected, second.selected, v.audioTracks[0].enabled].join(),
        'true,true,main,true,false,true', 'what they say');
    listen(v.videoTracks, 'picture', log);
    listen(v.audioTracks, 'sound', log);

    second.selected = true;
    until(() => v.videoWidth === W && !red(v), 'the second is shown');
    second.selected = false;
    until(() => v.videoWidth === 0, 'none is');
    first.selected = true;
    until(() => v.videoWidth === W && red(v), 'the first again');
    until(() => log.includes('picture change'), 'the page hears it');

    log.length = 0;
    stream.removeTrack(one);
    until(() => v.videoTracks.length === 1 && second.selected && !red(v), 'taken out, the next follows');
    sound.stop();
    until(() => v.audioTracks.length === 0 && log.includes('sound removetrack') && log.includes('picture removetrack'), 'an ended one is gone');
    v.srcObject = null;
    eq(v.videoTracks.length, 0, 'and all with the stream');
    v.remove();
}

fs.rmSync(dir,{ recursive: true, force: true });
console.log('test_media_tracks PASSED');
