// What GLSL ES 1.00 gives a WebGL 1 shader: an extension once the context has
// it and the shader asks for it, `for` alone as a loop, a constant made by a
// sequence, and a link that fails where the stages disagree about a varying.
flush();
try {
    const canvas = document.createElement('canvas');
    canvas.width = canvas.height = 4;
    document.body.appendChild(canvas);
    const gl = canvas.getContext('webgl');
    assert(gl, 'webgl context');

    const compile = (type, src) => {
        const s = gl.createShader(type);
        gl.shaderSource(s, src);
        gl.compileShader(s);
        return { s, ok: gl.getShaderParameter(s, gl.COMPILE_STATUS), log: gl.getShaderInfoLog(s) };
    };
    const P = 'precision mediump float;\n';
    const frag = (src) => compile(gl.FRAGMENT_SHADER, src);
    const vert = (src) => compile(gl.VERTEX_SHADER, src);
    const works = (r, what) => assert(r.ok, what + ': ' + r.log);
    const fails = (r, what) => assert(!r.ok, what + ' must not compile');

    // --- Extensions ---
    const uses = [
        ['OES_standard_derivatives', 'GL_OES_standard_derivatives', 'varying float v; void main() { gl_FragColor = vec4(dFdx(v) + fwidth(v)); }'],
        ['EXT_shader_texture_lod', 'GL_EXT_shader_texture_lod', 'uniform sampler2D t; void main() { gl_FragColor = texture2DLodEXT(t, vec2(0.5), 0.0); }'],
        ['EXT_frag_depth', 'GL_EXT_frag_depth', 'void main() { gl_FragColor = vec4(1.0); gl_FragDepthEXT = 0.5; }'],
        ['WEBGL_draw_buffers', 'GL_EXT_draw_buffers', 'void main() { gl_FragData[0] = vec4(1.0); gl_FragData[1] = vec4(1.0); }'],
    ];
    for (const [name, macro, body] of uses) {
        const ask = '#extension ' + macro + ' : enable\n', require = '#extension ' + macro + ' : require\n';
        const defined = '#ifdef ' + macro + '\nvoid main() {}\n#else\nbroken\n#endif\n';
        fails(frag(require + P + 'void main() {}'), name + ' required before getExtension');
        fails(frag(ask + P + body), name + ' before getExtension');
        fails(frag(defined), macro + ' before getExtension');
        assert(gl.getExtension(name), name);
        works(frag(defined), macro);
        works(frag(ask + P + body), name + ' asked for');
        if (name !== 'WEBGL_draw_buffers') fails(frag(P + body), name + ' not asked for');
    }

    // --- The language ---
    fails(frag(P + 'void main() { int i = 0; while (i < 3) i++; gl_FragColor = vec4(float(i)); }'), 'while');
    fails(frag(P + 'void main() { int i = 0; do { i++; } while (i < 3); gl_FragColor = vec4(float(i)); }'), 'do');
    works(frag(P + 'void main() { float s = 0.0; for (int i = 0; i < 3; i++) s += 0.1; gl_FragColor = vec4(s); }'), 'for');
    works(frag(P + 'const float c = (0.2, 0.5); float a[(1, 2)]; void main() { a[1] = c; gl_FragColor = vec4(a[1]); }'), 'a sequence is constant');
    for (const word of ['sampler1D', 'sampler3D', 'sampler2DShadow'])
        fails(frag(P + 'uniform vec4 ' + word + '; void main() { gl_FragColor = ' + word + '; }'), word + ' as a name');
    fails(frag('invariant gl_FrontFacing;\nvoid main() {}'), 'an invariant gl_FrontFacing');

    // --- The link ---
    const V = 'varying vec4 v; void main() { gl_Position = v = vec4(0.0); }', F = 'varying vec4 v; void main() { gl_FragColor = v; }';
    const links = (vs, fs) => {
        const p = gl.createProgram();
        const a = vert(vs), b = frag(P + fs);
        works(a, vs);
        works(b, fs);
        gl.attachShader(p, a.s);
        gl.attachShader(p, b.s);
        gl.linkProgram(p);
        return gl.getProgramParameter(p, gl.LINK_STATUS);
    };
    const plain = 'void main() { gl_Position = vec4(0.0); }', all = '#pragma STDGL invariant(all)\n';
    assert(links(V, F), 'a varying');
    assert(!links(plain, F), 'a varying the vertex shader does not have');
    assert(links(plain, 'varying vec4 v; void main() { gl_FragColor = vec4(1.0); }'), 'one that is not read');
    assert(!links('invariant ' + V, F) && !links(V, 'invariant ' + F), 'invariant in one stage');
    assert(links('invariant ' + V, 'invariant ' + F) && links(all + V, 'invariant ' + F), 'invariant in both');
    assert(!links(all + V, F), 'invariant(all) in the vertex shader alone');
    const coord = 'invariant gl_FragCoord; void main() { gl_FragColor = gl_FragCoord; }';
    assert(!links(plain, coord) && links('invariant gl_Position; ' + plain, coord), 'gl_FragCoord is as invariant as gl_Position');

    // --- Attachments past the first are WEBGL_draw_buffers' ---
    assert(gl.getError() === gl.NO_ERROR, 'no error so far');
    const other = document.createElement('canvas').getContext('webgl');
    const texture = other.createTexture();
    other.bindTexture(other.TEXTURE_2D, texture);
    other.bindFramebuffer(other.FRAMEBUFFER, other.createFramebuffer());
    const attach = () => {
        other.framebufferTexture2D(other.FRAMEBUFFER, other.COLOR_ATTACHMENT0 + 1, other.TEXTURE_2D, texture, 0);
        return other.getError();
    };
    assert(attach() === other.INVALID_ENUM, 'COLOR_ATTACHMENT1 before the extension');
    const db = other.getExtension('WEBGL_draw_buffers');
    assert(attach() === other.NO_ERROR, 'and with it');
    db.drawBuffersWEBGL([]);
    assert(other.getError() === other.NO_ERROR && other.getParameter(db.DRAW_BUFFER0_WEBGL) === other.NONE, 'no draw buffers');
    other.bindFramebuffer(other.FRAMEBUFFER, null);
    db.drawBuffersWEBGL([]);
    assert(other.getError() === other.INVALID_OPERATION, 'the canvas takes exactly one');

    // --- Every draw buffer has an output, or the draw is refused ---
    const targets = [0, 1].map((i) => {
        const t = other.createTexture();
        other.bindTexture(other.TEXTURE_2D, t);
        other.texImage2D(other.TEXTURE_2D, 0, other.RGBA, 4, 4, 0, other.RGBA, other.UNSIGNED_BYTE, null);
        other.bindFramebuffer(other.FRAMEBUFFER, i ? other.getParameter(other.FRAMEBUFFER_BINDING) : other.createFramebuffer());
        other.framebufferTexture2D(other.FRAMEBUFFER, other.COLOR_ATTACHMENT0 + i, other.TEXTURE_2D, t, 0);
        return t;
    });
    db.drawBuffersWEBGL([other.COLOR_ATTACHMENT0, other.COLOR_ATTACHMENT0 + 1]);
    other.bindBuffer(other.ARRAY_BUFFER, other.createBuffer());
    other.bufferData(other.ARRAY_BUFFER, new DataView(new Float32Array([-1, -1, 3, -1, -1, 3]).buffer), other.STATIC_DRAW);
    assert(other.getBufferParameter(other.ARRAY_BUFFER, other.BUFFER_SIZE) === 24, 'a DataView is data');
    const draw = (src) => {
        const p = other.createProgram();
        for (const [type, text] of [[other.VERTEX_SHADER, 'attribute vec2 p; void main() { gl_Position = vec4(p, 0.0, 1.0); }'], [other.FRAGMENT_SHADER, src]]) {
            const s = other.createShader(type);
            other.shaderSource(s, text);
            other.compileShader(s);
            other.attachShader(p, s);
        }
        other.linkProgram(p);
        assert(other.getProgramParameter(p, other.LINK_STATUS), src + other.getProgramInfoLog(p));
        other.useProgram(p);
        const at = other.getAttribLocation(p, 'p');
        other.enableVertexAttribArray(at);
        other.vertexAttribPointer(at, 2, other.FLOAT, false, 0, 0);
        other.drawArrays(other.TRIANGLES, 0, 3);
        return other.getError();
    };
    const RED = 'precision mediump float; void main() { gl_FragColor = vec4(1.0, 0.0, 0.0, 1.0); }';
    assert(draw(RED) === other.INVALID_OPERATION, 'gl_FragColor is one output');
    other.colorMask(false, false, false, false);
    assert(draw(RED) === other.NO_ERROR, 'nothing is written');
    other.colorMask(true, true, true, true);
    assert(draw('#extension GL_EXT_draw_buffers : require\n' + RED) === other.NO_ERROR, 'and with the extension it is all of them');
    for (const t of targets) {
        const got = new Uint8Array(4);
        other.framebufferTexture2D(other.FRAMEBUFFER, other.COLOR_ATTACHMENT0, other.TEXTURE_2D, t, 0);
        other.readPixels(1, 1, 1, 1, other.RGBA, other.UNSIGNED_BYTE, got);
        assert(got.join() === '255,0,0,255', 'each is red: ' + got);
    }

    // --- Calls within calls: a page's shader is refused, not followed to the end of the stack ---
    const nested = (n) => {
        const f = ['vec4 f' + n + '() { return vec4(1.0); }'];
        for (let i = n - 1; i >= 0; i--) f.push('vec4 f' + i + '() { return f' + (i + 1) + '(); }');
        return frag(P + f.join('\n') + '\nvoid main() { gl_FragColor = f0(); }');
    };
    works(nested(10), 'ten calls deep');
    fails(nested(10000), 'ten thousand calls deep');

    // --- What a framebuffer that is not bound still names ---
    const fb = gl.createFramebuffer(), t = gl.createTexture(), rb = gl.createRenderbuffer();
    gl.bindTexture(gl.TEXTURE_2D, t);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 4, 4, 0, gl.RGBA, gl.UNSIGNED_BYTE, null);
    gl.bindRenderbuffer(gl.RENDERBUFFER, rb);
    gl.renderbufferStorage(gl.RENDERBUFFER, gl.DEPTH_COMPONENT16, 4, 4);
    gl.bindFramebuffer(gl.FRAMEBUFFER, fb);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, t, 0);
    gl.framebufferRenderbuffer(gl.FRAMEBUFFER, gl.DEPTH_ATTACHMENT, gl.RENDERBUFFER, rb);
    gl.clearColor(0, 0, 1, 1);
    gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
    gl.bindFramebuffer(gl.FRAMEBUFFER, null);
    gl.deleteTexture(t);
    gl.deleteRenderbuffer(rb);
    assert(!gl.isTexture(t) && !gl.isRenderbuffer(rb), 'deleted');
    gl.bindTexture(gl.TEXTURE_2D, t);
    assert(gl.getError() === gl.INVALID_OPERATION, 'a deleted texture cannot be bound');
    gl.bindFramebuffer(gl.FRAMEBUFFER, fb);
    const named = (at) => gl.getFramebufferAttachmentParameter(gl.FRAMEBUFFER, at, gl.FRAMEBUFFER_ATTACHMENT_OBJECT_NAME);
    assert(named(gl.COLOR_ATTACHMENT0) === t && named(gl.DEPTH_ATTACHMENT) === rb, 'and are still the attachments');
    assert(gl.checkFramebufferStatus(gl.FRAMEBUFFER) === gl.FRAMEBUFFER_COMPLETE, 'complete');
    const px = new Uint8Array(4);
    gl.readPixels(1, 1, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, px);
    assert(px.join() === '0,0,255,255', 'with the picture they had: ' + px);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, null, 0);
    assert(gl.getFramebufferAttachmentParameter(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE) === gl.NONE, 'let go');
    assert(gl.getError() === gl.NO_ERROR, 'no error');

    // --- A buffer's size is a number, whatever it is written as ---
    gl.bindBuffer(gl.ARRAY_BUFFER, gl.createBuffer());
    gl.bufferData(gl.ARRAY_BUFFER, '8', gl.STATIC_DRAW);
    assert(gl.getBufferParameter(gl.ARRAY_BUFFER, gl.BUFFER_SIZE) === 8, 'a size in a string');

    // --- A restored context has given no extension yet ---
    const lose = gl.getExtension('WEBGL_lose_context');
    canvas.addEventListener('webglcontextlost', (e) => e.preventDefault());
    lose.loseContext();
    flush();
    lose.restoreContext();
    flush();
    assert(!gl.isContextLost(), 'restored');
    const derivatives = '#extension GL_OES_standard_derivatives : require\n' + P + 'void main() {}';
    fails(frag(derivatives), 'an extension of before the loss');
    assert(gl.getExtension('OES_standard_derivatives'), 'asked for again');
    works(frag(derivatives), 'and there again');
    console.log('test_webgl1_shader_rules: OK');
} catch (e) {
    console.log('ERROR ' + (e && e.stack || e));
    throw e;
}
