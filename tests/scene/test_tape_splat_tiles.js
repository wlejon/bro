// DiffTape.splatRender gives each tile of the image the splats that reach it,
// in tiles that grow when the lists would be too long. Neither the picture nor
// the gradient may depend on the tiles: clear splats added until the tiles
// grow change nothing.

if (!bro?.tensor?.createTape) {
    console.log('SKIP: bro.tensor.createTape unavailable');
} else if (bro.tensor.init(), String(bro.tensor.defaultDevice()).toLowerCase() === 'cpu') {
    skipTest('5500 splats as wide as a 2048 image take a GPU: over 5 minutes on a 4-core CPU');
} else {
    const SIZE = 2048, SEEN = 3000, CLEAR = 4000;

    let seed = 7;
    const rnd = () => { seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0; return seed / 4294967296; };
    // The first 1500 small, the rest as wide as the image: 5500 of those in
    // its 16384 tiles of 16 pixels are more than the 2^26 the lists may hold.
    const rows = new Float32Array((SEEN + CLEAR) * 16);
    for (let i = 0; i < SEEN + CLEAR; i++) {
        const s = i < SEEN / 2 ? 0.02 : 2;
        rows.set([rnd() * 3 - 1.5, rnd() * 3 - 1.5, rnd() * 2 - 1, i < SEEN ? 0.05 + 0.5 * rnd() : 0,
            s, s * (0.5 + rnd()), s, 0, rnd() - 0.5, rnd() - 0.5, rnd() - 0.5, 1, rnd(), rnd(), rnd(), 0], i * 16);
    }
    const target = bro.tensor.createTensor(SIZE * SIZE, 4);
    target.upload(new Float32Array(SIZE * SIZE * 4).fill(0.4));

    const run = (count) => {
        const splats = bro.tensor.createTensor(count, 16);
        splats.upload(rows.subarray(0, count * 16));
        const tape = bro.tensor.createTape();
        tape.param(splats);
        tape.begin();
        const image = tape.splatRender(splats, { position: [0, 0, 4], target: [0, 0, 0], fov: 45 }, SIZE, SIZE);
        tape.mseLoss(image, target);
        tape.backward();
        return { image: new Float32Array(image.download()), grad: new Float32Array(tape.gradOf(splats).download()) };
    };
    const a = run(SEEN), b = run(SEEN + CLEAR);

    let differ = 0, lit = 0;
    for (let i = 0; i < a.image.length; i++) {
        if (a.image[i] !== b.image[i]) differ++;
        if (a.image[i] > 0.1) lit++;
    }
    assert(lit > SIZE * SIZE, 'the splats are in the picture');
    assert(differ === 0, 'the picture is the same in larger tiles, got ' + differ + ' values that differ');

    let off = 0, size = 0;
    for (let i = 0; i < SEEN * 16; i++) {
        off += Math.abs(a.grad[i] - b.grad[i]);
        size += Math.abs(a.grad[i]);
    }
    assert(size > 0 && off < size * 1e-3, 'and so is the gradient, off by ' + off + ' of ' + size);
    console.log('PASS: splatRender is the same whatever its tiles');
}
