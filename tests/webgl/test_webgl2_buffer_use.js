// Who may use a buffer: one deleted lives while a vertex array or a transform
// feedback object that is not bound names it, one a transform feedback object
// captures to is used by nothing else, and a part of a view must be there.
flush();
const canvas = document.createElement('canvas');
canvas.width = canvas.height = 2;
document.body.appendChild(canvas);
const gl = canvas.getContext('webgl2');
assert(gl, 'webgl2');
const error = (name, what) => {
    const got = gl.getError();
    assert(got === gl[name], `${what}: ${name}, not 0x${got.toString(16)}`);
};
const program = (vs, fs, varyings) => {
    const p = gl.createProgram();
    for (const [type, text] of [[gl.VERTEX_SHADER, vs], [gl.FRAGMENT_SHADER, fs]]) {
        const s = gl.createShader(type);
        gl.shaderSource(s, `#version 300 es\nprecision mediump float;\n${text}`);
        gl.compileShader(s);
        gl.attachShader(p, s);
    }
    if (varyings) gl.transformFeedbackVaryings(p, varyings, gl.SEPARATE_ATTRIBS);
    gl.linkProgram(p);
    assert(gl.getProgramParameter(p, gl.LINK_STATUS), gl.getProgramInfoLog(p));
    return p;
};
const buffer = (data, target = gl.ARRAY_BUFFER) => {
    const b = gl.createBuffer();
    gl.bindBuffer(target, b);
    gl.bufferData(target, data, gl.STATIC_DRAW);
    return b;
};

// --- Deleted, and named by a vertex array ---
{
    const p = program('layout(location = 0) in vec2 at; layout(location = 1) in vec4 c; out vec4 v; void main() { v = c; gl_Position = vec4(at, 0.0, 1.0); }',
                      'in vec4 v; out vec4 o; void main() { o = v; }');
    gl.useProgram(p);
    const make = (rgba) => {
        const vao = gl.createVertexArray();
        gl.bindVertexArray(vao);
        const at = buffer(new Float32Array([-1, -1, 3, -1, -1, 3]));
        gl.enableVertexAttribArray(0);
        gl.vertexAttribPointer(0, 2, gl.FLOAT, false, 0, 0);
        const colors = buffer(new Uint8Array([...rgba, ...rgba, ...rgba]));
        gl.enableVertexAttribArray(1);
        gl.vertexAttribPointer(1, 4, gl.UNSIGNED_BYTE, true, 0, 0);
        const indices = buffer(new Uint8Array([0, 1, 2]), gl.ELEMENT_ARRAY_BUFFER);
        return { vao, buffers: [at, colors, indices] };
    };
    const red = make([255, 0, 0, 255]);
    const blue = make([0, 0, 255, 255]);
    gl.bindVertexArray(null);
    for (const b of red.buffers) {
        gl.deleteBuffer(b);
        assert(!gl.isBuffer(b), 'a deleted buffer is no buffer');
    }
    gl.bindBuffer(gl.ARRAY_BUFFER, red.buffers[1]);
    error('INVALID_OPERATION', 'a deleted buffer is not bound again');
    const shown = () => {
        gl.clearColor(0, 0, 0, 0);
        gl.clear(gl.COLOR_BUFFER_BIT);
        gl.drawElements(gl.TRIANGLES, 3, gl.UNSIGNED_BYTE, 0);
        const px = new Uint8Array(4);
        gl.readPixels(0, 0, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, px);
        return px.join();
    };
    gl.bindVertexArray(red.vao);
    assert(gl.getVertexAttrib(1, gl.VERTEX_ATTRIB_ARRAY_BUFFER_BINDING) === red.buffers[1], 'the array still names it');
    assert(shown() === '255,0,0,255', `and draws with it: ${shown()}`);
    gl.bindVertexArray(blue.vao);
    gl.deleteBuffer(blue.buffers[1]);
    assert(gl.getVertexAttrib(1, gl.VERTEX_ATTRIB_ARRAY_BUFFER_BINDING) === null, 'the bound array lets go');
    gl.deleteVertexArray(red.vao);
    gl.deleteVertexArray(blue.vao);
    error('NO_ERROR', 'vertex arrays');
}

