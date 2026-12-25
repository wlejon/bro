// Regression tests for Vulkan SPIR-V shader interface validation in WebGL2:
//   1. Inactive vertex attributes declared alongside active attributes must
//      neither collide with packed active locations (VUID-StandaloneSpirv-OpEntryPoint-08721)
//      nor remain unbound in VkGraphicsPipelineCreateInfo (VUID-VkGraphicsPipelineCreateInfo-Input-07904).
//   2. A vertex shader with zero active attributes (gl_VertexIndex only) plus
//      declared unused attributes must strip the unused inputs cleanly.
//   3. Fragment shaders with varyings they do not use, matched or not (e.g.
//      Three.js MeshBasicMaterial's `varying vec3 vNormal;`), must link, draw,
//      and pass Vulkan validation (VUID-RuntimeSpirv-OpEntryPoint-08743); one
//      that reads a varying the vertex shader does not have must not link.
//   4. Inactive vertex inputs referenced only inside an uncalled helper function
//      must be demoted to zero-initialized Private variables without validation errors.

const cv = document.createElement('canvas');
cv.setAttribute('width', '32');
cv.setAttribute('height', '32');
document.body.appendChild(cv);
flush();

const gl = cv.getContext('webgl2', { preserveDrawingBuffer: true });
if (!gl) {
    missingGpuContext('webgl2');
} else {
    // What a link that must fail says.
    function linkError(vsSrc, fsSrc) {
        const prog = gl.createProgram();
        for (const [type, src] of [[gl.VERTEX_SHADER, vsSrc], [gl.FRAGMENT_SHADER, fsSrc]]) {
            const s = gl.createShader(type);
            gl.shaderSource(s, src);
            gl.compileShader(s);
            assert(gl.getShaderParameter(s, gl.COMPILE_STATUS), 'compile: ' + gl.getShaderInfoLog(s));
            gl.attachShader(prog, s);
        }
        gl.linkProgram(prog);
        assert(!gl.getProgramParameter(prog, gl.LINK_STATUS), 'the link must fail');
        return gl.getProgramInfoLog(prog);
    }

    function link(vsSrc, fsSrc, bindMap) {
        const vs = gl.createShader(gl.VERTEX_SHADER);
        gl.shaderSource(vs, vsSrc);
        gl.compileShader(vs);
        assert(gl.getShaderParameter(vs, gl.COMPILE_STATUS), 'VS compile: ' + gl.getShaderInfoLog(vs));

        const fs = gl.createShader(gl.FRAGMENT_SHADER);
        gl.shaderSource(fs, fsSrc);
        gl.compileShader(fs);
        assert(gl.getShaderParameter(fs, gl.COMPILE_STATUS), 'FS compile: ' + gl.getShaderInfoLog(fs));

        const prog = gl.createProgram();
        gl.attachShader(prog, vs);
        gl.attachShader(prog, fs);
        if (bindMap) {
            for (const [name, loc] of Object.entries(bindMap)) gl.bindAttribLocation(prog, loc, name);
        }
        gl.linkProgram(prog);
        assert(gl.getProgramParameter(prog, gl.LINK_STATUS), 'Program link: ' + gl.getProgramInfoLog(prog));
        gl.deleteShader(vs);
        gl.deleteShader(fs);
        return prog;
    }

    function readCenter() {
        const px = new Uint8Array(4);
        gl.readPixels(16, 16, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, px);
        return Array.from(px);
    }

    const triVbo = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, triVbo);
    gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([
        -1, -1, 0,   3, -1, 0,   -1, 3, 0,
    ]), gl.STATIC_DRAW);

    // -------------------------------------------------------------------------
    // Case 1: Three.js skinned-mesh pattern (active + inactive `uv` in middle)
    // Used to trigger VUID-StandaloneSpirv-OpEntryPoint-08721 (location 2 clash)
    // and VUID-VkGraphicsPipelineCreateInfo-Input-07904 (missing location 2).
    // -------------------------------------------------------------------------
    {
        const prog = link(`
            attribute vec3 position;
            attribute vec3 normal;
            attribute vec2 uv;
            attribute vec4 skinIndex;
            attribute vec4 skinWeight;
            varying vec3 vCol;
            void main() {
                vCol = clamp(normal * 0.0 + skinWeight.rgb + skinIndex.rgb * 0.0 + vec3(0.0, 1.0, 0.0), 0.0, 1.0);
                gl_Position = vec4(position, 1.0);
            }
        `, `
            precision mediump float;
            varying vec3 vCol;
            void main() {
                gl_FragColor = vec4(vCol, 1.0);
            }
        `);
        const vao = gl.createVertexArray();
        gl.bindVertexArray(vao);
        gl.useProgram(prog);
        const locPos = gl.getAttribLocation(prog, 'position');
        assert(locPos >= 0, 'case 1: position active');
        assert(gl.getAttribLocation(prog, 'uv') === -1, 'case 1: uv inactive');
        gl.bindBuffer(gl.ARRAY_BUFFER, triVbo);
        gl.enableVertexAttribArray(locPos);
        gl.vertexAttribPointer(locPos, 3, gl.FLOAT, false, 0, 0);
        gl.clearColor(0, 0, 0, 1);
        gl.clear(gl.COLOR_BUFFER_BIT);
        gl.drawArrays(gl.TRIANGLES, 0, 3);
        const px = readCenter();
        assert(px[1] >= 250 && px[3] === 255, 'case 1 drew green: ' + JSON.stringify(px));
        assert(gl.getError() === gl.NO_ERROR, 'case 1 no GL error');
        gl.deleteVertexArray(vao);
        gl.deleteProgram(prog);
    }

    // -------------------------------------------------------------------------
    // Case 2: Zero active vertex attributes (gl_VertexIndex only) + unused `uv`
    // -------------------------------------------------------------------------
    {
        const prog = link(`#version 300 es
            in vec2 uv;
            in vec3 normal;
            void main() {
                vec2 p[3] = vec2[3](vec2(-1.0, -1.0), vec2(3.0, -1.0), vec2(-1.0, 3.0));
                gl_Position = vec4(p[gl_VertexID], 0.0, 1.0);
            }
        `, `#version 300 es
            precision mediump float;
            out vec4 fragColor;
            void main() { fragColor = vec4(0.0, 0.0, 1.0, 1.0); }
        `);
        const vao = gl.createVertexArray();
        gl.bindVertexArray(vao);
        gl.useProgram(prog);
        assert(gl.getProgramParameter(prog, gl.ACTIVE_ATTRIBUTES) === 0, 'case 2: 0 active attributes');
        gl.clearColor(0, 0, 0, 1);
        gl.clear(gl.COLOR_BUFFER_BIT);
        gl.drawArrays(gl.TRIANGLES, 0, 3);
        const px = readCenter();
        assert(px[0] === 0 && px[1] === 0 && px[2] === 255 && px[3] === 255, 'case 2 drew blue: ' + JSON.stringify(px));
        assert(gl.getError() === gl.NO_ERROR, 'case 2 no GL error');
        gl.deleteVertexArray(vao);
        gl.deleteProgram(prog);
    }

    // -------------------------------------------------------------------------
    // Case 3a: Unused fragment varying not declared in VS (Three.js MeshBasicMaterial)
    // Used to trigger VUID-RuntimeSpirv-OpEntryPoint-08743.
    // -------------------------------------------------------------------------
    {
        const prog = link(`
            attribute vec3 position;
            attribute vec3 normal;
            attribute vec2 uv;
            void main() {
                gl_Position = vec4(position, 1.0);
            }
        `, `
            precision mediump float;
            varying vec3 vNormal;
            void main() {
                gl_FragColor = vec4(1.0, 0.0, 0.0, 1.0);
            }
        `);
        const vao = gl.createVertexArray();
        gl.bindVertexArray(vao);
        gl.useProgram(prog);
        const locPos = gl.getAttribLocation(prog, 'position');
        gl.bindBuffer(gl.ARRAY_BUFFER, triVbo);
        gl.enableVertexAttribArray(locPos);
        gl.vertexAttribPointer(locPos, 3, gl.FLOAT, false, 0, 0);
        gl.clearColor(0, 0, 0, 1);
        gl.clear(gl.COLOR_BUFFER_BIT);
        gl.drawArrays(gl.TRIANGLES, 0, 3);
        const px = readCenter();
        assert(px[0] === 255 && px[1] === 0 && px[2] === 0 && px[3] === 255, 'case 3a drew red: ' + JSON.stringify(px));
        assert(gl.getError() === gl.NO_ERROR, 'case 3a no GL error');
        gl.deleteVertexArray(vao);
        gl.deleteProgram(prog);
    }

    // -------------------------------------------------------------------------
    // Case 3b: Fragment shader reads a varying the vertex shader does not have
    // (GLSL ES 3.00, 4.3.4: a link error)
    // -------------------------------------------------------------------------
    {
        const log = linkError(`#version 300 es
            in vec3 position;
            out vec2 vPresent;
            void main() {
                vPresent = vec2(0.0, 1.0);
                gl_Position = vec4(position, 1.0);
            }
        `, `#version 300 es
            precision mediump float;
            in vec2 vPresent;
            in vec3 vMissing;
            out vec4 fragColor;
            void main() {
                fragColor = vec4(vMissing.x, vPresent.y, vMissing.z, 1.0);
            }
        `);
        assert(log.includes('vMissing'), 'case 3b names the varying: ' + log);
        assert(gl.getError() === gl.NO_ERROR, 'case 3b no GL error');
    }

    // -------------------------------------------------------------------------
    // Case 4: Inactive vertex attribute referenced in an uncalled helper function
    // -------------------------------------------------------------------------
    {
        const prog = link(`#version 300 es
            in vec3 position;
            in vec2 deadUv;
            vec2 uncalledHelper() { return deadUv * 2.0; }
            void main() {
                gl_Position = vec4(position, 1.0);
            }
        `, `#version 300 es
            precision mediump float;
            out vec4 fragColor;
            void main() { fragColor = vec4(1.0, 1.0, 0.0, 1.0); }
        `);
        const vao = gl.createVertexArray();
        gl.bindVertexArray(vao);
        gl.useProgram(prog);
        const locPos = gl.getAttribLocation(prog, 'position');
        gl.bindBuffer(gl.ARRAY_BUFFER, triVbo);
        gl.enableVertexAttribArray(locPos);
        gl.vertexAttribPointer(locPos, 3, gl.FLOAT, false, 0, 0);
        gl.clearColor(0, 0, 0, 1);
        gl.clear(gl.COLOR_BUFFER_BIT);
        gl.drawArrays(gl.TRIANGLES, 0, 3);
        const px = readCenter();
        assert(px[0] === 255 && px[1] === 255 && px[2] === 0 && px[3] === 255, 'case 4 drew yellow: ' + JSON.stringify(px));
        assert(gl.getError() === gl.NO_ERROR, 'case 4 no GL error');
        gl.deleteVertexArray(vao);
        gl.deleteProgram(prog);
    }

    gl.deleteBuffer(triVbo);
    advanceTime(16);
}
