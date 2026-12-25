// What a buffer's first bind makes it, what deleting one unbinds, and the
// vertex arrays a draw refuses.

const canvas = document.createElement('canvas');
canvas.width = canvas.height = 4;
const gl = canvas.getContext('webgl');
if (!gl) {
    missingGpuContext('webgl');
} else {
    const refused = (gl, error, what) => {
        const got = gl.getError();
        assert(got === error, `${what}: error ${got}, not ${error}`);
    };

    // --- indices, or anything else ---
    const data = gl.createBuffer(), indices = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, data);
    gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, indices);
    refused(gl, gl.NO_ERROR, 'a buffer of each kind');
    gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, data);
    refused(gl, gl.INVALID_OPERATION, 'vertex data bound as indices');
    gl.bindBuffer(gl.ARRAY_BUFFER, indices);
    refused(gl, gl.INVALID_OPERATION, 'indices bound as vertex data');
    assert(gl.getParameter(gl.ARRAY_BUFFER_BINDING) === data, 'the binding is as it was');

    const gl2 = document.createElement('canvas').getContext('webgl2');
    const [x, y, free] = [gl2.createBuffer(), gl2.createBuffer(), gl2.createBuffer()];
    gl2.bindBuffer(gl2.COPY_READ_BUFFER, x);
    gl2.bindBuffer(gl2.ELEMENT_ARRAY_BUFFER, x);
    refused(gl2, gl2.NO_ERROR, 'a copy target decides nothing');
    gl2.bufferData(gl2.COPY_READ_BUFFER, 8, gl2.STATIC_DRAW);
    gl2.bindBuffer(gl2.UNIFORM_BUFFER, y);
    gl2.bufferData(gl2.UNIFORM_BUFFER, 8, gl2.STATIC_DRAW);
    gl2.bindBufferBase(gl2.UNIFORM_BUFFER, 0, x);
    refused(gl2, gl2.INVALID_OPERATION, 'indices bound as a uniform buffer');
    gl2.copyBufferSubData(gl2.COPY_READ_BUFFER, gl2.UNIFORM_BUFFER, 0, 0, 8);
    refused(gl2, gl2.INVALID_OPERATION, 'indices copied to a uniform buffer');
    gl2.bindBuffer(gl2.COPY_WRITE_BUFFER, free);
    gl2.bufferData(gl2.COPY_WRITE_BUFFER, 8, gl2.STATIC_DRAW);
    gl2.copyBufferSubData(gl2.COPY_READ_BUFFER, gl2.COPY_WRITE_BUFFER, 0, 0, 8);
    refused(gl2, gl2.NO_ERROR, 'indices copied to a buffer of no kind yet');
    gl2.bindBuffer(gl2.ARRAY_BUFFER, free);
    refused(gl2, gl2.INVALID_OPERATION, 'which makes it one of indices');

    // --- arrays ---
    const p = gl.createProgram();
    for (const [type, source] of [[gl.VERTEX_SHADER, 'attribute vec4 at; void main() { gl_Position = at; }'],
                                  [gl.FRAGMENT_SHADER, 'void main() { gl_FragColor = vec4(0, 1, 0, 1); }']]) {
        const s = gl.createShader(type);
        gl.shaderSource(s, source);
        gl.compileShader(s);
        gl.attachShader(p, s);
    }
    gl.bindAttribLocation(p, 0, 'at');
    gl.linkProgram(p);
    gl.useProgram(p);
    const pixel = () => {
        const px = new Uint8Array(4);
        gl.readPixels(1, 1, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, px);
        return Array.from(px).join();
    };
    gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([-1, -1, 1, -1, -1, 1, 1, 1]), gl.STATIC_DRAW);
    gl.enableVertexAttribArray(0);
    gl.vertexAttribPointer(0, 2, gl.FLOAT, false, 0, 0);
    for (const type of [0x1404, 0x1405, 0x140B, 0x8368]) {
        gl.vertexAttribPointer(0, 4, type, false, 0, 0);
        refused(gl, gl.INVALID_ENUM, `WebGL 1 has no vertex arrays of 0x${type.toString(16)}`);
    }

    // Deleted while bound, then another made and bound in its place.
    gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, new Uint8Array([0, 1, 2, 3]), gl.STATIC_DRAW);
    gl.deleteBuffer(indices);
    assert(gl.getParameter(gl.ELEMENT_ARRAY_BUFFER_BINDING) === null, 'a deleted index buffer is unbound');
    gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, gl.createBuffer());
    gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, new Uint8Array([0, 1, 2, 3]), gl.STATIC_DRAW);
    gl.drawElements(gl.TRIANGLE_STRIP, 4, gl.UNSIGNED_BYTE, 0);
    refused(gl, gl.NO_ERROR, 'a draw by the new indices');
    assert(pixel() === '0,255,0,255', 'and it is drawn: ' + pixel());

    gl.clear(gl.COLOR_BUFFER_BIT);
    gl.enableVertexAttribArray(3);
    for (const draw of [() => gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4), () => gl.drawElements(gl.TRIANGLE_STRIP, 4, gl.UNSIGNED_BYTE, 0)]) {
        draw();
        refused(gl, gl.INVALID_OPERATION, 'an enabled array without a buffer, though the program does not read it');
    }
    assert(pixel() === '0,0,0,0', 'nothing is drawn: ' + pixel());
    gl.disableVertexAttribArray(3);
    gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4);
    refused(gl, gl.NO_ERROR, 'disabled, it does not matter');

    gl.deleteBuffer(data);
    assert(gl.getVertexAttrib(0, gl.VERTEX_ATTRIB_ARRAY_BUFFER_BINDING) === null, 'the array lets go of a deleted buffer');
    gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4);
    refused(gl, gl.INVALID_OPERATION, 'and then has none');

    gl.vertexAttrib3fv(1, [1, 2]);
    refused(gl, gl.INVALID_VALUE, 'two values for vertexAttrib3fv');

    console.log('test_webgl_buffer_kinds: OK');
}
