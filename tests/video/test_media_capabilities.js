// navigator.mediaCapabilities: what it says of videos, sounds and recordings,
// and what it refuses to be asked.

function settle(promise) {
    let out = null;
    promise.then((value) => { out = { value }; }, (error) => { out = { error }; });
    assert(waitUntil(() => out), 'it answers');
    return out;
}
function info(promise) {
    const { value, error } = settle(promise);
    assert(!error, `it is answered: ${error}`);
    return value;
}
const caps = navigator.mediaCapabilities;
assert(caps instanceof MediaCapabilities && caps === navigator.mediaCapabilities, 'there is one');
const video = (more) => Object.assign({ contentType: 'video/webm; codecs="vp09.00.10.08"', width: 640, height: 360, bitrate: 1e6, framerate: 30 }, more);
const audio = (more) => Object.assign({ contentType: 'audio/webm; codecs="opus"', channels: '2', bitrate: 128000, samplerate: 48000 }, more);
const says = (i) => [i.supported, i.smooth, i.powerEfficient].join();

{   // Decoding.
    const small = info(caps.decodingInfo({ type: 'file', video: video(), audio: audio() }));
    assert(small.supported && small.smooth && small.keySystemAccess === null, `a small VP9: ${JSON.stringify(small)}`);
    assert(small.configuration.video.width === 640 && small.configuration.audio.channels === '2', 'with what was asked');
    const huge = info(caps.decodingInfo({ type: 'file', video: video({ width: 16000, height: 16000, framerate: 1000 }) }));
    assert(huge.supported && !huge.smooth, `256 billion pixels a second: ${JSON.stringify(huge)}`);
    assert(says(info(caps.decodingInfo({ type: 'file', video: video({ width: 20000 }) }))) === 'false,false,false', 'too wide');
    assert(says(info(caps.decodingInfo({ type: 'file', video: video({ contentType: 'video/webm; codecs="theora"' }) }))) === 'false,false,false', 'no such decoder');
    assert(info(caps.decodingInfo({ type: 'file', audio: { contentType: 'audio/mpeg' } })).supported, 'MP3 says itself what it is');
    assert(says(info(caps.decodingInfo({ type: 'media-source', video: video() }))) === says(info(caps.decodingInfo({ type: 'file', video: video() }))), 'the same in pieces');

    // As canPlayType has it, which asks the same decoders.
    for (const contentType of ['video/mp4; codecs="avc1.640028"', 'video/mp4; codecs="hvc1.1.6.L93.B0"', 'video/mp4; codecs="av01.0.04M.08"']) {
        const can = document.createElement('video').canPlayType(contentType) !== '';
        const i = info(caps.decodingInfo({ type: 'file', video: video({ contentType, width: 1280, height: 720 }) }));
        assert(i.supported === can, `${contentType}: ${i.supported}, ${can}`);
    }
}

{   // Recording.
    const i = info(caps.encodingInfo({ type: 'record', video: video({ contentType: 'video/webm; codecs="vp8"' }) }));
    assert(says(i) === 'true,true,false', `VP8 is recorded, by the CPU: ${JSON.stringify(i)}`);
    assert(!info(caps.encodingInfo({ type: 'record', video: video({ contentType: 'video/mp4; codecs="avc1.640028"' }) })).supported, 'H.264 is not');
    assert(info(caps.encodingInfo({ type: 'record', audio: audio() })).powerEfficient, 'Opus costs next to nothing');
}

{   // What is a mistake to ask.
    const wrong = [
        undefined, {}, { type: 'file' }, { video: video() }, { type: 'disc', video: video() },
        { type: 'file', video: video({ framerate: 0 }) }, { type: 'file', video: video({ framerate: 'x' }) },
        { type: 'file', video: video({ width: undefined }) }, { type: 'file', video: video({ contentType: 'fish' }) },
        { type: 'file', video: video({ contentType: 'audio/webm; codecs="opus"' }) },
        { type: 'file', video: video({ contentType: 'video/webm; codecs="vp8, vp09.00.10.08"' }) },
        { type: 'file', video: video({ contentType: 'video/webm; codecs="vp8"; foo="bar"' }) },
        { type: 'file', video: video({ contentType: 'video/webm' }) },
        { type: 'file', audio: audio({ contentType: 'video/webm; codecs="opus"' }) },
        { type: 'file', video: video({ transferFunction: 'loud' }) },
    ];
    for (const c of wrong) assert(settle(caps.decodingInfo(c)).error instanceof TypeError, `refused: ${JSON.stringify(c)}`);
    assert(settle(caps.encodingInfo({ type: 'file', video: video() })).error instanceof TypeError, 'a file is not encoded');
}

{   // A <video> with nothing in it.
    const q = document.createElement('video').getVideoPlaybackQuality();
    assert(q instanceof VideoPlaybackQuality && q.totalVideoFrames === 0 && q.droppedVideoFrames === 0, 'nothing was shown');
}
console.log('test_media_capabilities PASSED');
