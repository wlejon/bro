// An OffscreenCanvas's WebGPU context: read as an image, taken as a bitmap, and
// drawing a canvas of the page (src/bronze_host/host_offscreen_canvas.cpp).
const wait = (promise, what) => {
    let done = null;
    promise.then((value) => { done = { value }; }, (error) => { done = { error }; });
    assert(waitUntil(() => done), what + ' settles');
    if ('error' in done) throw done.error;
    return done.value;
};
const threw = (f) => { try { f(); return ''; } catch (e) { return e.name; } };

const adapter = wait(navigator.gpu.requestAdapter(), 'requestAdapter');
if (!adapter) missingGpuContext('webgpu');
else run(wait(adapter.requestDevice(), 'requestDevice'));

function run(device) {
    const wrong = [];
    device.addEventListener('uncapturederror', (e) => wrong.push(e.error.message));
    const format = navigator.gpu.getPreferredCanvasFormat();
    const fill = (context, r, g, b, a = 1) => {
        const encoder = device.createCommandEncoder();
        encoder.beginRenderPass({ colorAttachments: [{
            view: context.getCurrentTexture().createView(), clearValue: { r, g, b, a }, loadOp: 'clear', storeOp: 'store',
        }] }).end();
        device.queue.submit([encoder.finish()]);
    };

    const el = document.createElement('canvas');
    el.width = 40; el.height = 30;
    document.body.appendChild(el);
    const view = el.getContext('2d');
    const see = (image, x = 5, y = 5) => {
        view.clearRect(0, 0, 40, 30);
        view.drawImage(image, x, y, 1, 1, 0, 0, 1, 1);
        return [...view.getImageData(0, 0, 1, 1).data].join();
    };

    // ---- one of its own
    const oc = new OffscreenCanvas(40, 30);
    const context = oc.getContext('webgpu');
    assert(context instanceof GPUCanvasContext && oc.getContext('webgpu') === context && context.canvas === oc, 'one context');
    assert(oc.getContext('2d') === null && oc.getContext('webgl2') === null, 'and of no other type');
    const flat = new OffscreenCanvas(4, 4);
    flat.getContext('2d');
    assert(flat.getContext('webgpu') === null, 'none beside a 2D one');
    assert(threw(() => context.getCurrentTexture()) === 'InvalidStateError', 'nothing to draw on before configure()');
    assert(see(oc) === '0,0,0,0', 'blank: ' + see(oc));

    context.configure({ device, format, alphaMode: 'premultiplied' });
    const texture = context.getCurrentTexture();
    assert(texture.width === 40 && texture.height === 30, 'its size');
    fill(context, 1, 0, 0);
    assert(see(oc) === '255,0,0,255', 'drawn into a canvas: ' + see(oc));

    const bitmap = oc.transferToImageBitmap();
    assert(see(oc) === '0,0,0,0' && see(bitmap) === '255,0,0,255', 'the bitmap takes the picture');
    assert(context.getCurrentTexture() !== texture, 'and the texture has expired');

    oc.width = 20;
    fill(context, 0, 0, 1);
    assert(context.getCurrentTexture().width === 20 && see(oc) === '0,0,255,255', 'a new size: ' + see(oc));
    assert(wait(oc.convertToBlob(), 'convertToBlob').type === 'image/png', 'to a blob');

    // ---- one that draws a canvas of the page
    const shown = document.createElement('canvas');
    shown.width = 50; shown.height = 50;
    document.body.appendChild(shown);
    const control = shown.transferControlToOffscreen();
    const drawing = control.getContext('webgpu');
    drawing.configure({ device, format });
    fill(drawing, 0, 1, 0);
    const first = drawing.getCurrentTexture();
    assert(waitUntil(() => see(shown) === '0,255,0,255'), 'the page shows it: ' + see(shown));
    assert(drawing.getCurrentTexture() !== first, 'the frame ended its texture');
    fill(drawing, 1, 1, 0);
    assert(waitUntil(() => see(shown) === '255,255,0,255'), 'and the next: ' + see(shown));
    assert(threw(() => structuredClone(control, { transfer: [control] })) !== '', 'it stays here once it has a context');

    // ---- a worker has none
    const w = new Worker(URL.createObjectURL(new Blob([
        'postMessage({ gpu: new OffscreenCanvas(4, 4).getContext("webgpu") })'])));
    let answer = null;
    w.onmessage = (e) => { answer = e.data; };
    w.onerror = (e) => { answer = { error: e.message }; };
    assert(waitUntil(() => answer, { timeoutMs: 20000, wallMs: 2 }) && answer.gpu === null, 'null in a worker: ' + JSON.stringify(answer));
    w.terminate();

    assert(wrong.length === 0, 'no errors: ' + wrong.join('; '));
    console.log('offscreen webgpu ok');
}
