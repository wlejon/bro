// A VP9 film's colours: written by the BT.709 matrix and said to be, at every
// size. The file says so in its Colour element (matrix, transfer, primaries 1),
// and what is read back is what was put in, small and large.

const os = require('os');
const path = require('path');
const fs = require('fs');

const COLOURS = [[200, 40, 40], [40, 180, 60], [50, 70, 210], [186, 140, 90], [128, 128, 128]];

for (const [W, H] of [[64, 48], [1280, 720]]) {
    const src = path.join(os.tmpdir(), `bro_colour_${W}_${Date.now()}.webm`);
    const enc = new VideoEncoder({ path: src, width: W, height: H, fps: 10, quality: 'realtime', bitrateKbps: 8000, keyframeIntervalSec: 1 });
    const px = new Uint8Array(W * H * 4);
    for (const [r, g, b] of COLOURS) {
        for (let i = 0; i < W * H; ++i) { px[i * 4] = r; px[i * 4 + 1] = g; px[i * 4 + 2] = b; px[i * 4 + 3] = 255; }
        enc.addFrameRGBA(px);
    }
    enc.finish();

    // MatrixCoefficients 0x55B1, TransferCharacteristics 0x55BA, Primaries 0x55BB: one byte each, 1.
    const bytes = fs.readFileSync(src);
    const says = (id) => {
        for (let i = 0; i < Math.min(bytes.length, 4096) - 4; i++)
            if (bytes[i] === 0x55 && bytes[i + 1] === id && bytes[i + 2] === 0x81) return bytes[i + 3];
        return -1;
    };
    for (const id of [0xB1, 0xBA, 0xBB]) assert(says(id) === 1, `${W}x${H}: element 0x55${id.toString(16)} says ${says(id)}, not 1 (BT.709)`);

    const clip = bro.media.openVideo(src);
    COLOURS.forEach((want, k) => {
        const f = clip.frameAt(k / 10 + 0.04), at = 4 * ((H >> 1) * W + (W >> 1));
        const got = [f.data[at], f.data[at + 1], f.data[at + 2]];
        assert(want.every((v, c) => Math.abs(v - got[c]) <= 6), `${W}x${H}: ${want} is read back as ${got}`);
    });
}
console.log('PASS');