// --- Captured to, and bound elsewhere ---
{
    const p = program('layout(location = 0) in float a; layout(std140) uniform U { float f; }; out float r; void main() { r = a * 2.0 + f; gl_Position = vec4(0.0); gl_PointSize = 1.0; }',
                      'out vec4 o; void main() { o = vec4(1.0); }', ['r']);
    gl.useProgram(p);
    const source = buffer(new Float32Array([1, 2]));
    const into = buffer(8);
    const uniforms = buffer(new Float32Array([1, 0, 0, 0]));
    gl.bindBuffer(gl.ARRAY_BUFFER, null);
    gl.bindBufferBase(gl.UNIFORM_BUFFER, 0, uniforms);
    const array = (b) => {
        const vao = gl.createVertexArray();
        gl.bindVertexArray(vao);
        gl.bindBuffer(gl.ARRAY_BUFFER, b);
        gl.enableVertexAttribArray(0);
        gl.vertexAttribPointer(0, 1, gl.FLOAT, false, 0, 0);
        gl.bindBuffer(gl.ARRAY_BUFFER, null);
        return vao;
    };
    const good = array(source), bad = array(into);
    const tf = gl.createTransformFeedback();
    gl.bindTransformFeedback(gl.TRANSFORM_FEEDBACK, tf);
    gl.bindBufferBase(gl.TRANSFORM_FEEDBACK_BUFFER, 0, into);
    const draw = (vao, capture) => {
        gl.bindVertexArray(vao);
        if (capture) gl.beginTransformFeedback(gl.POINTS);
        gl.drawArrays(gl.POINTS, 0, 2);
        if (capture) gl.endTransformFeedback();
    };
    draw(good, true);
    error('NO_ERROR', 'captured');
    draw(bad, false);
    error('INVALID_OPERATION', 'a vertex array reads the captured buffer');
    draw(bad, true);
    error('INVALID_OPERATION', 'and while it is captured to');
    gl.bindVertexArray(good);
    gl.bindBuffer(gl.COPY_READ_BUFFER, into);
    draw(good, true);
    error('INVALID_OPERATION', 'bound where the draw does not read it');
    draw(good, false);
    error('NO_ERROR', 'which matters while capturing only');
    gl.bufferData(gl.COPY_READ_BUFFER, 8, gl.STATIC_DRAW);
    error('INVALID_OPERATION', 'bufferData of a buffer bound twice');
    gl.getBufferSubData(gl.COPY_READ_BUFFER, 0, new Float32Array(2));
    error('INVALID_OPERATION', 'getBufferSubData of it');
    gl.bindTransformFeedback(gl.TRANSFORM_FEEDBACK, null);
    const got = new Float32Array(2);
    gl.getBufferSubData(gl.COPY_READ_BUFFER, 0, got);
    error('NO_ERROR', 'the object is not bound now');
    assert(got.join() === '3,5', `what was captured: ${got}`);

    // An object that is not bound keeps its buffer.
    gl.deleteBuffer(into);
    gl.bindVertexArray(good);
    gl.bindTransformFeedback(gl.TRANSFORM_FEEDBACK, tf);
    assert(gl.getIndexedParameter(gl.TRANSFORM_FEEDBACK_BUFFER_BINDING, 0) === into, 'the object still names it');
    draw(good, true);
    error('NO_ERROR', 'and captures to it');
    gl.bindTransformFeedback(gl.TRANSFORM_FEEDBACK, null);
    gl.deleteTransformFeedback(tf);
}

// --- Parts of views ---
{
    gl.bindVertexArray(null);
    const b = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, b);
    const view = new Uint16Array([1, 2, 3, 4]);
    for (const [offset, length] of [[5], [0, 5], [3, 2]]) {
        gl.bufferData(gl.ARRAY_BUFFER, view, gl.STATIC_DRAW, offset, length);
        error('INVALID_VALUE', `bufferData from ${offset}, ${length} of 4`);
    }
    gl.bufferData(gl.ARRAY_BUFFER, view, gl.STATIC_DRAW, 1, 0);
    assert(gl.getBufferParameter(gl.ARRAY_BUFFER, gl.BUFFER_SIZE) === 6, 'a length of 0 is the rest');
    gl.bufferData(gl.ARRAY_BUFFER, 8, gl.STATIC_DRAW);
    gl.bufferSubData(gl.ARRAY_BUFFER, 0, view, 3, 2);
    error('INVALID_VALUE', 'bufferSubData past the end of the view');
    gl.bufferSubData(gl.ARRAY_BUFFER, 2, new DataView(view.buffer, 4, 4), 0, 2);
    const got = new Uint16Array(5);
    gl.getBufferSubData(gl.ARRAY_BUFFER, 0, got, 4, 2);
    error('INVALID_VALUE', 'getBufferSubData past the end of the view');
    gl.getBufferSubData(gl.ARRAY_BUFFER, 0, got, 1, 4);
    assert(got.join() === '0,0,3,0,0', `bytes of a DataView, to a part of a view: ${got}`);
    for (const no of [null, undefined, 42, '5.5', [4], {}]) {
        let threw = false;
        try { gl.bufferSubData(gl.ARRAY_BUFFER, 0, no); } catch (e) { threw = e instanceof TypeError; }
        assert(threw, `bufferSubData of ${String(no)} is a TypeError`);
    }
    error('NO_ERROR', 'parts of views');
}
console.log('PASS');
