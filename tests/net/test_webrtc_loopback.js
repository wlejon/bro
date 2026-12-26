// Two RTCPeerConnections in one page, over the machine's own network: perfect
// negotiation, data both ways, a tone that arrives as the tone it was (read
// from the output mix, which plays nowhere headless), and pictures.
// @realtime

// The network has the wall's time, the sound the page's: they go on together.
function until(ready, what, turns = 3000) {
    for (let i = 0; i < turns && !ready(); i++) { advanceTime(10); wallSleep(10); }
    assert(ready(), what);
}
function run(work, what) {
    let over = false, error = null;
    work().then(() => { over = true; }, (e) => { over = true; error = e; });
    until(() => over, `${what} came to its end`);
    assert(!error, `${what}: ${error && error.stack}`);
}

const a = new RTCPeerConnection(), b = new RTCPeerConnection();
const problems = [];

// Perfect negotiation, as every guide has it.
function negotiate(pc, other, polite) {
    let making = false, ignored = false;
    const got = async ({ description, candidate }) => {
        try {
            if (description) {
                const clash = description.type === 'offer' && (making || pc.signalingState !== 'stable');
                ignored = !polite && clash;
                if (ignored) return;
                await pc.setRemoteDescription(description);
                if (description.type !== 'offer') return;
                await pc.setLocalDescription();
                other.got({ description: pc.localDescription.toJSON() });
            } else {
                try { await pc.addIceCandidate(candidate); } catch (e) { if (!ignored) throw e; }
            }
        } catch (e) {
            problems.push(e);
        }
    };
    pc.onnegotiationneeded = async () => {
        try {
            making = true;
            await pc.setLocalDescription();
            other.got({ description: pc.localDescription.toJSON() });
        } catch (e) {
            problems.push(e);
        } finally {
            making = false;
        }
    };
    pc.onicecandidate = (e) => { if (e.candidate) other.got({ candidate: e.candidate.toJSON() }); };
    return got;
}
const toA = {}, toB = {};
toA.got = negotiate(a, toB, true);
toB.got = negotiate(b, toA, false);
const well = () => assert(!problems.length, `negotiation: ${problems.map((e) => `${e.name}: ${e.message}`)}`);

// ---- data -------------------------------------------------------------------

const ours = a.createDataChannel('talk', { protocol: 'test' });
assert(ours.readyState === 'connecting' && ours.binaryType === 'arraybuffer' && ours.ordered, 'a channel to be');
let theirs = null;
const atA = [], atB = [];
b.ondatachannel = (e) => {
    theirs = e.channel;
    theirs.onmessage = (m) => {
        atB.push(m.data);
        if (typeof m.data === 'string') theirs.send(`${m.data} back`);
    };
};
ours.onmessage = (m) => atA.push(m.data);
until(() => ours.readyState === 'open' && theirs, 'the channel opens');
well();
until(() => a.connectionState === 'connected' && b.connectionState === 'connected', 'both are connected');
assert(theirs.label === 'talk' && theirs.protocol === 'test' && theirs.id === ours.id, 'it is the same channel');
assert(a.signalingState === 'stable' && a.sctp.state === 'connected' && a.sctp.transport.state === 'connected', 'the states');

const large = Uint8Array.from({ length: 100000 }, (_, i) => (i * 7) & 255);
ours.send('héllo');
ours.send(new Blob([large]));
ours.send(large.subarray(5, 8));
until(() => atA.length === 1 && atB.length === 3, 'the messages come');
assert(atA[0] === 'héllo back' && atB[0] === 'héllo', 'text');
const whole = new Uint8Array(atB[1]);
assert(whole.length === large.length && whole.every((v, i) => v === large[i]), 'a blob in many packets');
assert(new Uint8Array(atB[2]).join() === '35,42,49', 'and what was sent after it, after it');
until(() => ours.bufferedAmount === 0, 'nothing waits');
let refused = null;
try { ours.send(new Uint8Array(a.sctp.maxMessageSize + 1)); } catch (e) { refused = e; }
assert(refused instanceof TypeError, 'too large a message is a TypeError');

// ---- sound and pictures -----------------------------------------------------

const context = new AudioContext();
const mix = context.createAnalyser();
mix.fftSize = 2048;
const wave = new Float32Array(mix.fftSize);
function heard() {
    mix.getFloatTimeDomainData(wave);
    let sum = 0, rising = 0;
    for (let i = 0; i < wave.length; i++) {
        sum += wave[i] * wave[i];
        if (i && wave[i - 1] < 0 && wave[i] >= 0) rising++;
    }
    return { level: Math.sqrt(sum / wave.length), hz: rising * context.sampleRate / wave.length };
}
const tone = context.createOscillator();
tone.frequency.value = 1000;
const out = context.createMediaStreamDestination();
tone.connect(out);
tone.start();

