// WebGL2RenderingContext & WebGLRenderingContext fast-call bindings:
//   - Cross-interface brand isolation: WebGL2 methods reject WebGL1 receivers
//     and vice versa with TypeError (both fast methods and raw methods).
//   - >= 2500-iteration Tier-2 hot loops on both WebGL2 and WebGL1 covering
//     state, buffer/VAO/texture bind, scalar uniforms, vertex attribs, and draws.
//   - Wrong-kind JsValue handle fail-soft inside/after Tier-2 compilation.
//   - Pixel readback and GL_NO_ERROR verification.

function expectTypeError(fn, what) {
    let err = null;
    try { fn(); } catch (e) { err = e; }
    assert(err instanceof TypeError, what + ' throws TypeError, got ' + err);
}

const c2 = document.createElement('canvas');
c2.width = 16;
c2.height = 16;
document.body.appendChild(c2);

const c1 = document.createElement('canvas');
c1.width = 16;
c1.height = 16;
document.body.appendChild(c1);
flush();

const gl2 = c2.getContext('webgl2');
const gl1 = c1.getContext('webgl');
if (!gl2 || !gl1) {
    missingGpuContext(!gl2 ? 'webgl2' : 'webgl');
} else {
    // --- Cross-interface brand checks (fast & raw methods, accessors) ---
    expectTypeError(() => WebGL2RenderingContext.prototype.viewport.call(gl1, 0, 0, 16, 16),
                    'WebGL2 viewport on WebGL1');
    expectTypeError(() => WebGLRenderingContext.prototype.viewport.call(gl2, 0, 0, 16, 16),
                    'WebGL1 viewport on WebGL2');
    expectTypeError(() => WebGL2RenderingContext.prototype.getParameter.call(gl1, gl2.VIEWPORT),
                    'WebGL2 getParameter on WebGL1');
    expectTypeError(() => WebGLRenderingContext.prototype.getParameter.call(gl2, gl1.VIEWPORT),
                    'WebGL1 getParameter on WebGL2');
    expectTypeError(
        () => Object.getOwnPropertyDescriptor(WebGL2RenderingContext.prototype, 'drawingBufferWidth').get.call(gl1),
        'WebGL2 drawingBufferWidth on WebGL1');
    expectTypeError(
        () => Object.getOwnPropertyDescriptor(WebGLRenderingContext.prototype, 'drawingBufferWidth').get.call(gl2),
        'WebGL1 drawingBufferWidth on WebGL2');

    function compile(gl, type, src) {
        const s = gl.createShader(type);
        gl.shaderSource(s, src);
        gl.compileShader(s);
        assert(gl.getShaderParameter(s, gl.COMPILE_STATUS), 'shader compile: ' + gl.getShaderInfoLog(s));
        return s;
    }

    // --- WebGL2 hot loop ---
    {
        const prog = gl2.createProgram();
        gl2.attachShader(prog, compile(gl2, gl2.VERTEX_SHADER,
            '#version 300 es\nin vec2 aPos;\nvoid main(){ gl_Position = vec4(aPos, 0.0, 1.0); }'));
        gl2.attachShader(prog, compile(gl2, gl2.FRAGMENT_SHADER,
            '#version 300 es\nprecision highp float;\n' +
            'uniform float uF1;\nuniform vec2 uF2;\nuniform vec3 uF3;\nuniform vec4 uF4;\n' +
            'uniform int uI;\nuniform uint uU;\nout vec4 o;\n' +
            'void main(){ o = vec4(uF1, uF2.y, uF4.z + float(uI) * 0.0 + float(uU) * 0.0 + uF3.x * 0.0, 1.0); }'));
        gl2.linkProgram(prog);
        assert(gl2.getProgramParameter(prog, gl2.LINK_STATUS), 'gl2 link: ' + gl2.getProgramInfoLog(prog));

        const vao = gl2.createVertexArray();
        const vbo = gl2.createBuffer();
        const ibo = gl2.createBuffer();
        const tex = gl2.createTexture();

        gl2.bindVertexArray(vao);
        gl2.bindBuffer(gl2.ARRAY_BUFFER, vbo);
        gl2.bufferData(gl2.ARRAY_BUFFER, new Float32Array([-1, -1, 3, -1, -1, 3]), gl2.STATIC_DRAW);
        gl2.bindBuffer(gl2.ELEMENT_ARRAY_BUFFER, ibo);
        gl2.bufferData(gl2.ELEMENT_ARRAY_BUFFER, new Uint16Array([0, 1, 2]), gl2.STATIC_DRAW);

        const posLoc = gl2.getAttribLocation(prog, 'aPos');
        const uF1 = gl2.getUniformLocation(prog, 'uF1');
        const uF2 = gl2.getUniformLocation(prog, 'uF2');
        const uF3 = gl2.getUniformLocation(prog, 'uF3');
        const uF4 = gl2.getUniformLocation(prog, 'uF4');
        const uI = gl2.getUniformLocation(prog, 'uI');
        const uU = gl2.getUniformLocation(prog, 'uU');

        function hotWebGL2(iters) {
            let dimSum = 0;
            for (let i = 0; i < iters; i++) {
                dimSum += gl2.drawingBufferWidth + gl2.drawingBufferHeight;
                gl2.viewport(0, 0, 16, 16);
                gl2.scissor(0, 0, 16, 16);
                gl2.enable(gl2.SCISSOR_TEST);
                gl2.disable(gl2.DEPTH_TEST);
                gl2.blendFunc(gl2.SRC_ALPHA, gl2.ONE_MINUS_SRC_ALPHA);
                gl2.depthMask(false);
                gl2.colorMask(true, true, true, true);
                gl2.clearColor(0, 0, 0, 1);
                gl2.clear(gl2.COLOR_BUFFER_BIT);
                gl2.useProgram(prog);
                gl2.bindVertexArray(vao);
                gl2.bindBuffer(gl2.ARRAY_BUFFER, vbo);
                gl2.bindBuffer(gl2.ELEMENT_ARRAY_BUFFER, ibo);
                gl2.enableVertexAttribArray(posLoc);
                gl2.vertexAttribPointer(posLoc, 2, gl2.FLOAT, false, 0, 0);
                gl2.activeTexture(gl2.TEXTURE0);
                gl2.bindTexture(gl2.TEXTURE_2D, tex);
                gl2.texParameteri(gl2.TEXTURE_2D, gl2.TEXTURE_MIN_FILTER, gl2.NEAREST);
                gl2.uniform1f(uF1, 1.0);
                gl2.uniform2f(uF2, 0.0, 0.5);
                gl2.uniform3f(uF3, 0.1, 0.2, 0.3);
                gl2.uniform4f(uF4, 0.0, 0.0, 0.25, 1.0);
                gl2.uniform1i(uI, i);
                gl2.uniform1ui(uU, i);
                if (i === iters - 1) {
                    gl2.drawElements(gl2.TRIANGLES, 3, gl2.UNSIGNED_SHORT, 0);
                }
            }
            return dimSum;
        }

        const ds = hotWebGL2(2500);
        assert(ds === 2500 * 32, 'gl2 drawingBuffer sum: ' + ds);

        const px = new Uint8Array(4);
        gl2.readPixels(8, 8, 1, 1, gl2.RGBA, gl2.UNSIGNED_BYTE, px);
        assert(px[0] >= 250 && Math.abs(px[1] - 128) <= 3 && Math.abs(px[2] - 64) <= 3 && px[3] === 255,
               'gl2 rendered pixel matches uniform values: ' + Array.from(px).join(','));

        // Wrong-kind handle must fail-soft (bind null / id 0) even after Tier-2 compilation
        gl2.bindTexture(gl2.TEXTURE_2D, vbo);
        assert(gl2.getParameter(gl2.TEXTURE_BINDING_2D) === null,
               'wrong-kind buffer handle fails soft in bindTexture');
        assert(gl2.getError() === gl2.NO_ERROR, 'gl2 NO_ERROR after hot loop');
    }

    // --- WebGL1 hot loop ---
    {
        const prog = gl1.createProgram();
        gl1.attachShader(prog, compile(gl1, gl1.VERTEX_SHADER,
            'attribute vec2 aPos;\nvoid main(){ gl_Position = vec4(aPos, 0.0, 1.0); }'));
        gl1.attachShader(prog, compile(gl1, gl1.FRAGMENT_SHADER,
            'precision mediump float;\nuniform vec4 uColor;\nvoid main(){ gl_FragColor = uColor; }'));
        gl1.linkProgram(prog);
        assert(gl1.getProgramParameter(prog, gl1.LINK_STATUS), 'gl1 link: ' + gl1.getProgramInfoLog(prog));

        const vbo = gl1.createBuffer();
        gl1.bindBuffer(gl1.ARRAY_BUFFER, vbo);
        gl1.bufferData(gl1.ARRAY_BUFFER, new Float32Array([-1, -1, 3, -1, -1, 3]), gl1.STATIC_DRAW);
        const posLoc = gl1.getAttribLocation(prog, 'aPos');
        const uColor = gl1.getUniformLocation(prog, 'uColor');

        function hotWebGL1(iters) {
            let dimSum = 0;
            for (let i = 0; i < iters; i++) {
                dimSum += gl1.drawingBufferWidth + gl1.drawingBufferHeight;
                gl1.viewport(0, 0, 16, 16);
                gl1.clearColor(0, 0, 0, 1);
                gl1.clear(gl1.COLOR_BUFFER_BIT);
                gl1.useProgram(prog);
                gl1.bindBuffer(gl1.ARRAY_BUFFER, vbo);
                gl1.enableVertexAttribArray(posLoc);
                gl1.vertexAttribPointer(posLoc, 2, gl1.FLOAT, false, 0, 0);
                gl1.uniform4f(uColor, 0.0, 1.0, 0.0, 1.0);
                if (i === iters - 1) {
                    gl1.drawArrays(gl1.TRIANGLES, 0, 3);
                }
            }
            return dimSum;
        }

        const ds1 = hotWebGL1(2500);
        assert(ds1 === 2500 * 32, 'gl1 drawingBuffer sum: ' + ds1);
        const px1 = new Uint8Array(4);
        gl1.readPixels(8, 8, 1, 1, gl1.RGBA, gl1.UNSIGNED_BYTE, px1);
        assert(px1[0] === 0 && px1[1] >= 250 && px1[2] === 0 && px1[3] === 255,
               'gl1 rendered green pixel: ' + Array.from(px1).join(','));
        assert(gl1.getError() === gl1.NO_ERROR, 'gl1 NO_ERROR after hot loop');
    }

    // --- TypedArray & BufferView C-ABI fast-call hot loop + JS Array / Float64Array / ArrayBuffer fallback ---
    {
        assert(gl2.uniformMatrix4fv.length === 3, 'uniformMatrix4fv.length === 3');
        assert(gl2.uniform4fv.length === 2, 'uniform4fv.length === 2');
        assert(gl2.uniform4iv.length === 2, 'uniform4iv.length === 2');
        assert(gl2.uniform4uiv.length === 2, 'uniform4uiv.length === 2');
        assert(gl2.bufferSubData.length === 3, 'bufferSubData.length === 3');
        assert(gl2.vertexAttrib4fv.length === 2, 'vertexAttrib4fv.length === 2');
        assert(gl2.drawBuffers.length === 1, 'drawBuffers.length === 1');
        assert(gl2.clearBufferfv.length === 3, 'clearBufferfv.length === 3');
        assert(gl2.invalidateFramebuffer.length === 2, 'invalidateFramebuffer.length === 2');
        assert(gl2.invalidateSubFramebuffer.length === 6, 'invalidateSubFramebuffer.length === 6');

        const prog = gl2.createProgram();
        gl2.attachShader(prog, compile(gl2, gl2.VERTEX_SHADER,
            '#version 300 es\n' +
            'in vec2 aPos;\n' +
            'in vec4 aTint;\n' +
            'uniform mat4 uMvp;\n' +
            'out vec4 vTint;\n' +
            'void main(){ vTint = aTint; gl_Position = uMvp * vec4(aPos, 0.0, 1.0); }'));
        gl2.attachShader(prog, compile(gl2, gl2.FRAGMENT_SHADER,
            '#version 300 es\nprecision highp float;\n' +
            'in vec4 vTint;\n' +
            'uniform vec4 uF4;\nuniform ivec4 uI4;\nuniform uvec4 uU4;\n' +
            'out vec4 o;\n' +
            'void main(){\n' +
            '  float r = uF4.x * vTint.x;\n' +
            '  float g = float(uI4.y) / 255.0;\n' +
            '  float b = float(uU4.z) / 255.0;\n' +
            '  o = vec4(r, g, b, 1.0);\n' +
            '}'));
        gl2.linkProgram(prog);
        assert(gl2.getProgramParameter(prog, gl2.LINK_STATUS), 'gl2 ta link: ' + gl2.getProgramInfoLog(prog));

        const vao = gl2.createVertexArray();
        const vbo = gl2.createBuffer();
        gl2.bindVertexArray(vao);
        gl2.bindBuffer(gl2.ARRAY_BUFFER, vbo);
        const triVerts = new Float32Array([-1, -1, 3, -1, -1, 3]);
        gl2.bufferData(gl2.ARRAY_BUFFER, triVerts.byteLength, gl2.DYNAMIC_DRAW);

        const posLoc = gl2.getAttribLocation(prog, 'aPos');
        const tintLoc = gl2.getAttribLocation(prog, 'aTint');
        const uMvp = gl2.getUniformLocation(prog, 'uMvp');
        const uF4 = gl2.getUniformLocation(prog, 'uF4');
        const uI4 = gl2.getUniformLocation(prog, 'uI4');
        const uU4 = gl2.getUniformLocation(prog, 'uU4');

        const fbo = gl2.createFramebuffer();
        const fboTex = gl2.createTexture();
        gl2.bindTexture(gl2.TEXTURE_2D, fboTex);
        gl2.texStorage2D(gl2.TEXTURE_2D, 1, gl2.RGBA8, 16, 16);
        gl2.bindFramebuffer(gl2.FRAMEBUFFER, fbo);
        gl2.framebufferTexture2D(gl2.FRAMEBUFFER, gl2.COLOR_ATTACHMENT0, gl2.TEXTURE_2D, fboTex, 0);

        const matId = new Float32Array([
            1, 0, 0, 0,
            0, 1, 0, 0,
            0, 0, 1, 0,
            0, 0, 0, 1,
        ]);
        const matPadded = new Float32Array(20);
        matPadded.set(matId, 4);
        const f4 = new Float32Array([0.5, 0.0, 0.0, 1.0]);
        const i4 = new Int32Array([0, 128, 0, 1]);
        const u4 = new Uint32Array([0, 0, 192, 1]);
        const tint = new Float32Array([1.0, 1.0, 1.0, 1.0]);
        const clearVal = new Float32Array([0.1, 0.2, 0.3, 1.0]);
        const drawBufs = new Uint32Array([gl2.COLOR_ATTACHMENT0]);

        function hotTypedArrayWebGL2(iters) {
            gl2.useProgram(prog);
            gl2.bindVertexArray(vao);
            gl2.bindBuffer(gl2.ARRAY_BUFFER, vbo);
            gl2.enableVertexAttribArray(posLoc);
            gl2.vertexAttribPointer(posLoc, 2, gl2.FLOAT, false, 0, 0);
            gl2.disableVertexAttribArray(tintLoc);
            for (let i = 0; i < iters; i++) {
                gl2.drawBuffers(drawBufs);
                gl2.clearBufferfv(gl2.COLOR, 0, clearVal);
                gl2.bufferSubData(gl2.ARRAY_BUFFER, 0, triVerts, 0, 6);
                gl2.vertexAttrib4fv(tintLoc, tint);
                gl2.uniformMatrix4fv(uMvp, false, matPadded, 4, 16);
                gl2.uniform4fv(uF4, f4);
                gl2.uniform4iv(uI4, i4);
                gl2.uniform4uiv(uU4, u4);
                if (i === iters - 1) {
                    gl2.drawArrays(gl2.TRIANGLES, 0, 3);
                }
            }
        }

        hotTypedArrayWebGL2(2600);
        const pxTa = new Uint8Array(4);
        gl2.readPixels(8, 8, 1, 1, gl2.RGBA, gl2.UNSIGNED_BYTE, pxTa);
        assert(Math.abs(pxTa[0] - 128) <= 3 && Math.abs(pxTa[1] - 128) <= 3 &&
               Math.abs(pxTa[2] - 192) <= 3 && pxTa[3] === 255,
               'TypedArray fast-call pixel: ' + Array.from(pxTa).join(','));

        // Fallback paths after Tier-2 compilation: plain JS Array, Float64Array, bare ArrayBuffer, length=0
        gl2.bufferSubData(gl2.ARRAY_BUFFER, 0, triVerts.buffer);
        gl2.bufferSubData(gl2.ARRAY_BUFFER, 0, triVerts, 0, 0); // explicit 0 length -> no-op
        gl2.uniformMatrix4fv(uMvp, false, Array.from(matId));
        gl2.uniform4fv(uF4, new Float64Array([1.0, 0.0, 0.0, 1.0]));
        gl2.uniform4iv(uI4, [0, 64, 0, 1]);
        gl2.uniform4uiv(uU4, [0, 0, 255, 1]);
        gl2.vertexAttrib4fv(tintLoc, [0.5, 1.0, 1.0, 1.0]);
        gl2.drawBuffers([gl2.COLOR_ATTACHMENT0]);
        gl2.clearBufferfv(gl2.COLOR, 0, [0, 0, 0, 1]);
        gl2.drawArrays(gl2.TRIANGLES, 0, 3);

        const pxFb = new Uint8Array(4);
        gl2.readPixels(8, 8, 1, 1, gl2.RGBA, gl2.UNSIGNED_BYTE, pxFb);
        assert(Math.abs(pxFb[0] - 128) <= 3 && Math.abs(pxFb[1] - 64) <= 3 &&
               pxFb[2] >= 250 && pxFb[3] === 255,
               'TypedArray fallback pixel: ' + Array.from(pxFb).join(','));

        gl2.invalidateFramebuffer(gl2.FRAMEBUFFER, drawBufs);
        gl2.bindFramebuffer(gl2.FRAMEBUFFER, null);
        assert(gl2.getError() === gl2.NO_ERROR, 'gl2 NO_ERROR after TypedArray fast-call + fallback');
    }
}

console.log('PASS: test_webgl_fast_calls');
