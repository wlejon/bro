// VideoEncoder's codec choice: VP9 in software (the default), AV1 in
// hardware through brovideo (src/video/webm_encoder.cpp, av1_obu.cpp). AV1
// needs a hardware encoder; where the machine has none the constructor says
// so, and the AV1 half is skipped.

const os = require('os');
const path = require('path');
const fs = require('fs');

const tmp = (name) => path.join(os.tmpdir(), `bro_test_${name}_${Date.now()}.webm`);
const W = 256, H = 144, FPS = 30, N = 45;

function frames(enc) {
    const px = new Uint8Array(W * H * 4);
    for (let f = 0; f < N; ++f) {
        for (let i = 0; i < W * H; ++i) {
            const p = i * 4, x = i % W, y = (i / W) | 0;
            px[p] = (x + f * 4) & 0xff; px[p + 1] = (y * 2) & 0xff; px[p + 2] = (f * 5) & 0xff; px[p + 3] = 255;
        }
        enc.addFrameRGBA(px);
    }
}
const has = (bytes, s) => {
    const t = Buffer.from(s, 'latin1');
    outer: for (let i = 0; i + t.length <= bytes.length; i++) {
        for (let j = 0; j < t.length; j++) if (bytes[i + j] !== t[j]) continue outer;
        return i;
    }
    return -1;
};

// The default is VP9, said by codec and backend.
{
    const p = tmp('vp9');
    const enc = new VideoEncoder({ path: p, width: W, height: H, fps: FPS, quality: 'realtime' });
    assert(enc.codec === 'vp9', 'default codec is vp9, got ' + enc.codec);
    assert(/libvpx/.test(enc.backend), 'vp9 backend names libvpx: ' + enc.backend);
    frames(enc);
    enc.finish();
    assert(has(fs.readFileSync(p), 'V_VP9') >= 0, 'vp9 file has a V_VP9 track');
    fs.unlinkSync(p);
}

// An unknown codec is the caller's mistake.
{
    let threw = null;
    try { new VideoEncoder({ path: tmp('bad'), width: W, height: H, codec: 'h264' }); } catch (e) { threw = e; }
    assert(threw instanceof TypeError, 'codec h264 is a TypeError: ' + threw);
}

// AV1 in hardware, where there is one.
{
    const p = tmp('av1');
    let enc = null, why = '';
    try { enc = new VideoEncoder({ path: p, width: W, height: H, fps: FPS, codec: 'av1', bitrateKbps: 4000 }); } catch (e) { why = String(e.message || e); }
    if (!enc) {
        assert(/hardware/.test(why), 'no AV1 encoder is said to be about hardware: ' + why);
        console.log('test_encoder_av1: no hardware AV1 encoder here, skipped (' + why + ')');
    } else {
        assert(enc.codec === 'av1', 'codec av1');
        assert(enc.backend.length > 0, 'av1 backend named: ' + enc.backend);
        frames(enc);
        assert(enc.finish() !== false, 'av1 finish ok: ' + enc.lastError);
        assert(enc.framesWritten === N, `av1 wrote ${enc.framesWritten} of ${N} frames`);
        const bytes = fs.readFileSync(p);
        assert(has(bytes, 'V_AV1') >= 0, 'av1 file has a V_AV1 track');
        // CodecPrivate (EBML id 0x63A2) holds an av1C record: marker+version 0x81.
        const cp = has(bytes, '\x63\xA2');
        assert(cp >= 0, 'av1 track has CodecPrivate');
        assert(bytes[cp + 3] === 0x81, 'CodecPrivate is av1C (0x81), got 0x' + bytes[cp + 3].toString(16));
        // The av1C record's configOBUs: a sequence header OBU (type 1, header 0x0A).
        assert(bytes[cp + 7] === 0x0A, 'av1C carries the sequence header OBU, got 0x' + bytes[cp + 7].toString(16));
        console.log(`test_encoder_av1: ${N} frames, ${bytes.length} bytes by ${enc.backend}`);
        fs.unlinkSync(p);

        // The viewport: each frame's readback held until the next is added
        // and read back as NV12, converted on the GPU. Every frame reaches
        // the file, the last one at finish(), and an addFrameRGBA between
        // two keeps its place after the held one.
        document.body.style.margin = '0';
        document.body.innerHTML = '<div style="width:50%;height:100%;background:#3c8ad2"></div>';
        const vw = innerWidth * devicePixelRatio, vh = innerHeight * devicePixelRatio;
        const pv = tmp('av1_viewport');
        const ev = new VideoEncoder({ path: pv, width: vw, height: vh, fps: FPS, codec: 'av1', bitrateKbps: 4000 });
        const solid = new Uint8Array(vw * vh * 4).fill(200);
        for (let f = 0; f < 20; ++f) {
            advanceTime(33);
            if (f === 10) ev.addFrameRGBA(solid);
            ev.addViewportFrame();
        }
        assert(ev.finish() !== false, 'av1 viewport finish ok: ' + ev.lastError);
        assert(ev.framesWritten === 21, `av1 viewport wrote ${ev.framesWritten} of 21 frames`);
        assert(has(fs.readFileSync(pv), 'V_AV1') >= 0, 'av1 viewport file has a V_AV1 track');
        // What the frames hold, where ffmpeg is on PATH to decode them: the
        // last frame is the page (the blue half, then the rest), not a
        // misread of the NV12 readback.
        const rgb = pv + '.rgb';
        // radeonsi VA-API AV1 pads 1080 lines to 1082 in coded frame_height (keeping 1080 in render_size);
        // crop to the configured viewport size just as a player does.
        const r = require('child_process').spawnSync('ffmpeg',
            ['-v', 'error', '-y', '-i', pv, '-vf', `reverse,crop=${vw}:${vh}:0:0`, '-frames:v', '1', '-f', 'rawvideo', '-pix_fmt', 'rgb24', rgb],
            { encoding: 'utf-8', timeout: 60000 });
        if (r.status === 0 && fs.existsSync(rgb)) {
            const px = fs.readFileSync(rgb);
            assert(px.length === vw * vh * 3, `a decoded frame is ${vw}x${vh} (${px.length} bytes)`);
            const at = (x, y) => Array.from(px.subarray((y * vw + x) * 3, (y * vw + x) * 3 + 3));
            const blue = at(vw >> 2, vh >> 1), rest = at((vw * 3) >> 2, vh >> 1);
            const near = (a, b) => a.every((v, i) => Math.abs(v - b[i]) <= 12);
            assert(near(blue, [0x3c, 0x8a, 0xd2]), 'the blue half decodes blue: ' + blue);
            assert(!near(rest, [0x3c, 0x8a, 0xd2]) && near(at((vw * 3) >> 2, vh >> 2), rest),
                   'the other half is one other colour: ' + rest);
            fs.unlinkSync(rgb);
        } else {
            console.log('test_encoder_av1: no ffmpeg on PATH, the viewport frames are not decoded');
        }
        fs.unlinkSync(pv);
    }
}
