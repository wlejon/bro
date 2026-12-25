// WebGPU's cold half, as JavaScript: navigator.gpu, GPUAdapter, GPUDevice, the
// errors, and what is only read (features, limits, information). The rest are
// C++ classes (webgpu_*.cpp), which a GPUDevice makes through its handle.
// `__bro_webgpu` is the way between the two; docs/webgpu-api.js has the page.
(function () {
    'use strict';

    const g = globalThis;
    const hooks = g.__bro_webgpu;
    if (!hooks) return;

    const key = {};   // what the constructors a page may not call are given
    function guard(k) {
        if (k !== key) throw new TypeError('Illegal constructor');
    }

    // ---- Constants ---------------------------------------------------------------

    function constants(name, values) {
        const o = {};
        for (const k of Object.keys(values)) Object.defineProperty(o, k, { value: values[k], enumerable: true });
        Object.defineProperty(o, Symbol.toStringTag, { value: name });
        g[name] = o;
    }
    constants('GPUBufferUsage', {
        MAP_READ: 0x1, MAP_WRITE: 0x2, COPY_SRC: 0x4, COPY_DST: 0x8, INDEX: 0x10, VERTEX: 0x20, UNIFORM: 0x40,
        STORAGE: 0x80, INDIRECT: 0x100, QUERY_RESOLVE: 0x200,
    });
    constants('GPUTextureUsage', { COPY_SRC: 0x1, COPY_DST: 0x2, TEXTURE_BINDING: 0x4, STORAGE_BINDING: 0x8, RENDER_ATTACHMENT: 0x10 });
    constants('GPUShaderStage', { VERTEX: 0x1, FRAGMENT: 0x2, COMPUTE: 0x4 });
    constants('GPUMapMode', { READ: 0x1, WRITE: 0x2 });
    constants('GPUColorWrite', { RED: 0x1, GREEN: 0x2, BLUE: 0x4, ALPHA: 0x8, ALL: 0xf });

    // ---- What is only read -------------------------------------------------------

    /** A read-only set of strings. */
    class NameSet {
        #names;
        constructor(k, names) {
            guard(k);
            this.#names = new Set(names);
        }
        get size() { return this.#names.size; }
        has(name) { return this.#names.has(String(name)); }
        forEach(fn, self) { for (const n of this.#names) fn.call(self, n, n, this); }
        keys() { return this.#names.values(); }
        values() { return this.#names.values(); }
        entries() { return this.#names.entries(); }
        [Symbol.iterator]() { return this.#names.values(); }
    }
    class GPUSupportedFeatures extends NameSet {}
    class WGSLLanguageFeatures extends NameSet {}

    /** A class whose instances read `names` off what they were made of. */
    function record(C, names) {
        const from = new WeakMap();
        for (const name of names)
            Object.defineProperty(C.prototype, name, {
                enumerable: true, configurable: true,
                get() {
                    const values = from.get(this);
                    if (!values) throw new TypeError('Illegal invocation');
                    return values[name];
                },
            });
        return (values) => {
            const o = Object.create(C.prototype);
            from.set(o, values);
            return o;
        };
    }
    class GPUSupportedLimits { constructor() { guard(); } }
    class GPUAdapterInfo { constructor() { guard(); } }
    class GPUDeviceLostInfo { constructor() { guard(); } }
    class GPUCompilationInfo { constructor() { guard(); } }
    class GPUCompilationMessage { constructor() { guard(); } }
    const makeLimits = record(GPUSupportedLimits, [
        'maxTextureDimension1D', 'maxTextureDimension2D', 'maxTextureDimension3D', 'maxTextureArrayLayers', 'maxBindGroups',
        'maxBindGroupsPlusVertexBuffers', 'maxBindingsPerBindGroup', 'maxDynamicUniformBuffersPerPipelineLayout',
        'maxDynamicStorageBuffersPerPipelineLayout', 'maxSampledTexturesPerShaderStage', 'maxSamplersPerShaderStage',
        'maxStorageBuffersPerShaderStage', 'maxStorageTexturesPerShaderStage', 'maxUniformBuffersPerShaderStage',
        'maxUniformBufferBindingSize', 'maxStorageBufferBindingSize', 'minUniformBufferOffsetAlignment',
        'minStorageBufferOffsetAlignment', 'maxVertexBuffers', 'maxBufferSize', 'maxVertexAttributes',
        'maxVertexBufferArrayStride', 'maxInterStageShaderVariables', 'maxColorAttachments',
        'maxColorAttachmentBytesPerSample', 'maxComputeWorkgroupStorageSize', 'maxComputeInvocationsPerWorkgroup',
        'maxComputeWorkgroupSizeX', 'maxComputeWorkgroupSizeY', 'maxComputeWorkgroupSizeZ', 'maxComputeWorkgroupsPerDimension',
    ]);
    const makeInfo = record(GPUAdapterInfo, ['vendor', 'architecture', 'device', 'description', 'subgroupMinSize', 'subgroupMaxSize', 'isFallbackAdapter']);
    const makeLostInfo = record(GPUDeviceLostInfo, ['reason', 'message']);
    const makeCompilationInfo = record(GPUCompilationInfo, ['messages']);
    const makeCompilationMessage = record(GPUCompilationMessage, ['message', 'type', 'lineNum', 'linePos', 'offset', 'length']);
    hooks.compilationInfo = (messages) => makeCompilationInfo({ messages: Object.freeze(messages.map(makeCompilationMessage)) });

    // ---- Errors ------------------------------------------------------------------

    class GPUError {
        #message;
        constructor(message) {
            if (new.target === GPUError) throw new TypeError('Illegal constructor');
            this.#message = String(message);
        }
        get message() { return this.#message; }
    }
    class GPUValidationError extends GPUError { constructor(message) { super(message); } }
    class GPUOutOfMemoryError extends GPUError { constructor(message) { super(message); } }
    class GPUInternalError extends GPUError { constructor(message) { super(message); } }
    const errorClasses = { 'validation': GPUValidationError, 'out-of-memory': GPUOutOfMemoryError, 'internal': GPUInternalError };
    const makeError = (type, message) => new errorClasses[type](message);

    class GPUPipelineError extends g.DOMException {
        #reason;
        constructor(message, options) {
            const reason = options && options.reason;
            if (reason !== 'validation' && reason !== 'internal')
                throw new TypeError('GPUPipelineError: reason is "' + reason + '", not a GPUPipelineErrorReason');
            super(message === undefined ? '' : String(message), 'GPUPipelineError');
            this.#reason = reason;
        }
        get reason() { return this.#reason; }
    }
    hooks.pipelineError = (message, reason) => new GPUPipelineError(message, { reason });

    class GPUUncapturedErrorEvent extends g.Event {
        #error;
        constructor(type, init) {
            if (!init || !(init.error instanceof GPUError)) throw new TypeError('GPUUncapturedErrorEvent: error is not a GPUError');
            super(type, init);
            this.#error = init.error;
        }
        get error() { return this.#error; }
    }

    // ---- GPUDevice ---------------------------------------------------------------

    class GPUDevice extends EventTarget {
        #h;
        #queue;
        #features;
        #limits;
        #info;
        #lost;
        #onerror = null;
        #listening = false;
        constructor(k, adapter, info, descriptor) {
            guard(k);
            super();
            let settle;
            this.#lost = new Promise((resolve) => { settle = resolve; });
            const made = hooks.requestDevice(adapter, descriptor, (what, kind, message) => {
                if (what === 'lost') {
                    settle(makeLostInfo({ reason: kind, message }));
                    return false;
                }
                // Logged, unless a listener says it has seen to it.
                return this.dispatchEvent(new GPUUncapturedErrorEvent('uncapturederror', { error: makeError(kind, message), cancelable: true }));
            });
            this.#h = made.handle;
            this.#queue = made.queue;
            this.#features = new GPUSupportedFeatures(key, made.features);
            this.#limits = makeLimits(made.limits);
            this.#info = info;
        }
        static handleOf(device) { return device.#h; }

        get label() { return this.#h.label; }
        set label(v) { this.#h.label = v; }
        get features() { return this.#features; }
        get limits() { return this.#limits; }
        get adapterInfo() { return this.#info; }
        get queue() { return this.#queue; }
        get lost() { return this.#lost; }
        get onuncapturederror() { return this.#onerror; }
        set onuncapturederror(fn) {
            this.#onerror = typeof fn === 'function' ? fn : null;
            if (!this.#onerror || this.#listening) return;
            this.#listening = true;
            this.addEventListener('uncapturederror', (e) => (this.#onerror ? this.#onerror.call(this, e) : undefined));
        }

        destroy() { this.#h.destroy(); }
        createBuffer(d) { return this.#h.createBuffer(d); }
        createTexture(d) { return this.#h.createTexture(d); }
        createSampler(d) { return this.#h.createSampler(d); }
        importExternalTexture(d) { return this.#h.importExternalTexture(d); }
        createBindGroupLayout(d) { return this.#h.createBindGroupLayout(d); }
        createPipelineLayout(d) { return this.#h.createPipelineLayout(d); }
        createBindGroup(d) { return this.#h.createBindGroup(d); }
        createShaderModule(d) { return this.#h.createShaderModule(d); }
        createComputePipeline(d) { return this.#h.createComputePipeline(d); }
        createRenderPipeline(d) { return this.#h.createRenderPipeline(d); }
        createComputePipelineAsync(d) { return this.#h.createComputePipelineAsync(d); }
        createRenderPipelineAsync(d) { return this.#h.createRenderPipelineAsync(d); }
        createCommandEncoder(d) { return this.#h.createCommandEncoder(d); }
        createRenderBundleEncoder(d) { return this.#h.createRenderBundleEncoder(d); }
        createQuerySet(d) { return this.#h.createQuerySet(d); }
        pushErrorScope(filter) { this.#h.pushErrorScope(filter); }
        popErrorScope() {
            try {
                const e = this.#h.popErrorScope();
                return Promise.resolve(e ? makeError(e[0], e[1]) : null);
            } catch (e) {
                return Promise.reject(e);
            }
        }
    }
    const deviceHandle = GPUDevice.handleOf;
    delete GPUDevice.handleOf;
    /** The handle in a GPUDevice; undefined for anything else. */
    hooks.handleOf = (device) => (device instanceof GPUDevice ? deviceHandle(device) : undefined);

    // ---- GPUAdapter, GPU ---------------------------------------------------------

    class GPUAdapter {
        #h;
        #features;
        #limits;
        #info;
        constructor(k, from) {
            guard(k);
            this.#h = from.handle;
            this.#features = new GPUSupportedFeatures(key, from.features);
            this.#limits = makeLimits(from.limits);
            this.#info = makeInfo(from.info);
        }
        get features() { return this.#features; }
        get limits() { return this.#limits; }
        get info() { return this.#info; }
        get isFallbackAdapter() { return this.#info.isFallbackAdapter; }
        requestDevice(descriptor) {
            try {
                return Promise.resolve(new GPUDevice(key, this.#h, this.#info, descriptor));
            } catch (e) {
                return Promise.reject(e);
            }
        }
        requestAdapterInfo() { return Promise.resolve(this.#info); }
    }

    class GPU {
        #languageFeatures = new WGSLLanguageFeatures(key, hooks.languageFeatures);
        constructor(k) { guard(k); }
        get wgslLanguageFeatures() { return this.#languageFeatures; }
        getPreferredCanvasFormat() { return hooks.preferredFormat; }
        requestAdapter(options) {
            try {
                const o = options ?? {};
                const power = o.powerPreference;
                if (power !== undefined && power !== 'low-power' && power !== 'high-performance')
                    throw new TypeError('requestAdapter: powerPreference is "' + power + '", not a GPUPowerPreference');
                // There is one adapter, the GPU the page is drawn with, and it is of either level.
                const level = o.featureLevel === undefined ? 'core' : String(o.featureLevel);
                if (level !== 'core' && level !== 'compatibility') return Promise.resolve(null);
                const from = hooks.requestAdapter();
                if (!from || (o.forceFallbackAdapter && !from.info.isFallbackAdapter)) return Promise.resolve(null);
                return Promise.resolve(new GPUAdapter(key, from));
            } catch (e) {
                return Promise.reject(e);
            }
        }
    }

    const classes = {
        GPU, GPUAdapter, GPUAdapterInfo, GPUDevice, GPUSupportedFeatures, GPUSupportedLimits, WGSLLanguageFeatures,
        GPUError, GPUValidationError, GPUOutOfMemoryError, GPUInternalError, GPUPipelineError, GPUUncapturedErrorEvent,
        GPUDeviceLostInfo, GPUCompilationInfo, GPUCompilationMessage,
    };
    for (const name of Object.keys(classes)) g[name] = classes[name];
    for (const all of [classes, hooks.classes])
        for (const name of Object.keys(all))
            if (all[name]) Object.defineProperty(all[name].prototype, Symbol.toStringTag, { value: name, configurable: true });
    hooks.gpu = new GPU(key);
})();
