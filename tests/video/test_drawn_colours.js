// The colours a <video> puts on the page: four at once, one in each quarter, at
// their own size and enlarged, on the first picture and on a later one. A canvas
// reads the same pictures by another way (the CPU's), and both are what went in.

const os = require('os');
const path = require('path');
const fs = require('fs');

const PICTURES = [
    [[200, 40, 40], [40, 180, 60], [50, 70, 210], [186, 140, 90]],
    [[128, 128, 128], [230, 220, 60], [30, 30, 34], [190, 60, 180]],
];

for (const [W, H] of [[64, 48], [1280, 720]]) {
    const src = path.join(os.tmpdir(), `bro_drawn_${W}_${Date.now()}.webm`);
    const enc = new VideoEncoder({ path: src, width: W, height: H, fps: 10, quality: 'realtime', bitrateKbps: 8000, keyframeIntervalSec: 1 });
    const px = new Uint8Array(W * H * 4);
    for (const colours of PICTURES) {
        for (let y = 0; y < H; y++) for (let x = 0; x < W; x++) {
            const c = colours[(y * 2 >= H ? 2 : 0) + (x * 2 >= W ? 1 : 0)];
            px.set(c, (y * W + x) * 4);
            px[(y * W + x) * 4 + 3] = 255;
        }
        // Each is held for half a second, so a seek into it cannot meet its neighbour.
        for (let k = 0; k < 5; k++) enc.addFrameRGBA(px);
    }
    enc.finish();

    const video = document.createElement('video');
    video.muted = true;
    video.style.cssText = 'position:absolute;left:0;top:0;display:block';
    document.body.style.margin = '0';
    document.body.appendChild(video);
    video.src = src;
    assert(waitUntil(() => video.readyState >= 2 && video.videoWidth === W), `${W}x${H}: the film opens`);

    PICTURES.forEach((colours, k) => {
        if (k) {
            video.currentTime = k * 0.5 + 0.25;
            assert(waitUntil(() => !video.seeking), `${W}x${H}: the seek ends`);
        }
        const canvas = document.createElement('canvas');
        canvas.width = W; canvas.height = H;
        const g = canvas.getContext('2d');
        g.drawImage(video, 0, 0);

        for (const [w, h] of [[W, H], [400, 300]]) {
            if (w > innerWidth || h > innerHeight) continue;
            video.style.width = w + 'px'; video.style.height = h + 'px';
            flush();
            colours.forEach((want, q) => {
                const fx = q & 1 ? 0.75 : 0.25, fy = q & 2 ? 0.75 : 0.25;
                const p = getPixel(Math.floor(fx * w), Math.floor(fy * h)), drawn = [p.r, p.g, p.b];
                const read = [...g.getImageData(Math.floor(fx * W), Math.floor(fy * H), 1, 1).data.slice(0, 3)];
                const near = (got) => want.every((v, c) => Math.abs(v - got[c]) <= 6);
                assert(near(drawn), `${W}x${H} drawn at ${w}x${h}, picture ${k}, quarter ${q}: ${want} is drawn as ${drawn}`);
                assert(near(read), `${W}x${H}, picture ${k}, quarter ${q}: ${want} is read by a canvas as ${read}`);
            });
        }
    });
    // The film lets go of its file first: Windows deletes none that is open.
    video.removeAttribute('src');
    video.load();
    video.remove();
    fs.unlinkSync(src);
}
console.log('PASS');
