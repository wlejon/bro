// An OffscreenCanvas's WebGL contexts, on the page and in a worker
// (src/bronze_host/host_offscreen_webgl.cpp).
const until = (pred, ms = 15000) => { const end = Date.now() + ms; while (!pred() && Date.now() < end) { advanceTime(16); wallSleep(2); } return pred(); };
const at = (ctx, x, y) => [...ctx.getImageData(x, y, 1, 1).data].join();

function onPage(view) {
    const oc = new OffscreenCanvas(40, 30);
    const gl = oc.getContext('webgl2');
    assert(gl instanceof WebGL2RenderingContext && oc.getContext('webgl2') === gl && gl.canvas === oc, 'one context');
    assert(oc.getContext('2d') === null && oc.getContext('webgl') === null, 'and of no other type');
    assert(gl.drawingBufferWidth === 40 && gl.drawingBufferHeight === 30, 'its size');
    assert(new OffscreenCanvas(4, 4).getContext('webgl') instanceof WebGLRenderingContext, 'WebGL 1');

    gl.clearColor(1, 0, 0, 1);
    gl.clear(gl.COLOR_BUFFER_BIT);
    gl.enable(gl.SCISSOR_TEST);
    gl.scissor(0, 0, 40, 10);  // the bottom of the picture
    gl.clearColor(0, 0, 1, 1);
    gl.clear(gl.COLOR_BUFFER_BIT);
    const px = new Uint8Array(4);
    gl.readPixels(5, 5, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, px);
    assert(px.join() === '0,0,255,255' && gl.getError() === 0, 'it draws: ' + px.join());
    view.drawImage(oc, 0, 0);
    assert(at(view, 5, 5) === '255,0,0,255' && at(view, 5, 25) === '0,0,255,255', 'drawn into a canvas, the right way up');

    const bmp = oc.transferToImageBitmap();
    view.clearRect(0, 0, 40, 30);
    view.drawImage(oc, 0, 0);
    assert(at(view, 5, 5) === '0,0,0,0', 'the bitmap took the picture: ' + at(view, 5, 5));
    view.drawImage(bmp, 0, 0);
    assert(bmp.width === 40 && at(view, 5, 25) === '0,0,255,255', 'and has it');

    oc.width = 20;
    assert(gl.drawingBufferWidth === 20, 'a new size');
    let blob = null;
    oc.convertToBlob().then((b) => { blob = b; });
    assert(until(() => blob) && blob.type === 'image/png', 'to a blob');

    // Lost, and given back.
    const heard = [];
    oc.addEventListener('webglcontextlost', (e) => { heard.push(e.type, e.target === oc); e.preventDefault(); });
    oc.addEventListener('webglcontextrestored', (e) => heard.push(e.type));
    assert(oc instanceof EventTarget, 'an EventTarget');
    const lose = gl.getExtension('WEBGL_lose_context');
    lose.loseContext();
    assert(gl.isContextLost() && until(() => heard.length === 2), 'it is lost: ' + heard);
    lose.restoreContext();
    assert(until(() => heard.length === 3) && !gl.isContextLost(), 'and back: ' + heard);
    assert(heard.join() === 'webglcontextlost,true,webglcontextrestored', heard.join());
}

function inWorker(view) {
    const src = `
const VS = '#version 300 es\\nvoid main() { gl_Position = vec4(vec2[3](vec2(-1, -1), vec2(3, -1), vec2(-1, 3))[gl_VertexID], 0, 1); }';
const FS = '#version 300 es\\nprecision highp float; uniform vec4 color; out vec4 o; void main() { o = color; }';
let gl, color;
function draw(r, g, b) {
    gl.viewport(0, 0, gl.drawingBufferWidth, gl.drawingBufferHeight);
    gl.uniform4f(color, r, g, b, 1);
    gl.drawArrays(gl.TRIANGLES, 0, 3);
}
onmessage = (e) => {
    if (e.data.canvas) {
        gl = e.data.canvas.getContext('webgl2');
        if (!gl) { postMessage({ error: 'no context' }); return; }
        const program = gl.createProgram();
        for (const [type, text] of [[gl.VERTEX_SHADER, VS], [gl.FRAGMENT_SHADER, FS]]) {
            const shader = gl.createShader(type);
            gl.shaderSource(shader, text);
            gl.compileShader(shader);
            gl.attachShader(program, shader);
        }
        gl.linkProgram(program);
        gl.useProgram(program);
        color = gl.getUniformLocation(program, 'color');
        draw(0, 1, 0);
        const own = new OffscreenCanvas(8, 8), other = own.getContext('webgl2');
        other.clearColor(1, 1, 0, 1);
        other.clear(other.COLOR_BUFFER_BIT);
        const bitmap = own.transferToImageBitmap();
        postMessage({ linked: gl.getProgramParameter(program, gl.LINK_STATUS), error: gl.getError(),
                      made: gl instanceof WebGL2RenderingContext, bitmap }, [bitmap]);
    } else {
        let n = 0;
        requestAnimationFrame(function step() {
            if (++n === 1) gl.canvas.width = 60;
            draw(1, 0, n / 10);
            if (n < 10) requestAnimationFrame(step); else postMessage({ n });
        });
    }
};`;
    const w = new Worker(URL.createObjectURL(new Blob([src], { type: 'text/javascript' })));
    let got = null;
    w.onmessage = (e) => { got = e.data; };
    w.onerror = (e) => { got = { error: e.message }; };
    const shown = document.createElement('canvas');
    shown.width = 50; shown.height = 50;
    document.body.appendChild(shown);
    const control = shown.transferControlToOffscreen();
    w.postMessage({ canvas: control }, [control]);
    assert(until(() => got) && !got.error && got.linked && got.made, 'the worker drew: ' + JSON.stringify(got));
    view.clearRect(0, 0, 40, 30);
    view.drawImage(got.bitmap, 0, 0);
    assert(at(view, 4, 4) === '255,255,0,255', 'a bitmap from there: ' + at(view, 4, 4));
    const see = () => { view.clearRect(0, 0, 40, 30); view.drawImage(shown, 10, 10, 1, 1, 0, 0, 1, 1); return at(view, 0, 0); };
    assert(until(() => see() === '0,255,0,255'), 'the page shows it: ' + see());
    got = null;
    w.postMessage('animate');
    assert(until(() => got) && got.n === 10, 'frames in the worker: ' + JSON.stringify(got));
    assert(until(() => see() === '255,0,255,255' && shown.width === 60), 'the last one shows, at its size: ' + see());
    w.terminate();

    // Nothing of it in a confined worker.
    const boxed = new Worker(URL.createObjectURL(new Blob([
        'postMessage({ gl: new OffscreenCanvas(4, 4).getContext("webgl2") })'])), { confined: true });
    let answer = null;
    boxed.onmessage = (e) => { answer = e.data; };
    boxed.onerror = (e) => { answer = { error: e.message }; };
    assert(until(() => answer) && answer.gl === null, 'a confined worker has none: ' + JSON.stringify(answer));
    boxed.terminate();
}

if (!document.createElement('canvas').getContext('webgl2')) {
    assert(new OffscreenCanvas(4, 4).getContext('webgl2') === null, 'no GPU, no context');
    console.log('offscreen webgl: no GPU here');
} else {
    const el = document.createElement('canvas');
    el.width = 40; el.height = 30;
    document.body.appendChild(el);
    const view = el.getContext('2d');
    onPage(view);
    inWorker(view);
    console.log('offscreen webgl ok');
}
