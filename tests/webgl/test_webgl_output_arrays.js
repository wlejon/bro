// Arrays of fragment outputs: gl_FragData in WebGL 1 and `out vec4 c[n]` in
// WebGL 2, with an attachment for every element or for some of them.

function pixel(gl, x = 1, y = 1) {
    const px = new Uint8Array(4);
    gl.readPixels(x, y, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, px);
    return Array.from(px).join();
}

function program(gl, vs, fs) {
    const p = gl.createProgram();
    for (const [type, source] of [[gl.VERTEX_SHADER, vs], [gl.FRAGMENT_SHADER, fs]]) {
        const s = gl.createShader(type);
        gl.shaderSource(s, source);
        gl.compileShader(s);
        assert(gl.getShaderParameter(s, gl.COMPILE_STATUS), gl.getShaderInfoLog(s));
        gl.attachShader(p, s);
    }
    gl.bindAttribLocation(p, 0, 'at');
    gl.linkProgram(p);
    assert(gl.getProgramParameter(p, gl.LINK_STATUS), gl.getProgramInfoLog(p));
    gl.useProgram(p);
}

function targets(gl, n) {
    gl.bindFramebuffer(gl.FRAMEBUFFER, gl.createFramebuffer());
    return Array.from({ length: n }, (_, i) => {
        const t = gl.createTexture();
        gl.bindTexture(gl.TEXTURE_2D, t);
        gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 4, 4, 0, gl.RGBA, gl.UNSIGNED_BYTE, null);
        gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0 + i, gl.TEXTURE_2D, t, 0);
        return t;
    });
}

function quad(gl) {
    gl.bindBuffer(gl.ARRAY_BUFFER, gl.createBuffer());
    gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([-1, -1, 1, -1, -1, 1, 1, 1]), gl.STATIC_DRAW);
    gl.enableVertexAttribArray(0);
    gl.vertexAttribPointer(0, 2, gl.FLOAT, false, 0, 0);
}

function context(kind) {
    const canvas = document.createElement('canvas');
    canvas.width = canvas.height = 4;
    const gl = canvas.getContext(kind);
    if (gl) quad(gl);
    return gl;
}

// Reads texture i through a framebuffer of its own.
function texturePixel(gl, t) {
    const was = gl.getParameter(gl.FRAMEBUFFER_BINDING);
    gl.bindFramebuffer(gl.FRAMEBUFFER, gl.createFramebuffer());
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, t, 0);
    const px = pixel(gl);
    gl.bindFramebuffer(gl.FRAMEBUFFER, was);
    return px;
}

const gl = context('webgl');
if (!gl) {
    missingGpuContext('webgl');
} else {
    const vs = 'attribute vec4 at; void main() { gl_Position = at; }';
    program(gl, vs, 'precision mediump float; uniform vec4 c; void main() { gl_FragData[0] = c; }');
    gl.uniform4f(gl.getUniformLocation(gl.getParameter(gl.CURRENT_PROGRAM), 'c'), 0, 1, 0, 1);
    gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4);
    assert(gl.getError() === gl.NO_ERROR, 'gl_FragData[0] draws');
    assert(pixel(gl) === '0,255,0,255', 'gl_FragData[0]: ' + pixel(gl));

    const db = gl.getExtension('WEBGL_draw_buffers');
    const [a, b] = targets(gl, 2);
    db.drawBuffersWEBGL([db.COLOR_ATTACHMENT0_WEBGL, db.COLOR_ATTACHMENT1_WEBGL]);
    program(gl, vs, '#extension GL_EXT_draw_buffers : require\nprecision mediump float;\n' +
        'void main() { gl_FragData[0] = vec4(1, 0, 0, 1); gl_FragData[1].xw = vec2(1); gl_FragData[1].b = 1.0; }');
    gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4);
    assert(gl.getError() === gl.NO_ERROR, 'gl_FragData to two attachments');
    assert(texturePixel(gl, a) === '255,0,0,255', 'gl_FragData[0]: ' + texturePixel(gl, a));
    assert(texturePixel(gl, b) === '255,0,255,255', 'gl_FragData[1], by component: ' + texturePixel(gl, b));

    const gl2 = context('webgl2');
    const [c, d, e] = targets(gl2, 3);
    program(gl2, '#version 300 es\nin vec4 at; void main() { gl_Position = at; }',
        '#version 300 es\nprecision mediump float; layout(location = 1) out vec4 some[2]; layout(location = 0) out vec4 first;\n' +
        'void main() { first = vec4(0, 0, 1, 1); some[0] = vec4(1, 1, 0, 1); some[1] = some[0].grba * vec4(1, 0, 1, 1); }');
    gl2.drawBuffers([gl2.COLOR_ATTACHMENT0, gl2.COLOR_ATTACHMENT1, gl2.COLOR_ATTACHMENT2]);
    gl2.drawArrays(gl2.TRIANGLE_STRIP, 0, 4);
    assert(gl2.getError() === gl2.NO_ERROR, 'an output array at a location');
    const got = [c, d, e].map((t) => texturePixel(gl2, t)).join(' ');
    assert(got === '0,0,255,255 255,255,0,255 255,0,0,255', 'each element at its own location: ' + got);

    console.log('test_webgl_output_arrays: OK');
}