const canvas = document.createElement('canvas');
canvas.width = 160;
canvas.height = 120;
document.body.appendChild(canvas);
const ctx = canvas.getContext('2d');
ctx.fillStyle = '#00ff00';
ctx.fillRect(0, 0, 160, 120);

const local = new MediaStream([...out.stream.getAudioTracks(), ...canvas.captureStream().getVideoTracks()]);
const tracks = [];
b.ontrack = (e) => tracks.push(e);
for (const track of local.getTracks()) a.addTrack(track, local);
until(() => tracks.length === 2, 'two tracks come');
well();
const remote = tracks[0].streams[0];
assert(remote.id === local.id && remote.getTracks().length === 2 && tracks[1].streams[0] === remote, 'in one stream, named as it was');
until(() => remote.getTracks().every((t) => !t.muted), 'and are heard of');
assert(heard().level < 0.001, `nothing plays them yet: ${heard().level}`);

const video = document.createElement('video');
document.body.appendChild(video);
video.srcObject = remote;
video.play();
until(() => video.videoWidth === 160 && video.videoHeight === 120, 'the picture has its size');
const look = document.createElement('canvas').getContext('2d', { willReadFrequently: true });
until(() => {
    look.drawImage(video, 0, 0);
    const [r, g, b] = look.getImageData(80, 60, 1, 1).data;
    return g > 200 && r < 60 && b < 60;
}, 'and its colour');

until(() => heard().level > 0.05, 'the tone is heard');
for (let i = 0; i < 50; i++) { advanceTime(10); wallSleep(10); }   // the jitter buffer settles
let steady = 0;
until(() => {
    const { level, hz } = heard();
    steady = level > 0.05 && Math.abs(hz - 1000) < 40 ? steady + 1 : 0;
    return steady >= 20;
}, 'as the tone it was');

run(async () => {
    const rows = [...(await b.getStats()).values()];
    const sound = rows.find((r) => r.type === 'inbound-rtp' && r.kind === 'audio');
    const pictures = rows.find((r) => r.type === 'inbound-rtp' && r.kind === 'video');
    assert(sound.totalSamplesReceived > 48000 / 2 && sound.audioLevel > 0.05, `sound: ${JSON.stringify(sound)}`);
    assert(pictures.framesDecoded > 0 && pictures.frameWidth === 160, `pictures: ${JSON.stringify(pictures)}`);
    const sender = a.getSenders().find((s) => s.track.kind === 'audio');
    assert([...(await sender.getStats()).values()].some((r) => r.type === 'outbound-rtp' && r.packetsSent > 0), 'and what was sent');
    for (const report of [await a.getStats(), await b.getStats()]) {
        for (const row of report.values()) {
            for (const key of Object.keys(row)) {
                if (key.endsWith('Id')) assert(report.has(row[key]), `${row.type}.${key} names a row: ${row[key]}`);
            }
        }
        const by = (type) => [...report.values()].find((r) => r.type === type) || {};
        const way = report.get(by('transport').selectedCandidatePairId);
        assert(way.localCandidateId && way.bytesSent > 0 && way.bytesReceived > 0 && way.responsesReceived > 0, `the way: ${JSON.stringify(way)}`);
        assert(by('transport').localCertificateId !== by('transport').remoteCertificateId, 'each end has its certificate');
    }
    const source = [...(await sender.getStats()).values()].find((r) => r.type === 'media-source');
    assert(source.trackIdentifier === sender.track.id && Math.abs(source.audioLevel - Math.SQRT1_2) < 0.1,
        `the tone as it is sent: ${JSON.stringify(source)}`);
    await sender.replaceTrack(null);
}, 'the statistics');
until(() => heard().level < 0.001, 'without a track it is silent');

// ---- the end ----------------------------------------------------------------

let closed = 0;
theirs.onclose = ours.onclose = () => closed++;
ours.close();
until(() => closed === 2, 'the channel closes at both ends');
video.srcObject = null;
a.close();
b.close();
assert(a.connectionState === 'closed' && b.signalingState === 'closed' && !remote.active, 'all is over');
tone.stop();
video.remove();
canvas.remove();
well();
console.log('test_webrtc_loopback PASSED');
