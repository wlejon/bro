// WebGPU without a canvas: a compute shader read back through a mapped range,
// error scopes, uncaptured errors, TypeErrors that name the member, the
// compiler's messages, pipelines made asynchronously, and the device's end.

const settle = (promise, what) => {
    let done = null;
    promise.then((value) => { done = { value }; }, (error) => { done = { error }; });
    assert(waitUntil(() => done), what + ' settles');
    return done;
};
const wait = (promise, what) => {
    const done = settle(promise, what);
    if ('error' in done) throw done.error;
    return done.value;
};
const throws = (fn) => {
    try { fn(); } catch (e) { return e; }
    return null;
};

const adapter = wait(navigator.gpu.requestAdapter(), 'requestAdapter');
if (!adapter) missingGpuContext('webgpu');
else run(wait(adapter.requestDevice({ label: 'the device' }), 'requestDevice'));

function run(device) {
    assert(adapter instanceof GPUAdapter && device instanceof GPUDevice, 'instances of their interfaces');
    assert(device.label === 'the device' && device.queue instanceof GPUQueue, 'its label and queue');
    assert(device.features.has('core-features-and-limits') && device.limits.maxBindGroups === 4, 'features and limits');
    const { STORAGE, COPY_SRC, COPY_DST, MAP_READ } = GPUBufferUsage;

    // --- Compute -------------------------------------------------------------------
    const N = 256;
    const code = `
        override factor: u32 = 1u;
        @group(0) @binding(0) var<storage, read_write> values: array<u32>;
        @compute @workgroup_size(64) fn main(@builtin(global_invocation_id) id: vec3u) {
            values[id.x] = values[id.x] * factor + id.x;
        }`;
    const module = device.createShaderModule({ code });
    const compute = { module, entryPoint: 'main', constants: { factor: 3 } };
    const pipeline = wait(device.createComputePipelineAsync({ layout: 'auto', compute }), 'createComputePipelineAsync');
    assert(pipeline instanceof GPUComputePipeline, 'a GPUComputePipeline');
    const storage = device.createBuffer({ size: N * 4, usage: STORAGE | COPY_SRC, mappedAtCreation: true });
    assert(storage.mapState === 'mapped', 'mapped at creation');
    new Uint32Array(storage.getMappedRange()).fill(7);
    storage.unmap();
    const result = device.createBuffer({ size: N * 4, usage: MAP_READ | COPY_DST });
    const group = device.createBindGroup({ layout: pipeline.getBindGroupLayout(0),
        entries: [{ binding: 0, resource: { buffer: storage } }] });
    const encoder = device.createCommandEncoder();
    const pass = encoder.beginComputePass();
    pass.setPipeline(pipeline);
    pass.setBindGroup(0, group);
    pass.dispatchWorkgroups(N / 64);
    pass.end();
    encoder.copyBufferToBuffer(storage, 0, result, 0, N * 4);
    device.queue.submit([encoder.finish()]);
    wait(device.queue.onSubmittedWorkDone(), 'onSubmittedWorkDone');
    const mapping = result.mapAsync(GPUMapMode.READ);
    assert(result.mapState === 'pending', 'pending until it is mapped');
    wait(mapping, 'mapAsync');
    const range = result.getMappedRange();
    const values = new Uint32Array(range);
    const bad = values.findIndex((v, i) => v !== 21 + i);
    assert(values.length === N && bad === -1, `every value is 7 * 3 + its index, not at ${bad}: ${values[bad]}`);
    result.unmap();
    assert(range.byteLength === 0 && result.mapState === 'unmapped', 'unmap detaches the ArrayBuffer');

    // --- Error scopes ----------------------------------------------------------------
    device.pushErrorScope('validation');
    device.pushErrorScope('out-of-memory');
    device.createBuffer({ size: 16, usage: MAP_READ | STORAGE });
    assert(wait(device.popErrorScope(), 'popErrorScope') === null, 'the scope of another filter has none');
    const error = wait(device.popErrorScope(), 'popErrorScope');
    assert(error instanceof GPUValidationError && error instanceof GPUError && error.message, 'the outer one has it');
    const none = settle(device.popErrorScope(), 'popErrorScope without a scope');
    assert(none.error && none.error.name === 'OperationError', 'without a scope: an OperationError');

    let heard = null;
    device.onuncapturederror = (e) => { heard = e.error; e.preventDefault(); };
    device.createBuffer({ size: 16, usage: MAP_READ | STORAGE });
    assert(heard === null, 'not told within the call');
    assert(waitUntil(() => heard), 'uncapturederror is dispatched');
    assert(heard instanceof GPUValidationError, 'with the error');

    // --- What is thrown ------------------------------------------------------------
    for (const [what, fn, member] of [
        ['a missing member', () => device.createBuffer({ usage: STORAGE }), 'size'],
        ['an integer out of range', () => device.createBuffer({ size: -1, usage: STORAGE }), 'size'],
        ['an unknown format', () => device.createTexture({ size: [1], format: 'rgb8', usage: 4 }), 'format'],
        ['a wrong object', () => device.createBindGroup({ layout: {}, entries: [] }), 'layout'],
        ['a member further down', () => device.createRenderPipeline({ layout: 'auto', vertex: { module },
            fragment: { module, targets: [{ format: 'none' }] } }), 'fragment.targets[0].format']]) {
        const e = throws(fn);
        assert(e instanceof TypeError && e.message.includes(member), `${what}: a TypeError naming ${member}, got ${e}`);
    }

    // --- The compiler's messages, and a pipeline that fails ----------------------------
    device.pushErrorScope('validation');
    const broken = device.createShaderModule({ code: 'fn f() -> f32 {\n  return nothing;\n}' });
    assert(wait(device.popErrorScope(), 'popErrorScope') instanceof GPUValidationError, 'a module that does not compile');
    const info = wait(broken.getCompilationInfo(), 'getCompilationInfo');
    assert(info.messages.length > 0 && info.messages[0].type === 'error' && info.messages[0].lineNum === 2,
           `the message is of line 2: ${info.messages.map((m) => `${m.type} ${m.lineNum}: ${m.message}`)}`);
    const failed = settle(device.createComputePipelineAsync({ layout: 'auto', compute: { module: broken } }), 'the pipeline');
    assert(failed.error instanceof GPUPipelineError && failed.error.reason === 'validation', `a GPUPipelineError, got ${failed.error}`);

    // --- The end ------------------------------------------------------------------------
    device.destroy();
    const lost = wait(device.lost, 'device.lost');
    assert(lost.reason === 'destroyed', `lost by destroy(), got ${lost.reason}`);
    console.log('test_webgpu_compute PASSED');
}
