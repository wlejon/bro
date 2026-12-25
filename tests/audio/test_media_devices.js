// navigator.mediaDevices, getUserMedia's microphones, levels and setSinkId, on
// the null audio system's devices: nothing is heard.

const OUTPUTS = [
    { kind: 'audiooutput', id: 'speakers', name: 'Speakers', isDefault: true },
    { kind: 'audiooutput', id: 'headset', name: 'Headset' },
];
const WEBCAM = { kind: 'audioinput', id: 'webcam', name: 'Webcam', isDefault: true, tone: 440, gain: 0.25 };
const BOOM = { kind: 'audioinput', id: 'boom', name: 'Boom', tone: 1000, gain: 0.5 };
const RAW = { echoCancellation: false, noiseSuppression: false, autoGainControl: false };

// The devices run on the wall's time, the page on its own: both move on together.
const until = (pred) => waitUntil(pred, { stepMs: 10, wallMs: 10 });

function settled(promise, what) {
    const o = { done: false };
    promise.then((value) => { o.done = true; o.value = value; }, (error) => { o.done = true; o.error = error; });
    assert(until(() => o.done), what + ' settles');
    return o;
}
function mustGive(promise, what) {
    const o = settled(promise, what);
    assert(!o.error, what + ': ' + o.error);
    return o.value;
}

if (typeof AudioContext === 'undefined') {
    skipTest('audio not compiled in');
} else {
    const md = navigator.mediaDevices;
    assert(md instanceof MediaDevices && md instanceof EventTarget, 'navigator.mediaDevices is a MediaDevices');
    assert(mustGive(md.enumerateDevices(), 'enumerateDevices').length === 0, 'headless has no devices of its own');
    const none = settled(md.getUserMedia({ audio: true }), 'getUserMedia').error;
    assert(none && none.name === 'NotFoundError', 'no microphone is a NotFoundError, got ' + none);

    let changes = 0;
    md.ondevicechange = () => { changes++; };
    audioDevices([...OUTPUTS, WEBCAM, BOOM]);
    assert(until(() => changes > 0), 'devicechange comes');
    let list = [];
    assert(until(() => (list = mustGive(md.enumerateDevices(), 'enumerateDevices')).length === 4), 'four devices');
    assert(list.map((d) => d.deviceId).join() === 'webcam,boom,speakers,headset', 'the list: ' + JSON.stringify(list));
    assert(list[0].kind === 'audioinput' && list[0].label === 'Webcam' && list[0] instanceof InputDeviceInfo, 'an input');
    assert(list[3].kind === 'audiooutput' && list[3].toJSON().label === 'Headset', 'an output');

    // --- what is refused
    const wrong = (audio) => settled(md.getUserMedia({ audio }), 'getUserMedia').error;
    let e = wrong({ deviceId: { exact: 'nobody' } });
    assert(e instanceof OverconstrainedError && e.constraint === 'deviceId', 'an unknown device, got ' + e);
    e = wrong({ sampleRate: { min: 400000 } });
    assert(e.name === 'OverconstrainedError' && e.constraint === 'sampleRate', 'an impossible rate, got ' + e);
    assert(settled(md.getUserMedia({}), 'getUserMedia').error instanceof TypeError, 'nothing asked for');
    assert(settled(md.getUserMedia({ video: true }), 'getUserMedia').error.name === 'NotFoundError', 'no camera');

    // --- two at once
    const first = mustGive(md.getUserMedia({ audio: true }), 'the default').getAudioTracks()[0];
    const boom = mustGive(md.getUserMedia({ audio: { deviceId: 'boom', sampleRate: 16000, channelCount: 2, ...RAW } }), 'the boom');
    const second = boom.getAudioTracks()[0];
    assert(first.label === 'Webcam' && second.label === 'Boom', 'labels');
    let s = first.getSettings();
    assert(s.deviceId === 'webcam' && s.echoCancellation && s.noiseSuppression && s.autoGainControl, 'defaults: ' + JSON.stringify(s));
    assert(s.sampleRate === 48000 && s.channelCount === 1 && s.latency > 0, 'and the rest: ' + JSON.stringify(s));
    s = second.getSettings();
    assert(s.deviceId === 'boom' && s.sampleRate === 16000 && s.channelCount === 2 && !s.echoCancellation, 'as asked: ' + JSON.stringify(s));
    assert(second.getCapabilities().channelCount.max === 2, 'capabilities');

    mustGive(first.applyConstraints({ echoCancellation: false }), 'applyConstraints');
    s = first.getSettings();
    assert(s.echoCancellation === false && s.noiseSuppression === true, 'one switch: ' + JSON.stringify(s));
    e = settled(first.applyConstraints({ deviceId: { exact: 'boom' } }), 'applyConstraints').error;
    assert(e && e.constraint === 'deviceId', 'an open microphone keeps its device, got ' + e);

    // --- a level, with nothing opened for it
    assert(until(() => { const l = bro.audio.inputLevel('boom'); return l && l.rms > 0.3; }), 'the level of the boom');
    assert(until(() => { const l = bro.audio.inputLevel(); return l && l.rms > 0.15 && l.rms < 0.2; }), 'and of the default');

    // --- unplugged
    let ended = 0;
    second.onended = () => { ended++; };
    audioDevices([...OUTPUTS, WEBCAM]);
    assert(until(() => ended === 1), 'the track of an unplugged microphone ends');
    assert(second.readyState === 'ended' && first.readyState === 'live' && !boom.active, 'and only that');
    let muted = 0;
    first.onmute = () => { muted++; };
    audioDevices(OUTPUTS);
    assert(until(() => muted === 1), 'the default gone, the track is muted');
    audioDevices([...OUTPUTS, WEBCAM]);
    assert(until(() => !first.muted), 'and is heard again');
    first.stop();
    assert(first.readyState === 'ended', 'stopped');

    // --- outputs
    const context = new AudioContext();
    assert(context.sinkId === '', 'the default output');
    let told = 0;
    context.onsinkchange = () => { told++; };
    mustGive(context.setSinkId('headset'), 'setSinkId');
    assert(context.sinkId === 'headset' && told === 1, 'the context is on the headset');
    e = settled(context.setSinkId('nobody'), 'setSinkId').error;
    assert(e && e.name === 'NotFoundError', 'an unknown output, got ' + e);
    mustGive(context.setSinkId(''), 'setSinkId');
    assert(context.sinkId === '', 'and back');

    const audio = document.createElement('audio');
    mustGive(audio.setSinkId('headset'), 'an element: setSinkId');
    assert(audio.sinkId === 'headset' && context.sinkId === '', 'the element alone is on the headset');
    e = settled(audio.setSinkId('nobody'), 'an element: setSinkId').error;
    assert(e && e.name === 'NotFoundError', 'an unknown output, got ' + e);

    audioDevices(null);
}
