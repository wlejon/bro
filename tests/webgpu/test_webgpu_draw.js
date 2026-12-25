// WebGPU's drawing, checked by its pixels: a triangle on a canvas, seen on the
// page and by drawImage, and a textured, instanced, indexed scene whose depth
// test decides, read back from its texture.

const wait = (promise, what) => {
    let done = null;
    promise.then((value) => { done = { value }; }, (error) => { done = { error }; });
    assert(waitUntil(() => done), what + ' settles');
    if ('error' in done) throw done.error;
    return done.value;
};
const near = (p, q, by = 3) => q.every((v, i) => Math.abs(p[i] - v) <= by);

document.body.style.margin = '0';
const S = 64;
const canvas = document.createElement('canvas');
canvas.width = S; canvas.height = S;
canvas.style.cssText = `position:absolute; left:0; top:0; width:${S}px; height:${S}px;`;
document.body.appendChild(canvas);
flush();

const adapter = wait(navigator.gpu.requestAdapter(), 'requestAdapter');
if (!adapter) missingGpuContext('webgpu');
else run(wait(adapter.requestDevice(), 'requestDevice'));

function run(device) {
    const wrong = [];
    device.addEventListener('uncapturederror', (e) => wrong.push(e.error.message));

    // --- A triangle ------------------------------------------------------------
    const context = canvas.getContext('webgpu');
    assert(context instanceof GPUCanvasContext, "getContext('webgpu') is a GPUCanvasContext");
    assert(context === canvas.getContext('webgpu') && context.canvas === canvas, 'one context, of its canvas');
    assert(canvas.getContext('2d') === null, 'the canvas has no other context');
    const format = navigator.gpu.getPreferredCanvasFormat();
    context.configure({ device, format });
    const flat = device.createShaderModule({ code: `
        @vertex fn vs(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
            let p = array(vec2f(0.0, 0.9), vec2f(-0.9, -0.9), vec2f(0.9, -0.9));
            return vec4f(p[i], 0.0, 1.0);
        }
        @fragment fn fs() -> @location(0) vec4f { return vec4f(1.0, 0.5, 0.0, 1.0); }` });
    const triangle = device.createRenderPipeline({
        layout: 'auto', vertex: { module: flat }, fragment: { module: flat, targets: [{ format }] },
    });
    const texture = context.getCurrentTexture();
    assert(texture === context.getCurrentTexture(), 'the same texture all frame');
    assert(texture.width === S && texture.height === S && texture.format === format, "the canvas's size and format");
    {
        const encoder = device.createCommandEncoder();
        const pass = encoder.beginRenderPass({ colorAttachments: [{
            view: texture.createView(), clearValue: { r: 0, g: 0, b: 1, a: 1 }, loadOp: 'clear', storeOp: 'store' }] });
        pass.setPipeline(triangle);
        pass.draw(3);
        pass.end();
        device.queue.submit([encoder.finish()]);
    }
    const copy = document.createElement('canvas');
    copy.width = S; copy.height = S;
    const ctx = copy.getContext('2d');
    ctx.drawImage(canvas, 0, 0);
    const drawn = ctx.getImageData(S / 2, S / 2, 1, 1).data;
    assert(near(drawn, [255, 128, 0, 255]), `drawImage reads the triangle, got ${Array.from(drawn)}`);
    const inside = getPixel(S / 2, S / 2), outside = getPixel(3, 3);
    assert(near([inside.r, inside.g, inside.b], [255, 128, 0]), `the page shows the triangle, got ${JSON.stringify(inside)}`);
    assert(near([outside.r, outside.g, outside.b], [0, 0, 255]), `and the clear around it, got ${JSON.stringify(outside)}`);

    // --- Two textured quads, the nearer drawn first ------------------------------
    const shader = device.createShaderModule({ code: `
        struct Out { @builtin(position) at: vec4f, @location(0) uv: vec2f, @location(1) shade: f32 }
        @group(0) @binding(0) var<uniform> size: vec2f;
        @group(0) @binding(1) var picture: texture_2d<f32>;
        @group(0) @binding(2) var nearest: sampler;
        @vertex fn vs(@location(0) corner: vec2f, @location(1) place: vec3f, @location(2) shade: f32) -> Out {
            var out: Out;
            out.at = vec4f(place.xy + corner * size, place.z, 1.0);
            out.uv = vec2f(corner.x, 1.0 - corner.y);
            out.shade = shade;
            return out;
        }
        @fragment fn fs(in: Out) -> @location(0) vec4f {
            return vec4f(textureSample(picture, nearest, in.uv).rgb * in.shade, 1.0);
        }` });
    const pipeline = device.createRenderPipeline({
        layout: 'auto',
        vertex: { module: shader, entryPoint: 'vs', buffers: [
            { arrayStride: 8, attributes: [{ shaderLocation: 0, offset: 0, format: 'float32x2' }] },
            { arrayStride: 16, stepMode: 'instance', attributes: [
                { shaderLocation: 1, offset: 0, format: 'float32x3' }, { shaderLocation: 2, offset: 12, format: 'float32' }] },
        ] },
        fragment: { module: shader, entryPoint: 'fs', targets: [{ format: 'rgba8unorm' }] },
        depthStencil: { format: 'depth24plus', depthWriteEnabled: true, depthCompare: 'less' },
    });
    const filled = (data, usage) => {
        const buffer = device.createBuffer({ size: data.byteLength, usage: usage | GPUBufferUsage.COPY_DST });
        device.queue.writeBuffer(buffer, 0, data);
        return buffer;
    };
    const corners = filled(new Float32Array([0, 0, 1, 0, 0, 1, 1, 1]), GPUBufferUsage.VERTEX);
    const places = filled(new Float32Array([-1, -0.5, 0.2, 1, -0.5, -0.5, 0.7, 0.5]), GPUBufferUsage.VERTEX);
    const indices = filled(new Uint16Array([0, 1, 2, 2, 1, 3]), GPUBufferUsage.INDEX);
    const uniforms = filled(new Float32Array([1, 1]), GPUBufferUsage.UNIFORM);
    const picture = device.createTexture({ size: [2, 2], format: 'rgba8unorm',
        usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST });
    device.queue.writeTexture({ texture: picture }, new Uint8Array([
        255, 0, 0, 255, 0, 255, 0, 255,
        0, 0, 255, 255, 255, 255, 255, 255]), { bytesPerRow: 8 }, [2, 2]);
    const group = device.createBindGroup({ layout: pipeline.getBindGroupLayout(0), entries: [
        { binding: 0, resource: { buffer: uniforms } },
        { binding: 1, resource: picture.createView() },
        { binding: 2, resource: device.createSampler() }] });

    const target = device.createTexture({ size: [S, S], format: 'rgba8unorm',
        usage: GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.COPY_SRC });
    const depth = device.createTexture({ size: [S, S], format: 'depth24plus', usage: GPUTextureUsage.RENDER_ATTACHMENT });
    const encoder = device.createCommandEncoder();
    const pass = encoder.beginRenderPass({
        colorAttachments: [{ view: target.createView(), loadOp: 'clear', storeOp: 'store' }],
        depthStencilAttachment: { view: depth.createView(), depthClearValue: 1, depthLoadOp: 'clear', depthStoreOp: 'discard' },
    });
    pass.setPipeline(pipeline);
    pass.setBindGroup(0, group);
    pass.setVertexBuffer(0, corners);
    pass.setVertexBuffer(1, places);
    pass.setIndexBuffer(indices, 'uint16');
    pass.drawIndexed(6, 2);
    pass.end();
    device.queue.submit([encoder.finish()]);

    const readTexture = (from) => {
        const buffer = device.createBuffer({ size: 256 * S, usage: GPUBufferUsage.MAP_READ | GPUBufferUsage.COPY_DST });
        const copying = device.createCommandEncoder();
        copying.copyTextureToBuffer({ texture: from }, { buffer, bytesPerRow: 256 }, [from.width, from.height]);
        device.queue.submit([copying.finish()]);
        wait(buffer.mapAsync(GPUMapMode.READ), 'mapAsync');
        const bytes = new Uint8Array(buffer.getMappedRange()).slice();
        buffer.unmap();
        return (x, y) => Array.from(bytes.subarray(y * 256 + x * 4, y * 256 + x * 4 + 4));
    };
    const at = readTexture(target);
    for (const [x, y, colour, what] of [
        [8, 24, [255, 0, 0, 255], 'the near quad, first texel'],
        [24, 24, [0, 255, 0, 255], 'the near quad over the far one'],
        [40, 24, [0, 128, 0, 255], 'the far quad, shaded'],
        [8, 40, [0, 0, 255, 255], 'the near quad, second row'],
        [24, 40, [255, 255, 255, 255], 'the near quad over the far one, second row'],
        [40, 40, [128, 128, 128, 255], 'the far quad, second row'],
        [56, 24, [0, 0, 0, 0], 'the clear'],
        [8, 8, [0, 0, 0, 0], 'the clear above']])
        assert(near(at(x, y), colour), `${what} at ${x},${y}: ${colour}, got ${at(x, y)}`);

    // --- A 2D canvas into a texture -----------------------------------------------
    ctx.fillStyle = '#20c040';
    ctx.fillRect(0, 0, S, S);
    ctx.fillStyle = '#ff0000';
    ctx.fillRect(0, 0, S, 8);
    const from2d = device.createTexture({ size: [S, S], format: 'rgba8unorm',
        usage: GPUTextureUsage.COPY_DST | GPUTextureUsage.COPY_SRC | GPUTextureUsage.RENDER_ATTACHMENT });
    device.queue.copyExternalImageToTexture({ source: copy, flipY: true }, { texture: from2d }, [S, S]);
    const flipped = readTexture(from2d);
    assert(near(flipped(5, 5), [0x20, 0xc0, 0x40, 255]), `the canvas's bottom comes first, got ${flipped(5, 5)}`);
    assert(near(flipped(5, S - 3), [255, 0, 0, 255]), `and its top last, got ${flipped(5, S - 3)}`);

    advanceTime(16);
    assert(wrong.length === 0, 'no uncaptured errors: ' + wrong.join('; '));
    device.destroy();
    console.log('test_webgpu_draw PASSED');
}
