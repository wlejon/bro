// drawImage, createPattern and createImageBitmap of a canvas that is not a 2D
// one: a WebGL canvas's drawing buffer and a 3D scene's last frame, not the
// empty 2D bitmap that lies over them.

function canvas(w, h) {
    const c = document.createElement('canvas');
    c.width = w;
    c.height = h;
    document.body.appendChild(c);
    return c;
}
const out = canvas(64, 64).getContext('2d');
const pixel = (x, y) => Array.from(out.getImageData(x, y, 1, 1).data);
const near = (p, r, g, b, a = 255) => [r, g, b, a].every((v, i) => Math.abs(p[i] - v) <= 2);

// --- WebGL ----------------------------------------------------------------------
const glCanvas = canvas(32, 32), gl = glCanvas.getContext('webgl2');
gl.clearColor(0, 1, 0, 1);
gl.clear(gl.COLOR_BUFFER_BIT);
gl.enable(gl.SCISSOR_TEST);
gl.scissor(0, 16, 32, 16);          // the upper half: WebGL counts from below
gl.clearColor(1, 0, 0, 1);
gl.clear(gl.COLOR_BUFFER_BIT);
out.drawImage(glCanvas, 0, 0);
assert(near(pixel(8, 4), 255, 0, 0) && near(pixel(8, 28), 0, 255, 0), `drawn, the right way up: ${pixel(8, 4)} / ${pixel(8, 28)}`);
assert(near(pixel(40, 8), 0, 0, 0, 0), 'at its own size');

// Half covered, with alpha multiplied in, as a WebGL canvas has it by default.
gl.clearColor(0.5, 0, 0, 0.5);
gl.clear(gl.COLOR_BUFFER_BIT);
out.clearRect(0, 0, 64, 64);
out.drawImage(glCanvas, 0, 0);
const half = pixel(8, 4);
assert(Math.abs(half[0] - 255) <= 4 && Math.abs(half[3] - 128) <= 2, `half red, not dark red: ${half}`);

out.fillStyle = out.createPattern(glCanvas, 'repeat');
out.clearRect(0, 0, 64, 64);
out.fillRect(0, 0, 64, 64);
assert(near(pixel(40, 60), 0, 255, 0), `a pattern of it: ${pixel(40, 60)}`);

// --- a 3D scene --------------------------------------------------------------------
const sceneCanvas = canvas(64, 64);
flush();
const scene = sceneCanvas.getContext('scene');
scene.setCamera({ fov: 50, near: 0.1, far: 50, position: [0, 0, 3], target: [0, 0, 0] });
const h = 0.5;
scene.createMesh({
    data: new Mesh({
        positions: new Float32Array([-h, -h, 0, h, -h, 0, h, h, 0, -h, h, 0]),
        indices: new Uint32Array([0, 1, 2, 0, 2, 3]),
        normals: new Float32Array([0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1]),
    }),
    color: [1, 1, 1], emissiveColor: [1, 1, 1], emissive: 1, castsShadow: false,
});
flush();
out.clearRect(0, 0, 64, 64);
out.drawImage(sceneCanvas, 0, 0, 64, 64);
const middle = pixel(32, 32), corner = pixel(1, 1);
assert(middle[3] > 250 && middle[0] > 20, `the scene's quad: ${middle}`);
assert(corner[3] < 5, `and nothing where it draws nothing: ${corner}`);

const bitmap = await createImageBitmap(sceneCanvas);
out.clearRect(0, 0, 64, 64);
out.drawImage(bitmap, 0, 0, 64, 64);
assert(near(pixel(32, 32), ...middle), `an ImageBitmap of it is the same: ${pixel(32, 32)}`);
console.log('test_draw_gpu_canvas: OK');
