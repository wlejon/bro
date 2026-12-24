// Regression tests for WebGL2 GLSL extension sanitization, comment-aware token
// scanning, and overflow-safe PBO readPixels bounds checking.

const canvas = document.createElement('canvas');
canvas.setAttribute('width', '16');
canvas.setAttribute('height', '16');
document.body.appendChild(canvas);
flush();

const gl = canvas.getContext('webgl2');
if (!gl) {
    missingGpuContext('webgl2');
} else {
    function compile(type, src) {
        const s = gl.createShader(type);
        gl.shaderSource(s, src);
        gl.compileShader(s);
        const ok = gl.getShaderParameter(s, gl.COMPILE_STATUS);
        const log = gl.getShaderInfoLog(s);
        gl.deleteShader(s);
        return { ok, log };
    }

    // 1. GL_EXT_spirv_intrinsics must never be usable from user GLSL (even if
    //    the internal preamble temporarily uses it).
    {
        const r = compile(gl.FRAGMENT_SHADER,
            '#version 300 es\n' +
            '#extension GL_EXT_spirv_intrinsics : require\n' +
            'precision mediump float;\n' +
            'out vec4 o;\n' +
            'void main() { o = vec4(1.0); }\n');
        assert(!r.ok, 'GL_EXT_spirv_intrinsics : require must fail compilation');
    }
    {
        const r = compile(gl.FRAGMENT_SHADER,
            '#version 300 es\n' +
            '#extension GL_EXT_spirv_intrinsics : enable\n' +
            'precision mediump float;\n' +
            'spirv_instruction(id = 1) void badOp();\n' +
            'out vec4 o;\n' +
            'void main() { o = vec4(1.0); }\n');
        assert(!r.ok, 'spirv_instruction must fail even with : enable');
    }

    // 2. Unsupported desktop extensions: : require must fail; : enable degrades cleanly.
    {
        const rReq = compile(gl.FRAGMENT_SHADER,
            '#version 300 es\n' +
            '#extension GL_ARB_bindless_texture : require\n' +
            'precision mediump float;\n' +
            'out vec4 o;\n' +
            'void main() { o = vec4(1.0); }\n');
        assert(!rReq.ok, 'unsupported desktop extension : require must fail');

        const rEn = compile(gl.FRAGMENT_SHADER,
            '#version 300 es\n' +
            '#extension GL_ARB_bindless_texture : enable\n' +
            'precision mediump float;\n' +
            'out vec4 o;\n' +
            'void main() { o = vec4(1.0); }\n');
        assert(rEn.ok, 'unsupported extension : enable should warn/strip and still compile: ' + rEn.log);
    }

    // 3. Commented-out GLSL tokens must not confuse mentions() rewriting.
    {
        const r = compile(gl.FRAGMENT_SHADER,
            '#version 300 es\n' +
            'precision mediump float;\n' +
            '// gl_FragColor = vec4(0.0);\n' +
            '/* texture2D(s, uv) */\n' +
            'out vec4 myOut;\n' +
            'void main() { myOut = vec4(0.2, 0.4, 0.6, 1.0); }\n');
        assert(r.ok, 'comments containing legacy ES1 tokens must compile cleanly: ' + r.log);
    }

    // 4. Overflow-safe readPixels into a PBO with a huge offset produces GL error, not crash.
    {
        while (gl.getError() !== gl.NO_ERROR) {}
        const pbo = gl.createBuffer();
        gl.bindBuffer(gl.PIXEL_PACK_BUFFER, pbo);
        gl.bufferData(gl.PIXEL_PACK_BUFFER, 64, gl.STREAM_READ);
        gl.readPixels(0, 0, 16, 16, gl.RGBA, gl.UNSIGNED_BYTE, 0x7fffffff);
        const err = gl.getError();
        assert(err !== gl.NO_ERROR, 'overflowing PBO readPixels offset must raise GL error');
        gl.bindBuffer(gl.PIXEL_PACK_BUFFER, null);
        gl.deleteBuffer(pbo);
    }

    // 5. Shader complexity caps reject oversized and deeply nested GLSL bombs cleanly.
    {
        const deep = '('.repeat(5000) + '1.0' + ')'.repeat(5000);
        const rDeep = compile(gl.FRAGMENT_SHADER,
            '#version 300 es\nprecision mediump float;\nout vec4 o;\nvoid main() { o = vec4(' + deep + '); }\n');
        assert(!rDeep.ok, 'pathologically nested GLSL expression must be rejected');

        const huge = '#version 300 es\nprecision mediump float;\nout vec4 o;\n//' + 'a'.repeat(1024 * 1024 + 64) + '\nvoid main(){o=vec4(1.0);}\n';
        const rHuge = compile(gl.FRAGMENT_SHADER, huge);
        assert(!rHuge.ok, 'oversized >1MiB GLSL shader must be rejected');
    }

    console.log('test_webgl_extension_sanitization: OK');
}
