// A WebGL canvas as the source of a texture, an ImageBitmap, a VideoFrame and
// toDataURL. Its drawing buffer's colours are multiplied by its alpha: a
// texture has them divided out unless UNPACK_PREMULTIPLY_ALPHA_WEBGL, and so
// does everything else that keeps colour and alpha apart.
flush();
const near = (p, q, by = 2) => p.length === q.length && p.every((v, i) => Math.abs(v - q[i]) <= by);
const main = async () => {
    const context = (type) => {
        const canvas = document.createElement('canvas');
        canvas.width = 4;
        canvas.height = 2;
        document.body.appendChild(canvas);
        const gl = canvas.getContext(type, { preserveDrawingBuffer: true });
        assert(gl, type);
        return { canvas, gl };
    };
    // The left half is half a red, the top right a whole green, the lower right nothing.
    const draw = ({ gl }) => {
        gl.clearColor(0, 0, 0, 0);
        gl.clear(gl.COLOR_BUFFER_BIT);
        gl.enable(gl.SCISSOR_TEST);
        gl.scissor(0, 0, 2, 2);
        gl.clearColor(0.5, 0, 0, 0.5);
        gl.clear(gl.COLOR_BUFFER_BIT);
        gl.scissor(2, 1, 2, 1);
        gl.clearColor(0, 1, 0, 1);
        gl.clear(gl.COLOR_BUFFER_BIT);
        gl.disable(gl.SCISSOR_TEST);
    };
    // The texel of `source`'s texture at a corner, the first row first.
    const texture = (gl, source, sub) => {
        const tex = gl.createTexture();
        gl.bindTexture(gl.TEXTURE_2D, tex);
        if (sub) {
            gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 4, 2, 0, gl.RGBA, gl.UNSIGNED_BYTE, null);
            gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, gl.RGBA, gl.UNSIGNED_BYTE, source);
        } else gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, source);
        const fb = gl.createFramebuffer();
        gl.bindFramebuffer(gl.FRAMEBUFFER, fb);
        gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, tex, 0);
        const px = new Uint8Array(4 * 2 * 4);
        gl.readPixels(0, 0, 4, 2, gl.RGBA, gl.UNSIGNED_BYTE, px);
        gl.bindFramebuffer(gl.FRAMEBUFFER, null);
        gl.deleteFramebuffer(fb);
        gl.deleteTexture(tex);
        assert(gl.getError() === gl.NO_ERROR, 'no error');
        return (x, y) => Array.from(px.subarray((y * 4 + x) * 4, (y * 4 + x) * 4 + 4));
    };
    const drawn = {};
    for (const type of ['webgl', 'webgl2']) draw(drawn[type] = context(type));
    const other = context('webgl2');
    for (const [name, to, from] of [['of a webgl canvas', other, drawn.webgl], ['of a webgl2 canvas', other, drawn.webgl2],
                                    ['of its own canvas', drawn.webgl, drawn.webgl]])
        for (const sub of [false, true]) {
            const gl = to.gl;
            const what = `${name}${sub ? ', a part' : ''}`;
            let at = texture(gl, from.canvas, sub);
            assert(near(at(0, 0), [255, 0, 0, 128]), `${what}: the red, divided: ${at(0, 0)}`);
            assert(near(at(3, 0), [0, 255, 0, 255]) && near(at(3, 1), [0, 0, 0, 0]), `${what}: the top row first: ${at(3, 0)}, ${at(3, 1)}`);
            gl.pixelStorei(gl.UNPACK_PREMULTIPLY_ALPHA_WEBGL, true);
            gl.pixelStorei(gl.UNPACK_FLIP_Y_WEBGL, true);
            at = texture(gl, from.canvas, sub);
            gl.pixelStorei(gl.UNPACK_PREMULTIPLY_ALPHA_WEBGL, false);
            gl.pixelStorei(gl.UNPACK_FLIP_Y_WEBGL, false);
            assert(near(at(0, 0), [128, 0, 0, 128]), `${what}: the red as it was drawn: ${at(0, 0)}`);
            assert(near(at(3, 1), [0, 255, 0, 255]) && near(at(3, 0), [0, 0, 0, 0]), `${what}: turned over`);
        }

    // --- What else keeps colour and alpha apart ---
    const canvas = drawn.webgl.canvas;
    const pixels = (source) => {
        const c = document.createElement('canvas');
        c.width = 4;
        c.height = 2;
        const g = c.getContext('2d');
        g.drawImage(source, 0, 0);
        return Array.from(g.getImageData(0, 0, 1, 1).data);
    };
    const bitmap = await createImageBitmap(canvas);
    assert(near(pixels(bitmap), [255, 0, 0, 128]), 'an ImageBitmap of it: ' + pixels(bitmap));
    const at = texture(other.gl, bitmap, false);
    assert(near(at(0, 0), [128, 0, 0, 128]) || near(at(0, 0), [255, 0, 0, 128]), 'a texture of that: ' + at(0, 0));
    const frame = new VideoFrame(canvas, { timestamp: 0 });
    assert(near(pixels(frame), [255, 0, 0, 128]), 'a VideoFrame of it: ' + pixels(frame));
    frame.close();
    const image = new Image();
    await new Promise((done, failed) => { image.onload = done; image.onerror = failed; image.src = canvas.toDataURL(); });
    assert(near(pixels(image), [255, 0, 0, 128]), 'its PNG: ' + pixels(image));
    assert(near(pixels(canvas), [255, 0, 0, 128]), 'drawImage of it: ' + pixels(canvas));
};
let outcome = null;
main().then(() => { outcome = 'done'; }, (e) => { outcome = e && e.stack || String(e); });
assert(waitUntil(() => outcome !== null), 'it ends');
assert(outcome === 'done', 'webgl canvas source: ' + outcome);
console.log('OK');
