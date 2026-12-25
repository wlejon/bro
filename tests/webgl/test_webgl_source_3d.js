// A picture (a canvas, an ImageData, an ImageBitmap) as the source of a 3D
// texture and of a texture array: its images are under one another in it.
flush();
const main = async () => {
    const canvas = document.createElement('canvas');
    canvas.width = canvas.height = 4;
    document.body.appendChild(canvas);
    const gl = canvas.getContext('webgl2');
    assert(gl, 'webgl2');

    // Four quarters: red, green over blue, white.
    const picture = document.createElement('canvas');
    picture.width = picture.height = 4;
    const ctx = picture.getContext('2d');
    const RED = '255,0,0,255', GREEN = '0,255,0,255', BLUE = '0,0,255,255', WHITE = '255,255,255,255';
    [[RED, 0, 0], [GREEN, 2, 0], [BLUE, 0, 2], [WHITE, 2, 2]].forEach(([c, x, y]) => {
        ctx.fillStyle = `rgb(${c.split(',').slice(0, 3)})`;
        ctx.fillRect(x, y, 2, 2);
    });
    const sources = { canvas: picture, ImageData: ctx.getImageData(0, 0, 4, 4), ImageBitmap: await createImageBitmap(picture) };

    const fb = gl.createFramebuffer();
    gl.bindFramebuffer(gl.FRAMEBUFFER, fb);
    const upload = (target, source, sub, { flip = false, skip = 0, imageHeight = 0, size = 2, depth = 2 } = {}) => {
        const tex = gl.createTexture();
        gl.bindTexture(target, tex);
        gl.pixelStorei(gl.UNPACK_FLIP_Y_WEBGL, flip);
        gl.pixelStorei(gl.UNPACK_SKIP_PIXELS, skip);
        gl.pixelStorei(gl.UNPACK_IMAGE_HEIGHT, imageHeight);
        if (sub) {
            gl.texStorage3D(target, 1, gl.RGBA8, size, size, depth);
            gl.texSubImage3D(target, 0, 0, 0, 0, size, size, depth, gl.RGBA, gl.UNSIGNED_BYTE, source);
        } else gl.texImage3D(target, 0, gl.RGBA8, size, size, depth, 0, gl.RGBA, gl.UNSIGNED_BYTE, source);
        gl.pixelStorei(gl.UNPACK_FLIP_Y_WEBGL, false);
        gl.pixelStorei(gl.UNPACK_SKIP_PIXELS, 0);
        gl.pixelStorei(gl.UNPACK_IMAGE_HEIGHT, 0);
        return tex;
    };
    const layer = (tex, z) => {
        gl.framebufferTextureLayer(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, tex, 0, z);
        const px = new Uint8Array(4);
        gl.readPixels(0, 0, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, px);
        return px.join();
    };
    for (const target of [gl.TEXTURE_3D, gl.TEXTURE_2D_ARRAY])
        for (const sub of [false, true])
            for (const [name, source] of Object.entries(sources)) {
                const what = `${name}, ${target === gl.TEXTURE_3D ? '3D' : 'an array'}${sub ? ', a part' : ''}`;
                let tex = upload(target, source, sub);
                assert(layer(tex, 0) === RED && layer(tex, 1) === BLUE, `${what}: the left half: ${layer(tex, 0)}; ${layer(tex, 1)}`);
                tex = upload(target, source, sub, { skip: 2 });
                assert(layer(tex, 0) === GREEN && layer(tex, 1) === WHITE, `${what}: the right half`);
                tex = upload(target, source, sub, { size: 1, imageHeight: 2 });
                assert(layer(tex, 0) === RED && layer(tex, 1) === BLUE, `${what}: images two rows apart`);
                // Turned as one picture, so the last image is the first (a
                // bitmap was turned, or not, when it was made).
                tex = upload(target, source, sub, { flip: true });
                const first = name === 'ImageBitmap' ? RED : BLUE;
                assert(layer(tex, 0) === first, `${what}: turned: ${layer(tex, 0)}`);
                assert(gl.getError() === gl.NO_ERROR, `${what}: no error`);
                upload(target, source, sub, { depth: 3 });
                assert(gl.getError() === gl.INVALID_OPERATION, `${what}: three images are more than it has`);
            }

    // Flipped whole, then the part taken: the first row of it is the last.
    const part = (flip, rows) => {
        const tex = gl.createTexture();
        gl.bindTexture(gl.TEXTURE_2D, tex);
        gl.pixelStorei(gl.UNPACK_FLIP_Y_WEBGL, flip);
        gl.pixelStorei(gl.UNPACK_SKIP_ROWS, rows);
        gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA8, 1, 1, 0, gl.RGBA, gl.UNSIGNED_BYTE, sources.ImageData);
        gl.pixelStorei(gl.UNPACK_FLIP_Y_WEBGL, false);
        gl.pixelStorei(gl.UNPACK_SKIP_ROWS, 0);
        gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, tex, 0);
        const px = new Uint8Array(4);
        gl.readPixels(0, 0, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, px);
        return px.join();
    };
    assert(part(false, 0) === RED && part(false, 3) === BLUE, 'a row of the picture');
    assert(part(true, 0) === BLUE && part(true, 3) === RED, 'a row of the picture flipped');

    // Into integers: the colours are multiplied by the alpha first.
    {
        const half = ctx.createImageData(1, 1);
        half.data.set([200, 100, 50, 128]);
        const tex = gl.createTexture();
        gl.bindTexture(gl.TEXTURE_2D, tex);
        gl.pixelStorei(gl.UNPACK_PREMULTIPLY_ALPHA_WEBGL, true);
        gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA8UI, gl.RGBA_INTEGER, gl.UNSIGNED_BYTE, half);
        gl.pixelStorei(gl.UNPACK_PREMULTIPLY_ALPHA_WEBGL, false);
        gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, tex, 0);
        const px = new Uint32Array(4);
        gl.readPixels(0, 0, 1, 1, gl.RGBA_INTEGER, gl.UNSIGNED_INT, px);
        assert(px.join() === '100,50,25,128', `premultiplied integers: ${px}`);
    }

    // A type of few bits keeps few of the picture's.
    const ramp = ctx.createImageData(256, 1);
    for (let i = 0; i < 256; i++) ramp.data.set([i, i, i, 255], i * 4);
    for (const [format, type, reds, greens] of [[gl.RGBA, gl.UNSIGNED_SHORT_4_4_4_4, 16, 16], [gl.RGBA, gl.UNSIGNED_SHORT_5_5_5_1, 32, 32],
                                                [gl.RGB, gl.UNSIGNED_SHORT_5_6_5, 32, 64], [gl.RGBA, gl.UNSIGNED_BYTE, 256, 256]]) {
        const tex = gl.createTexture();
        gl.bindTexture(gl.TEXTURE_2D, tex);
        gl.texImage2D(gl.TEXTURE_2D, 0, format, format, type, ramp);
        gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, tex, 0);
        const px = new Uint8Array(256 * 4);
        gl.readPixels(0, 0, 256, 1, gl.RGBA, gl.UNSIGNED_BYTE, px);
        const count = (c) => new Set(px.filter((_, i) => i % 4 === c)).size;
        assert(count(0) === reds && count(1) === greens, `${type}: ${count(0)} reds, ${count(1)} greens`);
        assert(px[255 * 4] === 255 && px[3] === 255, `${type}: the whole of it is whole`);
    }

    assert(gl.getError() === gl.NO_ERROR, 'no error so far');
    gl.texStorage3D(gl.TEXTURE_2D, 1, gl.RGBA8, 4, 4, 4);
    assert(gl.getError() === gl.INVALID_ENUM, 'texStorage3D has no 2D textures');
};
main().then(() => console.log('PASS'), (e) => { assert(false, String(e && e.stack || e)); });
