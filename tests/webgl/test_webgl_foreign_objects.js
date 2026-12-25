// An object of one context is none of another's: every call given one is
// INVALID_OPERATION and does nothing, but the is* ones, which answer false.
// Also what getExtension and the calls that take a name make of odd ones.
flush();
try {
    const make = () => {
        const canvas = document.createElement('canvas');
        canvas.width = canvas.height = 4;
        document.body.appendChild(canvas);
        const gl = canvas.getContext('webgl');
        assert(gl, 'webgl context');
        const shader = (type, src) => {
            const s = gl.createShader(type);
            gl.shaderSource(s, src);
            gl.compileShader(s);
            return s;
        };
        const vs = shader(gl.VERTEX_SHADER, 'attribute vec4 p; void main() { gl_Position = p; }');
        const fs = shader(gl.FRAGMENT_SHADER, 'precision mediump float; uniform vec4 c; void main() { gl_FragColor = c; }');
        const program = gl.createProgram();
        gl.attachShader(program, vs);
        gl.attachShader(program, fs);
        gl.linkProgram(program);
        assert(gl.getProgramParameter(program, gl.LINK_STATUS), 'linked');
        gl.useProgram(program);
        const texture = gl.createTexture(), buffer = gl.createBuffer(), framebuffer = gl.createFramebuffer();
        gl.bindTexture(gl.TEXTURE_2D, texture);
        gl.bindBuffer(gl.ARRAY_BUFFER, buffer);
        gl.bindFramebuffer(gl.FRAMEBUFFER, framebuffer);
        return { canvas, gl, vs, fs, program, texture, buffer, framebuffer, at: gl.getUniformLocation(program, 'c') };
    };
    const a = make(), b = make();
    const gl = a.gl;
    assert(gl.getError() === gl.NO_ERROR && b.gl.getError() === gl.NO_ERROR, 'made without an error');

    const refused = {
        bindTexture: () => gl.bindTexture(gl.TEXTURE_2D, b.texture),
        bindBuffer: () => gl.bindBuffer(gl.ARRAY_BUFFER, b.buffer),
        bindFramebuffer: () => gl.bindFramebuffer(gl.FRAMEBUFFER, b.framebuffer),
        framebufferTexture2D: () => gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, b.texture, 0),
        deleteTexture: () => gl.deleteTexture(b.texture),
        deleteBuffer: () => gl.deleteBuffer(b.buffer),
        deleteProgram: () => gl.deleteProgram(b.program),
        deleteShader: () => gl.deleteShader(b.vs),
        compileShader: () => gl.compileShader(b.vs),
        shaderSource: () => gl.shaderSource(b.vs, 'x'),
        attachShader: () => gl.attachShader(a.program, b.vs),
        detachShader: () => gl.detachShader(b.program, b.vs),
        linkProgram: () => gl.linkProgram(b.program),
        useProgram: () => gl.useProgram(b.program),
        bindAttribLocation: () => gl.bindAttribLocation(b.program, 0, 'p'),
        getProgramParameter: () => gl.getProgramParameter(b.program, gl.LINK_STATUS),
        getShaderParameter: () => gl.getShaderParameter(b.vs, gl.COMPILE_STATUS),
        getUniformLocation: () => gl.getUniformLocation(b.program, 'c'),
        getUniform: () => gl.getUniform(a.program, b.at),
        uniform4f: () => gl.uniform4f(b.at, 1, 1, 1, 1),
    };
    for (const [name, call] of Object.entries(refused)) {
        call();
        const e = gl.getError();
        assert(e === gl.INVALID_OPERATION, `${name} of another context's object: 0x${e.toString(16)}`);
    }
    assert(gl.getAttribLocation(b.program, 'p') === -1 && gl.getError() === gl.INVALID_OPERATION, 'getAttribLocation: -1');
    assert(!gl.isTexture(b.texture) && !gl.isBuffer(b.buffer) && !gl.isProgram(b.program) && !gl.isShader(b.vs), 'is*: false');
    assert(gl.getError() === gl.NO_ERROR, 'and no error');
    assert(gl.getParameter(gl.TEXTURE_BINDING_2D) === a.texture && gl.getParameter(gl.ARRAY_BUFFER_BINDING) === a.buffer
        && gl.getParameter(gl.CURRENT_PROGRAM) === a.program, 'what was bound still is');
    assert(b.gl.isTexture(b.texture) && b.gl.isProgram(b.program) && b.gl.getShaderSource(b.vs).includes('gl_Position'),
        'and the other context has all of its own');
    assert(b.gl.getError() === gl.NO_ERROR, 'with no error of its own');

    // --- Names ---
    const lose = gl.getExtension('WEBGL_lose_context');
    assert(lose && gl.getExtension('webgl_LOSE_context') === lose, 'an extension is found however it is cased, the same object');
    for (const bad of ['a$b', 'a@b', '"', 'é', 'x'.repeat(257)]) {
        gl.getUniformLocation(a.program, bad);
        assert(gl.getError() === gl.INVALID_VALUE, 'getUniformLocation of ' + bad.slice(0, 8));
        gl.bindAttribLocation(a.program, 0, bad);
        assert(gl.getError() === gl.INVALID_VALUE, 'bindAttribLocation of ' + bad.slice(0, 8));
    }
    gl.bufferData(gl.ARRAY_BUFFER, null, gl.STATIC_DRAW);
    assert(gl.getError() === gl.INVALID_VALUE, 'bufferData of null');
    gl.bufferData(gl.ARRAY_BUFFER, 16, 0x88E1);
    assert(gl.getError() === gl.INVALID_ENUM, 'STREAM_READ is not WebGL 1\'s');

    // --- Objects from before a loss are none of the restored context's ---
    let restored = false;
    a.canvas.addEventListener('webglcontextlost', (e) => e.preventDefault());
    a.canvas.addEventListener('webglcontextrestored', () => { restored = true; });
    lose.loseContext();
    flush();
    lose.restoreContext();
    assert(waitUntil(() => restored), 'restored');
    assert(gl.getError() === gl.NO_ERROR, 'fresh');
    gl.deleteTexture(a.texture);
    assert(gl.getError() === gl.INVALID_OPERATION, 'deleteTexture of a lost texture');
    gl.bindBuffer(gl.ARRAY_BUFFER, a.buffer);
    assert(gl.getError() === gl.INVALID_OPERATION, 'bindBuffer of a lost buffer');
    console.log('OK');
} catch (e) {
    console.error('webgl foreign objects: ' + (e && e.stack || e));
    throw e;
}
