// Deeply nested inline GLSL ES structs must be rejected cleanly by the ESSL
// parser before recursing past kMaxStructNesting (no C++ stack overflow).

const canvas = document.createElement('canvas');
canvas.width = 16;
canvas.height = 16;
document.body.appendChild(canvas);
const gl = canvas.getContext('webgl2');
assert(gl, 'webgl2 context available');

const depth = 1000;
let src = 'void main() { ';
for (let i = 0; i < depth; i++) src += 'struct { ';
src += 'float x; ';
for (let i = 0; i < depth; i++) src += '} s' + i + '; ';
src += 'gl_Position = vec4(0.0); }';

const sh = gl.createShader(gl.VERTEX_SHADER);
gl.shaderSource(sh, src);
gl.compileShader(sh);
assert(gl.getShaderParameter(sh, gl.COMPILE_STATUS) === false, 'deeply nested struct rejected');
const log = gl.getShaderInfoLog(sh) || '';
assert(/nested too deeply/i.test(log), `expected nesting error in info log (${log})`);
gl.deleteShader(sh);

console.log('test_webgl_struct_nesting_limit OK');
