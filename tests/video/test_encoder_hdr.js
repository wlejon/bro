// VideoEncoder `hdr`: the viewport recorded as HDR10 AV1. While the encoder
// is open the engine's output is HDR (Engine::setHdrOutput): the scene
// tonemaps to BT.2100 PQ, the compositor keeps it in RGBA16F with the UI
// carried to PQ, and each frame is read back as P010, converted on the GPU.
// The file says what it is: a 10-bit av1C, and a Colour element with the
// BT.2020 primaries and matrix, the PQ transfer and a mastering display.
// Reads other than the video one stay SDR: a scene capture during the
// recording is the SDR picture. Needs a hardware AV1 encoder.

const os = require('os');
const path = require('path');
const fs = require('fs');

const tmp = (name) => path.join(os.tmpdir(), `bro_test_${name}_${Date.now()}.webm`);
const has = (bytes, s) => {
    const t = Buffer.from(s, 'latin1');
    outer: for (let i = 0; i + t.length <= bytes.length; i++) {
        for (let j = 0; j < t.length; j++) if (bytes[i + j] !== t[j]) continue outer;
        return i;
    }
    return -1;
};

document.body.style.margin = '0';
document.body.innerHTML = '<div style="position:absolute;left:0;top:0;width:30%;height:100%;background:#3c8ad2"></div>';
const canvas = document.createElement('canvas');
canvas.setAttribute('width', '320');
canvas.setAttribute('height', '240');
canvas.style.cssText = 'position:absolute;right:0;top:0';
document.body.appendChild(canvas);
flush();

const scene = canvas.getContext('scene');
if (!scene) {
    missingGpuContext('scene');
} else {
    scene.setCamera({ fov: 60, near: 0.1, far: 100, position: [0, 1, 4], target: [0, 0, 0], up: [0, 1, 0] });
    scene.createLight({ type: 'directional', intensity: 6 });
    scene.createMesh({ mesh: Mesh.box(1, 1, 1), color: [0.9, 0.9, 0.9, 1] });
    scene.setDither(false);
    flush();
    const sdr = scene.toImageData();

    const vw = innerWidth * devicePixelRatio, vh = innerHeight * devicePixelRatio;
    const p = tmp('hdr');
    let enc = null, why = '';
    try {
        enc = new VideoEncoder({ path: p, width: vw, height: vh, fps: 30, codec: 'av1', hdr: true, bitrateKbps: 8000 });
    } catch (e) { why = String(e.message || e); }
    if (!enc) {
        assert(/hardware|HDR|P010|10-bit/.test(why), 'no HDR encoder is said why: ' + why);
        console.log('test_encoder_hdr: no hardware HDR AV1 encoder here, skipped (' + why + ')');
    } else {
        assert(enc.hdr === true, 'encoder.hdr');
        // 8-bit sRGB is not what it encodes.
        assert(enc.addFrameRGBA(new Uint8Array(vw * vh * 4)) === false, 'RGBA into an HDR encoder is refused');
        assert(/P010/.test(enc.lastError), 'the refusal names P010: ' + enc.lastError);

        for (let f = 0; f < 20; ++f) {
            advanceTime(33);
            enc.addViewportFrame();
        }
        // An SDR read during HDR output: the scene's PQ carried back to sRGB
        // matches the SDR render, a level or two apart.
        const during = scene.toImageData();
        assert(during && sdr && during.width === sdr.width && during.height === sdr.height, 'capture during HDR');
        let worst = 0;
        for (let i = 0; i < sdr.data.length; i += 4 * 97)
            for (let c = 0; c < 3; ++c) worst = Math.max(worst, Math.abs(sdr.data[i + c] - during.data[i + c]));
        assert(worst <= 6, `an SDR capture during HDR output is the SDR picture (worst ${worst} levels)`);

        assert(enc.finish() !== false, 'hdr finish ok: ' + enc.lastError);
        assert(enc.framesWritten === 20, `hdr wrote ${enc.framesWritten} of 20 frames`);
        const bytes = fs.readFileSync(p);
        assert(has(bytes, 'V_AV1') >= 0, 'a V_AV1 track');
        // av1C: 0x81, seq_profile|level, then tier|high_bitdepth|... : 10 bits.
        const cp = has(bytes, '\x63\xA2');
        assert(cp >= 0 && bytes[cp + 3] === 0x81, 'CodecPrivate is av1C');
        assert((bytes[cp + 5] & 0x40) !== 0, 'av1C says high_bitdepth (10 bits)');
        // Colour (EBML): MatrixCoefficients 9, BitsPerChannel 10,
        // TransferCharacteristics 16 (PQ), Primaries 9 (BT.2020).
        assert(has(bytes, '\x55\xB0') >= 0, 'a Colour element');
        assert(has(bytes, '\x55\xB1\x81\x09') >= 0, 'MatrixCoefficients BT.2020 NCL');
        assert(has(bytes, '\x55\xB2\x81\x0A') >= 0, 'BitsPerChannel 10');
        assert(has(bytes, '\x55\xBA\x81\x10') >= 0, 'TransferCharacteristics PQ');
        assert(has(bytes, '\x55\xBB\x81\x09') >= 0, 'Primaries BT.2020');
        assert(has(bytes, '\x55\xD0') >= 0, 'MasteringMetadata');
        console.log(`test_encoder_hdr: 20 HDR frames, ${bytes.length} bytes by ${enc.backend}`);
        fs.unlinkSync(p);

        // Finished, the output is SDR again: an SDR recording takes NV12.
        const ps = tmp('after');
        const after = new VideoEncoder({ path: ps, width: vw, height: vh, fps: 30, codec: 'av1', bitrateKbps: 4000 });
        for (let f = 0; f < 5; ++f) {
            advanceTime(33);
            after.addViewportFrame();
        }
        assert(after.finish() !== false && after.framesWritten === 5, 'an SDR recording after: ' + after.lastError);
        fs.unlinkSync(ps);
    }
}
