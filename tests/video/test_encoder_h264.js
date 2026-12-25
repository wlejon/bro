// VideoEncoder with codec 'h264': an .mp4 of H.264 by the system's encoder and
// AAC by broaudio's, read and played again by the engine; AAC alone in an .m4a.
// Where the machine has no H.264 encoder the constructor says so.
const os = require('os'), path = require('path'), fs = require('fs');
const tmp = (end) => path.join(os.tmpdir(), `bro_test_h264_${Date.now()}${end}`);
const W = 320, H = 180, FPS = 30, N = 75, RATE = 44100;

function sound(frames, from) {
    const pcm = new Float32Array(frames * 2);
    for (let i = 0; i < frames; i++) {
        pcm[2 * i] = 0.4 * Math.sin((from + i) / RATE * 2 * Math.PI * 440);
        pcm[2 * i + 1] = 0.4 * Math.sin((from + i) / RATE * 2 * Math.PI * 880);
    }
    return pcm;
}
const refused = (options) => { try { new VideoEncoder(options).finish(); return ''; } catch (e) { return e.message; } };
assert(/MP4 file/.test(refused({ path: tmp('.webm'), width: W, height: H, codec: 'h264' })), 'not into WebM');
assert(/audioCodec/.test(refused({ path: tmp('.mp4'), width: W, height: H, audioCodec: 'mp3', audioSampleRate: RATE })), 'no other sound');

{
    const p = tmp('.m4a'), enc = new VideoEncoder({ path: p, audioCodec: 'aac', audioSampleRate: RATE, audioBitrateKbps: 160 });
    for (let at = 0; at < RATE; at += 1000) enc.addAudioFramesPCM(sound(Math.min(1000, RATE - at), at));
    assert(enc.finish(), enc.lastError);
    const about = bro.media.probe(p);
    assert(about.tracks.length === 1 && about.tracks[0].codec === 'aac', JSON.stringify(about));
    assert(Math.abs(about.duration - 1) < 0.002, `as long as what was put in: ${about.duration}`);
    fs.unlinkSync(p);
}

let enc = null, why = '';
const p = tmp('.mp4');
try { enc = new VideoEncoder({ path: p, width: W, height: H, fps: FPS, codec: 'h264', bitrateKbps: 3000, audioSampleRate: RATE }); } catch (e) { why = e.message; }
if (!enc) {
    assert(/no H\.264 encoder/.test(why), why);
    skipTest(`test_encoder_h264: ${why}`);
} else {
    assert(enc.codec === 'h264' && enc.backend, `${enc.codec} ${enc.backend}`);
    const px = new Uint8Array(W * H * 4);
    for (let f = 0; f < N; f++) {
        // Red on the left, blue on the right, a white bar that goes across.
        for (let i = 0; i < W * H; i++) {
            const x = i % W, bar = Math.abs(x - f * 4) < 6;
            px[4 * i] = bar ? 255 : x < W / 2 ? 220 : 20;
            px[4 * i + 1] = bar ? 255 : 30;
            px[4 * i + 2] = bar ? 255 : x < W / 2 ? 20 : 220;
            px[4 * i + 3] = 255;
        }
        assert(enc.addFrameRGBA(px), enc.lastError);
        enc.addAudioFramesPCM(sound(RATE / FPS, f * RATE / FPS));
    }
    assert(enc.finish(), enc.lastError);
    const about = bro.media.probe(p), [v, a] = about.tracks;
    assert(v.codec === 'h264' && a.codec === 'aac', JSON.stringify(about));
    assert(Math.abs(about.duration - N / FPS) < 0.02, `its length: ${about.duration}`);

    const video = document.createElement('video');
    video.src = p;
    document.body.append(video);
    assert(waitUntil(() => video.readyState >= 2), 'it is played');
    video.currentTime = 1;
    assert(waitUntil(() => !video.seeking && video.readyState >= 2), 'and gone about in');
    const c = document.createElement('canvas'), g = c.getContext('2d');
    [c.width, c.height] = [W, H];
    g.drawImage(video, 0, 0, W, H);
    const at = (x) => [...g.getImageData(x, 90, 1, 1).data];
    const [l, r, bar] = [at(40), at(280), at(30 * 4)];
    assert(l[0] > 190 && l[2] < 60 && r[2] > 190 && r[0] < 60, `its colours: ${l} and ${r}`);
    assert(bar[1] > 180, `the frame of its time: ${bar}`);
    video.removeAttribute('src');
    video.load();
    video.remove();
    // It is let go of when the player's threads have ended.
    assert(waitUntil(() => { try { fs.unlinkSync(p); return true; } catch { return false; } }), 'the file is let go of');
}
console.log('h264 encoder ok');
