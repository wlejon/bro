// What a texture made of an ImageBitmap holds: the bitmap's own
// premultiplyAlpha and imageOrientation decide, the UNPACK parameters do not.

const gl = document.createElement('canvas').getContext('webgl2');
if (!gl) {
    missingGpuContext('webgl2');
} else {
    // One column: red above green, both half transparent.
    const source = new ImageData(new Uint8ClampedArray([200, 0, 0, 128, 0, 200, 0, 128]), 1, 2);
    const RED = [200, 0, 0, 128], GREEN = [0, 200, 0, 128];
    const RED_TIMES_ALPHA = [100, 0, 0, 128], GREEN_TIMES_ALPHA = [0, 100, 0, 128];

    const texture = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_2D, texture);
    gl.bindFramebuffer(gl.FRAMEBUFFER, gl.createFramebuffer());

    // The texture's two texels, first row first, by either upload call.
    const texels = (picture, sub) => {
        if (sub) {
            gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 1, 2, 0, gl.RGBA, gl.UNSIGNED_BYTE, null);
            gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, gl.RGBA, gl.UNSIGNED_BYTE, picture);
        } else {
            gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, picture);
        }
        gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, texture, 0);
        const out = new Uint8Array(8);
        gl.readPixels(0, 0, 1, 2, gl.RGBA, gl.UNSIGNED_BYTE, out);
        assert(gl.getError() === gl.NO_ERROR, 'no error from the upload');
        return out;
    };
    const holds = (picture, first, second, what) => {
        for (const sub of [false, true]) {
            const got = [...texels(picture, sub)], want = [...first, ...second];
            assert(got.every((v, i) => Math.abs(v - want[i]) <= 1),
                   `${what}${sub ? ', texSubImage2D' : ''}: ${got}, not ${want}`);
        }
    };

    const multiplied = await createImageBitmap(source);
    const asked = await createImageBitmap(source, { premultiplyAlpha: 'premultiply' });
    const straight = await createImageBitmap(source, { premultiplyAlpha: 'none' });
    const flipped = await createImageBitmap(source, { premultiplyAlpha: 'none', imageOrientation: 'flipY' });

    for (const unpack of [false, true]) {
        gl.pixelStorei(gl.UNPACK_PREMULTIPLY_ALPHA_WEBGL, unpack);
        gl.pixelStorei(gl.UNPACK_FLIP_Y_WEBGL, unpack);
        const given = `UNPACK parameters ${unpack}`;
        holds(multiplied, RED_TIMES_ALPHA, GREEN_TIMES_ALPHA, `a bitmap as it comes, ${given}`);
        holds(asked, RED_TIMES_ALPHA, GREEN_TIMES_ALPHA, `'premultiply', ${given}`);
        holds(straight, RED, GREEN, `'none', ${given}`);
        holds(flipped, GREEN, RED, `'none' and 'flipY', ${given}`);
        holds(structuredClone(straight), RED, GREEN, `a clone of 'none', ${given}`);
    }

    // The parameters are for the other sources.
    holds(source, GREEN_TIMES_ALPHA, RED_TIMES_ALPHA, 'ImageData, UNPACK parameters true');

    console.log('OK');
}
